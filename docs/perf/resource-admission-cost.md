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

Results: pending jobs 261130-140909-b7c200 (attribution) and 261130-140913-d63ffa (counts).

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
| refund `n > 0` (`reset`, destructor) | ancestors `used -= n` (relaxed), then the leaf `used -= n` (release) | same; if the leaf's result is exactly `ORPHAN`, acquire fence, free the state and release its parent handle | 1 per level (same) |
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
