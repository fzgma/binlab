# 构建与测试

## 要求

- CMake 3.25+、Ninja。
- 支持 C++23 及所用标准库设施的编译器和标准库。
- Windows：MSYS2 UCRT64 GCC，或 MSVC x64。
- Linux：原生 GCC/Clang 工具链。

所有命令从仓库根目录执行。不同工具链、架构和依赖配置使用独立构建目录。

依赖必须在配置前准备好。CMake 只发现和校验已有依赖，不下载、安装、升级依赖或运行包管理器；缺少包或必要 API 时配置失败。CI 在单独的环境准备步骤中安装或构建依赖。

## 依赖

| 依赖 | 用途 | MSYS2 UCRT64 包 | vcpkg Port |
|---|---|---|---|
| CLI11 | CLI | `mingw-w64-ucrt-x86_64-cli11` | `cli11` |
| toml++ | 配置 | `mingw-w64-ucrt-x86_64-tomlplusplus` | `tomlplusplus` |
| Boost.JSON / Boost.Math | JSON 与数学函数 | `mingw-w64-ucrt-x86_64-boost` | `boost-json`、`boost-math` |
| zlib | 压缩 | `mingw-w64-ucrt-x86_64-zlib` | `zlib` |
| Zstandard | 压缩 | `mingw-w64-ucrt-x86_64-zstd` | `zstd` |
| xxHash | 哈希 | `mingw-w64-ucrt-x86_64-xxhash` | `xxhash` |
| Catch2 v3 | 仅测试 | `mingw-w64-ucrt-x86_64-catch` | `catch2` |

各环境不要求相同依赖版本。CMake 编译、链接检查实际需要的 API，包括 XXH3-128、Zstd streaming、Boost.JSON serializer 和 Boost.Math 卡方分布。`BUILD_TESTING=OFF` 时不要求 Catch2。

## Windows：MSYS2 UCRT64

在 **MSYS2 UCRT64** Shell 中准备工具和依赖：

```bash
pacman -S --needed \
  mingw-w64-ucrt-x86_64-gcc \
  mingw-w64-ucrt-x86_64-cmake \
  mingw-w64-ucrt-x86_64-ninja \
  mingw-w64-ucrt-x86_64-pkgconf \
  mingw-w64-ucrt-x86_64-cli11 \
  mingw-w64-ucrt-x86_64-tomlplusplus \
  mingw-w64-ucrt-x86_64-boost \
  mingw-w64-ucrt-x86_64-zlib \
  mingw-w64-ucrt-x86_64-zstd \
  mingw-w64-ucrt-x86_64-xxhash \
  mingw-w64-ucrt-x86_64-catch
```

确认 `MSYSTEM=UCRT64`，`g++`、`cmake`、`ctest`、`ninja`、`pkg-config` 来自 `/ucrt64/bin`。不要混用其他 MSYS2 Environment、MSVC 或 vcpkg 的二进制依赖。

```bash
cmake --preset msys2-ucrt64-debug
cmake --build --preset msys2-ucrt64-debug --parallel 4
ctest --preset msys2-ucrt64-debug

cmake --preset msys2-ucrt64-release
cmake --build --preset msys2-ucrt64-release --parallel 4
ctest --preset msys2-ucrt64-release

./build/msys2-ucrt64-release/binlab.exe
```

也可以在 PowerShell 中将 UCRT64 的 `bin` 目录放在 PATH 首位后使用上述命令。Preset 不包含安装盘符；CMake 根据所选编译器确定 MSYS2 前缀，并检查依赖来源。

## Windows：MSVC 与 vcpkg

打开 Visual Studio **x64 Developer PowerShell**，准备 Ninja 和可用的 vcpkg，并设置 `VCPKG_ROOT` 指向 vcpkg 根目录。

仓库的 `vcpkg.json` 声明生产依赖，`tests` feature 包含 Catch2。先显式安装依赖：

```powershell
& "$env:VCPKG_ROOT/vcpkg.exe" install --triplet x64-windows-static --x-feature=tests `
  "--x-install-root=$PWD/vcpkg_installed"
