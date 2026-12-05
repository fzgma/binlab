# BinLab 架构

## 1. 定位与边界

BinLab 是 C++23 二进制分析核心库与 CLI，面向 Windows 和 Linux。核心库 `binlab_core` 为静态库，CMake 导出目标为 `BinLab::Core`；`binlab` 是独立命令行程序。输入始终只读，分析和最终导出分为两步。

公共头文件仅依赖标准库，不暴露 TOML、JSON 库或命令行库的类型。内部 Analyzer、Registry、调度器、内存管理器和结果存储不属于外部插件 API。不提供跨编译器或跨标准库版本的二进制 ABI 保证。

## 2. 模块与数据流

```text
CLI / C++ 调用方
    │
    ▼
Configuration → BinLab → AnalysisRequest → AnalysisTask
                                              │
    ByteSource → InputReader / Decoder → ExecutionCoordinator
                                              │
                                  Inline / WorkerPool Analyzer
                                              │
                                   AnalyzerResultWriter
                                              │
                                     ResultSink / Writer
                                              │
                                   私有已提交 JSONL 分段
                                              │
                                       Exporter
                                              │
                                       JSON / Text
```

| 路径 | 职责 |
| --- | --- |
| `include/binlab/` | 配置、请求、任务、报告、输入源等公共 C++ 类型 |
| `src/core/`、`src/config/` | 公共门面、TOML 转换、配置展开与验证 |
| `src/input/`、`src/decoder/` | 输入源、连续读取和严格解码 |
| `src/memory/` | 任务预算、RAII 额度、受控 PMR 分配、系统内存查询 |
| `src/analyzer/` | 内部 Analyzer 协议、注册与内置算法 |
| `src/execution/` | 调度、工作线程、FIFO 和背压 |
| `src/task/` | 任务状态、同步/异步执行、取消、快照和导出入口 |
| `src/result/` | 结果校验、事务存储、流式导出和文本排版 |
| `app/cli/` | 参数映射、终端交互、信号处理和退出码 |
| `examples/`、`tests/` | 公共 API 示例与自动化测试 |

## 3. 公共 API 与任务

`Configuration::parse/load` 显式接收配置，转换为 Core 自有的 `ConfigValue`。`resolve` 展开 Feature Set 和覆盖参数。`BinLab` 门面提供配置、分析器查询和任务创建；不隐式读取宿主程序的配置文件。也可直接使用 `AnalysisTask::create(AnalysisRequest)`。

请求包含输入源所有权、输入编码、分析器选择及运行选项。任务独占输入源，不可复制、可以移动。

- `run()` 同步运行；`start()` 启动异步执行，`wait()` 等待并取得缓存的终态报告。
- `snapshot()` 提供任务状态、读取/解码/分发字节数及各分析器进度；分发量不等于每个分析器已处理量。
- `request_cancel()` 可在执行期间协作取消。析构请求取消并等待执行线程退出，没有分离线程。
- 不可在其他调用仍使用任务时并发移动或销毁任务。

任务状态为 `Created → Preparing → Running → Finalizing → Completed`，失败和取消分别终止于 `Failed`、`Cancelled`。`Completed` 仍可能包含个别分析器失败，调用者必须检查 `has_analyzer_errors` 和各项摘要。`run/wait` 的 expected 错误用于 API 使用等错误；任务执行失败通常通过终态报告表达。无法构造报告等意外异常可从执行边界重新抛出。

## 4. 输入协议

### 字节源与读取

`ByteSource` 提供 `read(span<byte>) -> expected<ReadResult, Error>`、`info()`、`cancel()`。内置实现为 `FileSource`、`MemorySource`、`StdinSource`；首版单遍读取，没有网络、seek 或 reopen。

`ReadResult` 分别记录本次字节数与 EOF：

- 零字节且非 EOF：检查取消后继续读取。
- EOF 可同时携带最后一批数据：先处理数据，随后立即停止读取。
- 到 EOF 累计原始数据为零，或合法解码后为空：返回 `EmptyInput`。

