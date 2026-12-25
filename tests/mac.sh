#!/bin/sh
# Everything eta-protocol's Mac check does, on our own Mac (ETA's packaging/mac-updates.sh) and on GitHub's. Needs flac.
set -e
cd "$(dirname "$0")/.."
sh tests/run.sh
sh tests/decode_test.sh