```

然后配置和构建：

```powershell
cmake --preset msvc-vcpkg
cmake --build --preset msvc-debug --parallel 4
ctest --preset msvc-debug
cmake --build --preset msvc-release --parallel 4
ctest --preset msvc-release

./build/msvc-vcpkg/Release/binlab.exe
```

该 Preset 使用 Ninja Multi-Config、`x64-windows-static`、Release `/MT` 和 Debug `/MTd`，并在 Toolchain 初始化前设置 `VCPKG_MANIFEST_INSTALL=OFF`。包安装目录为仓库的 `vcpkg_installed`。

生产构建可不启用 tests feature，并关闭测试：

```powershell
& "$env:VCPKG_ROOT/vcpkg.exe" install --triplet x64-windows-static `
  "--x-install-root=$PWD/vcpkg_installed"
cmake --preset msvc-vcpkg -DBUILD_TESTING=OFF
cmake --build --preset msvc-release --parallel 4
```

更换 Triplet、安装目录或 CRT 时，需同时调整对应配置，并使用新的构建目录。清单不强制修改已有 vcpkg registry baseline；依赖由选定的 vcpkg checkout/registry 提供。

## Linux：系统依赖

通过发行版包管理器准备 CMake、Ninja、C++23 工具链及依赖开发包。包应提供头文件、库及 CMake Config/pkg-config 元数据，Catch2 必须是 v3。具体包名随发行版变化。

```bash
cmake --preset linux-debug
cmake --build --preset linux-debug --parallel 4
ctest --preset linux-debug

cmake --preset linux-release
cmake --build --preset linux-release --parallel 4
ctest --preset linux-release

./build/linux-release/binlab
```

Linux Preset 默认选择 `g++`。选择其他已配置工具链时，可在首次配置时传入 `-DCMAKE_CXX_COMPILER=clang++` 等参数，并使用独立构建目录。依赖位于其他已准备前缀时，显式指定 `CMAKE_PREFIX_PATH`，必要时设置 `PKG_CONFIG_PATH`。

## 常用选项

| 选项 | 默认值 | 含义 |
|---|---|---|
| `BUILD_TESTING` | `ON` | 构建测试、依赖集成测试和头文件独立编译检查 |
| `BINLAB_DEPENDENCY_PROVIDER` | `AUTO` | 根据工具链选择 MSYS2、VCPKG 或 SYSTEM；可显式断言来源 |
| `BINLAB_MSYS2_ENVIRONMENT` | 空 | 断言当前 MSYS2 Environment，UCRT64 Preset 已设置 |
| `BINLAB_STATIC_DEPENDENCIES` | `OFF` | 要求第三方编译库为静态库；MSVC Preset 和 Linux CI 开启 |
| `VCPKG_MANIFEST_INSTALL` | 调用方设置 | 使用 vcpkg 时必须在首次配置前设为 `OFF` |

静态 `binlab_core` 不代表最终程序没有动态依赖。Linux 系统库、Windows CRT 和第三方库的链接方式需要分别设置。改变工具链或依赖来源时不要复用旧的 CMakeCache。

## 测试

普通 test Preset 运行全部用例。也可筛选依赖集成或第二至第四阶段：

```bash
ctest --preset msys2-ucrt64-debug -L dependencies
ctest --preset msys2-ucrt64-debug -L phases_2_4
```

多配置构建手动调用 CTest 时必须传配置名：

```powershell
ctest --test-dir build/msvc-vcpkg -C Release --output-on-failure --no-tests=error
```

测试覆盖公共类型、输入、内存管理、Analyzer 基础和第三方库集成。默认构建还会逐个编译公共头和内部头。Catch2 仅链接测试目标；Large/Stress 测试开关尚未提供。

依赖发现与版本记录输出到构建目录的 `binlab-dependencies.txt`；API 编译链接失败详情见 `CMakeFiles/CMakeConfigureLog.yaml`。

## CI

`.github/workflows/build-test.yml` 支持主分支 push、Pull Request、手动触发及工作流复用：

