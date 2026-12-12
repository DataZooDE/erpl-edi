#!/usr/bin/env bash
# Prove red/green: the test commit's tests fail without the feature commit and pass with it.
#   scripts/prove_red.sh <test-commit> <feat-commit> [make-target]
set -euo pipefail
test_commit=$1; feat_commit=$2; target=${3:-core_tests}
wt=$(mktemp -d)
trap 'git worktree remove --force "$wt" >/dev/null 2>&1 || true' EXIT
git worktree add -q --detach "$wt" "$test_commit"
ln -sfn "$PWD/test/data/external" "$wt/test/data/external"
V="$PWD/build/release/vcpkg_installed/x64-linux"
# make/edi.mk directly: a worktree's extension-ci-tools submodule is usually empty.
run() { make -C "$wt" -f make/edi.mk PROJ_DIR="$wt/" EDI_MAIN="$PWD" VCPKG_PREFIX="$V" "$target"; }
out=$(run 2>&1) && { echo "NOT RED: $target passes at $test_commit"; exit 1; }
# red must mean failing tests, not a broken build
# a test binary that crashes (stack overflow, SIGSEGV) after compiling is red too
grep -qE "test cases?:.*failed|FAILED|Segmentation fault|Aborted|core dumped" <<<"$out" || { echo "NOT RED (build error?) at $test_commit:"; tail -5 <<<"$out"; exit 1; }
git -C "$wt" checkout -q --detach "$feat_commit"
run >/dev/null
echo "red at $test_commit ($(grep -oE "test cases?:.*failed|Segmentation fault|Aborted" <<<"$out" | head -1)), green at $feat_commit"
