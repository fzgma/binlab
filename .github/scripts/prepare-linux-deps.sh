#!/usr/bin/env bash
# Runs only while preparing the CI image, never from the BinLab CMake project.
set -euo pipefail
binlab_environment=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source "$binlab_environment/setup-gcc.sh"
source "$binlab_environment/linux-deps.env"

binlab_prefix=/opt/binlab/deps
binlab_temp=$(mktemp -d /tmp/binlab-deps.XXXXXX)
trap 'rm -rf -- "$binlab_temp"' EXIT
mkdir -p "$binlab_prefix/share/licenses"
cd "$binlab_temp"
export CFLAGS='-march=x86-64 -mtune=generic -fPIC'
export CXXFLAGS='-march=x86-64 -mtune=generic -fPIC'

fetch() {
    local name=$1 url=$2 checksum=$3
    curl --fail --location --retry 3 "$url" -o "$name.archive"
    printf '%s  %s\n' "$checksum" "$name.archive" | sha256sum --check
    mkdir "$name"
    tar -xf "$name.archive" -C "$name" --strip-components=1
    mkdir -p "$binlab_prefix/share/licenses/$name"
    local file
    for file in LICENSE LICENSE.txt LICENSE_1_0.txt COPYING README README.md; do
        if [[ -f "$name/$file" ]]; then
            cp "$name/$file" "$binlab_prefix/share/licenses/$name/"
        fi
    done
}

install_cmake() {
    local source=$1 build=$2
    shift 2
    cmake -S "$source" -B "$build" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$binlab_prefix" \
        -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
        -DBUILD_SHARED_LIBS=OFF -DBUILD_TESTING=OFF "$@"
    cmake --build "$build" --parallel 2
    cmake --install "$build"
}

fetch cli11 "https://codeload.github.com/CLIUtils/CLI11/tar.gz/refs/tags/v$cli11_version" "$cli11_sha256"
install_cmake cli11 cli11-build -DCLI11_BUILD_TESTS=OFF -DCLI11_BUILD_EXAMPLES=OFF \
    -DCLI11_BUILD_DOCS=OFF -DCLI11_SANITIZERS=OFF -DCLI11_INSTALL=ON
fetch tomlplusplus "https://codeload.github.com/marzer/tomlplusplus/tar.gz/refs/tags/v$tomlplusplus_version" "$tomlplusplus_sha256"
install_cmake tomlplusplus toml-build -DBUILD_EXAMPLES=OFF

fetch boost "https://archives.boost.io/release/$boost_version/source/boost_$boost_archive_version.tar.bz2" "$boost_sha256"
(
    cd boost
    ./bootstrap.sh --with-toolset=gcc --with-libraries=json --prefix="$binlab_prefix"
    ./b2 --with-json toolset=gcc variant=release link=static threading=multi \
        cxxstd=23 "cxxflags=$CXXFLAGS" --layout=system --prefix="$binlab_prefix" \
        --libdir="$binlab_prefix/lib" -j2 install
)
fetch zlib "https://zlib.net/fossils/zlib-$zlib_version.tar.gz" "$zlib_sha256"
install_cmake zlib zlib-build -DZLIB_BUILD_EXAMPLES=OFF
fetch zstd "https://codeload.github.com/facebook/zstd/tar.gz/refs/tags/v$zstd_version" "$zstd_sha256"
install_cmake zstd/build/cmake zstd-build -DZSTD_BUILD_SHARED=OFF -DZSTD_BUILD_STATIC=ON \
    -DZSTD_BUILD_PROGRAMS=OFF -DZSTD_BUILD_TESTS=OFF -DZSTD_MULTITHREAD_SUPPORT=OFF
fetch xxhash "https://codeload.github.com/Cyan4973/xxHash/tar.gz/refs/tags/v$xxhash_version" "$xxhash_sha256"
install_cmake xxhash/cmake_unofficial xxhash-build -DXXHASH_BUILD_XXHSUM=OFF
fetch catch2 "https://codeload.github.com/catchorg/Catch2/tar.gz/refs/tags/v$catch2_version" "$catch2_sha256"
install_cmake catch2 catch2-build -DCATCH_BUILD_TESTING=OFF -DCATCH_INSTALL_DOCS=OFF
cp "$binlab_environment/linux-deps.env" "$binlab_prefix/versions.env"
