#!/bin/bash
# A2: Detent's ownership bench (benchmarks/resource_ownership_bench.cc at the adoption head) built against
#   main     Detent's pre-adoption headers (JOB_REF_MAIN)
#   before   the adoption head's headers over allocators at JOB_REF_BEFORE
#   after    the adoption head's headers over this tree
#   again    main once more (the A/A)
# Rounds rotate the arm order; each value is the median over rounds in ns per operation. A row passes
# when after/main - 1 is within the A/A noise (the largest |again/main - 1| over rounds), or below 1.
#   ab.sh OUT [ROUNDS]   with --ref MAIN=<Detent>@<pre-adoption> --ref HEAD=<Detent>@<adoption head>
#                        --ref BEFORE=<allocators>@<before>
set -euo pipefail
tree=$(cd "$(dirname "$0")/../.." && pwd)
main=${JOB_REF_MAIN:?--ref MAIN=Detent@pre-adoption}
head=${JOB_REF_HEAD:?--ref HEAD=Detent@adoption head}
before=${JOB_REF_BEFORE:?--ref BEFORE=allocators@before}
mkdir -p "$1"
out=$(cd "$1" && pwd)
rounds=${2:-11}
cxx=/usr/local/opt/llvm/bin/clang++
"$cxx" --version | head -1 | tee "$out/toolchain.txt"
grep -q 'clang version 23.1.2' "$out/toolchain.txt"
flags=(-std=c++20 -O3 -DNDEBUG)
bench=$head/benchmarks/resource_ownership_bench.cc
git -C "$before" rev-parse HEAD > "$out/before.txt"
git -C "$tree" rev-parse HEAD > "$out/after.txt"
"$cxx" "${flags[@]}" -I "$main/include" "$bench" -o "$out/main.bin"
"$cxx" "${flags[@]}" -I "$head/include" -I "$before/include" "$bench" -o "$out/before.bin"
"$cxx" "${flags[@]}" -I "$head/include" -I "$tree/include" "$bench" -o "$out/after.bin"

/usr/local/bin/python3 -I - "$out" "$rounds" <<'PY'
import json, re, statistics, subprocess, sys
from pathlib import Path

out, rounds = Path(sys.argv[1]), int(sys.argv[2])
arms = ["main", "before", "after", "again"]
samples, sizes = {}, {}
for index in range(rounds):
    for arm in arms[index % 4:] + arms[:index % 4]:
        text = subprocess.run([out / (("main" if arm == "again" else arm) + ".bin")], check=True,
                              capture_output=True, text=True).stdout
        for m in re.finditer(r"^(\S+) operations=(\d+) seconds=([\d.e-]+)", text, re.M):
            samples.setdefault(m[1], {}).setdefault(arm, []).append(float(m[3]) / int(m[2]) * 1e9)
        line = text.splitlines()[0]
        sizes[arm] = dict((k, int(v)) for k, v in re.findall(r"(\w+)=(\d+)", line))
print("SIZES " + json.dumps(sizes))
ok = True
for row, by_arm in samples.items():
    med = {arm: round(statistics.median(v), 3) for arm, v in by_arm.items()}
    noise = max(abs(a / m - 1) for a, m in zip(by_arm["again"], by_arm["main"]))
    ratio = med["after"] / med["main"]
    passed = ratio - 1 <= noise
    ok &= passed
    print("AB " + json.dumps({"row": row, "ns": med, "before_over_main": round(med["before"] / med["main"], 4),
                              "after_over_main": round(ratio, 4), "aa_noise": round(noise, 4),
                              "after_minus_main_ns": round(med["after"] - med["main"], 3), "within_aa": passed}),
          flush=True)
print(f"AB {'PASS' if ok else 'FAIL'}: every row's after/main within its A/A noise")
sys.exit(0 if ok else 1)
PY
