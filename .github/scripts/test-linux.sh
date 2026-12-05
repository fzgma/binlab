#!/usr/bin/env bash
set -euo pipefail
binlab_distribution=${1:?Expected distribution name}
binlab_runtime="$PWD/build/runtime-$binlab_distribution"
mkdir -p "$binlab_runtime/payload"
tar -xzf build/binlab-linux-x86_64-tests.tar.gz -C "$binlab_runtime/payload"
(
    cd "$binlab_runtime/payload"
    sha256sum -c SHA256SUMS
)
cmake -S "$binlab_runtime/payload/tests/runtime" -B "$binlab_runtime/ctest" \
    -G 'Unix Makefiles' -DCMAKE_MAKE_PROGRAM=/bin/true \
    "-DBINLAB_RUNTIME_BIN_DIR=$binlab_runtime/payload/bin"
ctest --test-dir "$binlab_runtime/ctest" --output-on-failure --no-tests=error \
    --output-junit "$binlab_runtime/ctest/results.xml"
