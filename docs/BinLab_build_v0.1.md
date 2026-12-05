---
title: "BinLab v1 分析方法与第三方依赖集成规范"
subtitle: "分析方法、算法规格与依赖集成"
author: "BinLab Project"
date: "2026-12-05"
lang: zh-CN
---

**BinLab Project**  
**版本：** 阶段版 v0.3  
**日期：** 2026-12-05  
**文档状态：** v1 分析范围与算法规格基线（供实现、测试与评审使用）  
**适用范围：** v1 分析方法、算法语义、参数基线、资源要求、测试规范、第三方依赖及构建集成

---

## 修订记录

| 版本 | 日期 | 变更 |
|---|---|---|
| v0.1 | 2026-12-05 | 初始分析方法、依赖选型与测试规范 |
| v0.2 | 2026-12-05 | 增加按开发环境选择原生依赖来源的规则；明确 MSYS2 使用 pacman、MSVC 使用 vcpkg、Linux 使用系统包管理器；禁止项目自动安装或补全依赖；补充当前 MSYS2 UCRT64 包核对快照 |
| v0.3 | 2026-12-05 | 细化九种分析方法的数学语义、参数、流式实现、资源和测试要求；明确动态 Large 测试；补充环境原生依赖管理约束；更新上游参考版本与许可证说明 |

## 文档状态与决策标记

本文与《BinLab 架构规范（阶段版 v0.1）》配套使用。架构规范定义总体模块边界；本文进一步定义 v1 分析器及其依赖。

本文使用以下标记：

| 标记 | 含义 |
|---|---|
| **[已确认]** | 用户已明确选择，后续实现应遵守，除非修订文档 |
| **[已采纳基线]** | 用户已确认上一轮推荐方案，作为 v1 实现基线 |
| **[建议基线]** | 推荐实现方式，但仍允许详细设计或实现评审调整 |
| **[待定]** | 尚未决定，不得擅自当成冻结协议 |
| **[暂缓]** | 明确不属于当前 v1 范围 |

代码片段、TOML 示例及逻辑结果字段用于说明设计，不自动构成最终公共 C++ ABI 或 JSON Schema。除非标记为已确认，字段名称仍可在结果模型专项设计中调整。

## 目录

1. 目的与范围
2. v1 分析方法清单
3. 通用算法约定
4. `freq`：Byte Frequency
5. `ent`：Shannon Entropy
6. `men`：Min-Entropy
7. `chi`：Chi-Square Test
8. `ac`：Autocorrelation
9. `mi`：Mutual Information
10. `ng`：N-gram
11. `rbd`：Repeated Block Detection
12. `cmp`：Compression Ratio
13. Feature Set 建议
14. 资源管理与执行策略
15. 第三方依赖选型
16. 依赖来源、环境策略与 CMake 集成
17. 测试规范（含动态 Large 测试）
18. 许可证与供应链要求
19. 未决事项与明确不包含的内容
33. 上游资料

---

# 1. 目的与范围

## 1.1 目的

本文确定 BinLab v1 首版分析方法的范围与算法语义，并规定实现时使用的第三方依赖、版本管理、测试方式及资源要求。

目标不是追求分析器数量，而是保证每一种方法都有可复现的数学定义、明确的输入语义、可控的资源消耗、稳定的逻辑结果，以及可以自动验证的测试依据。

## 1.2 已确认的 v1 决策

| 决策 | 状态 |
|---|---|
| v1 纳入全部 9 种分析方法 | **[已确认]** |
| `rbd` Repeated Block Detection 纳入 v1 | **[已确认]** |
| 采用完整推荐第三方依赖方案 | **[已确认]** |
| `simple` 推荐包含 4 种基础统计方法，`full` 推荐包含全部 9 种 | **[已采纳基线]** |
| AC 使用全局均值归一化的自相关定义 | **[已采纳基线]** |
| MI 使用精确联合频数的 Plug-in Estimator，不做采样或偏差修正 | **[已采纳基线]** |
| Chi-Square 采用期望频数 5 的渐近近似适用性门槛 | **[已采纳基线]** |
| RBD 使用非重叠、按解码后流偏移对齐的固定长度块 | **[已采纳基线]** |
| RBD 使用 XXH3-128 建索引，并进行完整字节比较 | **[已采纳基线]** |
| 压缩比对比 zlib 格式与 Zstandard frame | **[已采纳基线]** |
| Large 测试数据动态生成，不在仓库中存放大型输入文件 | **[已确认]** |

## 1.3 与总体架构的关系

本文服从《BinLab 架构规范（阶段版 v0.1）》中的既有决定：

- 输入、解码、分析和结果输出采用流式处理，面向数 GB 输入。
- Raw Binary 原样处理；Hex/Base64 忽略 ASCII 空格、Tab、CR、LF，解码为连续字节流。
- 不从换行推断 Record 边界。
- Analyzer 之间可以并发，单个 Analyzer 内部不并行。
- 轻量分析在 Inline 执行；复杂分析进入统一 WorkerPool。
- Analyzer 动态内存通过 MemoryManager 受控申请。
- Analyzer 正式结果仅在 `finalize()` 阶段提交。
- Analyzer 结果采用独立事务；`finalize()` 正常结束并成功提交才有效。
- 用户取消时不调用 `finalize()`，不保留任何分析结果，安全清理后退出。

本文不重新定义 ByteSource、DataEvent、SourceRange、AnalysisTask、ResultSink 或最终 JSON Schema 的完整公共接口。总体架构规范中仍标记为待定的输入源 EOF、零字节读取、能力接口、跨块 SourceRange、多遍字段语义、最终错误分类、结果 Schema 和 TOML 日期时间映射，继续保持待定。

## 1.4 不在本文范围内

- 完整 CLI 命令行参数规范。
- 完整 JSON Schema 与 JSONL 内部事件协议。
- Analyzer 公共 C++ ABI 的最终签名。
- ByteSource / Decoder 的完整契约。
- AnalysisTask 多任务并行和跨任务全局资源仲裁。
- 磁盘外部索引、RBD 磁盘溢写、近似统计等 v1 之后能力。

---

# 2. v1 分析方法清单

## 2.1 首版 9 种方法

| ID | 名称 | 简要功能 | 执行位置建议 | 资源特征 |
|---|---|---|---|---|
| `freq` | Byte Frequency | 统计 256 种字节值的频数与频率 | Inline | 固定、极低 |
| `ent` | Shannon Entropy | 计算字节分布的信息熵 | Inline | 固定、极低 |
| `men` | Min-Entropy | 计算最高概率字节对应的最小熵 | Inline | 固定、极低 |
| `chi` | Chi-Square Test | 检验字节频数与均匀分布的偏离 | Inline | 固定、极低 |
| `ac` | Autocorrelation | 计算指定 Lag 的序列自相关 | WorkerPool | 随 Lag 数量和最大 Lag 增长 |
| `mi` | Mutual Information | 计算指定 Lag 下的字节互信息 | WorkerPool | 每个 Lag 需要联合频数矩阵 |
| `ng` | N-gram | 统计连续 N 字节序列频数 | WorkerPool | 随唯一 N-gram 数增长 |
| `rbd` | Repeated Block Detection | 检测对齐的非重叠重复数据块 | WorkerPool | 最坏情况下接近输入规模并有哈希表开销 |
| `cmp` | Compression Ratio | 比较 zlib 与 Zstandard 流式压缩结果 | WorkerPool | 压缩器上下文与缓冲区 |

ID 是稳定标识，与 C++ 类名、显示名称分离。CLI、TOML、API 和最终结果使用 ID。

## 2.2 方法范围与实验性

**[已确认]** 以上 9 种均属于 v1 计划支持的正式分析方法。`rbd` 不因资源开销较高而降为实验性或可选插件。

“纳入 v1”不代表每个输入和内存预算下都保证成功。资源不足时必须按 Analyzer 既定错误、降级和 Partial 语义处理，不得悄悄改变算法定义。

## 2.3 结果字段的状态

本文中出现的 Metric、Table 和列名是算法层逻辑结果建议。最终 `ResultMetric`、`ResultTable` 的公共类型和序列化字段仍服从结果模型专项设计；空输入时的未定义数值必须显式表示，不能伪装成 0、NaN 或 Infinity。

