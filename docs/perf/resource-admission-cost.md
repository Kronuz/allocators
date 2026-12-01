# Admission and account costs

Detent's adoption of `ByteAccount`, `ByteCharge` and `PagedStorage` (Detent's
`docs/perf/resource-adoption.md`) lost four rows against Detent's own copies:

| Row | Detent copy | allocators:51da477 | Measured cost |
|---|---:|---:|---|
| account construction | 1.44 ns | 62.95 ns | the account's state is a heap block |
| root admission | 15.78 ns | 26.44 ns | +10.7 ns |
| depth-eight admission | 88.79 ns | 101.25 ns | +12.5 ns |
| single-page arena | 70.46 ns | 101.06 ns | +30.6 ns |

Detent's copies kept a raw ledger pointer in each ticket and paged storage, with the ledger
required to outlive them. allocators states the opposite: a charge and a `PagedStorage` keep the
account's counter state alive after the account is gone. It keeps that state behind a
`std::shared_ptr`, so every charge and every paged storage takes and drops a reference: two atomic
read-modify-writes each.

## Attribution (A1)

`bench/admission/attribution.sh` builds Detent's ownership bench against Detent's pre-adoption
headers, against this tree, and against two one-change variants: `charge-ref.patch` (a charge
refers to its account's state without owning it) and `arena-ref.patch` (paged storage refers to its
account without sharing it). The variants drop the lifetime guarantee; they only attribute.
`account_parts.cc` splits an account's construction. `bench/admission/counts.sh` counts how often
Detent's workloads run each operation.

Attribution, job 261130-185454-4b7f27 (exclusive, thermally gated, 21 rounds, allocators:f09112d,
which is 51da477 plus probes). "A/A" is the largest per-round |again/main - 1| of the row.

| Row | Detent copy | 51da477 | Gap | charge-ref saves | arena-ref saves | A/A |
|---|---:|---:|---:|---:|---:|---:|
| account construction | 1.16 ns | 51.60 ns | +50.4 ns | none (-3.9) | none (-3.4) | 54% |
| root admission | 14.67 ns | 23.72 ns | +9.1 ns | 9.3 ns | none (-1.3) | 21% |
| depth-eight admission | 80.80 ns | 91.77 ns | +11.0 ns | 10.0 ns | none (-5.2) | 26% |
| single-page arena | 69.44 ns | 88.70 ns | +19.3 ns | none (-0.1) | 21.3 ns | 34% |

Charge-by-reference recovers root admission (9.3 of 9.1 ns) and depth-eight admission (10.0 of 11.0
ns); the arena's account handle costs 21.3 ns of the single-page arena's 19.3 ns gap. Neither
variant moves account construction. The A/A spread is wide against these gaps, so the savings
attribute causes; they are not precise to the nanosecond.

Account construction splits (`account_parts.cc`): `make_shared` of the state 50.5 ns, `new` and
`delete` of the state 42.5 ns, `operator new` of 96 bytes and its delete 38.3 ns, the whole account
54.0 ns. The gap over Detent's copy is the state's heap allocation, shared by every ownership
scheme that keeps the counters alive past the account.

Counts per operation, jobs 261130-140913-d63ffa and 261130-184606-a18d16 (light, Detent at the
adoption head 940dcffd):

| Workload | Per | Accounts | Shares | Admits | Arenas | Pages |
|---|---|---:|---:|---:|---:|---:|
| full publication, 10,000 knobs, 1 namespace | publication | 3 | 10,099 | 43,915 | 10,099 | 10,114 |
| full publication, 10,000 knobs, 1,000 namespaces | publication | 3 | 18,002 | 117,010 | 18,002 | 18,002 |
| reader first read, core | first read | 1 | 0 | 5 | 0 | 0 |
| reader first read, Client | first read | 3 | 1 | 13 | 1 | 1 |
| warm read, core or pinned | read | 0 | 0 | 0 | 0 | 0 |
| publisher cycle, 1 namespace | cycle | 0 | 12 | 125 | 12 | 16 |
| publisher cycle, 300 namespaces | cycle | 0 | 12 | 106 | 12 | 14 |
| authority durable write | knob written | 0 | 0 | 0 | 0 | 0 |

Every admission is at depth one. d63ffa stopped at the publisher cycle over 1,000 namespaces: the
adoption head's test writer refuses that store ("local disk admission pressure", its disk ledger),
so `counts.sh` runs the cycle at 1 and 300 namespaces.

## Proposed recovery: bytes keep the state alive

The reference a charge takes duplicates what its bytes already say: a charge with bytes is counted
in its account's `used` word, which admission and refund already update atomically. The state can
live while it has a handle or any charged bytes, with one bit of `used` marking "no handles left".
A charge then costs exactly what Detent's copy cost (one compare-and-swap and one subtract per
level); only handles count references.