- Linux 在 manylinux_2_28 x86_64 中使用 GCC Toolset 15，构建并测试 Debug/Release。依赖由独立的镜像准备脚本从固定版本源码构建，下载校验值位于 `.github/scripts/linux-deps.env`。
- Release 使用通用 x86-64 指令集，静态链接第三方库和 C++ 运行库，保留动态 glibc。ELF 检查要求 glibc 符号不超过 2.28，并检查动态依赖和声明的 ISA 要求。
- AlmaLinux 8、Ubuntu 24.04、Debian 13 下载同一个 Release 测试包，校验 SHA-256 后运行，不重新编译项目或依赖。
- Windows 使用 MSVC x64。CI 先运行显式 vcpkg 安装，再通过关闭自动安装的 CMake Preset 构建和测试 Debug/Release。
- CI 保存 JUnit、CTest/配置日志、依赖版本、可执行产物及许可证记录。

使用 Docker 重现 Linux 构建：

```bash
docker build --pull -f .github/docker/build.Dockerfile -t binlab-manylinux .github
docker run --rm -v "$PWD:/workspace" -w /workspace binlab-manylinux \
  bash .github/scripts/build-linux.sh
```

运行已生成的测试包：

```bash
docker build --pull -f .github/docker/test.Dockerfile \
  --build-arg BASE_IMAGE=ubuntu:24.04 -t binlab-runtime .github
docker run --rm -v "$PWD:/workspace" -w /workspace binlab-runtime \
  bash .github/scripts/test-linux.sh ubuntu-24.04
```

## C++ 源码集成

```cmake
add_subdirectory(path/to/binlab)
target_link_libraries(my_application PRIVATE BinLab::Core)
```

```cpp
#include <binlab/binlab.hpp>
```

Core 对外使用 C++23 接口，调用方需使用兼容工具链和标准库，不提供跨工具链二进制 ABI 保证。

## 安装与 CMake package

完成 Release 构建后安装到指定前缀：

```powershell
cmake --install build/msys2-ucrt64-release --prefix path/to/binlab-install
```

MSVC 多配置构建使用 `cmake --install build/msvc-vcpkg --config Release --prefix path/to/binlab-install`；Linux 使用相应的 Release 构建目录。安装包含 CLI、公共头文件、静态库及 `lib/cmake/BinLab` 下的配置与目标导出；lib/include/bin 位置遵循 GNUInstallDirs。

消费者：

```cmake
cmake_minimum_required(VERSION 3.25)
project(MyApplication LANGUAGES CXX)
find_package(BinLab CONFIG REQUIRED)
add_executable(my_application main.cpp)
target_link_libraries(my_application PRIVATE BinLab::Core)
set_target_properties(my_application PROPERTIES CXX_EXTENSIONS OFF)
```

配置消费者时通过 `CMAKE_PREFIX_PATH` 或 `BinLab_DIR` 指向安装前缀。BinLabConfig 在消费者环境重新查找链接所需的 toml++、Boost.JSON/Math、zlib、Zstd、xxHash 和 Threads，不记录生产机器的依赖绝对路径，不要求 CLI11/Catch2，也不会安装依赖。

静态 Core 最终消费者仍需要其链接依赖；公共头文件本身不包含这些第三方类型。所用标准库 ABI、架构、运行库和依赖链接方式须与 BinLab 构建匹配。共享依赖的 DLL/so 部署由使用者或打包流程处理，普通 `cmake --install` 不自动复制第三方运行库。

## API 示例

源码构建可设置 `-DBINLAB_BUILD_EXAMPLES=ON`。也可直接在独立项目中构建安装后的 API 示例：

```powershell
cmake -S examples -B build/api-example -G Ninja -DCMAKE_PREFIX_PATH=path/to/binlab-install
cmake --build build/api-example
./build/api-example/binlab_api_example sample.bin report.json
```

示例只包含安装后的公共头文件并链接 `BinLab::Core`。`BinLab::create` 不隐式查找宿主程序配置；加载 TOML 时显式传入 BinLabOptions::config_file，或使用 Configuration::parse 构造门面。选择、参数和运行覆盖见 [config.md](config.md)，CLI 使用见 [README](../README.md)。