---

# 3. 通用算法约定

## 3.1 输入数据

所有方法分析 Decoder 输出的连续字节流。字节值为无符号 0～255。

- `N` 表示本次分析器实际接收的解码后字节数。
- `stream_offset` 是解码后连续流中的偏移。
- Chunk 边界不是数据边界，所有跨窗口算法必须跨 Chunk 正确维护状态。
- 不存在 Record 概念，不允许按换行或 Reader Chunk 重置统计状态。
- 计数和偏移使用足够宽的无符号整数，并检查溢出。

## 3.2 数值计算

- 频数、窗口数、字节数等计数使用 `std::uint64_t`，溢出必须显式报错。
- 浮点计算使用 `double` 或更高精度中间类型；需要累计大量项时采用数值稳定的累计策略。
- 不允许将 NaN 或 Infinity 直接写入 JSON。
- 数学上未定义的量必须表示为未定义/不可用，并通过诊断或状态表达；最终 JSON 的空值编码仍待结果 Schema 冻结。
- 跨平台浮点结果允许在测试中设定合理容差；整数计数、偏移、Hash 碰撞后的内容判定必须精确一致。

## 3.3 确定性

同一输入、同一参数、同一算法版本应产生确定的计数、行顺序和逻辑结果。

浮点结果在不同平台可能存在末位差异，因此以约定容差比较，不要求跨平台逐 bit 一致。

需要排序的输出必须定义稳定的次级排序键，避免 Hash Map 遍历顺序影响结果。

## 3.4 Analyzer 生命周期与 Partial

- `consume()` 只更新内部统计状态，不提交正式结果。
- 正常 EOF 后由 `finalize()` 提交完整结果。
- `consume()` 失败时，只有 Analyzer 能确认内部统计状态一致、已处理范围明确且结果可解释时，才允许安全生成 Partial。
- 不安全时丢弃该 Analyzer 全部结果，标记 Failed。
- 资源不足不能导致精确算法静默变成近似算法。
- 用户取消时不进行 Partial finalize，丢弃整个任务全部结果。

---

# 4. `freq`：Byte Frequency

## 4.1 定义

对每个字节值 \(b\in[0,255]\)，计算出现次数：

\[
C(b)=\sum_{i=0}^{N-1}[x_i=b]
\]

当 \(N>0\) 时，频率为：

\[
P(b)=\frac{C(b)}{N}
\]

## 4.2 算法要求

- 使用 256 个计数器。
- 每个输入字节只更新一个计数器。
- 不保存输入内容。
- Chunk 边界不影响结果。
- 计数器及总字节数溢出时报告错误。
- 不得忽略 `0x00`、`0x0A` 或任何其他字节值。

时间复杂度：\(O(N)\)。额外空间：\(O(256)\)。

## 4.3 逻辑结果建议

Metric：

- `total_bytes`
- `unique_byte_values`

Table：`byte_frequency`，固定 256 行，按 byte 升序：

| 字段 | 逻辑类型 | 说明 |
|---|---|---|
| `byte` | UInt64 | 字节值 0～255 |
| `count` | UInt64 | 出现次数 |
| `frequency` | Real / 未定义 | 出现频率 |

没有出现的字节仍保留一行，count 为 0。

空输入时所有 count 为 0，但频率在数学上未定义。最终结果 Schema 必须能表达该状态；不得把它解释为 256 个频率均为 0 后仍声称其和为 1。

---

# 5. `ent`：Shannon Entropy

## 5.1 定义

\[
H(X)=-\sum_{b=0}^{255}P(b)\log_2P(b)
\]

只对 \(P(b)>0\) 的项求和。单位为 bits/byte，理论范围为 0～8。

## 5.2 算法要求

- 基于字节频数计算。
- 不需要保存原始输入。
- 可复用内部 ByteHistogram 统计实现，但 Analyzer 实例之间不共享可变运行状态。
- 使用稳定的对数计算。
- 确保输出为有限数值。

时间复杂度：输入扫描 \(O(N)\)，最终统计最多处理 256 项；额外空间为固定大小。

## 5.3 边界行为

| 输入 | 结果 |
|---|---|
| 空输入 | 未定义，不返回 0 作为熵值 |
| 所有字节相同 | 0 bits/byte |
| 256 种字节等概率 | 8 bits/byte |
| 其他分布 | 按定义计算 |

逻辑 Metric 建议：`entropy_bits_per_byte`、`total_bytes`、`unique_byte_values`。

---

# 6. `men`：Min-Entropy

## 6.1 定义

\[
H_\infty(X)=-\log_2\left(\max_bP(b)\right)
\]

单位为 bits/byte，理论范围为 0～8。

## 6.2 算法要求

- 基于字节频数计算。
- 不保存原始输入。
- 若多个字节并列最高频，`most_frequent_byte` 选择数值最小者，确保结果确定。
- 输出有限数值。

## 6.3 边界行为

- 空输入：Min-Entropy 未定义。
- 单一字节重复：0 bits/byte。
- 256 种字节等概率：8 bits/byte。

逻辑 Metric 建议：

- `min_entropy_bits_per_byte`
- `most_frequent_byte`
- `most_frequent_byte_count`
- `total_bytes`

---

# 7. `chi`：Chi-Square Test

## 7.1 原假设与统计量

原假设：256 种字节等概率出现。

\[
H_0:P(b)=\frac{1}{256}
\]

期望频数：

\[
E=\frac{N}{256}
\]

卡方统计量：

\[
\chi^2=\sum_{b=0}^{255}\frac{(O_b-E)^2}{E}
\]

自由度：

\[
df=256-1=255
\]

## 7.2 p-value

使用 Boost.Math 的卡方分布实现计算上尾概率（互补 CDF），不得自行编写未经验证的不完全 Gamma 函数。

建议调用形式为 `boost::math::cdf(boost::math::complement(chi_squared_distribution<double>(df), statistic))`；具体异常和数值边界处理按所锁定 Boost 版本验证。

## 7.3 小样本规则

**[已采纳基线]** 当期望频数小于 5 时，不提供渐近卡方检验 p-value，但仍可输出统计量并给出警告：

\[
E<5\iff N<1280
\]

当 \(N=1280\) 时 \(E=5\)，达到本规则的最低门槛。该门槛是常用近似适用性经验规则，不是所有分布下的严格保证。

空输入时统计检验未定义。

## 7.4 结果建议与解释限制

Metric 建议：`chi_square_statistic`、`degrees_of_freedom`、`expected_frequency`、`p_value`（适用时）。

Chi-Square 仅检验字节频数与均匀分布的偏离，不检验序列独立性，也不能单独证明文件“随机”或“不随机”。报告应避免作出超出统计检验范围的结论。

---

# 8. `ac`：Autocorrelation

## 8.1 定义

**[已采纳基线]** v1 使用基于整个输入全局均值的归一化自相关，而不是将两个重叠子序列各自重新计算均值的 Pearson 相关系数。

输入为字节数值序列 \(x_0,\ldots,x_{N-1}\)。

全局均值：

\[
\mu=\frac{1}{N}\sum_{i=0}^{N-1}x_i
\]

对正 Lag \(k\)：

\[
r(k)=\frac{\sum_{i=0}^{N-k-1}(x_i-\mu)(x_{i+k}-\mu)}{\sum_{i=0}^{N-1}(x_i-\mu)^2}
\]

只计算用户指定的正 Lag，不计算 Lag 0。

## 8.2 参数基线

```toml
[feature_sets.full.parameters.ac]
lags = [1, 2, 4, 8, 16, 32, 64]
```

| 参数 | 建议限制 |
|---|---:|
| Lag 数量 | 1～64 |
| 单个 Lag | 1～65536 |
| Lag | 必须为正整数，不允许重复 |

默认值和上限属于 v1 已采纳参数基线；若后续性能测试证明不合理，必须通过规范修订调整。

## 8.3 流式实现

不保存完整输入。保留足够的历史字节，使最大 Lag 所需的配对可以跨 Chunk 完成。

为避免必须二次读取才能取得最终均值，可对每个 Lag 累积以下量：

- 配对数 \(m=N-k\)
- 前端序列和 \(S_x=\sum x_i\)
- 后端序列和 \(S_y=\sum x_{i+k}\)
- 配对乘积和 \(S_{xy}=\sum x_ix_{i+k}\)

