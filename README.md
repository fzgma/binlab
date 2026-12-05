# BinLab

BinLab 是面向大型二进制输入的 C++23 分析工具与核心库。当前完成基础类型、输入链路、内存管理和 Analyzer 基础协议，尚未实现任务调度或产品分析算法。

本轮在 Windows / GCC 16.2.0 的 Debug、Release 下构建成功，无编译器警告；第二至第四阶段 CTest 均为 12/12 通过。按本轮范围未重跑第一阶段用例，完整记录见[阶段验证报告](docs/phases-2-4-validation.md)。

架构基线：[BinLab 架构规范 v0.1](docs/BinLab_v0.1.md)。实现范围和暂定设计见[第一阶段开发记录](docs/phase-1-foundation.md)。原始输入文件不会被修改。

后续已确认语义见[补充决定](docs/confirmed-decisions.md)；当前输入接口、平台取消限制和待验证项见[第二阶段开发记录](docs/phase-2-input.md)。原始架构规范保持不变，`1.py` 算法移植已暂缓。

内部模块设计见[第三阶段：内存管理](docs/phase-3-memory.md)和[第四阶段：Analyzer 基础](docs/phase-4-analyzer.md)。MemoryManager、Analyzer、Registry、Writer 协议均位于私有 src 路径，不导出外部插件接口。

## 构建与测试

需要 CMake 3.25+、Ninja，以及具有 C++23 `std::expected` 支持的编译器和标准库。无需下载第三方依赖。第一阶段曾在 Windows / MSYS2 UCRT64 GCC 16.2.0（libstdc++）、Ninja 1.13.2、CMake 4.3.1 验证。确保 `g++`、`ninja`、`cmake`、`ctest` 及工具链运行时 DLL 位于 PATH 中。

在项目根目录执行（PowerShell 或 Linux shell）：

```sh
cmake --preset gcc-debug
cmake --build --preset gcc-debug --parallel 4
ctest --preset gcc-debug

cmake --preset gcc-release
cmake --build --preset gcc-release --parallel 4
ctest --preset gcc-release
```

Windows 运行基础入口：

```powershell
.\build\gcc-debug\binlab.exe
```

Linux 对应入口为 `./build/gcc-debug/binlab`。程序仅输出 `BinLab 0.1.0`，未实现 CLI 参数或分析命令。Linux 配置路径已兼容，但尚未在 Linux 实机验证。

也可不用预设，手动指定编译器与配置：

```sh
cmake -S . -B build/custom -G Ninja -DCMAKE_CXX_COMPILER=g++ -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON
cmake --build build/custom --parallel 4
ctest --test-dir build/custom --output-on-failure
```

`BUILD_TESTING=OFF` 仅构建库和 CLI。Debug、Release、RelWithDebInfo、MinSizeRel 使用 CMake 标准配置；多配置生成器通过 `--config` 和 `ctest -C` 选择配置。未默认启用警告即错误，不关闭编译器警告，不启用编译器语言扩展。

测试包含基础类型检查和 CLI 入口检查；每个公共头文件还会作为独立翻译单元在默认构建中编译。测试检查不依赖 `assert`，Release 下同样有效。没有添加 C++23 标准库能力冒烟测试。

仅运行第二至第四阶段用例：

```sh
ctest --preset gcc-debug -L phases_2_4
ctest --preset gcc-release -L phases_2_4
```

阶段测试覆盖输入/解码、stdin、取消、内存/PMR、Analyzer 工厂和手动联调；普通 `ctest --preset` 命令还会包含已有第一阶段用例。

## C++ 集成

当前通过源码子目录集成，尚未提供安装包或 `find_package` 导出：

```cmake
add_subdirectory(path/to/binlab)
target_link_libraries(my_application PRIVATE BinLab::Core)
```

```cpp
#include <binlab/binlab.hpp>

binlab::ConfigValue parameters{
    binlab::ConfigValue::Table{
        {"enabled", binlab::ConfigValue{true}},
        {"window", binlab::ConfigValue{std::int64_t{256}}}
    }
};
```

公共接口位于 `include/binlab/`；内部源码位于 `src/`，内部包含路径不会传播给调用方。核心库为静态库 `binlab_core`，别名为 `BinLab::Core`。调用方应使用兼容的编译器和标准库；不承诺跨工具链二进制 ABI 兼容。

## 输入链路 API

下面是同步文件读取的调用方式，不缓存完整输入：

```cpp
#include <binlab/binlab.hpp>
#include <utility>

int main() {
    auto source = binlab::FileSource::open("sample.hex");
    if (!source) {
        return 1;
    }
    binlab::InputReader reader{std::move(*source), binlab::InputFormat::Hex};
    const auto result = reader.read([](const binlab::DataEvent& event)
        -> std::expected<void, binlab::Error> {
        // Process event.bytes now; copy it if it must outlive this callback.
        static_cast<void>(event);
        return {};
    });
    return result ? 0 : 1;
}
```

InputReader 独占输入源、单次使用、同步交付借用数据块；可从另一线程调用 cancel()，但不能并发调用 read() 或在读取期间析构。空输入与合法解码后为空返回 EmptyInput；Hex/Base64 严格处理非法字符和残缺编码，不进行混合文本提取或 Padding 修补。首版单遍，不支持网络、seek/reopen 或逐字节 SourceMap。

构造时还可传入第四个参数 `std::pmr::memory_resource*`，用于输入及解码输出缓冲。默认使用标准 PMR Resource，内部 Engine 后续可注入受任务预算管理的 Resource；调用方必须保证 Resource 的生命周期覆盖 read()。