`cancel()` 幂等、noexcept，可跨线程调用并尽可能解除阻塞读取；不要求同一源支持并发 read/read。未知原始大小使用 `optional<uint64_t>`，0 表示已知为空。

`SourceInfo::name` 仅供显示；文件源另提供 `file_path` 身份，用于拒绝将最终输出写回原输入。包装文件的自定义源也应提供该身份。

### 解码与坐标

Binary 原样保留所有字节，包括 `0x0A`。Hex/Base64 只忽略 ASCII 空格、Tab、CR、LF；解码器跨读取块保存未完成编码单元，严格拒绝非法字符、残缺编码和不合法 Padding，不提取混合文本或修补输入。

`DataEvent::stream_offset` 是连续的解码后偏移。`SourceRange` 是原始输入半开区间 `[begin,end)`，描述当前 Chunk 涉及的完整编码单元包围范围，可包含空白，起点可以落在先前读取块。相邻范围不保证连续或互斥，不提供逐字节 SourceMap。

`DataEvent::bytes` 是借用的 span，仅在同步回调期间有效；复制事件不会延长载荷生命周期。异步调度必须持有拥有缓冲区的对象。独立 `InputReader` 可接收标准 PMR Resource，资源必须覆盖读取期间的缓冲生命周期。

## 5. Analyzer 与执行调度

每个任务为每个选择项创建独立实例，调用顺序为 `plan → initialize → consume* → finalize`。`plan` 验证参数并声明执行方式和资源需求，不读取输入或建立大型运行状态。初始化屏障完成后才开始读取输入。

Analyzer 不自行创建线程。Inline 实例在分发路径执行，WorkerPool 实例通过任务局部工作池调度。同一实例生命周期调用串行、数据 FIFO；不同实例可以并行。Ready Queue 与 scheduling quantum 控制可运行实例的推进。

每个异步实例有事件数和字节数上限，输入共享载荷另有额度；队列满时通过可取消等待施加背压，不依赖无限缓存。结果队列也受字节数和命令数限制。块、队列和线程参数是可配置的实现参数，不是永久协议常量。

输入或基础设施失败终止任务。单个分析器失败可以隔离，其他实例继续。普通 consume 错误仅在实例明确允许安全 finalize partial 时提交部分结果；意外异常不自动当作可安全提交的部分结果。结果状态为 `Success`、`Partial`、`Failed`、`Skipped`、`Cancelled`。

### 内置算法

| ID | 计算与边界 |
| --- | --- |
| `freq` | 256 个字节值的精确计数及频率 |
| `ent` | 由字节频率计算香农熵，单位比特/字节 |
| `men` | 由最大字节概率计算最小熵 |
| `chi` | 相对均匀字节分布的卡方统计量，自由度 255；期望频数小于 5 时省略渐近 p 值 |
| `ac` | 以全局均值计算指定滞后量的归一化自相关；未定义情形通过摘要表达 |
| `mi` | 由指定滞后量的联合字节频率计算互信息，单位比特 |
| `ng` | 跨 Chunk 的重叠窗口精确计数，按频数降序、字节序打破平局，输出每种大小的 top_k |
| `rbd` | 从流起点对齐的非重叠完整块检测；XXH3-128 索引后比较原始块确认相等，统计尾部不足块字节；重复项按次数降序、首次偏移排序 |
| `cmp` | 独立完整 zlib 封装流与 Zstandard 帧；zlib 默认级别、Zstd 级别 3；压缩大小含格式开销，压缩比为压缩大小/原始大小 |

N-gram 与重复块保留精确键，不在内存不足时自动降级为近似算法。`top_k` 限制生成结果数量，不限制计数期间的不同键数量。参数范围和默认值见[配置指南](config.md)。

## 6. 内存与所有权

每个任务独立拥有 MemoryManager、WorkerPool 和结果存储，没有跨任务共享预算或全局工作池。