以及全局 \(N\)、\(\sum x_i\)、\(\sum x_i^2\)。在最终获得 \(\mu\) 后：

\[
Numerator_k=S_{xy}-\mu(S_x+S_y)+m\mu^2
\]

\[
Denominator=\sum x_i^2-N\mu^2
\]

再计算 \(r(k)=Numerator_k/Denominator\)。累计使用有界历史缓冲区，不保存整个文件。中间和应采用溢出安全、数值稳定的累计策略，并通过跨平台容差测试。

时间复杂度约为 \(O(NK)\)，其中 K 为 Lag 数量；额外历史缓存为 \(O(k_{max})\)，每个 Lag 还需固定数量的累计状态。

## 8.4 边界行为

- 空输入：全部 Lag 未定义。
- 常量序列：全局方差为 0，相关系数未定义。
- \(k\ge N\)：该 Lag 没有有效配对，结果未定义并附诊断，不应产生越界访问。
- Chunk 边界不得重置历史状态。

---

# 9. `mi`：Mutual Information

## 9.1 定义

**[已采纳基线]** 使用未经有限样本偏差修正的 Plug-in Mutual Information Estimator，对指定 Lag 的配对字节变量进行精确频数统计。

对 Lag \(k>0\)，定义有效配对：

\[
(X_i,Y_i)=(x_i,x_{i+k}),\quad 0\le i<N-k
\]

有效配对数：

\[
M=N-k
\]

基于有效配对得到联合分布 \(p(x,y)\)，并从同一组配对的联合计数推导边缘分布 \(p_X(x)\)、\(p_Y(y)\)：

\[
I(X;Y)=\sum_{x,y:p(x,y)>0}p(x,y)\log_2\frac{p(x,y)}{p_X(x)p_Y(y)}
\]

单位为 bits。

不能直接使用全文件整体字节频率替代每个 Lag 的两个配对边缘分布，因为配对的左、右子序列范围不同。

## 9.2 参数基线

```toml
[feature_sets.full.parameters.mi]
lags = [1, 2, 4, 8, 16, 32]
```

| 参数 | 建议限制 |
|---|---:|
| Lag 数量 | 1～64 |
| 单个 Lag | 1～65536 |
| Lag | 必须为正整数，不允许重复 |

## 9.3 内存与计数结构

每个 Lag 维护一个 256×256 的联合频数矩阵。使用 uint64 计数时：

\[
256\times256\times8=524288\text{ bytes}=512\text{ KiB}
\]

默认 6 个 Lag 的联合矩阵约占 3 MiB；64 个 Lag 约占 32 MiB，另加历史字节缓存和对象开销。

必须在 `plan()` 阶段根据 Lag 数量计算可预估内存，在 `initialize()` 通过 MemoryContext 申请。不能绕过 MemoryManager。

## 9.4 边界与统计解释

- \(k\ge N\)：没有有效配对，该 Lag 未定义。
- 空输入：全部 Lag 未定义。
- 仅有一个或极少配对时，估计结果可能非常不稳定，应报告样本数量。
- 本版本不采样、不使用稀疏近似替代精确频数，也不做偏差修正。
- 经验互信息存在有限样本偏差；正值不自动证明存在实际依赖关系。
- 计数矩阵溢出必须报错。

逻辑结果建议：每个 Lag 输出 `lag`、`pair_count`、`mutual_information_bits`。

---

# 10. `ng`：N-gram

## 10.1 定义

对 N 字节连续滑动窗口：

\[
G_i^{(n)}=(x_i,x_{i+1},\ldots,x_{i+n-1})
\]

窗口步长固定为 1，窗口允许重叠。有效窗口数：

\[
W_n=\max(0,N-n+1)
\]

每个配置的 N 独立统计。

## 10.2 参数基线

```toml
[feature_sets.full.parameters.ng]
sizes = [2, 3, 4]
top_k = 200
```

| 参数 | 建议限制 |
|---|---:|
| N 值 | 2～64 |
| N 值数量 | 1～16 |
| `top_k` | 1～100000 |

N-gram 必须跨 DataEvent Chunk 维护窗口状态。

## 10.3 精确统计要求

- 完整扫描有效输入窗口。
- 使用精确计数，不使用采样或 Count-Min Sketch 等近似方案替代。
- Top K 仅限制输出行数，不限制扫描范围，也不允许据此提前丢弃统计键。
- 内部哈希值只用于索引；键的相等性必须由完整 N 字节内容确定。
- 内存申请经 MemoryContext 记账。
- 计数溢出报错。

推荐以定长/小对象优化的字节键配合 Hash Map 实现；N 最大 64，具体容器在性能测试后决定。可采用 XXH3-64 作为 Hash Map 的哈希函数，但必须保留完整键进行相等比较。

## 10.4 Top K 排序

1. Count 降序。
2. Count 相同时，按原始字节序列字典序升序。

`bytes_hex` 仅用于展示，比较必须基于原始字节序列，不得基于格式化后的字符串临时规则。

## 10.5 资源不足与 Partial

不同 N-gram 的唯一键数量可能很大。资源不足时：

- 不得静默切换成近似统计。
- 若已处理前缀的 Hash Map 和窗口状态保持一致，并可准确报告已覆盖的输入范围，可以由 Analyzer 声明可安全 Partial finalize。
- Partial 结果必须显式包含覆盖范围/已处理字节量，不得冒充全文件统计。
- 若内部状态不一致或无法证明结果覆盖范围，则丢弃结果并标记 Failed。

逻辑结果建议：`ngram_summary`（N、总窗口数、唯一键数）和 `ngram_top`（N、bytes_hex、count、frequency）。

---

# 11. `rbd`：Repeated Block Detection

## 11.1 v1 检测语义

**[已采纳基线]** v1 使用固定长度、非重叠、从解码后 Stream Offset 0 开始对齐的块。

对于块长度 B，块边界为：

\[
\left[0,B\right),\left[B,2B\right),\left[2B,3B\right),\ldots
\]

每个块只参与一个对应 B 的检测序列。最后不足 B 字节的尾部不构成完整块，不参与该 B 的统计，并记录尾部剩余长度。

不同 B 分别维护独立统计状态。

## 11.2 参数基线

```toml
[feature_sets.full.parameters.rbd]
block_sizes = [16, 32, 64]
top_k = 100
```

| 参数 | 建议限制 |
|---|---:|
| Block Size | 16 B～1 MiB |
| Block Size 数量 | 1～8 |
| `top_k` | 1～100000 |

## 11.3 Hash 索引与精确比较

**[已采纳基线]** 使用 XXH3-128 作为候选块索引指纹，并对候选块执行完整字节比较。

处理步骤：

1. 将输入流组装为完整 B 字节块，允许块跨 DataEvent Chunk。
2. 对完整块计算 XXH3-128。
3. 在 Hash 索引中查找同指纹候选。
4. 对同指纹候选逐字节比较完整块内容。
5. 只有内容完全相同才合并计数。
6. 同 Hash 但内容不同的块必须作为不同内容记录，不能错误合并。

XXH3-128 是非密码学 Hash，不能作为内容相同的证明，也不能用于安全完整性验证。xxHash 上游说明 XXH3 可输出 64 位或 128 位值，128 位变体称为 XXH128；最终判定仍必须由完整字节比较完成（参见第 20.1 节第 14 项）。

## 11.4 最坏情况与内存

为了在发生 Hash 碰撞时精确比较，内存索引必须保存每个不同块的代表内容，或采用能确保取回真实原始块内容的机制。v1 建议保存代表块内容。

当所有块都不同，代表内容总量接近输入长度；另有 Hash Map 节点、索引、对齐与分配器开销。因此 RBD 的最坏情况内存为 \(O(U\times B)\) 加索引元数据，其中 U 为不同块数量；在高唯一性输入下可接近 \(O(N)\)，实际占用可能超过输入字节数。

必须通过 MemoryManager 申请。v1 不承诺任意文件大小下总能完成，不默认提供磁盘外部索引或磁盘溢写。

## 11.5 输出与排序建议

只输出出现次数至少为 2 的内容组。

字段建议：

