#!/bin/bash
# A1 call counts: how often Detent's real workloads run each accounting operation that
# resource-adoption's losing rows time. Detent at the adoption head (JOB_REF_HEAD) is built over this
# allocators tree with counts.patch applied; each program prints its counts at exit. A per-operation
# count is the difference of two runs that differ only in the number of operations, divided by it.
#   counts.sh OUT    with --ref HEAD=<Detent>@<adoption head>
# Workloads: the reader's first read (first_read_core --core, first_read_phases --client: one read per
# process), warm reads (reader_bench, core and pinned), the publisher's cycle with the agent store's
# admission (publisher_cycles.cc; at 1 and 300 namespaces, since the adoption head's test writer refuses
# 1,000 with "local disk admission pressure"), a full publication (first_read_phases --generate) and the
# authority's durable writes (detent_authority_durable_bench).
set -euo pipefail
tree=$(cd "$(dirname "$0")/../.." && pwd)
head=${JOB_REF_HEAD:?--ref HEAD=Detent@adoption head}
mkdir -p "$1"
out=$(cd "$1" && pwd)
llvm=/usr/local/opt/llvm/bin
sdk=$(sed -n 's/^-isysroot //p' "$("$llvm/clang++" --version | sed -n 's/^Configuration file: //p')")
rm -rf "$out/allocators"
mkdir -p "$out/allocators"
git -C "$tree" archive HEAD | tar -x -C "$out/allocators"
patch -s -d "$out/allocators" -p1 < "$tree/bench/admission/counts.patch"
cat > "$out/targets.cmake" <<EOF
add_executable(first_read_phases "$head/tests/detent_system/first_read_phases.cc")
target_include_directories(first_read_phases PRIVATE "\${PROJECT_SOURCE_DIR}/src/detent_local")
target_link_libraries(first_read_phases PRIVATE detent::local_view detent::testing_store)
add_executable(first_read_core "$head/tests/detent_system/first_read_phases.cc")
target_compile_definitions(first_read_core PRIVATE FIRST_READ_CORE=1)
target_link_libraries(first_read_core PRIVATE detent::reader)
add_executable(admission_publisher "$tree/bench/admission/publisher_cycles.cc")
target_link_libraries(admission_publisher PRIVATE detent::testing_store)
EOF
echo "cmake_language(DEFER CALL include \"$out/targets.cmake\")" > "$out/defer.cmake"
build=$out/build
cmake -S "$head" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PROJECT_detent_INCLUDE="$out/defer.cmake" \
	-DFETCHCONTENT_SOURCE_DIR_ALLOCATORS="$out/allocators" \
	-DCMAKE_CXX_COMPILER="$llvm/clang++" -DCMAKE_C_COMPILER="$llvm/clang" -DCMAKE_OSX_SYSROOT="$sdk" \
	-DDETENT_BUILD_AUTHORITY=ON -DDETENT_BUILD_RELAY=OFF -DDETENT_BUILD_EXAMPLES=OFF \
	-DDETENT_BUILD_BENCHMARKS=ON -DDETENT_BUILD_TESTS=ON -DDETENT_READ_COUNTERS=OFF >/dev/null
cmake --build "$build" -j4 --target first_read_phases first_read_core admission_publisher detent_authority_durable_bench \
	reader_bench
bin() { find "$build" -name "$1" -type f -perm -u+x | head -1; }

/usr/local/bin/python3 -I - "$out" "$(bin first_read_phases)" "$(bin first_read_core)" "$(bin admission_publisher)" \
	"$(bin detent_authority_durable_bench)" "$(bin reader_bench)" <<'PY'
import json, os, re, shutil, subprocess, sys
from pathlib import Path

out, phases, core, publisher, durable, reader = Path(sys.argv[1]), *sys.argv[2:]
env = dict(os.environ, ALLOCATORS_COUNTS="1")


def counts(*command):
    result = subprocess.run([str(c) for c in command], capture_output=True, text=True, env=env)
    if result.returncode:
        sys.exit(f"{' '.join(map(str, command))}: exit {result.returncode}: {result.stderr.strip()}")
    line = [l for l in result.stderr.splitlines() if l.startswith("COUNTS exit ")][-1]
    return {k: int(v) for k, v in re.findall(r"(\w+)=(\d+)", line)}


def report(workload, per, total, operations=1):
    cell = {"workload": workload, "per": per, "operations": operations,
            "counts": {k: round(v / operations, 3) for k, v in total.items() if v}}
    print("COUNTS " + json.dumps(cell), flush=True)


def fresh(name):
    path = out / name
    shutil.rmtree(path, ignore_errors=True)
    return path


for namespaces in (1, 1000):
    store = fresh(f"store-{namespaces}ns")
    report(f"full publication, {namespaces} namespaces, 10000 knobs", "publication",
           counts(phases, "--generate", store, namespaces, 10000))
    report(f"reader first read (core), {namespaces} namespaces", "first read",
           counts(core, "--core", store, "n0:k0", 1))
    report(f"reader first read (Client), {namespaces} namespaces", "first read",
           counts(phases, "--client", store, "n0", "k0", 1))
    keys = out / f"keys-{namespaces}ns"
    keys.write_text("".join(f"n{i % namespaces}:k{i}\n" for i in range(0, 10000, 10)))
    for kind in ("core", "pinned"):
        run = lambda calls: counts(reader, "--store", store, "--keys", keys, "--calls", calls, "--repetitions", 1,
                                   "--reader", kind)
        small, large = run(1000), run(11000)
        report(f"warm reads (reader_bench {kind}), {namespaces} namespaces", "read",
               {k: large[k] - small[k] for k in large}, 10000)
for namespaces in (1, 300):
    small = counts(publisher, fresh("pub-a"), namespaces, 1000, 16)
    large = counts(publisher, fresh("pub-b"), namespaces, 1000, 80)
    report(f"publisher cycle, {namespaces} namespaces, 1000 knobs", "cycle (a delta, a collection per 16)",
           {k: large[k] - small[k] for k in large}, 64)
small = counts(durable, fresh("authority-a"), 2000)
large = counts(durable, fresh("authority-b"), 4000)
report("authority durable writes", "knob written", {k: large[k] - small[k] for k in large}, 2000)
for name in ("pub-a", "pub-b", "authority-a", "authority-b", "store-1ns", "store-1000ns", "keys-1ns", "keys-1000ns"):
    shutil.rmtree(out / name, ignore_errors=True)
PY
