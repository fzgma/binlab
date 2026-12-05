# 首版补充决定（用户已确认）

本记录归纳第一阶段完成后讨论并经用户明确确认的决定。它补充《BinLab 架构规范 v0.1》，原规范内容保持不变；原阶段记录中的对应待定项以本记录为准。

## 输入源与读取

- ByteSource 采用规范 **12.4** 的方向：`expected<ReadResult, Error> read(span<byte>)`、`SourceInfo info() const`、`void cancel() noexcept` 和虚析构。Core 接管 Source 所有权。
- 首版支持文件、内存和标准输入，不支持网络来源。
- 首版单遍读取，不提供 seek/reopen 操作，不加入 pass_index。能力描述与可调用操作一起设计，暂不保留没有对应操作的 SourceCapabilities。
- 零字节且非 EOF 时，在检查取消后重读；不能当作 EOF。收到 EOF 后立即停止后续读取，但必须先处理该次随 EOF 返回的数据。
- 到 EOF 累计原始数据仍为 0 时，返回 `EmptyInput`，对应空文件情况；Hex/Base64 原始数据只有允许的格式空白、合法解码结果为 0 时，同样返回 `EmptyInput`，消息区分“解码后输入为空”。
- cancel 可跨线程、幂等、noexcept，并尽可能解除阻塞读取。取消后的读取返回 Cancelled；不要求 read/read 并发安全。

## SourceRange

- 使用原始输入半开区间，表示本批输出所涉及的完整编码单元的包围范围。
- Binary 与原始字节直接对应；Hex 覆盖字符对；Base64 覆盖编码组及其 Padding。
- 范围可包含编码单元之间或内部被忽略的空白；跨 Reader 块的编码单元从其实际原始起点计算。
- 不承诺相邻事件的范围严格相接或互不重叠，也不提供逐字节 SourceMap。

## Error 与 Diagnostic

- 在基础三类错误外，输入阶段增加 FileNotFound、FileAccessDenied、ReadFailed、EmptyInput、DecodeFailed、Cancelled；不据此冻结完整错误列表或数值编码。
- Error 的 offset 存在时必须同时携带坐标：RawSource 或 DecodedStream。Decoder 通常使用原始输入坐标。Diagnostic 使用同样的上下文模型。
- Diagnostic 使用独立且带组件前缀的字符串代码，例如 `input.empty`，保留 Info / Warning / Error 严重程度。
- 原因链、底层 std::error_code 关联、stacktrace 和 source_location 继续暂缓。

## 结果模型

- Metric ID、Table ID 分别在所属 Analyzer 内唯一，Column ID 在表内唯一；ID 非空、区分大小写、稳定，显示名称可以重复。
- 首版不支持 null 或缺失单元格；行必须精确匹配列数和类型，不做隐式数值转换。
- 非有限浮点值不能成为正式结果。接收边界发现 NaN/Infinity 时明确报错，不替换成特殊数值、字符串或 null。
- total_rows 表示实际输出行数，未知用 optional；截断前总数和截断元数据以后单独设计。
- Success、Partial、Failed、Skipped、Cancelled 是 Analyzer 结果状态，不决定 TaskStatus。

## 配置值

- ConfigValue 保持 Boolean、Integer、Floating Point、String、Array、Table 六类。
- 未来 TOML 解析器遇到原生日期、时间、日期时间时返回 InvalidConfiguration，并指出键和不支持的类型。
- 需要日期时间文本的参数必须显式使用 TOML 字符串，由参数校验逻辑解释；不自动转换 TOML 日期时间。

## 后续范围调整

- 用户曾提出复用根目录 `1.py` 的算法，随后明确暂缓算法移植。原脚本保持不变，当前不移植统计算法或混合文本 Base64 提取。
- 用户已授权第二阶段输入链路首版实现；随后要求暂缓测试、编译及运行验证，先完成代码并报告。第二阶段交付不表示已通过构建或测试。
- 后续用户授权第三阶段内存管理、第四阶段 Analyzer 基础，并要求在两阶段实现完成后编写和运行 2–4 阶段测试，问题待全部完成后集中修复。该指示结束此前暂缓验证状态；实际范围与结果见[验证记录](phases-2-4-validation.md)。
