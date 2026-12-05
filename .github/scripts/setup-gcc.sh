#!/usr/bin/env bash
set -euo pipefail

binlab_toolchain=/opt/rh/gcc-toolset-15/root/usr
export PATH="$binlab_toolchain/bin:$PATH"
export CC="$binlab_toolchain/bin/gcc"
export CXX="$binlab_toolchain/bin/g++"
export AR="$binlab_toolchain/bin/ar"
export RANLIB="$binlab_toolchain/bin/ranlib"
export LD_LIBRARY_PATH="$binlab_toolchain/lib64:$binlab_toolchain/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
for binlab_compiler in "$CC" "$CXX"; do
    binlab_version=$("$binlab_compiler" -dumpfullversion -dumpversion)
    test "${binlab_version%%.*}" = 15
done
for binlab_library in libstdc++.a libgcc.a; do
    binlab_library_path=$("$CXX" -print-file-name="$binlab_library")
    case "$binlab_library_path" in
        "$binlab_toolchain/"*) test -f "$binlab_library_path" ;;
        *) echo "Unexpected compiler runtime: $binlab_library_path" >&2; exit 1 ;;
    esac
done