| 字段 | 说明 |
|---|---|
| `block_size` | 块长度 |
| `fingerprint` | XXH3-128 的固定宽度十六进制展示 |
| `first_offset` | 首次出现的解码后偏移 |
| `last_offset` | 最后一次出现的解码后偏移 |
| `occurrence_count` | 总出现次数 |

排序：出现次数降序；并列时首次偏移升序。v1 不保存所有重复位置数组，以免结果量和内存不受控；只保存首次、最后一次位置和计数。

## 11.6 Partial

资源不足时，如果已完成块的统计索引一致且已处理边界明确，可以安全提交前缀 Partial 结果，并报告已处理完整块数、处理字节数、未完成尾块状态。若状态不一致则丢弃结果。

---

# 12. `cmp`：Compression Ratio

## 12.1 目标

对同一份解码后输入数据分别执行 zlib 格式压缩和 Zstandard frame 压缩，只统计压缩输出字节数，不生成持久化压缩文件。

v1 默认比较：

- zlib wrapper stream（Deflate 压缩数据封装在 zlib 格式中）
- 标准 Zstandard frame

不得将 raw DEFLATE 与 zlib wrapper 的字节数混称为同一种格式。

## 12.2 压缩率

\[
R=\frac{C}{N}
\]

\[
S=(1-R)\times100\%
\]

其中 C 是压缩输出字节数，N 是原始解码后输入字节数。R 是 Compression Ratio，S 是 Space Saving Percent。

空输入时 N=0，压缩器可能仍输出格式头和结束数据，但 R 与 S 未定义，不能返回 0。

## 12.3 压缩参数基线

| 压缩器 | 格式 | 默认级别 | 线程 |
|---|---|---|---|
| zlib | zlib wrapper stream | `Z_DEFAULT_COMPRESSION` | 当前 Analyzer 内同步调用 |
| Zstandard | 标准 Zstd frame | level 3 | `ZSTD_c_nbWorkers = 0` |

`nbWorkers=0` 用于保持压缩器本身不再开启内部工作线程，符合 Analyzer 内部不并行的约束。Zstandard 的 `ZSTD_compressStream2()` 支持流式输入输出；在 `nbWorkers=0` 时为阻塞执行（参见第 20.1 节第 11 项）。

压缩输出缓冲区固定有界（初始建议 64 KiB），每次压缩输出立即累加长度，不保存完整压缩结果。

## 12.4 流式流程

```text
DataEvent
  ├── zlib deflate stream -> bounded output buffer -> compressed byte counter
  └── Zstd stream         -> bounded output buffer -> compressed byte counter
```

两个压缩器处于同一个 `cmp` Analyzer 内，按顺序处理同一个输入事件，不创建 Analyzer 内部线程。

输入结束时分别执行压缩流结束操作，直到所有待输出字节排空；最终计数必须包含对应 wrapper/frame 头部、校验字段和结束标记。

## 12.5 内存与库分配

- zlib 的 `z_stream` 提供分配回调字段；实现可以评估将其接入受控分配路径。
- Zstd context 的内部分配必须纳入资源规划。若所选稳定 API 不提供可用的受控分配接口，必须通过保守预算预留并在设计记录中注明：MemoryManager 的受控记账不等于进程 RSS 的绝对上限。
- 不得假设只记账 64 KiB 输出缓冲就代表压缩器总内存只有 64 KiB。
- 需要在 `plan()` 阶段估计压缩器上下文与输出缓冲成本。

逻辑结果建议每种压缩器输出：codec、original_size、compressed_size、ratio、space_saving_percent、compression_level、frame_format。具体 JSON 字段仍以结果 Schema 为准。

---

# 13. Feature Set 建议

## 13.1 `simple`

**[已采纳基线]** 包含：

```toml
[feature_sets.simple]
analyses = ["freq", "ent", "men", "chi"]
```

定位为基础统计与分布检查。

## 13.2 `full`

**[已采纳基线]** 包含全部 9 种：

```toml
[feature_sets.full]
analyses = ["freq", "ent", "men", "chi", "ac", "mi", "ng", "rbd", "cmp"]
```

完整参数示例：

```toml
[feature_sets.full.parameters.ac]
lags = [1, 2, 4, 8, 16, 32, 64]

[feature_sets.full.parameters.mi]
lags = [1, 2, 4, 8, 16, 32]

[feature_sets.full.parameters.ng]
sizes = [2, 3, 4]
top_k = 200

[feature_sets.full.parameters.rbd]
block_sizes = [16, 32, 64]
top_k = 100

[feature_sets.full.parameters.cmp]
codecs = ["zlib", "zstd"]
```

这些默认参数是 v1 已采纳基线。具体参数类型、严格校验和 TOML 日期时间映射仍由配置系统规范确定。

## 13.3 资源语义

`full` 代表选择全部方法，不保证所有方法都能在任意内存预算下成功。`ng` 和 `rbd` 可能因高唯一性输入消耗大量内存；`mi` 的矩阵内存随 Lag 数量线性增长；`cmp` 具有第三方压缩器自身内存开销。

---

# 14. 资源管理与执行策略

## 14.1 执行模式

| Analyzer | v1 执行模式基线 |
|---|---|
| `freq` | Inline |
| `ent` | Inline |
| `men` | Inline |
| `chi` | Inline |
| `ac` | WorkerPool |
| `mi` | WorkerPool |
| `ng` | WorkerPool |
| `rbd` | WorkerPool |
| `cmp` | WorkerPool |

执行模式在任务准备阶段确定。单个 Analyzer 不得自行创建线程或在内部进行并行计算。

## 14.2 静态预估与动态申请

- 固定统计结构可在 `plan()` 阶段计算。
- MI 的联合频数矩阵可按 Lag 数精确预估。
- AC 的历史窗口可按最大 Lag 预估。
- N-gram 和 RBD 的唯一键数量通常未知，必须运行期间动态申请。
- 动态申请必须经 AnalyzerMemoryContext / TrackedAllocator 等受控路径。
- 申请失败后 Analyzer 可以尝试其自身声明的降级策略；仍无法精确完成时，返回资源不足或抛出约定资源耗尽异常。
- 不允许以近似算法悄悄替换精确算法。

## 14.3 第三方内部内存

MemoryManager 追踪受控分配，不等于操作系统进程 RSS/Working Set 的绝对上限。第三方库内部申请、线程栈、运行时分配和文件映射等可能产生额外占用。

对 zlib、Zstd 等第三方压缩器，必须在任务规划时估算或预留其上下文开销，并对外说明预算含义。不能声称 50% RAM 预算就是进程硬性内存上限。

## 14.4 不支持的隐式降级

除非具体 Analyzer 在规格中明确定义并由用户批准，以下行为均不允许：

- 精确 N-gram 自动改成采样 N-gram。
- RBD 仅按 Hash 判相等。
- MI 因内存不足只统计部分 Lag，却不标记 Partial。
- 压缩结果只取部分输入，却按全输入计算压缩率。
- 将未定义值替换成 0。

---

# 15. 第三方依赖选型

## 15.1 依赖清单与参考版本

v1 使用以下完整依赖集合。版本列是 **2026-12-05 核对到的上游参考版本**，用于实现和兼容性验证，不表示所有开发环境必须强制安装完全相同的版本。

**[已确认]** 依赖来源必须尊重当前开发环境：

- Windows + MSYS2：使用当前 MSYS2 环境对应的 pacman 二进制包。
- Windows + MSVC：使用用户已经配置的 vcpkg 环境。
- Linux：使用当前发行版和系统环境提供的开发包及库。
- 不要求不同环境统一依赖版本；应验证所用版本具备 BinLab 实际使用的 API 和行为。

