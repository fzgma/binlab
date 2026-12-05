#!/usr/bin/env bash
set -euo pipefail
source .github/scripts/setup-gcc.sh
binlab_prefix=${BINLAB_DEPS_PREFIX:?Use the prepared manylinux CI image}
binlab_status=0
for binlab_configuration in Debug Release; do
    binlab_lower=${binlab_configuration,,}
    binlab_directory="build/linux-$binlab_lower"
    if ! cmake --preset "linux-$binlab_lower" \
        "-DCMAKE_CXX_COMPILER=$CXX" "-DCMAKE_AR=$AR" "-DCMAKE_RANLIB=$RANLIB" \
        "-DCMAKE_PREFIX_PATH=$binlab_prefix" -DBINLAB_STATIC_DEPENDENCIES=ON \
        '-DCMAKE_CXX_FLAGS=-march=x86-64 -mtune=generic' \
        '-DCMAKE_EXE_LINKER_FLAGS=-static-libstdc++ -static-libgcc'; then
        binlab_status=1
        continue
    fi
    if ! cmake --build "$binlab_directory" --parallel 2 -- -k 0; then
        binlab_status=1
        continue
    fi
    if ! ctest --test-dir "$binlab_directory" --output-on-failure --no-tests=error \
        --output-junit "$PWD/$binlab_directory/results.xml"; then
        binlab_status=1
    fi
done
if [[ "$binlab_status" != 0 ]]; then exit "$binlab_status"; fi

binlab_stage=build/linux-package
mkdir -p "$binlab_stage/bin" "$binlab_stage/tests/runtime" "$binlab_stage/licenses"
while IFS= read -r binlab_program; do
    test -x "$binlab_program"
    cp "$binlab_program" "$binlab_stage/bin/"
done < build/linux-release/ci-programs-Release.txt
python .github/scripts/check-linux-elf.py "$binlab_stage"/bin/*
cp tests/RegisterTests.cmake tests/stdin_test.cmake tests/cli_test.cmake "$binlab_stage/tests/"
cp tests/runtime/CMakeLists.txt "$binlab_stage/tests/runtime/"
cp -R "$binlab_prefix/share/licenses/." "$binlab_stage/licenses/"
cp LICENSE "$binlab_stage/licenses/BinLab-LICENSE"
cp legal/GPL-3.0.txt "$binlab_stage/licenses/BinLab-GPL-3.0.txt"
{
    printf 'commit=%s\n' "${GITHUB_SHA:-local}"
    cat /etc/os-release
    "$CXX" --version
    getconf GNU_LIBC_VERSION
    cat "$binlab_prefix/versions.env"
    cat build/linux-release/binlab-dependencies.txt
} > "$binlab_stage/build-info.txt"
(
    cd "$binlab_stage"
    find bin tests licenses -type f -print0 | sort -z | xargs -0 sha256sum > SHA256SUMS
    sha256sum build-info.txt >> SHA256SUMS
    tar -czf ../binlab-linux-x86_64-tests.tar.gz bin tests licenses build-info.txt SHA256SUMS
)
