#!/bin/bash
# The resources test (its orphan stress included) under a sanitizer, over this tree's headers with
# optional mutant patches from bench/admission/mutants/ applied. macOS TSan does not report a read
# racing a delete, so the memory-order mutants run under Linux TSan (vm-tsan.sh).
#   sanitize.sh address|thread OUT [MUTANT.patch...]
set -euo pipefail
tree=$(cd "$(dirname "$0")/../.." && pwd)
mode=${1:?address|thread}
mkdir -p "$2"
out=$(cd "$2" && pwd)
shift 2
rm -rf "$out/include"
cp -R "$tree/include" "$out/"
# A mutant that does not apply exits 0, so its fails-without job reports it unkilled, never killed.
for mutant in "$@"; do
	patch -s -d "$out" -p1 < "$tree/bench/admission/mutants/$mutant" || { echo "mutant $mutant does not apply" >&2; exit 0; }
done
case $mode in
address) flags=(-fsanitize=address,undefined -fno-sanitize-recover=all) ;;
thread) flags=(-fsanitize=thread) ;;
*) echo "unknown mode $mode" >&2; exit 2 ;;
esac
/usr/local/opt/llvm/bin/clang++ -std=c++20 -O1 -g "${flags[@]}" -I "$out/include" "$tree/test/resources.cc" \
	-o "$out/resources_test"
for run in 1 2 3; do
	TSAN_OPTIONS=halt_on_error=1 ASAN_OPTIONS=halt_on_error=1 "$out/resources_test"
done
