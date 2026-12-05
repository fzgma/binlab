# TOML 配置编写指南

## 1. 创建与加载配置

Core 使用 `Configuration::parse/load` 解析、验证 TOML，转换为自己的 ConfigValue，不在公共接口中暴露 TOML 或 CLI11 类型。API 不自动查找配置文件。CLI 显式 `--config` 优先，否则查找可执行文件旁的 `binlab.toml`；默认文件不存在时使用内置配置，存在但无效时失败。

可从仓库的 [binlab.example.toml](../binlab.example.toml) 复制开始。先准备示例中的 `temporary` 目录，再保存以下内容为 `custom.toml`：

```toml
default_mode = "custom"

[runtime]
memory_limit = "50%"
workers = 4
temp_dir = "temporary"

[parameters.ng]
sizes = [2, 3, 4]
top_k = 200

[parameters.cmp]
codecs = ["zlib", "zstd"]

[feature_sets.custom]
description = "基础统计与精确 n-gram"
extends = "simple"
analyses = ["ng", "ac"]
exclude = ["chi"]

[feature_sets.custom.parameters.ng]
top_k = 50
```

`temp_dir` 必须由调用者准备为已有目录。TOML 路径相对配置文件目录，CLI/API 显式路径相对当前工作目录；parse 文本时可指定 base_directory，未指定时使用解析当时的工作目录。

```powershell
binlab config validate custom.toml
binlab analyze sample.bin --config custom.toml
binlab analyze sample.bin --config custom.toml -m custom --set 'ng.top_k=10'
```

`default_mode` 指定未显式选择时运行的集合。`runtime` 定义运行资源，`parameters.<id>` 定义全局算法参数，`feature_sets.<名称>` 定义集合，其下的 `parameters.<id>` 只为对应集合提供参数。

配置中不设置输入文件、输入编码和输出路径；这些在每次调用时通过 CLI 或 Core 请求传入。参数名和 Analyzer ID 区分大小写，显示名称不会替代 ID。

## 2. 选择与继承

- `simple` 固定为 freq、ent、men、chi；`full` 固定为这四项加 ac、mi、ng、rbd、cmp。允许配置其参数与描述，成员变化通过自定义集合表达。
- 自定义集合最多一个父级，父级不得再有父级；多重继承、循环、祖孙链均报错。
- 父集合成员在前，子集合新增成员在后，重复项保留首次位置；exclude 最后应用，优先于同一集合的 analyses。排除项的参数可保留，但仍验证。
- 未显式选择时使用 default_mode，默认 simple。仅 `--analyze`/显式 analyses 时替换默认选择。
- 同时指定 mode 和 analyses 时，先取该集合已展开的成员，再追加显式列表，按首次位置去重。显式列表可以重新选择集合排除的 Analyzer，体现 CLI/API 显式选择的优先级。
- 例如 `-m simple -a ent,ng,ng` 最终执行 freq、ent、men、chi、ng，各一次。

## 3. 参数和优先级

参数逐层应用：算法默认参数 → 顶层 parameters → 父集合 parameters → 子集合 parameters → CLI/API 显式 parameters。

Table 递归逐键合并，标量和 Array 整体替换，Array 不拼接。CLI 使用 `--set 'ng.top_k=10'` 或 `--set 'ac.lags=[1,2,8]'`，右侧是一个严格 TOML 值；同一参数重复覆盖时最后一次生效。参数字段、范围和类型由同一 Analyzer plan 验证，CLI 不重复实现算法校验。

所有已声明集合和参数都验证，包括未选择集合及排除项参数。未知字段、未知 Analyzer、不匹配类型、NaN/Infinity、TOML 原生日期/时间均报 InvalidConfiguration，并保留键或 Analyzer 上下文；带引号的日期仍是字符串。配置文件上限为 4 MiB、值嵌套深度上限为 64。

| Analyzer | 参数与范围 | 默认值 |
|---|---|---|
| freq、ent、men、chi | 无参数 | — |
| ac | lags：1–64 个不同整数，范围 1–65536 | `[1,2,4,8,16,32,64]` |
| mi | lags：1–64 个不同整数，范围 1–65536 | `[1,2,4,8,16,32]` |
| ng | sizes：1–16 个不同整数，范围 2–64；top_k：1–100000 | sizes=`[2,3,4]`，top_k=`200` |
| rbd | block_sizes：1–8 个不同整数，范围 16–1048576；top_k：1–100000 | block_sizes=`[16,32,64]`，top_k=`100` |
| cmp | codecs：zlib/zstd 的非空无重复子集；压缩级别固定 | `["zlib","zstd"]`；zlib 默认级别、Zstd 级别 3 |

