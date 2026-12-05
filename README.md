# BinLab

> 面向二进制数据的跨平台 C++23 分析工具与核心库。

BinLab 支持**字节频数、熵、卡方检验、自相关、互信息、N-gram、重复块检测和压缩比分析**，提供中文文本报告、JSON 导出、TOML 配置和公共 C++ API。分析过程只读输入，不修改原始文件。

面向 Windows 和 Linux，提供命令行程序 `binlab` 与静态库 `BinLab::Core`。

## 1. 功能

- **三种输入编码**：Binary、Hex、Base64，支持文件、标准输入及 Core 内存源。
- **九种内置分析器**：可单独选择，也可通过 Feature Set 组合运行。
- **可读报告**：中文摘要、分组表格、数字与单位格式化；`--detail` 展开全部已生成结果。
- **JSON 导出**：使用稳定字段和指标 ID，便于脚本处理。
- **配置与参数覆盖**：TOML、单层集合继承、排除成员和命令行逐参数覆盖。
- **流式处理与资源预算**：有界队列、任务内存记账、协作取消，结果通过磁盘分段保存。
- **输出保护**：文件导出采用同目录临时文件和原子替换，拒绝覆盖原输入。
- **C++ 集成**：支持源码子目录集成及安装后的 CMake package。

## 2. 快速开始

先按[构建指南](docs/build.md)准备依赖并构建程序。以下示例假定程序位于当前目录。

### Windows

```powershell
# 基础统计，直接显示中文报告
.\binlab.exe analyze sample.bin

# 全部分析器，详细文本写入文件
.\binlab.exe analyze sample.bin -m full --detail -o report.txt

# 导出 JSON
.\binlab.exe analyze sample.bin -m full --result-format json -o report.json

.\binlab.exe analyze --help
```

### Linux

```bash
./binlab analyze sample.bin
./binlab analyze sample.bin -m full --detail -o report.txt
./binlab analyze sample.bin -m full --result-format json -o report.json
./binlab analyze --help
```

本地构建依赖所用系统与工具链。Linux CI 产物目标为 x86-64、glibc 2.28+；Alpine/musl 不在该产物的兼容范围内，详见 [CI 说明](docs/ci.md)。

## 3. 常用命令

| 命令 | 用途 |
| --- | --- |
| `binlab analyze <输入>` | 分析文件；输入为 `-` 时读取 stdin |
| `binlab analyzers list` | 列出内置分析器 |
| `binlab analyzers info <id>` | 查看分析器和参数范围 |
| `binlab config validate <配置>` | 验证 TOML 配置 |
| `binlab version` | 查看版本 |
| `binlab --help` | 查看帮助 |

不指定子命令时显示版本。分析默认使用 `simple` 集合、Text 格式并写 stdout；`-o/--output` 指定文件，`-o -` 指定 stdout。

### 选择分析器与配置

| ID | 分析内容 |
| --- | --- |
| `freq` | 字节频数和频率 |
| `ent` | 香农熵 |
| `men` | 最小熵和最高频字节 |
| `chi` | 相对均匀分布的卡方检验 |
| `ac` | 指定滞后量的自相关 |
| `mi` | 指定滞后量的互信息 |
| `ng` | 精确 N-gram 计数与高频序列 |
| `rbd` | 对齐完整块的重复检测 |
| `cmp` | zlib / Zstandard 流式压缩比 |

`simple` 包含 `freq,ent,men,chi`，`full` 包含全部九项。`--mode` 与 `--analyze` 同时指定时合并去重，保持首次出现顺序。

```powershell
binlab analyze sample.bin -a ent,ng --set 'ng.top_k=20'
binlab analyze sample.bin -m simple -a ng --set 'ng.sizes=[2,4,8]'
binlab analyze sample.bin -c custom.toml -m custom --memory-limit 4GiB --workers 4
binlab config validate binlab.example.toml
```

未指定 `--config` 时，CLI 查找可执行文件旁的 `binlab.toml`；文件不存在则使用内置配置，存在但无效则报错。完整规则见 [TOML 配置指南](docs/config.md)，配置示例见 [binlab.example.toml](binlab.example.toml)。

### 输入编码与管道

