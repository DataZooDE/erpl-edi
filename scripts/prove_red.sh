#!/usr/bin/env bash
# Prove red/green: the test commit's tests fail without the feature commit and pass with it.
#   scripts/prove_red.sh <test-commit> <feat-commit> [make-target]
set -euo pipefail
test_commit=$1; feat_commit=$2; target=${3:-core_tests}
wt=$(mktemp -d)
trap 'git worktree remove --force "$wt" >/dev/null 2>&1 || true' EXIT
git worktree add -q --detach "$wt" "$test_commit"
ln -s "$PWD/build/release" "$wt/build_release_link" 2>/dev/null || true
if make -C "$wt" "$target" VCPKG_PREFIX="$PWD/build/release/vcpkg_installed/x64-linux" >/dev/null 2>&1; then
	echo "NOT RED: $target passes at $test_commit"; exit 1
fi
git -C "$wt" checkout -q --detach "$feat_commit"
make -C "$wt" "$target" VCPKG_PREFIX="$PWD/build/release/vcpkg_installed/x64-linux" >/dev/null
echo "red at $test_commit, green at $feat_commit"