The state becomes one `new`-allocated block with an intrusive handle count, in place of
`make_shared`'s control block. A handle is a `ByteAccount` (an account, a `share()`, a
`PagedStorage`'s account) or a child state's reference to its parent. `ByteAccount`, `ByteCharge`
and `PagedStorage` keep their signatures and stated lifetimes.

Words of a state: `handles` (count) and `used` (bytes, with `ORPHAN`, its top bit, set once
`handles` reaches zero). A state is in one of three states:

- held: `handles > 0`, `ORPHAN` clear; `used` holds the charged bytes.
- orphaned: `handles == 0`, `used == ORPHAN | b` with `b > 0`; only charges refer to it.
- freed: deleted, by the one transition that leaves `handles == 0` and `used == ORPHAN`.

| Event | held | orphaned | Atomics (Detent's copy) |
|---|---|---|---|
| construct root | new state, `handles = 1`, `used = 0` | | none (none) |
| construct child | new state, `handles = 1`; parent `handles += 1` | parent cannot be orphaned: the caller holds it | 1 (1: the parent `shared_ptr`) |
| `share()`, `PagedStorage` construction or move | `handles += 1` (relaxed) | unreachable: needs a handle | 1 (none) |
| handle destroyed, not the last | `handles -= 1` (acq_rel) | unreachable | 1 (none) |
| last handle destroyed | `handles` to 0, then `used.fetch_or(ORPHAN)` (acq_rel); if `used` was 0, free the state and release its parent handle; else orphaned | unreachable | 2 (none) |
| `admit(n)` | each level CAS `used += n` (relaxed), leaf first; pressure rolls back the levels taken; `ORPHAN` is clear at every level (the caller holds the leaf, each state holds its parent) | unreachable: needs a handle | 1 CAS per level (same) |
| refund `n > 0` (`reset`, destructor) | ancestors `used -= n` (relaxed), then the leaf `used -= n` (acq_rel) | same; if the leaf's result is exactly `ORPHAN`, free the state and release its parent handle | 1 per level (same) |
| refund of a zero-byte charge | nothing | nothing | 0 (1 per level) |
| charge move, swap, `absorb` | no counter changes: bytes move between charges of one state | same | 0 (0) |
| `used()`, `peak()`, `limit()` | load through a handle; `ORPHAN` is clear | unreachable: needs a handle | load (same) |

What each transition relies on:

- A state with charged bytes in its own `used` is alive, and a live state holds its parent, so a
  refund walks a live chain until its leaf subtraction; the leaf goes last for that reason.
- Only the leaf's word decides a free: an ancestor reaches `handles == 0` only after every child
  state is freed, and a child is freed only after every refund through it has subtracted its
  ancestors.
- Exactly one transition frees: the `fetch_or` that finds `used == 0`, or the refund whose
  subtraction leaves exactly `ORPHAN`. Both are read-modify-writes on one word.
- A zero-byte charge does not retain the state; it only compares its pointer in `absorb`, which
  never dereferences it.
- `ORPHAN` takes the top bit of `used`: admission compares against `min(limit, ORPHAN - 1)`, so a
  limit above 2^63 - 1 bytes admits at most 2^63 - 1. `limit()` still returns the limit given.

Expected effect, from the counts above: root and depth-eight admission and every charged
allocation return to Detent's atomics; a single-page arena keeps one handle reference (two
atomics) for the guarantee that it outlives its account. Account construction keeps its heap block
but drops `shared_ptr`'s control-block dispatch.

## Recovery (A2)

A/B, job 261130-185448-78cb05 (exclusive after thermal-gate, 15 rounds, allocators:48e2c90; the
headers are unchanged since). The A/A band is the largest per-round |again/main - 1|, 16-45% here.

| Row | Detent copy | 51da477 | 48e2c90 | Within A/A |
|---|---:|---:|---:|---|
| account construction | 1.39 ns | 58.71 ns | 56.11 ns | no: +54.7 ns |
| root admission | 14.17 ns | 21.67 ns | 15.97 ns | yes |
| depth-eight admission | 81.40 ns | 93.27 ns | 85.60 ns | yes |
| single-page arena | 67.54 ns | 94.45 ns | 88.57 ns | no: +21.0 ns |

Account construction keeps its heap block, as the lifecycle table states: a first read pays it once
(core) or three times (Client), a publication three times, a warm read, a publisher cycle and a
durable write never. The lead accepted that gap (Detent D167). The single-page arena keeps one
handle reference and its own state walk: 12 per publisher cycle, 10,099 to 18,002 per full
publication, 1 per Client first read. That gap goes to the lead. The throttled interim run
261130-143033-4baa7a had it at +10.8 ns, inside its wider band.