| 依赖 | 上游参考版本 | 用途 | 许可证标识（上游） | 生产/开发 |
|---|---:|---|---|---|
| CLI11 | 2.7.2 | CLI 参数与子命令解析 | BSD-3-Clause | 生产 CLI |
| toml++ | 3.5.1 | TOML 解析与诊断 | MIT | 生产 Core 内部 |
| Boost.JSON | 1.92.0 | JSON/JSONL 结构处理与流式序列化 | BSL-1.0 | 生产 Core 内部 |
| Boost.Math | 1.92.0 | 卡方分布与数值函数 | BSL-1.0 | 生产 Core 内部 |
| zlib | 1.4 | zlib wrapper / Deflate 压缩 | Zlib License | 生产 Core 内部 |
| Zstandard | 1.6.0 | Zstd 流式压缩 | BSD-3-Clause（上游仓库 LICENSE；发行包元数据需另核） | 生产 Core 内部 |
| xxHash | 0.8.4 | XXH3-128 / N-gram 哈希索引 | BSD-2-Clause（库） | 生产 Core 内部 |
| Catch2 | 3.16.1 | 单元、集成和压力测试 | BSL-1.0 | 仅开发/测试 |

版本号只作为参考基线。MSYS2、vcpkg、Linux 发行版的包版本可能包含发行版修订号，也可能因维护节奏而与上游版本不同。不能只根据版本号字符串推断兼容性；应以包管理器安装的头文件、库、CMake package config、实际编译链接和测试结果为准。

## 15.2 依赖职责边界

### CLI11

只由 CLI 层使用。CLI11 类型不得出现在 Core 公共 API 或 Core 公共头文件中。

### toml++

只由 Configuration / Infrastructure 层使用。TOML 文档解析后应转换为 BinLab 自己的 ConfigValue；Analyzer 不直接依赖 `toml::table`、`toml::node` 等类型。

### Boost.JSON

负责 JSON 结构解析和序列化，不负责 BinLab 的业务结果模型。可按事件/行分批构建 JSON 值并使用 serializer 分段输出，避免构造完整的大型结果字符串。

### Boost.Math

只提供经验证的数学分布和特殊函数，不负责 Analyzer 生命周期或统计数据采集。Chi-Square p-value 使用卡方分布上尾概率。

### zlib

只使用 zlib 库 API，不需要 minizip。压缩格式为 zlib wrapper stream，而不是 raw DEFLATE。

### Zstandard

只链接 libzstd，不依赖 `zstd` 命令行程序。首版压缩执行显式保持单线程。

### xxHash

只使用 Hash 库，不构建或依赖 `xxhsum` 命令行工具。XXH3-128 用作 RBD 候选索引；完整字节比较仍是相等性判定。

### Catch2

只用于测试目标，不进入 `binlab_core` 的生产运行依赖。

## 15.3 不引入的依赖

v1 不引入以下框架/库：

| 库 | 决定 | 原因 |
|---|---|---|
| OpenMP | 不采用 | Analyzer 内部不并行 |
| oneTBB | 不采用 | 已有固定上限 WorkerPool 设计，不需要工作窃取框架 |
| Eigen | 不采用 | 当前方法无需大型矩阵库 |
| FFTW | 暂不采用 | AC v1 使用有限 Lag 流式计算 |
| simdjson | 暂不采用 | Boost.JSON 已覆盖需求 |
| RapidJSON | 不采用 | 不维护第二套 JSON 实现 |
| spdlog | 暂不采用 | 先使用统一 Diagnostic 与输出体系 |
| OpenSSL | 不采用 | v1 方法不需要密码学功能 |
| fmt | 暂不采用 | 等 C++23 标准库能力确认后再决定 |

---

# 16. 依赖来源、环境策略与 CMake 集成

## 16.1 总原则：使用环境已有的依赖

**[已确认] BinLab 不负责为用户安装、下载、编译或补全开发环境及第三方依赖。**

项目仅负责：

1. 声明需要哪些第三方依赖。
2. 从当前工具链和包管理器提供的标准位置发现依赖。
3. 检查所需头文件、库、CMake Target 和必要 API 是否可用。
4. 在依赖缺失或不兼容时，清楚报告缺少的依赖和检测结果。

项目不负责：

- 安装或升级编译器、CMake、Ninja、MSYS2、vcpkg 或 Linux 包管理器。
- 自动运行 `pacman`、`vcpkg install`、`apt`、`dnf`、`zypper`、`apk`、`brew` 等安装命令。
- 在 CMake 配置期间自动下载依赖。
- 使用 FetchContent、CPM.cmake、ExternalProject 或自写下载脚本补齐缺失依赖。
- 自动 bootstrap vcpkg。
- 自动切换编译器、Triplet、MSYS2 Environment 或包管理器。
- 在依赖不满足时偷偷回退到另一套包管理来源。

依赖缺失或 API 不兼容时，CMake 配置应失败并给出清晰错误。用户负责按自己的环境管理方式安装或配置依赖，然后重新配置项目。
## 16.2 环境与依赖来源矩阵

| 开发环境 | 唯一优先依赖来源 | 不允许的自动行为 |
|---|---|---|
| Windows + MSYS2 GCC/Clang | 当前 MSYS2 Environment 对应的 pacman 仓库 | 不使用 vcpkg、MSVC 库或其他 MSYS2 Environment 的包补洞 |
| Windows + MSVC | 用户现有 vcpkg 安装和选定 Triplet | 不自动下载/Bootstrap vcpkg，不在 CMake 配置时自动执行依赖安装 |
| Linux | 当前发行版系统包、系统安装前缀及其 pkg-config/CMake 元数据 | 不自动调用发行版包管理器，不私自构建或下载依赖 |

开发者可以在项目外部自行维护工具链或包管理器；BinLab 仓库不接管这些环境。

## 16.3 Windows + MSYS2：pacman

MSYS2 环境必须与编译器保持一致。项目应尊重调用 CMake 时正在使用的 MSYS2 Environment，不擅自将 UCRT64、MINGW64、CLANG64 或 CLANGARM64 相互混用。

MSYS2 官方使用 pacman 管理二进制包；MinGW 系列包名包含 Environment 前缀。常见前缀：

| MSYS2 Environment | 包名前缀 |
|---|---|
| UCRT64 | `mingw-w64-ucrt-x86_64-` |
| MINGW64 | `mingw-w64-x86_64-`（仅兼容既有环境；MSYS2 已标记为逐步弃用） |
| CLANG64 | `mingw-w64-clang-x86_64-` |
| CLANGARM64 | `mingw-w64-clang-aarch64-` |

MSYS2 已在 2026-03-15 的环境说明中标记 MINGW64 为弃用环境。本文保留其包名前缀仅用于识别和兼容既有开发环境；新建 MSYS2 环境应优先考虑 UCRT64 或当前受支持的 Clang 环境，最终仍遵循用户已选定的 Environment。

以下是 **UCRT64 环境**截至 2026-12-05 的包名核对示例，不代表要求所有用户切换到 UCRT64：

| BinLab 依赖 | UCRT64 pacman 包 | 核对到的包版本 |
|---|---|---:|
| CLI11 | `mingw-w64-ucrt-x86_64-cli11` | 2.7.2-1 |
| toml++ | `mingw-w64-ucrt-x86_64-tomlplusplus` | 3.4.0-3 |
| Boost.JSON + Boost.Math | `mingw-w64-ucrt-x86_64-boost`（包含 Boost headers/components，依赖对应 boost-libs） | 1.92.0-4 |
| zlib | `mingw-w64-ucrt-x86_64-zlib` | 1.4-2 |
| Zstandard | `mingw-w64-ucrt-x86_64-zstd` | 1.6.0-1 |
| xxHash | `mingw-w64-ucrt-x86_64-xxhash` | 0.8.4-1 |
| Catch2 v3 | `mingw-w64-ucrt-x86_64-catch` | 3.16.1-1 |

示例包名及版本应以当前启用的 MSYS2 仓库为准。上表是文档日期的包数据库快照，不应复制为跨时间的永久版本锁。

如开发者自行决定安装上述 UCRT64 依赖，可在对应 UCRT64 Shell 中使用 pacman。项目本身不得执行该命令：

```bash
pacman -S --needed \
  mingw-w64-ucrt-x86_64-cli11 \
  mingw-w64-ucrt-x86_64-tomlplusplus \
  mingw-w64-ucrt-x86_64-boost \
  mingw-w64-ucrt-x86_64-zlib \
  mingw-w64-ucrt-x86_64-zstd \
  mingw-w64-ucrt-x86_64-xxhash \
  mingw-w64-ucrt-x86_64-catch
```

如果开发者使用 MINGW64 或 CLANG64，应使用该 Environment 对应的包名前缀和仓库，不能照搬 UCRT64 前缀。