默认值可通过公共 `available_analyzers()` 或 `BinLab::available_analyzers()` 查询；CLI `analyzers info <id>` 给出参数范围。

`top_k` 是每组生成结果的数量上限，不是内存计数键上限。Text `--detail` 仅展开已生成行，不提高 top_k；需要更多项时显式调整参数。N-gram 和重复块使用精确统计，输入不同键较多时仍可能耗尽预算。

## 4. 运行选项

`runtime` 支持 memory_limit、workers、temp_dir，以及 RuntimeOptions 中同名的整数字段：chunk_bytes、analyzer_queue_bytes、analyzer_queue_events、shared_input_bytes、scheduling_quantum、result_queue_bytes、result_queue_commands、serialization_block_bytes、max_result_record_bytes、max_table_columns、max_identifier_bytes、max_analyzers、max_diagnostics、max_diagnostic_message_bytes。

除诊断数量/消息长度可为零外，缓冲和计数字段须为正整数。workers 为正整数。Core 在执行前验证块大小与队列容量等约束。

memory_limit 支持：

- 非负整数字节数，或字符串 `"4096"` / `"4096B"`。
- `"4096MiB"`、`"4 GiB"`，单位区分大小写，不接受含糊的 MB/GB。
- `"1%"`–`"100%"`：在任务准备时对当前可用物理内存取样一次，转换为固定预算，执行期间不浮动。
- `"auto"`：默认可用物理内存 50% 的现有自动预算规则。

CLI/API runtime 字段逐键覆盖 TOML；百分比与绝对容量互斥。所有内存记账仍是受控工作内存预算，不是进程 RSS 硬上限。

常用资源覆盖：

```powershell
binlab analyze sample.bin -c custom.toml --memory-limit 4GiB --workers 4 --temp-dir temporary
```

以下是高级 runtime 字段的默认值，单位为字节或计数；这些是可调整的实现默认值：

| 字段 | 默认值 | 作用 |
| --- | ---: | --- |
| chunk_bytes | 65536 | 输入块大小 |
| analyzer_queue_bytes | 4194304 | 每个异步分析器的数据字节额度 |
| analyzer_queue_events | 64 | 每个异步分析器的事件额度 |
| shared_input_bytes | 16777216 | 共享输入载荷额度 |
| scheduling_quantum | 4 | 单次调度推进事件数 |
| result_queue_bytes | 1048576 | 结果队列字节额度 |
| result_queue_commands | 32 | 结果队列命令额度 |
| serialization_block_bytes | 65536 | 序列化块大小 |
| max_result_record_bytes | 1048576 | 单条结果记录大小上限 |
| max_table_columns | 1024 | 每张表的列数上限 |
| max_identifier_bytes | 256 | 标识符字节上限 |
| max_analyzers | 256 | 分析器数量上限 |
| max_diagnostics | 256 | 保存诊断数量上限 |
| max_diagnostic_message_bytes | 4096 | 诊断消息字节上限 |

未指定 workers 时由执行层按硬件并发情况选择；未指定 temp_dir 时使用系统临时目录。调小队列或块参数必须同时满足相互容量约束，单个字段在合法范围内不代表组合一定可执行。

## 5. 类型与常见错误

```toml
# 正确：整数参数使用整数，数组整体替换
[parameters.ng]
sizes = [2, 8]
top_k = 50
```

- `top_k = 50.0` 是浮点数，不能代替整数。
- `lags = [1,1]` 包含重复项，会被拒绝。
- `codecs = []` 为空，或包含未知压缩器，会被拒绝。
- 自定义集合不能继承一个本身已有父级的集合。
- 不在任何集合中使用的错误参数也会导致配置验证失败。
- `when = 2026-12-05` 是 TOML 日期，不属于 Core 配置值；需要文本时应写成字符串，而且参数本身必须受支持。
- `memory_limit = "4GB"` 单位不受支持；使用 `"4GiB"` 或明确字节数。

CLI `--set` 右侧必须恰好包含一个 TOML 值，大小不超过 1 MiB。Shell 传数组、空格或字符串时注意引号，例如 `--set 'cmp.codecs=["zlib"]'`；TOML 字符串自身仍需引号。

CLI 总体用法与退出码见 [README](../README.md)，模块与类型职责见[架构说明](architecture.md)。
