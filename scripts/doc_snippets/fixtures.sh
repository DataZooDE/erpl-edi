#!/usr/bin/env bash
# The working directory the docs run in ($1): the repository's test/ linked in, so every SQL block
# in the README, the guides and the plugin reads test/data/committed/... exactly as written.
# Run from the repository root.
set -euo pipefail
ln -sfn "$PWD/test" "$1/test"