CMake 应优先从当前 MSYS2 Environment 的标准前缀发现 CMake package config 或 pkg-config 元数据。不得硬编码其他 Environment 的 `/ucrt64` 路径，也不得将 MSYS 原生包与 MinGW 编译器的二进制包混用。

MSYS2 当前包版本可能与上游参考版本不同；以包仓库当前提供的包为起点，检查实际 API 和构建结果。BinLab 不自行下载上游源码覆盖 pacman 包。

## 16.4 Windows + MSVC：vcpkg

MSVC 环境使用用户已经安装并配置的 vcpkg。BinLab 不负责下载、克隆或 bootstrap vcpkg，也不负责安装缺失包。

推荐 vcpkg 包名：

| BinLab 依赖 | vcpkg Port |
|---|---|
| CLI11 | `cli11` |
| toml++ | `tomlplusplus` |
| Boost.JSON | `boost-json` |
| Boost.Math | `boost-math` |
| zlib | `zlib` |
| Zstandard | `zstd` |
| xxHash | `xxhash` |
| Catch2 v3 | `catch2`（仅测试 Feature） |

可在仓库提供 `vcpkg.json` 作为依赖声明，但不得让 CMake 配置阶段自动补全用户环境。使用 vcpkg CMake Toolchain 时，调用者必须在首次 CMake 配置时显式设置 `VCPKG_MANIFEST_INSTALL=OFF`，并确保它在 vcpkg Toolchain 初始化前生效；不要在项目 `CMakeLists.txt` 的 `project()` 之后才设置。示例：

```powershell
cmake -S . -B build/msvc `
  -DCMAKE_TOOLCHAIN_FILE="$env:VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" `
  -DVCPKG_MANIFEST_INSTALL=OFF
```

CMake 只查找已经安装的包；缺失时报告错误。

如用户选择 Manifest Mode，应由用户在配置项目之前自行运行 vcpkg 命令安装清单中声明的依赖，例如在项目目录执行 `vcpkg install --triplet x64-windows`；需要测试依赖时再由用户启用 `tests` Feature。该命令不由项目脚本、CMake 或代码 Agent 自动执行。

vcpkg 版本由用户现有 vcpkg registry baseline、Triplet 和包安装状态决定。项目可以维护经过实际验证的 `vcpkg.json` 版本约束，但不得在未验证的情况下伪造 baseline commit 或 overlay port 哈希。用户环境已经存在的 vcpkg 版本若与本文上游参考版本不同，需验证 API 与测试，不要求为满足文档数字而自动升级。

## 16.5 Linux：系统环境

Linux 使用当前发行版的系统包管理器和系统安装前缀。BinLab 不限定必须使用 apt、dnf、zypper、pacman 或 apk，也不提供自动安装脚本。

依赖对应的发行版开发包概念如下，具体包名随发行版及版本变化：

| 依赖 | Linux 系统包提供的内容 |
|---|---|
| CLI11 | CLI11 headers + CMake package config |
| toml++ | toml++ headers + CMake package config |
| Boost.JSON | Boost.JSON headers/library + CMake config |
| Boost.Math | Boost.Math headers（通常属于 Boost headers/devel 包） |
| zlib | zlib headers + library + pkg-config/CMake metadata |
| Zstandard | libzstd headers + library + pkg-config/CMake metadata |
| xxHash | xxHash headers + library + CMake/pkg-config metadata |
| Catch2 v3 | Catch2 v3 headers/library + CMake package config（仅测试） |

例如 Debian/Ubuntu 系发行版通常使用 `*-dev` 开发包命名，但不得假定所有发行版都使用相同包名或提供相同版本。开发者自行使用本机包管理器查询并管理依赖。

CMake 优先使用发行版提供的 CMake package config；对提供 pkg-config 文件的库，可使用 `PkgConfig` 查找。不得因为发行版版本较旧而自动从 GitHub 下载新版本。如果系统版本缺少 BinLab 需要的 API，配置失败并报告要求，是否升级由用户决定。

## 16.6 CMake 依赖发现与内部统一目标

CMake 负责发现已有依赖，不负责安装。建议将所有依赖发现集中在 `cmake/FindDependencies.cmake` 或同等模块中，避免每个子目录重复使用不同的查找逻辑。

优先通过 `find_package()` 使用上游或发行版提供的 CMake Config；必要时使用 CMake 内置 Find 模块或 `PkgConfig`。实际 imported target 名称应根据当前包提供的 config 进行确认，不得假定三个环境的 target 名称一定完全相同。

建议在 BinLab 内部创建统一的依赖接口目标，例如：

- `BinLab::DepCLI11`
- `BinLab::DepTomlPlusPlus`
- `BinLab::DepBoostJSON`
- `BinLab::DepBoostMath`
- `BinLab::DepZLIB`
- `BinLab::DepZstd`
- `BinLab::DepXXHash`
- `BinLab::DepCatch2`

这些是 BinLab 自己的内部适配目标，映射到当前环境实际发现的 imported target。它们不进入公共 C++ API。

依赖发现至少验证：

1. 必需头文件存在并可编译。
2. 需要编译库的依赖能够链接。
3. 必需 API 确实存在，例如 XXH3-128、Zstd streaming compression、Boost.JSON serializer。
4. Catch2 版本为 v3，且仅在启用测试时要求。
5. 运行时动态库可由当前构建环境正常定位；若目标是动态链接，部署要求应单独记录。

缺失时使用 `message(FATAL_ERROR ...)`，报告依赖名、当前工具链/环境、已尝试的发现方式和需要用户自行处理的事项。不得在报错后调用包管理器或下载依赖。

## 16.7 按环境区分的 CMake 配置

建议提供独立 Preset 或说明，而不是单一 Preset 强制所有用户采用同一依赖系统：

| Preset 示例 | 环境 | 依赖发现方式 |
|---|---|---|
| `msys2-ucrt64` | MSYS2 UCRT64 GCC | pacman 安装前缀中的 CMake Config / pkg-config |
| `msys2-mingw64` | MSYS2 MINGW64 GCC | 当前 MINGW64 环境前缀 |
| `msvc-vcpkg` | Visual Studio/MSVC | 用户现有 vcpkg Toolchain，manifest install 关闭 |
| `linux-system` | Linux GCC/Clang | 系统 CMake Config / pkg-config |

Preset 不应把开发者机器的绝对路径写进仓库。MSVC Preset 可以使用环境变量指向用户现有的 vcpkg Toolchain，但不得在 CMake 中自动寻找、下载或 bootstrap vcpkg。

项目不应自动根据“找不到包”就更换包管理器。例如 MSYS2 中找不到 pacman 包时，不得自动转向 vcpkg 或 FetchContent。

## 16.8 目标依赖隔离

```text
binlab_core
  ├── toml++
  ├── Boost.JSON
  ├── Boost.Math
  ├── zlib
  ├── Zstandard
  └── xxHash

binlab (CLI executable)
  ├── BinLab::Core
  └── CLI11

binlab_tests
  ├── BinLab::Core
  └── Catch2
```

所有第三方类型均不得出现在 BinLab 公共 API 中。例如：

- 公共 Metric 类型不得包含 `boost::json::value`。
- 公共 ConfigValue 不得包含 `toml::node`。
- 公共 CLI/API 请求类型不得包含 `CLI::App`。
- 公共分析结果不得直接暴露 `ZSTD_CCtx`、`z_stream` 或 `XXH3_state_t`。

静态 `binlab_core` 的安装导出必须正确传递下游链接需要的依赖。`PRIVATE` 链接不代表静态库最终消费者永远不需要这些链接项。

## 16.9 版本兼容与升级

- 上游参考版本用于算法/依赖集成的验证基线，不要求所有环境强制相同版本。
- 各环境需记录实际检测到的依赖版本、来源、编译器、标准库和架构。
- 任何实际采用的版本必须通过相关 API 编译/链接测试和完整测试集。
- 如果某一环境自带版本缺少必要 API，应明确失败；不得静默采用行为不同的替代库。
- 依赖升级由用户/维护者在各自包管理器中管理；项目只更新兼容性记录和必要的 CMake 查找逻辑。
- 发行包需记录实际链接/运行时依赖版本及许可证。