```powershell
binlab analyze sample.hex --input-format hex -a ent,freq
binlab analyze sample.b64 --input-format base64 --result-format json
```

```bash
cat sample.b64 | ./binlab analyze - --input-format base64
```

Binary 保留所有字节，包括换行。Hex/Base64 只忽略 ASCII 空格、Tab、CR、LF，严格检查非法字符和残缺编码；不从混合文本中提取 Base64。空输入或合法解码后为空均报错。

### 文本报告与详细模式

默认 Text 显示概况、统计摘要和表格预览：频数按出现次数显示前 16 项；N-gram 和重复块按大小分组，每组最多 20 项；其他表格最多 20 项。省略行或缩略长内容时明确提示。

`--detail` 显示全部已生成行、有效参数、已处理范围和说明诊断，长内容完整换行，列较多时逐条显示字段。频数表按字节值顺序展示全部 256 项。

**详细模式不改变分析参数。** 例如 `ng.top_k=200` 仍只生成每组最多 200 项；需要更多结果时显式提高 `top_k`。`--detail` 不影响 JSON，JSON 始终保留完整的已生成结果。脚本应读取 JSON，避免解析面向人的文本排版。

报告和帮助使用 UTF-8 简体中文，命令、参数、稳定 ID 和技术格式值保持原样。进度、诊断和错误写 stderr；仅 stderr 连接交互终端时刷新进度，`--quiet` 可关闭进度。

### 取消与退出码

Ctrl+C 请求协作取消，等待工作线程退出并清理临时结果；Windows Ctrl+Break 使用同一路径。分析失败或取消不生成最终文件。stdout 在完整文档准备后开始发布，已经写出的字节无法撤回。

| 退出码 | 含义 |
| ---: | --- |
| 0 | 全部成功 |
| 1 | 存在失败或部分成功的分析器 |
| 2 | 参数或配置错误 |
| 3 | 输入读取、空输入或解码失败 |
| 4 | 结果存储、写入或导出失败 |
| 5 | 内部或基础设施失败 |
| 130 | 用户取消 |

## 4. 从源码构建与 C++ 集成

要求 **CMake 3.25+、Ninja、C++23 编译器**。

以已准备好依赖的 MSYS2 UCRT64 为例：

```bash
cmake --preset msys2-ucrt64-release
cmake --build --preset msys2-ucrt64-release --parallel 4
ctest --preset msys2-ucrt64-release
```

其他平台、依赖准备和安装方式见[构建指南](docs/build.md)。安装后可在 CMake 中使用：

```cmake
find_package(BinLab CONFIG REQUIRED)
target_link_libraries(my_application PRIVATE BinLab::Core)
```

公共入口为 `<binlab/binlab.hpp>`。Core 提供 `BinLab` 配置门面、`AnalysisTask` 同步/异步任务、取消、快照和完成后导出；完整用法见 [API 示例](examples/analyze.cpp)。不承诺跨编译器或跨标准库版本的二进制 ABI 兼容。

## 5. 使用边界

- 首版单遍读取，不支持网络来源、seek/reopen 或逐字节 SourceMap。
- 内存预算覆盖受控工作内存，不是进程 RSS 硬上限。N-gram 和重复块精确统计可能随不同键数量增长；额度不足时明确失败，不自动改用近似算法。
- 重复块检测以输入起点对齐，不是滑动窗口扫描；尾部不足一块的字节单独统计。
- 卡方检验在期望频数小于 5 时省略渐近 p 值并给出诊断。统计结果不能单独证明数据随机或密码学安全。
- 输出可能覆盖已有目标文件，但拒绝覆盖原输入；文件原子替换不等于断电持久性保证。
- Core 内部 Registry 和 Analyzer 协议不作为外部插件接口提供。JSON 文档带版本号，尚未冻结为长期公共 Schema。

## 6. 文档

- [项目架构](docs/architecture.md)
- [构建指南](docs/build.md)
- [TOML 配置指南](docs/config.md)
- [CI 说明](docs/ci.md)

## 7. 开源协议

[GNU Lesser General Public License v3.0](LICENSE)，相关 GPL 条款文本见 [legal/GPL-3.0.txt](legal/GPL-3.0.txt)。