MemoryManager 维护预算、已用、峰值以及基础设施和各 Analyzer 的记账。MemoryLease 是可移动、不可复制的 RAII 额度预留；TrackedMemoryResource 将 PMR 实际分配与额度绑定，物理分配失败自动回滚预留。同一分配不应同时手工和自动重复记账，Resource 与 upstream 必须覆盖容器生命周期。

默认预算以准备时可用物理内存的 50% 计算；显式字节额度覆盖默认值，显式百分比在任务准备时采样并固定。Windows 查询物理内存，Linux 结合 meminfo 和可见 cgroup v1/v2 限制。隐藏的容器祖先限制无法凭空识别。

预算覆盖经过管理器的受控工作内存，不等于进程 RSS 限额；线程栈、标准库控制对象和部分外部库内存不承诺全部纳入。预算不足与真实物理分配失败分别保留明确错误路径。

## 7. 结果模型与存储

`MetricValue` 支持 bool、int64、uint64、double、string。Metric ID 和 Table ID 分别在所属分析器内唯一，Column ID 在表内唯一；ID 与显示名称分离，非空且区分大小写。

Table Descriptor 描述列模式，不在内存中积累全部行。行必须精确匹配列数和类型，不做隐式数值转换，不支持 null 或缺失单元格。正式结果拒绝 NaN/Infinity。未知总行数用 optional；`total_rows` 是实际输出行数，不是 top_k 截取前键数。

AnalyzerResultWriter 校验结果契约，经有界队列交给 Writer 保存为私有 JSONL 分段。每个 Analyzer 使用事务：成功或允许的部分结果才提交，失败/取消则回滚；最终导出只读取已提交分段。中间存储路径不作为公共 API 暴露，任务生命周期结束时清理。

## 8. 导出与显示

只有 Completed 任务允许 `export_to`。导出流式读取 JSONL，验证记录及行模式，生成最终 JSON 或 Text；不把完整结果表加载到内存。导出失败不改写缓存报告，保留可重试的已提交分段。同一任务的导出串行执行。

文件输出先写目标同目录临时文件，再原子替换目标；提交前失败保留原目标，拒绝覆盖原输入。此协议不承诺断电持久性。流输出先在私有目录准备完整文档，再以有界缓冲发布；发布后不能撤回已写字节。导出有独立 stop_token，完成后的 `request_cancel()` 不改变报告或取消导出。

JSON 保留稳定 ID 与完整的已生成行，文档带版本号。Text 提供中文摘要、分组表格和默认预览；`TextOptions::detail` 展开全部已生成行、参数和处理范围，长内容换行，不影响算法或 JSON。渲染仅保留当前模式/行和有限预览，不积累整表。显示文本中的控制字符会转义。

## 9. 配置、CLI 与错误

ConfigValue 包含 Boolean、Integer、FloatingPoint、String、Array、Table，支持嵌套和精确类型检查，不暴露 TOML 专属类型。TOML 日期/时间不自动转换为字符串。配置全量验证、继承和覆盖规则见 [config.md](config.md)。

CLI 将参数映射到公共 Core API，不复制解码或算法实现。结果走 stdout 或目标文件，进度与诊断走 stderr；只有交互 stderr 刷新进度。Ctrl+C/SIGINT 和 Windows Ctrl+Break 的处理器只设置取消标志，由普通线程执行取消、唤醒和 join。用法与退出码见[README](../README.md)。

可预期失败使用 `expected<T, Error>`，无返回值使用 `expected<void, Error>`；不可恢复或意外失败使用异常，并由执行边界处理。Error 带代码、消息、组件和可选 Analyzer/偏移上下文；偏移存在时明确 RawSource 或 DecodedStream 坐标。Diagnostic 使用 Info/Warning/Error 严重程度及带组件前缀的字符串代码，数量和消息长度有界。

## 10. 接口与兼容性边界

最终公共 JSON Schema、错误枚举数值编码、外部插件 ABI、跨任务全局资源仲裁均不在当前兼容性保证内。首版没有网络输入、多遍调度、stacktrace 或 source_location。构建、依赖发现与安装见 [build.md](build.md)，自动化验证流程见 [ci.md](ci.md)。