# 17. 测试规范（含动态 Large 测试）

## 17.1 测试目标

测试必须验证算法的数学正确性、流式边界正确性、资源限制、第三方库集成和跨平台确定性。

“程序没有崩溃”不是算法通过的充分条件。每个 Analyzer 应至少有可手工推导或由可信独立实现给出预期值的测试向量。

## 17.2 基础数据集

| 数据集 | 定义 | 主要测试 |
|---|---|---|
| Empty | 空输入 | 空值与边界行为 |
| ConstantZero | 所有字节为 `0x00` | 频数、熵、Min-Entropy、AC 零方差 |
| ConstantFF | 所有字节为 `0xFF` | 字节上界与计数 |
| UniformCycle | `00 01 ... FF` 循环 | 频数、熵 8、Min-Entropy 8、Chi-Square |
| Periodic | 固定周期序列 | AC、MI、N-gram |
| RepeatingBlock | 确定性块重复 | RBD、N-gram、压缩 |
| DeterministicRandom | 固定种子生成 | 综合统计与可复现性 |
| Compressible | 高重复/低复杂度模式 | zlib、Zstd |
| Small | 极小输入 | 窗口不足与 Lag 边界 |

小型固定夹具可以纳入仓库；数百 MiB 或数 GiB 的大型样本不得预置在仓库中。

## 17.3 Large 必须动态生成

**[已确认]** Large 测试不得依赖仓库中预置的大型二进制文件。必须使用测试专用动态生成器按需生成数据。

建议测试组件名：`GeneratedDataSource`。它属于测试代码，不是生产 Core API，也不受生产 ByteSource 最终接口未决项约束。

必须满足：

1. 总生成字节数使用 `std::uint64_t` 表示。
2. 支持指定 Chunk 大小。
3. 只使用固定容量生成缓冲区，不按总生成长度分配内存。
4. 不将生成数据写入大型临时输入文件。
5. 不保留已经消费的数据块。
6. 生成结果由模式、seed 和绝对字节位置决定，确保换 Chunk 大小后数据内容不变。
7. 能够从指定绝对偏移重建数据，便于断点和跨块测试。
8. 测试数据经过与正常输入一致的分析链路。
9. Large 测试不能关闭 MemoryManager 或绕过资源限制。
10. 记录生成字节数、实际处理字节数、Chunk 数、峰值受控内存、耗时、降级和最终状态。

## 17.4 动态生成模式

| 模式 | 生成规则 | 主要用途 |
|---|---|---|
| UniformCycle | 字节值等于绝对偏移低 8 位 | 均匀字节频数与熵 |
| Constant | 所有位置返回固定字节值 | 熵、方差、边界 |
| Periodic | 重复用户指定的短周期字节序列 | AC、MI、N-gram |
| DeterministicRandom | 固定算法、seed、绝对计数器生成字节 | 综合统计与稳定性 |
| RepeatingBlock | 重复确定性固定块 | RBD、N-gram、压缩 |
| Compressible | 可重复、稀疏或低熵的确定性模式 | 压缩比例 |
| MixedPattern | 按指定长度拼接多个模式 | 综合/边界测试 |

DeterministicRandom 不应使用 `std::rand()`。建议采用定义明确的基于绝对计数器的 SplitMix64 派生字节流，并明确按移位方式提取字节，避免宿主机字节序影响结果。该生成器仅用于可复现测试，不是密码学随机数发生器，也不用于证明统计学随机性。

## 17.5 Large 分组

### Large-Functional

验证数百 MiB 至数 GiB 数据的流式处理。重点包括 `freq`、`ent`、`men`、`chi`、`ac`、`mi`、`cmp`；`ng` 与 `rbd` 使用预先设计的低唯一度数据模式，使其在确定预算下可完成。

### Large-Memory

重点验证 `ng`、`rbd`、`mi` 的内存申请、预算耗尽、Partial 安全性和 Failed 回滚。

至少覆盖：

- 高重复输入，统计结构较小，可完成。
- 高唯一性输入，主动触发内存预算不足。
- 预算拒绝后没有未记账内存或悬挂引用。
- 精确算法没有静默退化为近似算法。

测试应使用显式、可复现的测试预算，而不是依赖运行机器当时的空闲 RAM 才能稳定触发。

### Large-Compression

用动态数据源向 zlib 与 Zstd 提供多 GiB 数据，不保存完整原始输入和压缩输出，只统计压缩输出字节数。压缩器适配层另需通过小型和中型数据执行压缩/解压回环校验，确认输出可还原原始字节。

## 17.6 测试规模与执行分层

| 等级 | 建议规模 | 默认执行策略 |
|---|---:|---|
| Unit | KB 以下 | 每次构建/测试 |
| Integration | MB 级 | 常规 CI |
| Large | 数百 MiB～数 GiB | 单独 Stress 测试 |
| Extreme | 高于常规 Large 的规模 | 手动性能/压力测试 |

Large 测试应由独立构建选项控制，例如 `BINLAB_BUILD_STRESS_TESTS=ON`，默认关闭，避免普通 CTest 每次运行都消耗大量时间。启用后使用 CTest label（例如 `large;stress`）筛选。

不同 Chunk 大小的等价性测试应重点使用小型/中型输入，覆盖 1 B、7 B、64 B、64 KiB、1 MiB 等边界；不需要将 4 GiB 输入分别用 1 B Chunk 重复扫描。

Large 输入默认使用 64 KiB 或 1 MiB 等合理 Chunk，具体在基准测试后确认。

## 17.7 算法测试矩阵

| Analyzer | 必须验证 |
|---|---|
| `freq` | 256 项计数、零计数项、计数总和、频率总和 |
| `ent` | 常量为 0、均匀循环为 8、空输入未定义 |
| `men` | 常量为 0、均匀循环为 8、并列最大值决胜规则 |
| `chi` | 均匀频数统计量为 0、自由度 255、小样本不提供 p-value |
| `ac` | 已知周期在相应 Lag 呈现预期相关、常量序列未定义、Lag 边界 |
| `mi` | 完全相同/确定关系样本、独立构造样本、边缘频数来自有效配对 |
| `ng` | 重叠窗口、跨 Chunk、精确计数、Top K 稳定排序 |
| `rbd` | 块对齐、非重叠、跨 Chunk、尾块丢弃、Hash 碰撞时内容验证 |
| `cmp` | 空输入、压缩输出计数、跨 Chunk、不同模式的压缩效果、流结束处理 |

## 17.8 Chunk 等价性

同一数据、同一配置，用不同 Chunk 切分后应得到相同整数结果、相同偏移、相同表行顺序和等价浮点结果。

重点覆盖：

- AC 的最大 Lag 跨 Chunk。
- MI 配对跨 Chunk。
- N-gram 窗口跨 Chunk。
- RBD 完整块跨 Chunk。
- zlib 与 Zstd 连续流跨 Chunk。

---

# 18. 许可证与供应链要求

## 18.1 许可证记录

项目需要维护第三方依赖许可证清单。由于不同环境可能使用不同包版本和打包方式，实际发行时必须以所使用包的许可证文件和发行版包元数据为准。

- CLI11：BSD-3-Clause。
- toml++：MIT。
- Boost：BSL-1.0。
- zlib：zlib License。
- Zstandard：上游仓库 LICENSE 为 BSD-3-Clause；部分发行包元数据（例如 MSYS2 包）可能同时标记 GPL-2.0-or-later。发行时必须核对实际使用和分发的包、文件及其许可证声明，不得仅依据仓库顶层 LICENSE 推断整个发行包的许可证。
- xxHash 库：BSD-2-Clause。不要因使用 xxHash 库而把独立命令行工具 `xxhsum` 的 GPL 许可误认为库本身许可。
- Catch2：BSL-1.0。

上表为上游许可证基线。各平台包可能包含拆分包、补丁或额外构件；发布前应核对最终实际链接和分发的文件。

## 18.2 供应链与环境责任

- MSYS2 依赖版本与来源由 pacman 仓库和当前 Environment 决定。
- MSVC 依赖版本与来源由用户现有 vcpkg registry、baseline、Triplet 和安装状态决定。
- Linux 依赖版本与来源由当前发行版和系统包管理器决定。
- BinLab 不替用户安装、更新或修复上述环境。
- 项目不在 CMake 配置/构建时下载第三方源码或执行包管理器。
- 维护者应记录实际构建矩阵中的依赖来源、包版本、许可证和安全公告核对情况。
- 升级压缩依赖时执行压缩回环、跨 Chunk 和跨平台回归测试。

