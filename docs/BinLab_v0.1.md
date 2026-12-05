---
title: BinLab 架构规范
subtitle: 阶段版 v0.1
author: BinLab Project
date: "2026-12-05"
---

**文档状态：** 阶段性架构基线（用于后续实现与评审）  
**适用范围：** BinLab 首版整体架构、核心模块边界与对外使用方式  
**语言与平台：** C++23；Windows 优先，兼容 Linux

\newpage

## 目录

1. [项目定位与总体目标](#1-项目定位与总体目标)
2. [架构原则](#2-架构原则)
3. [总体分层与模块边界](#3-总体分层与模块边界)
4. [一次分析任务的整体流程](#4-一次分析任务的整体流程)
5. [输入系统与数据流](#5-输入系统与数据流)
6. [Analyzer 体系](#6-analyzer-体系)
7. [ExecutionCoordinator 与并发模型](#7-executioncoordinator-与并发模型)
8. [内存管理](#8-内存管理)
9. [错误处理与诊断](#9-错误处理与诊断)
10. [结果模型与 ResultSink](#10-结果模型与-resultsink)
11. [AnalysisTask](#11-analysistask)
12. [公共 Core API](#12-公共-core-api)
13. [CLI 设计](#13-cli-设计)
14. [配置系统与 Feature Set](#14-配置系统与-feature-set)
15. [构建、安装与外部集成](#15-构建安装与外部集成)
16. [建议的源码目录](#16-建议的源码目录)
17. [状态、结果与取消语义](#17-状态结果与取消语义)
18. [已确认决策汇总](#18-已确认决策汇总)
19. [待定事项与暂缓事项](#19-待定事项与暂缓事项)
20. [后续实现顺序](#20-后续实现顺序)

\newpage

---

## 文档说明

本文将目前讨论形成的 BinLab 架构整理为一份可供实现、评审和后续迭代使用的规范。本文不代表所有类名、函数签名、队列容量和配置语法均已冻结。

为避免把建议误当成用户已确认的决定，本文使用以下标记：

| 标记 | 含义 |
|---|---|
| **[已确认]** | 已明确选择或确认的设计决策，后续实现应遵守，除非重新修订规范 |
| **[建议基线]** | 当前推荐方案，适合作为实现起点，但仍可在详细设计或评审中调整 |
| **[待定]** | 尚未决定，不应由实现者自行假设为固定要求 |
| **[暂缓]** | 明确留待后续阶段处理 |

代码片段均为概念接口或示例。除非明确标注为已冻结接口，否则不得将示例直接视为最终公共 ABI。

# 1. 项目定位与总体目标

## 1.1 项目定位

**[已确认]** BinLab 是一个以 C++23 实现的二进制数据分析工具与核心库，包含：

- 命令行应用程序（CLI）。
- 可供其他 C++ 程序调用的独立 Core Library API。
- 一组可注册、配置和调度的 Analyzer。
- 面向大型输入的流式输入、分析和结果输出链路。

项目优先支持 Windows，同时兼容 Linux。依赖选择不设严格限制，以功能、正确性和性能为主要考量。

## 1.2 输入与规模

**[已确认]**

- 面向二进制数据分析，输入可能达到数 GB。
- 必须采用流式处理，不能默认将完整输入加载到 RAM。
- 支持文件输入及可扩展的输入源。
- 首版输入格式包括 Raw Binary、Hex 和 Base64。
- Hex 与 Base64 的格式空白处理见第 5 章。
- 只读取和分析输入，不修改原始输入文件。
- 可以生成分析结果文件，但不得改写原始输入。

## 1.3 交付形态

**[建议基线]** 建议交付两个主要目标：

| 目标 | 形式 | 责任 |
|---|---|---|
| `binlab_core` | 静态库 | 提供核心分析能力与公共 C++ API |
| `binlab` | 可执行程序 | 提供命令行交互，调用 Core API |

首版不设计插件系统。暂不承诺 C ABI、Python Binding 或跨工具链二进制 ABI。

## 1.4 首版分析能力候选

以下是目前讨论过的分析能力清单，具体是否全部进入首版及 ID 是否冻结仍需后续确认。

| 分析能力 | 候选 ID | 状态 |
|---|---|---|
| Shannon Entropy | `ent` | 候选 |
| Min-Entropy | `men` | 候选 |
| Byte Frequency | `freq` | 候选 |
| Chi-Square Test | `chi` | 候选 |
| Autocorrelation | `ac` | 候选 |
| Mutual Information | `mi` | 候选 |
| N-gram | `ng` | 候选 |
| Repeated Block Detection | `rbd` | 候选 |
| Compression Ratio | `cmp` | 候选 |
| Hamming Distance | `hd` | 候选 |

**[建议基线]** Analyzer ID 应稳定、全局唯一，并与 C++ 类名、显示名称分离。CLI、TOML、API 和 JSON 使用稳定 ID。

---

# 2. 架构原则

BinLab 的实现应遵守以下原则。

1. **流式优先：** 输入、解码、分析及结果输出均应支持有界内存处理。
2. **分层解耦：** Reader 不依赖 Analyzer；Decoder 不依赖 Analyzer；Analyzer 不依赖 CLI、Reader 或其他 Analyzer。
3. **单一核心：** CLI 与外部 C++ 程序使用同一套 Core API，不允许 CLI 复制分析逻辑。
4. **Analyzer 隔离：** 每个 AnalysisTask 独立创建 Analyzer 实例，Analyzer 之间不共享可变运行状态。
5. **受控资源：** Analyzer 动态内存经统一 MemoryManager 记账；队列和基础设施缓冲也纳入任务资源预算。
6. **确定性生命周期：** Analyzer 的 `initialize()`、`consume()` 和 `finalize()` 严格受 Engine 管理，同一实例不允许并发调用。
7. **结果事务化：** Analyzer 结果在其 `finalize()` 正常完成并成功提交后才有效；提交失败或回滚的内容不得出现在最终结果中。
8. **取消安全：** 用户取消采用协作式退出，安全回收资源，不强制杀线程。
9. **内部协议隔离：** JSONL、队列命令、分段文件等属于 Core 内部实现，不暴露给普通 API 使用者。
10. **显式状态：** 未知输入大小、部分结果、失败、取消等状态必须明确表达，不用伪造数值或隐式行为代替。

---

# 3. 总体分层与模块边界

## 3.1 逻辑分层

```text
CLI Application                 External C++ Application
       |                                  |
       +---------------+------------------+
                       |
                    Core API
                       |
                  AnalysisTask
                       |
       +---------------+----------------+
       |               |                |
 Configuration    Input Pipeline   Result Pipeline
                       |                |
                 ByteSource          ResultSink
                       |                |
                    Decoder          Exporter
                       |
                 Analysis Engine
                       |
             ExecutionCoordinator
                       |
             Analyzer / MemoryManager
```

## 3.2 模块职责

| 模块 | 职责 | 是否属于公共 API |
|---|---|---|
| CLI Application | 参数解析、终端展示、退出码映射 | 否，独立应用程序 |
| Core API | 创建任务、启动/等待、查询状态与报告 | 是 |
| Configuration | TOML 解析、参数合并、验证、Feature Set 展开 | 仅公开必要接口 |
| ByteSource / Reader | 提供原始输入字节 | 自定义输入接口建议公开 |
| Decoder | Binary/Hex/Base64 解码 | 否 |
| AnalysisTask | 管理一次任务的生命周期 | 是 |
| Analysis Engine | Analyzer 创建、生命周期调度、事件分发 | 否 |
| Analyzer Registry | 保存描述信息与 Factory | 仅只读查询能力可公开 |
| ExecutionCoordinator | WorkerPool、队列、调度、背压 | 否 |
| Analyzer | 具体分析算法 | 首版不向外部用户注册/扩展 |
| MemoryManager | 预算、分配记账、压力管理 | 否 |
| ResultSink | 有界写入队列、分段事务、Writer Thread | 否 |
| Exporter | JSON/Text 最终输出 | 通过输出选项间接使用 |

## 3.3 任务隔离

**[建议基线]** 每个 AnalysisTask 拥有独立的任务状态、Analyzer 实例、输入流水线、结果事务和任务级资源管理对象。不同任务之间不得共享 Analyzer 可变状态。

多个 AnalysisTask 是否允许同时运行，以及多个任务是否共享全局线程和内存额度，仍为待定事项。

---

# 4. 一次分析任务的整体流程

## 4.1 主流程

```text
创建 AnalysisTask
        |
        v
配置解析与验证
        |
        v
创建 Analyzer 实例
        |
        v
Analyzer plan()
        |
        v
并发 initialize()
        |
        v
等待所有初始化完成
        |
        v
开始 Input Pipeline
        |
        v
Decoder 产生 DataEvent
        |
        v
Inline Analyzer / WorkerPool Analyzer
        |
        v
输入结束并排空各 Analyzer 队列
        |
        v
符合条件的 Analyzer finalize()
        |
        v
ResultSink 事务提交
        |
        v
Exporter 流式生成最终结果
        |
        v
任务完成
```

## 4.2 初始化要求

**[已确认]** Analyzer 的初始化可以并发执行；必须等待所有 Analyzer 初始化操作结束，才能开始读取输入。

- 初始化成功的 Analyzer 进入运行阶段。
- 初始化失败的 Analyzer 被隔离，不参与后续数据分发。
- 其他 Analyzer 继续工作。
- 如果没有任何可运行的 Analyzer，建议在开始读取输入前终止任务；具体任务状态与错误码由实现细化。

## 4.3 输入结束与最终化

正常 EOF 后，Engine 应：

1. 停止接受新的输入事件。
2. 等待各 Analyzer 的待处理队列排空。
3. 等待正在运行的 `consume()` 返回。
4. 对符合最终化条件的 Analyzer 调用 `finalize()`。
5. 等待所有结果事务提交或回滚。
6. 关闭 ResultSink。
7. 使用 Exporter 生成最终输出。

**[已确认]** 只有 `finalize()` 可以提交正式分析结果。诊断信息不属于正式分析结果，可以在运行过程中独立报告。

---

# 5. 输入系统与数据流

## 5.1 输入格式

**[已确认]** 首版支持：

| 输入格式 | 处理规则 |
|---|---|
| Raw Binary | 原样读取，所有字节均为数据，包括 `0x0A` |
| Hex | 解码为连续字节流，忽略 ASCII 空格、Tab、CR、LF |
| Base64 | 解码为连续字节流，忽略 ASCII 空格、Tab、CR、LF |

Hex/Base64 的换行仅视为格式空白，不表示记录边界。Raw Binary 的换行是原始数据，不得忽略。

首版不设计 Record 系统，不定义 RecordBegin/RecordEnd 事件，不从换行推断 Record 边界。

## 5.2 ByteSource / Reader

建议统一输入抽象：

```cpp
class ByteSource {
public:
    virtual ~ByteSource() = default;
    virtual ReadResult read(std::span<std::byte> buffer) = 0;
    virtual SourceInfo get_info() const = 0;
    virtual SourceCapabilities get_capabilities() const = 0;
};
```

建议实现：

- `FileSource`：普通文件。
- `StdinSource`：标准输入。
- `MemorySource`：内存输入，用于 API 与测试。
- 外部程序可提供自定义 ByteSource（公共接口细节待冻结）。

读取必须按块进行。64 KiB 是曾讨论的初始块大小，不是协议限制或已冻结常量。

## 5.3 Decoder

Decoder 将原始 Reader 数据转换为连续解码后的字节流。

- Binary Decoder 原样透传。
- Hex Decoder 跨 Reader Chunk 保存未完成字节状态。
- Base64 Decoder 跨 Reader Chunk 保存未完成编码组状态。
- 忽略规定的 ASCII 空白。
- 严格模式下非法字符、不完整 Hex 字节、非法 Base64 Padding、EOF 时未完成编码单元均报错。
- 不自动修复非法输入。

Reader、Decoder 和 Analyzer 互相解耦。Decoder 不认识具体 Analyzer。

输入事件流建议包含 `InputBeginEvent`、`DataEvent` 和 `InputEndEvent`。前者携带输入源元信息，`DataEvent` 携带解码后的数据块及偏移信息，`InputEndEvent` 携带总解码字节数。事件结构与具体 Sink 回调签名仍待冻结。

## 5.4 Stream Offset 与 SourceRange

**[已确认]**

- Stream Offset 在解码后连续递增。
- 不维护逐解码字节 SourceMap，避免大型输入造成过高内存开销。
- 保留 Chunk 级 SourceRange，用于描述输入块的原始来源范围。
- SourceRange 不承诺对 Hex/Base64 的每个解码字节提供逐字符精确映射。

概念结构：

```cpp
struct SourceRange {
    std::uint64_t begin;
    std::uint64_t end; // exclusive
};

struct DataEvent {
    std::span<const std::byte> bytes;
    std::uint64_t stream_offset;
    SourceRange source_range;
    std::uint32_t pass_index;
};
```

`pass_index` 是多遍读取设计中的建议字段，最终是否作为公共 Event 字段仍需确认。

## 5.5 数据块生命周期

异步队列内部采用共享只读数据块是建议方案：

```cpp
struct DataBlock {
    std::vector<std::byte> bytes;
    std::uint64_t stream_offset;
    SourceRange source_range;
};

using SharedDataBlock = std::shared_ptr<const DataBlock>;
```

Analyzer 接收的 `DataEvent` 可仅提供只读 span。该 span 只在一次 `consume()` 调用期间有效。Analyzer 如需保留输入数据，必须复制到自己的受控内存中。

## 5.6 多遍输入

**[已确认方向]** 多遍读取由 Engine 调度，Analyzer 不自行重开文件，也不自行控制 Reader。

若分析器要求多遍输入，Engine 负责协调 seek/reopen 或缓存复用。当前首选方向是缓存原始输入并在不同 Pass 中重新经过 Decoder；缓存介质、上限和溢出策略仍待详细设计。

---

# 6. Analyzer 体系

## 6.1 静态描述与运行实例分离

Analyzer Registry 保存 Descriptor 与 Factory，不保存运行中的 Analyzer 实例。

建议：

```cpp
struct AnalyzerDescriptor {
    std::string id;
    std::string name;
    std::string description;
    AnalyzerRequirements requirements;
};
```

ID 应稳定、全局唯一，并与实现类名及显示名称分离。

## 6.2 AnalyzerConfig

Analyzer 只接收自己的有效配置，不直接依赖 TOML 解析库。

配置层负责：

- 加载 TOML。
- 解析 Feature Set 继承。
- 合并父子参数。
- 应用 CLI/API 显式覆盖。
- 校验类型、范围与合法性。

之后将已验证的参数交给 Analyzer。

**[建议基线]** AnalysisTask 创建后，其有效配置不可动态修改；需要修改配置时创建新的任务。Analyzer 实例只属于一个 AnalysisTask，不提供跨任务复用与 `reset()`。

## 6.3 AnalyzerPlan 与执行方式

**[已确认]** Analyzer 根据算法复杂度、输入规模、参数与资源需求，决定采用 Inline 或 WorkerPool 执行。复杂分析进入统一 WorkerPool；轻量分析可在输入分发线程中同步处理。

建议在读取输入前，由 Analyzer 产生本次任务的计划：

```cpp
enum class AnalyzerExecutionMode {
    Inline,
    WorkerPool
};

struct AnalyzerPlan {
    AnalyzerExecutionMode execution_mode;
    std::uint32_t required_passes = 1;
    std::optional<std::uint64_t> estimated_memory;
};
```

建议接口：

```cpp
virtual std::expected<AnalyzerPlan, Error> plan(
    const AnalyzerConfig& config,
    const InputInfo& input
) const = 0;
```

计划生成阶段不应读取完整输入、不申请大型动态内存、不创建线程、不修改 Analyzer 运行状态。

## 6.4 AnalyzerContext

Analyzer 通过受限 Context 获取公共能力，不直接访问 AnalysisTask、Reader、Decoder、其他 Analyzer 或 WorkerPool。

建议：

```cpp
class AnalyzerContext {
public:
    AnalyzerMemoryContext& memory() noexcept;
    CancellationToken cancellation() const noexcept;
    const InputInfo& input_info() const noexcept;
    DiagnosticReporter& diagnostics() noexcept;
};
```

Context 的具体类名和服务拆分尚未冻结。

## 6.5 Analyzer 生命周期

建议核心接口：

```cpp
class Analyzer {
public:
    virtual ~Analyzer() = default;

    virtual std::expected<AnalyzerPlan, Error> plan(
        const AnalyzerConfig& config,
        const InputInfo& input
    ) const = 0;

    virtual std::expected<void, Error> initialize(
        const AnalyzerConfig& config,
        AnalyzerContext& context
    ) = 0;

    virtual std::expected<void, Error> consume(
        const DataEvent& event,
        AnalyzerContext& context
    ) = 0;

    virtual bool can_finalize_partial() const noexcept {
        return false;
    }

    virtual std::expected<void, Error> finalize(
        FinalizeReason reason,
        AnalyzerResultWriter& writer,
        AnalyzerContext& context
    ) = 0;
};
```

此为当前推荐的接口草案，类型和签名待形成正式公共头文件。

| 阶段 | 责任 | 正式结果写入 |
|---|---|---|
| `plan()` | 制定本次执行计划 | 不允许 |
| `initialize()` | 建立内部状态、申请初始资源 | 不允许 |
| `consume()` | 顺序处理 DataEvent、更新状态 | 不允许 |
| `can_finalize_partial()` | 判断失败后的状态是否仍安全 | 不允许 |
| `finalize()` | 计算最终指标并提交结果 | 允许 |

## 6.6 部分结果规则

**[已确认]** 当 `consume()` 返回普通错误时：

- 若 Analyzer 判断内部状态仍然安全，则允许调用 `finalize(AfterConsumeFailure)`，提交有效部分结果，结果状态为 Partial。
- 若内部状态不安全，则不调用 `finalize()`，丢弃该 Analyzer 的结果并标记 Failed。
- `can_finalize_partial()` 默认返回 false，支持部分结果的 Analyzer 明确覆盖。
- 如果 `finalize()` 自身失败，事务回滚，已经写出的内容全部丢弃。
- 若 `consume()` 抛出非预期异常，默认不信任内部状态，不提交部分结果。

正常 EOF 时调用 `finalize(InputCompleted)`。最终化成功并且结果事务提交成功，结果才被标记为有效。

## 6.7 Analyzer Registry

建议 Registry 保存：

- `AnalyzerDescriptor`。
- Analyzer Factory。
- 稳定 ID 到 Factory 的映射。

每个 AnalysisTask 独立创建 Analyzer 实例。任务运行期间 Registry 应保持只读，避免运行时注册或删除导致竞争。

---

# 7. ExecutionCoordinator 与并发模型

## 7.1 并发边界

**[已确认]**

- 多个复杂 Analyzer 可以通过 WorkerPool 并发执行。
- 单个 Analyzer 内部不并行。
- Analyzer 不得自行创建工作线程。
- 同一 Analyzer 实例的生命周期调用不得重叠。
- 轻量 Analyzer 使用 Inline 模式，在输入分发线程中执行。
- 复杂 Analyzer 使用 WorkerPool。
- 执行方式在任务准备阶段确定，不在每个 DataEvent 到达时动态切换。

## 7.2 WorkerPool

**[已确认方向]** 采用固定上限线程池，首版不引入工作窃取调度器。

WorkerPool 负责：

- 执行被调度的 Analyzer 工作单元。
- 捕获线程边界上的异常。
- 管理 Worker 退出与唤醒。
- 不绑定某个 Analyzer 到某个固定线程。

最大线程数、默认值和跨任务线程池复用范围待定。

## 7.3 AnalyzerSlot 与队列

建议每个异步 Analyzer 拥有独立 Slot：

- Analyzer 实例引用。
- FIFO 输入队列。
- 当前生命周期状态。
- 是否正在执行。
- 是否已经在 Ready Queue 中。
- 待处理数据字节数。

全局 Ready Queue 只保存当前有工作可执行的 Analyzer Slot，不直接保存所有输入数据。

## 7.4 调度策略

**[已确认方向]** 使用有限批次调度（Scheduling Quantum）：一个 Worker 在一个调度轮次中处理有限数量的连续 DataEvent，然后让出执行权；若该 Analyzer 仍有积压数据，再重新进入 Ready Queue。

具体批次数量由性能测试确定。

## 7.5 数据分发与背压

建议结构：

```text
Decoder
   |
Event Dispatcher
   +--> Inline Analyzer
   +--> Analyzer A FIFO Queue --> WorkerPool
   +--> Analyzer B FIFO Queue --> WorkerPool
   +--> Analyzer C FIFO Queue --> WorkerPool
```

- 每个 WorkerPool Analyzer 使用独立 FIFO 队列。
- 单 Analyzer 队列和全局队列/数据缓冲均有容量限制。
- 容量按字节数计量，而非仅按事件数量。
- 队列中的共享 DataBlock 只按实际物理数据占用记账一次。
- 队列满时实施背压，暂停输入读取或分发，不能无限积压。

## 7.6 线程安全与死锁约束

**[已确认原则]**

1. 同一 Analyzer 实例最多有一个执行者。
2. Analyzer 之间不得相互同步等待，也不得直接调用其他 Analyzer。
3. 调度状态由 Coordinator 统一管理。
4. 不得持有调度锁调用 Analyzer。
5. 不得持有调度锁执行文件 I/O。
6. 不得持有调度锁等待内存申请或队列空间。
7. 等待操作必须可被取消通知唤醒。
8. 锁与资源应采用 RAII 管理。
9. 不允许异常逃逸出 Worker 入口。

**[建议基线]** Coordinator 使用统一调度互斥量保护 Ready Queue、Slot 状态和调度关系；锁只覆盖状态修改，实际算法执行在锁外完成。

## 7.7 初始化与最终化的并发

- Analyzer 初始化可以并发执行；所有初始化结束后才能读取输入。
- **[建议基线]** 正常输入结束后，满足条件的 Analyzer 可以并发执行 `finalize()`，但同一个 Analyzer 的 `consume()` 必须全部结束后才能进入 `finalize()`。
- 同一个 Analyzer 的 `consume()` 完成后才可以进入 `finalize()`。
- 多个 Analyzer 的 `finalize()` 可以并发，但通过各自独立结果事务写入。

---

# 8. 内存管理

## 8.1 预算

**[已确认]** 首版默认内存预算为系统当前可用物理 RAM 的 50%，支持 TOML、CLI 和 API 显式调整。

优先级：

`显式 CLI/API > TOML > 默认值`

已讨论的配置示例：

```toml
[memory]
limit = "50%"
```

以及绝对容量（如 `4096 MiB`、`4 GiB`）和 `auto`。这些配置语法仍需最终确认。

## 8.2 MemoryManager

MemoryManager 负责统一管理受控内存申请、释放和使用量记账。

建议接口方向：

```cpp
class MemoryManager {
public:
    MemorySnapshot current_memory() const;
    std::uint64_t budget() const;
    std::uint64_t used() const;
    std::uint64_t available_budget() const;
    std::expected<MemoryLease, Error> acquire(std::uint64_t bytes);
    void refresh();
};
```

接口仍为草案。

## 8.3 AnalyzerMemoryContext

- 每个 Analyzer 有独立的 `AnalyzerMemoryContext`。
- Context 绑定 Analyzer ID，申请时无需调用方重复传 ID。
- MemoryManager 汇总全局用量与各 Analyzer 用量。
- 使用 `MemoryLease` RAII 自动归还额度。
- 受控 Allocator 可用于 vector、unordered_map 等容器。
- 静态可预估的需求可以提前申请；未知规模的需求运行时动态申请。
- 申请失败时由 Analyzer 尝试算法降级；所有降级均无法继续时，按资源耗尽错误处理。

## 8.4 资源不足与预算变化

- MemoryManager 跟踪的是受控分配，不等于进程 RSS/Working Set。
- 线程栈、第三方库内部申请、文件映射等可能带来额外占用。
- 50% 是算法工作内存预算，不是进程绝对 RAM 上限。
- 系统可用内存下降或预算更新时，不强制释放已经取得的 Lease；只限制后续申请并可通知内存压力。
- 多 Analyzer 采用先申请先得，不做统一预分配。

## 8.5 平台内存信息

建议通过 `SystemMemoryProvider` 抽象平台差异：

- Windows 使用系统内存状态 API。
- Linux 读取可用内存信息。
- Linux 容器环境还应考虑 cgroup 限制。

具体平台实现和容器识别细节待定。

---

# 9. 错误处理与诊断

## 9.1 三层错误模型

**[已确认方向]**

| 层次 | 用途 | 机制 |
|---|---|---|
| 可预期操作失败 | 参数错误、读取错误、预算申请失败等 | `std::expected<T, Error>` |
| 不可恢复执行失败或意外异常 | 无法按正常错误路径继续的情况 | 异常 |
| 诊断信息 | 警告、降级、错误上下文 | `Diagnostic` |

有返回值操作建议使用 `std::expected<T, Error>`；无返回值操作建议使用 `std::expected<void, Error>`。

## 9.2 Analyzer 错误隔离

- 普通 Analyzer 失败只影响该 Analyzer。
- 初始化失败的 Analyzer 不进入输入处理。
- `consume()` 返回普通错误时，按第 6.6 节判断是否能提交部分结果。
- 意外异常由 Engine/Worker 边界捕获并转换为内部错误。
- Reader/Decoder 的关键输入错误终止整个任务。
- ResultSink 磁盘写入或内部故障终止整个任务。

## 9.3 错误分类候选

曾讨论的错误代码候选包括：

- `InvalidArgument`
- `InvalidConfiguration`
- `FileNotFound`
- `FileAccessDenied`
- `ReadFailed`
- `DecodeFailed`
- `InvalidInput`
- `MemoryLimitExceeded`
- `ResourceExhausted`
- `StorageExhausted`
- `AnalysisFailed`
- `UnsupportedOperation`
- `SerializationFailed`
- `WriteFailed`
- `Cancelled`
- `InternalError`

**[待定]** 最终 ErrorCode 列表、模块分组、底层 `std::error_code` 关联、原因链和错误结构尚未冻结。

## 9.4 Stacktrace 与 Source Location

**[暂缓]** 已提出 C++23 `std::stacktrace` 和 `std::source_location`，但暂不确定纳入范围及捕获策略，等待标准库依赖清单确定后再做统一设计。

已经明确暂缓 C++23 冒烟测试。后续确定实际使用的标准库功能后，再设计编译、链接和运行检查，不能仅凭语言标准选项判断标准库能力。

---

# 10. 结果模型与 ResultSink

## 10.1 输出格式

**[已确认方向]**

- 终端支持人类可读文本输出。
- 最终结构化结果使用标准 JSON。
- 大型任务使用内部 JSONL 中间结果。
- JSONL 是内部实现，不作为首版主要用户输出格式。
- 不使用 CSV。
- JSONC 暂不支持；配置文件使用支持注释的 TOML。
- 最终 JSON 应流式生成，不能把全部结果一次性加载到 RAM。

## 10.2 结果模型候选

建议状态：

- Analyzer：`Success`、`Partial`、`Failed`、`Skipped`、`Cancelled`。
- Task：`Completed`、`CompletedWithErrors`、`Failed`、`Cancelled` 等。

具体枚举仍需正式冻结。

结果模型候选包括：

- `AnalysisRunResult`：整体分析结果与 schema version。
- `InputSummary`：输入来源、格式、已处理大小、可选源大小。
- `AnalyzerResult`：Analyzer ID、名称、状态、Metrics、Tables、Diagnostics。
- `ResultMetric`：稳定 ID、名称、值和可选单位。
- `ResultTable`：列定义、行数据、总行数及截断信息。
- `Diagnostic`：严重级别、代码和消息。

未知输入大小使用 `optional` 表示，不用 0 代表未知。JSON 不允许输出 NaN/Infinity；非有限浮点值必须在序列化前处理。

## 10.3 AnalyzerResultWriter

Analyzer 仅获得当前 Analyzer 专属的 Writer，不直接访问全局 ResultSink。

建议接口：

```cpp
class AnalyzerResultWriter {
public:
    std::expected<void, Error> write_metric(
        const ResultMetric& metric);

    std::expected<void, Error> begin_table(
        const ResultTableDescriptor& table);

    std::expected<void, Error> write_rows(
        std::span<const ResultRow> rows);

    std::expected<void, Error> end_table();
};
```

Analyzer 不应获得事务 `commit()`、`abort()` 或任意文件路径权限。

## 10.4 事务边界

**[已确认]** 每个 Analyzer 的 `finalize()` 结果独立处理。只有正常结束并提交成功，其结果才有效；若 `finalize()` 失败，已写入的分段全部丢弃。

建议内部拆分：

- `AnalyzerResultWriter`：只负责写入。
- `AnalyzerResultTransaction`：由 Engine 持有，管理事务提交与回滚。
- `ResultSink`：管理全局写入队列、Writer Thread 和分段存储。

提交路径：

1. Engine 在 `finalize()` 前创建该 Analyzer 的独立事务。
2. Analyzer 通过 Writer 写入结果。
3. `finalize()` 正常返回。
4. Engine 请求事务提交。
5. Writer Thread 处理该事务此前的全部写入命令。
6. 写入结束记录，Flush、Close，并将临时分段重命名为已提交分段。
7. 只有提交确认成功，结果才标记为有效。

回滚路径：

1. `finalize()` 返回错误或发生异常。
2. Engine 请求 Abort。
3. Writer Thread 关闭并删除对应 `.part` 分段。
4. 该 Analyzer 的正式结果为空，状态和诊断仍可保留在任务报告中。

磁盘写入失败、磁盘空间不足、ResultSink 内部故障属于任务级失败，不仅仅是当前 Analyzer 失败。

## 10.5 ResultSink 并发写入

**[建议基线]**

- 多个 Analyzer 可以并发提交。
- 使用全局有界写入队列。
- 使用单独 Writer Thread 执行实际文件 I/O。
- 每个 Analyzer 使用独立 JSONL 临时分段，避免失败回滚需要在共享文件中删除区段。
- 写入队列满时阻塞生产者，形成背压。
- Analyzer 等待结果队列空间时不得持有调度锁或写入线程依赖的锁。

已讨论的初始参数（非冻结值）：

| 参数 | 初始建议 |
|---|---:|
| 全局队列容量 | 1 MiB |
| 序列化输出块 | 约 64 KiB |
| Writer Thread | 1 个 |

## 10.6 增量序列化与分批写入

- `write_rows()` 必须支持分批处理。
- 不允许为了写入一个大表而先在内存中构造完整 JSON 字符串。
- 内部可将序列化结果拆成多个字节块进入有界队列。
- JSONL 的大表数据可以拆分为多个 `table_rows` 事件。
- 单行/单字段最大序列化尺寸仍待设置合理上限。

## 10.7 最终 JSON 导出

Exporter 按任务中确定的 Analyzer 顺序读取成功提交的 JSONL 分段，流式生成最终 JSON。

Analyzer 的完成先后顺序不能改变最终结果排列顺序。

文件输出建议采用：

1. 写入目标目录下的临时文件。
2. 完成 JSON 序列化。
3. Flush、Close。
4. 使用平台适配的原子替换/重命名方式提交最终文件。

目标文件替换的跨平台语义需实现验证。标准输出无法撤回已发布字节；若输出到 stdout，应先完成内部分析和最终序列化准备，再进入发布阶段。

## 10.8 用户取消与结果清理

**[已确认]** 用户取消时：

- 停止读取与分发新数据。
- 唤醒等待队列空间、资源或任务的线程。
- 等待正在执行的 Analyzer 调用安全退出。
- 不调用任何 Analyzer 的 `finalize()`。
- 不保留任何 Analyzer 分析结果。
- 关闭文件句柄并释放队列、Lease 和其他资源。
- 删除任务临时目录和临时输出文件。
- 不生成最终 JSON。

取消状态可以通过任务控制接口报告，但不得输出一份包含部分分析结果的最终分析文件。

---

# 11. AnalysisTask

## 11.1 职责

AnalysisTask 管理一次完整分析任务：

- 接收并持有 AnalysisRequest。
- 协调配置验证与资源准备。
- 创建 Analyzer 实例。
- 管理 Input Pipeline、Analysis Engine 和 Result Pipeline。
- 启动、等待、取消任务。
- 提供状态、进度快照和轻量任务报告。

AnalysisTask 不实现分析算法，也不暴露 WorkerPool、AnalyzerSlot 或 ResultSink 内部结构。

## 11.2 同步与异步

**[已确认意图]** 统一任务接口同时支持同步和异步使用；Analyzer 的 Inline/WorkerPool 选择与任务本身同步/异步启动是两个独立层次。

建议接口：

```cpp
class AnalysisTask {
public:
    std::expected<void, Error> start();
    std::expected<TaskReport, Error> run();
    std::expected<TaskReport, Error> wait();
    void request_cancel() noexcept;
    TaskSnapshot snapshot() const;
};
```

- `run()`：同步执行直到结束。
- `start()`：异步启动并返回。
- `wait()`：等待异步任务并取得报告。
- `request_cancel()`：请求协作式取消。
- `snapshot()`：返回线程安全快照。

具体返回类型与重复等待语义待公共 API 评审。

## 11.3 生命周期状态

候选状态：

| 状态 | 含义 |
|---|---|
| Created | 已创建，尚未启动 |
| Preparing | 解析配置、创建和初始化 Analyzer |
| Running | 正在读取和分析 |
| Finalizing | 正在完成 Analyzer 与提交结果 |
| Exporting | 正在生成最终输出 |
| Completed | 成功完成 |
| CompletedWithErrors | 任务完成但部分 Analyzer 失败 |
| Failed | 任务级失败 |
| Cancelled | 用户取消 |

`CompletedWithErrors` 是否作为正式 TaskStatus 仍待确认。

## 11.4 进度

建议进度信息包括：

- 已读取原始字节数。
- 已解码字节数。
- 已处理字节数。
- 可选总输入大小。
- Analyzer 总数、完成数、失败数。
- 当前任务阶段。

未知总输入大小时，只显示已处理量，不展示虚假的百分比。首版建议采用快照轮询，不先引入进度回调。

## 11.5 生命周期与所有权

**[建议基线]** AnalysisTask 是独占所有权、可移动、不可复制的对象。一个实例只能启动一次。对象析构时若任务仍在运行，应请求取消并等待内部线程退出；禁止 detach 后继续访问已销毁对象。

---

# 12. 公共 Core API

## 12.1 API 目标

外部 C++ 程序应只需描述输入、分析选择、输出与运行选项，然后创建、执行和查询 AnalysisTask。调用方不需要管理 Analyzer、WorkerPool、队列或 JSONL。

## 12.2 BinLab 门面

建议门面：

```cpp
class BinLab {
public:
    static std::expected<BinLab, Error> create(
        const BinLabOptions& options = {});

    std::expected<AnalysisTask, Error> create_task(
        AnalysisRequest request);

    std::vector<AnalyzerInfo> available_analyzers() const;
    std::vector<FeatureSetInfo> available_feature_sets() const;
};
```

类名和签名属于建议基线，尚未冻结。

## 12.3 AnalysisRequest

建议组成：

```cpp
struct AnalysisRequest {
    InputSpec input;
    AnalysisSelection selection;
    OutputOptions output;
    RuntimeOptions runtime;
};
```

- `InputSpec`：输入源与输入格式。
- `AnalysisSelection`：Feature Set 或显式 Analyzer ID/参数。
- `OutputOptions`：文本/JSON、输出位置等。
- `RuntimeOptions`：内存预算、WorkerPool 上限、临时目录等。

显式 CLI/API > TOML > 默认值的覆盖顺序继续适用。

## 12.4 自定义输入源

**[建议基线]** 允许外部 C++ 程序通过 `ByteSource` 提供数据流，包括网络接收内容、解密后的字节流、内存数据或其他程序产生的内容。

建议方向：

```cpp
class ByteSource {
public:
    virtual ~ByteSource() = default;
    virtual std::expected<ReadResult, Error> read(
        std::span<std::byte> buffer) = 0;
    virtual SourceInfo info() const = 0;
    virtual void cancel() noexcept = 0;
};
```

Core 接管传入 Source 的所有权。自定义 Source 的 `cancel()` 应能从其他线程调用，并尽可能解除阻塞读取。接口的 EOF/零字节读取规则、capabilities 和所有权细节待冻结。

## 12.5 TaskReport

建议只提供轻量摘要：

- Task 状态。
- InputSummary。
- AnalyzerSummary 列表。
- 诊断摘要。
- 可选输出路径。

不把完整大型 Metric/Table 数据全部保存在 TaskReport 中。完整结构化结果由最终 JSON 文件承载。

## 12.6 对外查询

外部应用可查询可用 Analyzer 和 Feature Set 的描述信息，用于 GUI 或其他前端生成选择界面。首版只读查询，不提供外部注册 Analyzer 的插件机制。

---

# 13. CLI 设计

## 13.1 职责

CLI 将命令行参数转换为 AnalysisRequest，调用 Core API，展示进度和报告，并将任务状态映射为进程退出码。不得在 CLI 中复制 Decoder、Analyzer、MemoryManager、ResultSink 或 Exporter 的核心逻辑。

## 13.2 命令结构建议

```text
binlab
├── analyze
├── analyzers
│   ├── list
│   └── info
├── config
│   └── validate
└── version
```

| 命令 | 功能 |
|---|---|
| `analyze` | 执行分析 |
| `analyzers list` | 列出可用 Analyzer |
| `analyzers info <id>` | 查看 Analyzer 描述和参数 |
| `config validate` | 验证 TOML 配置 |
| `version` | 显示版本和构建信息 |

命令树属于建议基线。

## 13.3 analyze 示例

```powershell
binlab analyze sample.bin
binlab analyze sample.hex --input-format hex
binlab analyze sample.txt --input-format base64
binlab analyze sample.bin --mode simple
binlab analyze sample.bin --analyze ent,freq,ng
binlab analyze sample.bin --config custom.toml
binlab analyze sample.bin --memory-limit 4GiB
binlab analyze sample.bin --workers 4
binlab analyze sample.bin --result-format json --output result.json
some-command | binlab analyze - --input-format hex
```

这些示例用于表达能力，不表示所有参数名称和默认行为已冻结。

## 13.4 参数建议

| 参数 | 用途 |
|---|---|
| `-h, --help` | 帮助 |
| `-v, --version` | 版本 |
| `--input-format` | Binary / Hex / Base64 |
| `-c, --config` | TOML 路径 |
| `-m, --mode` | simple / full |
| `-a, --analyze` | 指定 Analyzer ID |
| `-o, --output` | 输出路径 |
| `--result-format` | text / json |
| `--memory-limit` | 内存预算 |
| `--workers` | WorkerPool 上限 |
| `--temp-dir` | 临时目录 |

`--mode` 与 `--analyze` 同时出现时的行为还未决定。互斥是当前建议，不得当成已确认规则。

未知 Analyzer ID 必须明确报错，不得静默忽略或自动退回默认集合。

## 13.5 输出流

建议规则：

- 默认终端输出为 Text。
- `--result-format json` 选择标准 JSON。
- `--output <path>` 写入文件。
- `--output -` 写入 stdout。
- 进度、提示和诊断输出到 stderr。
- stdout 输出 JSON 时不得混入进度条或日志。

## 13.6 取消与 Ctrl+C

CLI 将 Ctrl+C 转换为 Core 的协作式取消请求，不直接强杀 Worker。取消后按第 10.8 节清理，不产生最终分析文件。

## 13.7 退出码建议

| 退出码 | 含义 |
|---:|---|
| 0 | 全部成功 |
| 1 | 部分 Analyzer 失败 |
| 2 | 参数或配置错误 |
| 3 | 输入读取或解码失败 |
| 4 | 结果写入或导出失败 |
| 5 | 内部错误 |
| 130 | 用户取消 |

这是建议映射，后续应冻结为 CLI 稳定约定。

---

# 14. 配置系统与 Feature Set

## 14.1 配置格式

**[已确认]** 配置使用 TOML。TOML 支持注释，因此首版不增加 JSONC 配置格式。

默认配置路径建议为可执行文件同目录下的 `binlab.toml`，并支持显式 `--config` 覆盖。外部 API 的默认配置路径需要避免依赖宿主程序当前工作目录，具体策略待冻结。

## 14.2 Feature Set

**[已确认]**

- 预定义 `simple` 与 `full`。
- 支持 `-m/--mode simple|full`。
- `-a/--analyze` 支持一个或多个 Analyzer ID。
- 支持在 TOML 中定义自定义集合。
- 支持简单的父子继承。
- 子集合可增加 Analyzer、覆盖父集合参数，并排除继承来的 Analyzer。
- `exclude` 优先级高于 `analyses`。
- 禁止多重继承、循环继承和多层祖孙继承链。
- 可被继承的父集合本身不能再有父级。

## 14.3 配置示例

```toml
[feature_sets.custom_1]
description = "扩展分析集合"
extends = "simple"
analyses = ["ng", "ac"]
exclude = ["chi"]

[feature_sets.custom_1.parameters.ng]
sizes = [2, 3, 4]
top_k = 200
```

## 14.4 优先级与覆盖

**[已确认]**

`显式 CLI/API > TOML > 默认值`

逐参数覆盖，不是整层替换。

以下行为仍待确定：

- 未指定 `-m` 或 `-a` 时是否默认使用 `simple`。
- `-m` 与 `-a` 同时指定时是合并、覆盖还是报错。
- `simple` 与 `full` 各自包含哪些 Analyzer。
- 每个 Analyzer 的参数字段与类型规范。

---

# 15. 构建、安装与外部集成

## 15.1 CMake 目标

建议：

```cmake
add_library(binlab_core STATIC
    # Core sources
)

add_library(BinLab::Core ALIAS binlab_core)

add_executable(binlab
    app/cli/main.cpp
)

target_link_libraries(binlab PRIVATE BinLab::Core)
```

CLI 应链接 Core Library，不重复实现分析功能。

## 15.2 安装导出

建议安装公共头文件、静态库和 CMake package export，使外部项目可以：

```cmake
find_package(BinLab CONFIG REQUIRED)
target_link_libraries(my_application PRIVATE BinLab::Core)
```

外部源码：

```cpp
#include <binlab/binlab.hpp>
```

## 15.3 ABI 约定

**[建议基线]**

- 公共 API 使用 C++23。
- 要求调用方使用兼容的编译器与标准库。
- 首版以源码级 API 兼容和同一工具链下静态链接为目标。
- 不承诺不同编译器、不同标准库版本之间的 C++ ABI 兼容。
- 可以使用 PImpl 隐藏复杂内部实现，但 PImpl 不等于跨工具链 ABI 保证。

## 15.4 标准库能力检测

**[暂缓]** 等实际确定使用哪些 C++ 标准库设施后，再增加 CMake 编译、链接和运行冒烟测试。当前不预设必须检测 `std::print`、`std::stacktrace` 或其他尚未决定采用的设施。

---

# 16. 建议的源码目录

```text
bin-lab/
├── CMakeLists.txt
├── CMakePresets.json
├── README.md
├── LICENSE
├── config/
│   └── binlab.toml
├── include/
│   └── binlab/
│       ├── binlab.hpp
│       ├── version.hpp
│       ├── error.hpp
│       ├── request.hpp
│       ├── task.hpp
│       ├── report.hpp
│       ├── config.hpp
│       └── input/
│           └── byte_source.hpp
├── src/
│   ├── core/
│   ├── task/
│   ├── input/
│   ├── decoder/
│   ├── analyzer/
│   ├── execution/
│   ├── memory/
│   ├── result/
│   ├── config/
│   └── exporters/
├── app/
│   └── cli/
└── tests/
    ├── core/
    ├── task/
    ├── input/
    ├── decoder/
    ├── analyzers/
    ├── execution/
    ├── memory/
    ├── result/
    └── integration/
```

目录为组织建议，可随着模块实现调整，但公共头文件和内部实现应保持边界清晰。

---

# 17. 状态、结果与取消语义

本章集中列出容易混淆的状态区别。

## 17.1 Analyzer 状态与 Task 状态分离

一个 Analyzer 失败不等于整个任务失败。输入、解码或结果存储基础设施失败则可能使整个任务失败。

| 场景 | Analyzer 结果 | Task 结果 |
|---|---|---|
| 所有 Analyzer 正常完成 | Success | Completed |
| 某 Analyzer 安全提交部分结果 | Partial | 建议 CompletedWithErrors |
| 某 Analyzer 无法安全最终化 | Failed，无正式结果 | 建议 CompletedWithErrors |
| 输入读取/解码失败 | 任务中止，状态按报告策略记录 | Failed |
| ResultSink 写入失败 | 不保证结果完整 | Failed |
| 用户取消 | 全部丢弃 | Cancelled |

`CompletedWithErrors` 是否为正式 TaskStatus 仍待定。

## 17.2 用户取消的优先级

用户取消优先于部分结果策略：

- 不调用 `can_finalize_partial()` 来生成取消结果。
- 不调用 `finalize()`。
- 不保留此前已成功提交的临时 Analyzer 分段。
- 不生成最终 JSON。
- 安全等待正在运行的调用退出后清理资源。

## 17.3 任务报告与分析结果

任务控制状态（例如 Cancelled）可以由 `AnalysisTask` 的状态查询接口返回，但这不意味着要生成一份部分分析结果文件。分析结果文件与任务控制报告是不同概念。

---

# 18. 已确认决策汇总

本节用于实现时快速核对。下表只列出已明确确认的设计方向。

| 领域 | 已确认内容 |
|---|---|
| 项目形态 | C++23 Core Library + CLI；Windows 优先，兼容 Linux |
| 输入规模 | 面向大型文件，必须流式处理，不修改原文件 |
| 输入格式 | Binary、Hex、Base64 |
| Hex/Base64 空白 | 忽略 ASCII 空格、Tab、CR、LF |
| Raw Binary 换行 | 保留为实际字节 |
| 记录模型 | 首版不设计 Record，不按换行分记录 |
| 数据偏移 | 解码后连续 Stream Offset |
| Source Mapping | 保留 Chunk 级 SourceRange，不做逐字节 SourceMap |
| Analyzer 生命周期 | initialize → consume → finalize |
| 正式结果 | 仅在 finalize 阶段提交 |
| 并发范围 | Analyzer 之间并发，Analyzer 内部不并行 |
| 执行方式 | 轻量 Inline，复杂分析进入共享 WorkerPool |
| 线程池 | 固定上限；首版不采用工作窃取调度器 |
| 数据队列 | 每个 WorkerPool Analyzer 独立 FIFO，有界并背压 |
| 调度 | 有限批次调度，避免单个 Analyzer 长时间独占 Worker |
| 初始化 | Analyzer 并发初始化，全部完成后开始读取输入 |
| 线程安全 | Analyzer 独占；不允许相互同步等待；锁内不调用 Analyzer 或执行 I/O |
| 内存预算 | 默认当前可用物理 RAM 的 50%，支持 TOML/CLI/API 调整 |
| 内存记账 | 受控申请、独立 AnalyzerMemoryContext、RAII Lease |
| 配置格式 | TOML；不引入 JSONC |
| 配置优先级 | CLI/API > TOML > 默认值；逐参数覆盖 |
| Feature Set | simple/full、自定义集合、有限父子继承、exclude 优先 |
| 结果格式 | 内部 JSONL，最终标准 JSON，支持终端 Text；不采用 CSV |
| ResultSink | 有界队列、单 Writer Thread、Analyzer 独立结果事务/分段 |
| 结果提交 | finalize 正常结束且事务提交成功才有效；失败分段丢弃 |
| 取消 | 不 finalize、不保留结果、清理临时文件与资源 |
| 外部调用 | 通过统一 Core API；CLI 不包含独立分析实现 |
| 插件 | 首版不需要插件系统 |

---

# 19. 待定事项与暂缓事项

这些内容不能由实现者默认为已决定。

## 19.1 API 与任务

- `AnalysisTask`、`BinLab`、`AnalysisRequest` 的最终类名和函数签名。
- `CompletedWithErrors` 是否正式纳入 TaskStatus。
- `wait()` 重复调用及报告缓存语义。
- AnalysisTask 析构等待策略的精确约定。
- 多个 AnalysisTask 是否允许同时运行。
- 多任务之间是否共享全局内存预算和线程池。

## 19.2 执行与资源

- WorkerPool 默认线程数量与上限。
- Scheduling Quantum 的批次数量。
- 单 Analyzer 队列和全局缓冲的具体容量。
- Inline Analyzer 的耗时约束与调度监测策略。
- 多遍输入的缓存介质、缓存上限及磁盘降级策略。
- ResultSink 队列、序列化块和单条结果尺寸的最终数值。

## 19.3 分析能力与配置

- 首版具体包含哪些 Analyzer。
- 所有 Analyzer ID 是否最终采用候选值。
- `simple`、`full` 的具体内容。
- 未指定模式时是否默认 `simple`。
- `--mode` 与 `--analyze` 同时出现时的行为。
- 各 Analyzer 参数 Schema。

## 19.4 错误与诊断

- ErrorCode 最终分类。
- `std::error_code`、原因链和错误上下文。
- Stacktrace/Source Location 是否纳入及如何配置。
- JSON 中诊断字段的最终 Schema。

## 19.5 输出与平台

- 自定义 OutputTarget 公共接口。
- stdout 发布阶段的取消边界。
- Windows/Linux 原子替换实现细节。
- 临时目录命名、权限和异常退出后的陈旧文件清理。
- 跨平台文件名与路径规范。

## 19.6 明确暂缓

- C++23 标准库冒烟测试：等待实际标准库依赖确定后再编写。
- `std::stacktrace` 与 `std::source_location`：暂不冻结。
- C ABI、Python Binding、插件系统：首版不设计。

---

# 20. 后续实现顺序

建议按依赖关系推进实现，而不是同时铺开所有模块。

1. **基础工程与公共类型：** CMake、错误类型、输入/输出基础数据模型、配置 Value。
2. **输入链路：** ByteSource、FileSource、MemorySource、Binary/Hex/Base64 Decoder、DataEvent。
3. **内存管理：** SystemMemoryProvider、MemoryManager、AnalyzerMemoryContext、MemoryLease。
4. **Analyzer 基础：** Descriptor、Factory、Config、Plan、Context、生命周期接口。
5. **ExecutionCoordinator：** 固定 WorkerPool、Slot、FIFO 队列、Ready Queue、有限批次调度、背压与取消唤醒。
6. **AnalysisTask：** 状态机、同步/异步入口、进度快照、报告。
7. **ResultSink：** 有界写入队列、单 Writer Thread、事务分段、提交/回滚。
8. **Exporter：** JSONL 流式读取、最终 JSON/Text 输出、原子文件提交。
9. **首批 Analyzer：** 先实现简单统计类，再实现需要复杂内存和结构的 Analyzer。
10. **Configuration 与 Feature Set：** TOML、继承、覆盖、参数验证。
11. **公共 Core API：** 安装头文件、API 示例、CMake package export。
12. **CLI：** 子命令、参数映射、进度、退出码和 Ctrl+C 取消。
13. **压力与故障测试：** 数 GB 输入、慢 Analyzer、队列满、内存不足、磁盘写入失败、取消竞态、多 Analyzer 并发和异常退出。

---

## 文档结束

本文是 BinLab 当前阶段的架构基线。后续任何改变已确认决策的实现，都应先更新架构规范或记录明确的例外，不应在代码中静默改变模块职责、并发边界、结果提交和取消语义。
