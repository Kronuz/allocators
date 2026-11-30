#!/bin/bash
# A1 attribution of resource-adoption's losing rows by one-change A/Bs. Detent's ownership bench
# (benchmarks/resource_ownership_bench.cc at the adoption head) is built against:
#   main     Detent's pre-adoption headers (JOB_REF_MAIN)
#   branch   the adoption head's headers over this allocators tree
#   charge   branch plus charge-ref.patch: a charge refers to its account's state without owning it
#   arena    charge plus arena-ref.patch: paged storage refers to its account without sharing it
#   again    main once more (the A/A)
# charge and arena are attribution only: they drop the lifetime guarantees the API states.
# account_parts.cc splits the branch's account construction. Rounds rotate the arm order; each value
# is the median over rounds, in ns per operation.
#   attribution.sh OUT [ROUNDS]   with --ref MAIN=<Detent>@<pre-adoption> --ref HEAD=<Detent>@<adoption head>
set -euo pipefail
tree=$(cd "$(dirname "$0")/../.." && pwd)
main=${JOB_REF_MAIN:?--ref MAIN=Detent@pre-adoption}
head=${JOB_REF_HEAD:?--ref HEAD=Detent@adoption head}
mkdir -p "$1"
out=$(cd "$1" && pwd)
rounds=${2:-7}
cxx=/usr/local/opt/llvm/bin/clang++
"$cxx" --version | head -1 | tee "$out/toolchain.txt"
grep -q 'clang version 23.1.2' "$out/toolchain.txt"
flags=(-std=c++20 -O3 -DNDEBUG)
bench=$head/benchmarks/resource_ownership_bench.cc

variant() { # NAME PATCH...: this tree's headers with the patches applied
	local dir=$out/$1
	shift
	rm -rf "$dir"
	mkdir -p "$dir"
	cp -R "$tree/include" "$dir/"
	for patch in "$@"; do patch -s -d "$dir" -p1 < "$tree/bench/admission/$patch"; done
}
variant branch
variant charge charge-ref.patch
variant arena charge-ref.patch arena-ref.patch
"$cxx" "${flags[@]}" -I "$main/include" "$bench" -o "$out/main.bin"
for arm in branch charge arena; do
	"$cxx" "${flags[@]}" -I "$head/include" -I "$out/$arm/include" "$bench" -o "$out/$arm.bin"
done
"$cxx" "${flags[@]}" -I "$out/branch/include" "$tree/bench/admission/account_parts.cc" -o "$out/parts.bin"

/usr/local/bin/python3 -I - "$out" "$rounds" <<'PY'
import json, re, statistics, subprocess, sys
from pathlib import Path

out, rounds = Path(sys.argv[1]), int(sys.argv[2])
arms = ["main", "branch", "charge", "arena", "again"]
samples = {}
for index in range(rounds):
    order = arms[index % len(arms):] + arms[:index % len(arms)]
    for arm in order + ["parts"]:
        binary = out / (("main" if arm == "again" else arm) + ".bin")
        text = subprocess.run([binary], check=True, capture_output=True, text=True).stdout
        for m in re.finditer(r"^(\S+) operations=(\d+) seconds=([\d.e-]+)", text, re.M):
            samples.setdefault(m[1], {}).setdefault(arm, []).append(float(m[3]) / int(m[2]) * 1e9)
for row, by_arm in samples.items():
    med = {arm: round(statistics.median(v), 3) for arm, v in by_arm.items()}
    cell = {"row": row, "ns": med}
    if "main" in med:
        aa = [a / m for a, m in zip(by_arm["again"], by_arm["main"])]
        cell["aa_noise"] = round(max(abs(x - 1) for x in aa), 4)
        cell["branch_minus_main"] = round(med["branch"] - med["main"], 3)
        cell["charge_ref_saves"] = round(med["branch"] - med["charge"], 3)
        cell["arena_ref_saves"] = round(med["charge"] - med["arena"], 3)
    print("ATTRIBUTION " + json.dumps(cell), flush=True)
PY