## 18.3 版本信息说明

第 15.1 节中的版本是上游参考版本。MSYS2 包版本快照用于说明 pacman 原生依赖的可用性；vcpkg 和 Linux 系统包版本由实际环境决定。不得将某一个环境的包版本写成所有环境必须一致的全局版本，也不得声称未实际测试的平台已通过验证。

# 19. 未决事项与明确不包含的内容

## 19.1 仍待单独设计的事项

| 项目 | 说明 |
|---|---|
| 各平台依赖最低兼容版本 | 根据实际 API 使用和三平台构建测试确定；上游参考版本不等于全平台强制版本 |
| MSYS2 默认 Environment | 不统一指定；遵循开发者当前使用的 MSYS2 Environment |
| MSVC vcpkg baseline / Triplet | 由实际 MSVC 工具链与现有 vcpkg 安装验证 |
| Linux 发行版构建矩阵 | 后续选定实际 CI 发行版后记录 |
| 最终结果 Schema | 本文逻辑 Metric/Table 字段不是最终 JSON 字段协议 |
| 未定义数值的序列化 | 空输入熵、零方差 AC、空输入压缩比等需要明确的 null/omitted/status 编码 |
| ByteSource 与 EOF 契约 | 由输入系统专项设计统一 |
| SourceRange 跨块表达 | 由解码与来源追踪专项设计统一 |
| 多遍输入字段语义 | `pass_index` 是否进入 DataEvent 仍待定 |
| 最终 ErrorCode 分类 | 本文不冻结全局错误枚举 |
| TOML 日期时间映射 | 本文不决定 TOML local date/time/datetime 如何进入 ConfigValue |
| 第三方 allocator 接入 | zlib 可研究自定义 zalloc/zfree；Zstd 需按选定稳定 API 与预算方案验证 |
| 各环境实际依赖版本矩阵 | 需在 MSYS2、MSVC/vcpkg、Linux 实际构建后记录；不要求跨环境完全相同 |
| 精确压缩器上下文预算 | 需要对选定版本、压缩级别和流大小进行估算与测量 |

## 19.2 v1 不支持

- Hamming Distance（`hd`）：待明确比较对象与语义，暂缓。
- Windowed Entropy：窗口、步长和输出规模待定义，暂缓。
- Bit-level Autocorrelation：与字节级 AC 不同，暂缓。
- 任意滑动位置的 RBD：v1 仅非重叠、对齐块。
- RBD 磁盘外部索引/自动 spill：暂缓。
- N-gram 近似统计：不纳入 v1。
- MI 采样或近似估计：不纳入 v1。
- Analyzer 内部多线程：不支持。
- OpenMP / oneTBB 工作窃取调度：不引入。

---

# 20. 上游资料

以下资料用于核对版本、API 与许可证。版本信息以文档日期 2026-12-05 为参考；如果后续升级依赖，必须重新核对对应发行页和许可证。

## 20.1 上游发行记录与项目主页

1. CLI11 Releases，包含 v2.7.2：<https://github.com/CLIUtils/CLI11/releases>。
2. CLI11 License（BSD-3-Clause）：<https://github.com/CLIUtils/CLI11/blob/main/LICENSE>。
3. toml++ Releases，包含 v3.5.1：<https://github.com/marzer/tomlplusplus/releases>。
4. toml++ CMake Target：<https://github.com/marzer/tomlplusplus/blob/master/CMakeLists.txt>。
5. Boost Latest Release，1.92.0：<https://www.boost.org/releases/latest/>。
6. Boost.JSON Release Notes：<https://www.boost.org/latest/libs/json/doc/html/release_notes.html>。
7. Boost.Math 文档：<https://www.boost.org/doc/libs/latest/libs/math/>。
8. zlib Releases：<https://github.com/madler/zlib/releases>。
9. zlib License：<https://zlib.net/zlib_license.html>。
10. Zstandard Releases：<https://github.com/facebook/zstd/releases>。
11. Zstandard API Manual：<https://facebook.github.io/zstd/doc/api_manual.html>。
12. Zstandard License：<https://github.com/facebook/zstd/blob/dev/LICENSE>。
13. xxHash Releases：<https://github.com/Cyan4973/xxHash/releases>。
14. xxHash 项目说明与算法选择：<https://github.com/Cyan4973/xxHash>。
15. xxHash License：<https://xxhash.com/>。
16. Catch2 Releases：<https://github.com/catchorg/Catch2/releases>。
17. Catch2 CMake Integration：<https://github.com/catchorg/Catch2/blob/devel/docs/cmake-integration.md>。

## 20.2 环境原生依赖管理与 CMake 集成资料

18. MSYS2 Package Management：<https://www.msys2.org/docs/package-management/>。
19. MSYS2 Package Naming / Environment 前缀：<https://www.msys2.org/docs/package-naming/>。
20. MSYS2 Environments（包含 MINGW64 弃用说明）：<https://www.msys2.org/docs/environments/>。
21. MSYS2 UCRT64 CLI11 包：<https://packages.msys2.org/packages/mingw-w64-ucrt-x86_64-cli11>。
22. MSYS2 UCRT64 toml++ 包：<https://packages.msys2.org/packages/mingw-w64-ucrt-x86_64-tomlplusplus>。
23. MSYS2 UCRT64 Boost 包（含 Boost.JSON / Boost.Math 头文件与组件）：<https://packages.msys2.org/packages/mingw-w64-ucrt-x86_64-boost>。
24. MSYS2 UCRT64 zlib 包：<https://packages.msys2.org/packages/mingw-w64-ucrt-x86_64-zlib>。
25. MSYS2 UCRT64 Zstandard 包：<https://packages.msys2.org/packages/mingw-w64-ucrt-x86_64-zstd>。
26. MSYS2 UCRT64 xxHash 包：<https://packages.msys2.org/packages/mingw-w64-ucrt-x86_64-xxhash>。
27. MSYS2 UCRT64 Catch2 v3 包：<https://packages.msys2.org/packages/mingw-w64-ucrt-x86_64-catch>。
28. vcpkg Manifest Mode：<https://learn.microsoft.com/vcpkg/concepts/manifest-mode>。
29. vcpkg CMake integration / `VCPKG_MANIFEST_INSTALL`：<https://learn.microsoft.com/vcpkg/users/buildsystems/cmake-integration>。
30. vcpkg Versioning：<https://learn.microsoft.com/vcpkg/users/versioning>。
31. vcpkg Overlay Ports：<https://learn.microsoft.com/vcpkg/concepts/overlay-ports>。
32. CMake FindZLIB：<https://cmake.org/cmake/help/latest/module/FindZLIB.html>。
33. CMake FindPkgConfig：<https://cmake.org/cmake/help/latest/module/FindPkgConfig.html>。

## 20.3 版本核对备注

- CLI11 2.7.2、toml++ 3.5.1、Boost 1.92.0、zlib 1.4、Zstandard 1.6.0、xxHash 0.8.4、Catch2 3.16.1 是本文的上游参考版本，不是所有环境必须完全一致的强制版本。
- MSYS2 UCRT64 包名和版本是文档日期的仓库快照；实际使用时应以当前 pacman 仓库和当前 Environment 为准。
- MSVC 使用用户现有 vcpkg 安装；Linux 使用发行版系统包。各环境只要求实际使用的版本满足 BinLab 所用 API 并通过测试。
- CMake 不运行任何包管理器安装命令，不下载或构建缺失依赖；缺少依赖时直接报错并要求用户自行管理环境。
- 如果某个环境包版本缺少所需 API，应明确报告不兼容，不得偷偷切换包管理器或改用另一套依赖来源。

---

## 文档结束

本文定义 BinLab v1 的分析方法范围、数学语义与依赖选型基线。实现者应遵守已确认内容；对标为建议基线或待定的事项，必须保留决策记录，不得擅自扩大解释。算法实现、CMake 集成和测试全部通过后，可将本阶段版升级为正式 v1 规范。