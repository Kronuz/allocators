#!/bin/bash
# The resources test under Linux TSan (clang 18, as CI's linux-tsan) in the Linux gate VM, over this
# tree with an optional mutant from bench/admission/mutants/ applied. macOS TSan does not report a
# read racing a delete that only a weakened order leaves unsynchronized; Linux TSan does.
#   vm-tsan.sh [MUTANT.patch]
# Exit: 0 the test passed (a mutant survived, or did not apply), 1 the test failed (a mutant killed),
# 126 the harness failed (VM, copy or build), so a fails-without job never reads it as a kill.
set -uo pipefail
tree=$(cd "$(dirname "$0")/../.." && pwd)
mutant=${1:-}
name=${mutant%.patch}
name=${name:-head}
vm="${ADMISSION_VM:-$HOME/.scratch/vm-document-gate/vm.sh} linux"
harness() { echo "vm-tsan: $*" >&2; exit 126; }
started=0
if [[ $($vm status) != running ]]; then $vm start >/dev/null || harness "VM did not start"; started=1; fi
cleanup() { if ((started)); then $vm stop; fi; }
trap cleanup EXIT
trap 'exit 143' INT TERM
mkdir -p "$tree/.scratch"
work=$(mktemp -d "$tree/.scratch/vm-tsan.XXXXXX") || harness "no work directory"
git -C "$tree" archive HEAD include test | tar -x -C "$work" || harness "archive failed"
if [[ -n $mutant ]] && ! patch -s -d "$work" -p1 < "$tree/bench/admission/mutants/$mutant"; then
	echo "mutant $mutant does not apply" >&2
	rm -rf "$work"
	exit 0
fi
remote=admission-tsan/$name
tar -C "$work" -cf - . | $vm ssh "rm -rf ~/$remote && mkdir -p ~/$remote && tar -xf - -C ~/$remote" || harness "copy failed"
rm -rf "$work"
$vm ssh "cd ~/$remote && clang++-18 -std=c++20 -O1 -g -fsanitize=thread -I include test/resources.cc -o resources_test" ||
	harness "build failed"
# setarch -R: clang 18's TSan cannot map its shadow under the kernel's 32-bit mmap randomization.
$vm ssh "cd ~/$remote && uname -r && clang++-18 --version | head -1 &&
	for run in 1 2 3; do TSAN_OPTIONS=halt_on_error=1 setarch \$(uname -m) -R ./resources_test || exit 1; done"
case $? in
0) ;;
1) echo "vm-tsan: $name failed under Linux TSan" >&2; exit 1 ;;
*) harness "ssh failed while running the test" ;;
esac
echo "vm-tsan: $name passed under Linux TSan"
