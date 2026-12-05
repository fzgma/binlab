# 持续集成

## 1. 入口与触发

工作流为 [build-test.yml](../.github/workflows/build-test.yml)，在 main 分支 push、Pull Request、手动触发及 `workflow_call` 复用时运行。仓库权限为 `contents: read`，checkout 不保留凭据。同一工作流和 ref 的新运行取消旧运行。

CI 分为 Linux 构建、Linux 同产物运行矩阵、Windows MSVC 三部分。环境准备允许安装或编译依赖；项目 CMake 始终只发现和校验已有依赖，不负责下载或安装。

```text
linux-build：manylinux_2_28 / GCC 15
    ├── Debug 构建 + CTest
    └── Release 构建 + CTest + ELF 检查 + 打包
             │
             └── linux-test：同一 Release 测试包
                     ├── AlmaLinux 8
                     ├── Ubuntu 24.04
                     └── Debian 13

windows：MSVC x64 / vcpkg
    ├── Debug 构建 + CTest
    └── Release 构建 + CTest + 独立启动检查 + 打包
```

工作流定义说明预期执行流程，不表示任意提交已经通过远端验证；实际结果以对应 GitHub Actions run 为准。

## 2. Linux 构建环境

`linux-build` 在 ubuntu-latest Runner 上构建并运行 [build.Dockerfile](../.github/docker/build.Dockerfile)，项目编译发生在 `quay.io/pypa/manylinux_2_28_x86_64` 容器中。

- 使用 GCC Toolset 15、CMake 3.31.6、Ninja 1.11.1.3。
- [prepare-linux-deps.sh](../.github/scripts/prepare-linux-deps.sh) 从源码准备 CLI11、toml++、Boost、zlib、Zstandard、xxHash、Catch2，安装到 `/opt/binlab/deps`。
- 固定版本和下载 SHA-256 记录在 [linux-deps.env](../.github/scripts/linux-deps.env)，与开发者本机包版本独立。
- Buildx 使用 GitHub Actions 缓存；基础镜像使用 pull，并以每周刷新键更新环境层。镜像只在当前 Runner 加载，不推送镜像仓库。

[build-linux.sh](../.github/scripts/build-linux.sh) 分别配置并构建 Debug、Release，通过 CTest 执行全部注册测试，记录 JUnit。一个配置失败仍尝试另一个配置，任一失败则构建任务失败，不继续打包。

编译使用 `-march=x86-64 -mtune=generic`。第三方编译库及 libstdc++/libgcc 静态链接，glibc 动态链接；不使用开发机器特定指令集。

## 3. Linux 兼容性检查与同产物测试

Release 打包前，[check-linux-elf.py](../.github/scripts/check-linux-elf.py) 检查收集的程序：glibc 符号需求不超过 2.28、动态依赖符合策略，并检查声明的 ISA 要求。目标为通用 x86-64 / glibc 2.28+，不包含 musl 兼容性承诺。

测试包包含 Release CLI、各测试程序、共享 CTest 注册文件、所需测试脚本、许可证、构建信息和 `SHA256SUMS`，归档为 `binlab-linux-x86_64-tests.tar.gz`。

`linux-test` 下载同一归档，在 AlmaLinux 8、Ubuntu 24.04 和 Debian 13 容器中运行。运行镜像只准备 CMake 等测试工具，不重新编译项目或依赖。[test-linux.sh](../.github/scripts/test-linux.sh) 解包并校验全部 SHA-256，通过 `tests/runtime` 的无编译器 CMake 工程注册测试，再执行 CTest。矩阵 `fail-fast: false`，一个发行版失败不取消其他发行版。

这套验证针对 CLI 和测试包的运行兼容性，不等于在各发行版验证安装后 C++ 静态库 ABI。

## 4. Windows MSVC

Windows 任务使用 windows-latest、MSVC x64 开发环境和 Runner 已有的 vcpkg checkout。

1. 显式运行 vcpkg，安装清单依赖和 tests feature，Triplet 为 `x64-windows-static`。
2. 使用 `msvc-vcpkg` Preset 和 Ninja Multi-Config 配置；`VCPKG_MANIFEST_INSTALL=OFF` 禁止 CMake 自动安装依赖。
3. 分别构建、测试 Debug 与 Release，生成 JUnit。CRT 分别为 `/MTd` 和 `/MT`。
4. 收集 Release CLI、依赖许可证、工具集/vcpkg revision、已安装包状态和依赖发现记录。
5. 将 PATH 缩减为 Windows 系统目录，启动打包后的 CLI，检查没有意外依赖开发环境中的 DLL。

vcpkg 二进制缓存键包含 Runner OS、MSVC 工具集、vcpkg revision 和 `vcpkg.json` 哈希。此任务不使用 MSYS2；MSYS2 UCRT64 本地构建方法见 [build.md](build.md)。

独立启动检查验证程序能启动，不替代完整的功能测试；完整 CTest 在对应构建配置下运行。

## 5. 测试与产物

CTest 注册由 [tests/RegisterTests.cmake](../tests/RegisterTests.cmake) 共享，源码构建和 Linux 运行包使用相同清单。覆盖公共类型、输入解码、内存记账、Analyzer 协议、结果管线、配置、CLI 工作流和取消；构建还包含公共与内部头文件的独立包含检查。CI 不声明穷尽并发竞态、断电恢复或所有大输入压力场景。

| Artifact | 内容 |
| --- | --- |
| `binlab-linux-x86_64-tests` | 同产物运行测试归档，含校验和 |
| `binlab-linux-x86_64` | Linux Release CLI、许可证、构建信息 |
| `binlab-windows-x86_64` | Windows Release CLI、许可证、工具链和依赖记录 |
| `logs-linux-build` | Linux JUnit、CTest 日志、CMake 配置日志及依赖信息 |
| `logs-almalinux-8`、`logs-ubuntu-24.04`、`logs-debian-13` | 各运行环境的 JUnit 与 CTest 日志 |
| `logs-windows` | Windows JUnit、CTest、配置、依赖及可用的 vcpkg 错误记录 |

Artifact 保留 14 天。日志步骤在工作流未取消时尝试上传；具体文件取决于执行到了哪个步骤。产物上传不等于 GitHub Release 发布，当前工作流不创建 Release。

## 6. 本地复现

Docker 构建和运行命令、MSVC/vcpkg 命令及各 Preset 用法统一见[构建指南](build.md)。修改 CI 依赖时同步维护版本、校验和与许可证收集；修改测试注册时同时考虑源码和同产物运行工程。
