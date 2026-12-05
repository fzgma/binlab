#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <initializer_list>
#include <limits>
#include <span>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>
#include "analyzer/analyzer.hpp"

namespace binlab::builtin {
inline Error error(std::string message, ErrorCode code = ErrorCode::InvalidConfiguration) {
    return {code, std::move(message), "analyzer", {}, {}};
}
inline void require(bool condition, const char* message) {
    if (!condition) { throw std::invalid_argument(message); }
}
inline void increment(std::uint64_t& count, std::uint64_t amount = 1) {
    if (amount > std::numeric_limits<std::uint64_t>::max() - count) {
        throw MemoryAllocationError(error("分析器计数溢出", ErrorCode::AnalysisFailed));
    }
    count += amount;
}
inline void check_cancel(AnalyzerContext& context) {
    if (context.cancellation().stop_requested()) {
        throw MemoryAllocationError(error("分析已取消", ErrorCode::Cancelled));
    }
}
inline void keys(const AnalyzerConfig& config, std::initializer_list<std::string_view> allowed) {
    for (const auto& [key, value] : config) {
        static_cast<void>(value);
        require(std::find(allowed.begin(), allowed.end(), key) != allowed.end(), "未知分析器参数");
    }
}
inline std::uint64_t integer(const AnalyzerConfig& config, std::string_view key,
    std::uint64_t fallback, std::uint64_t minimum, std::uint64_t maximum) {
    const auto found = config.find(std::string(key));
    if (found == config.end()) { return fallback; }
    const auto* number = found->second.get_if<std::int64_t>();
    require(number && *number >= 0 && static_cast<std::uint64_t>(*number) >= minimum &&
        static_cast<std::uint64_t>(*number) <= maximum, "整数参数超出允许范围");
    return static_cast<std::uint64_t>(*number);
}
// Parameters have small normative bounds; a fixed array avoids plan allocations.
struct Sizes { std::array<std::size_t, 64> values{}; std::size_t count{0}; };
inline Sizes sizes(const AnalyzerConfig& config, std::string_view key,
    std::initializer_list<std::size_t> defaults, std::size_t max_count, std::size_t minimum, std::size_t maximum) {
    Sizes out;
    const auto found = config.find(std::string(key));
    if (found == config.end()) {
        for (const auto n : defaults) { out.values[out.count++] = n; }
    } else {
        const auto* array = found->second.get_if<ConfigValue::Array>();
        require(array && !array->empty() && array->size() <= max_count, "参数列表长度无效");
        for (const auto& item : *array) {
            const auto* n = item.get_if<std::int64_t>();
            require(n && *n >= 0 && static_cast<std::uint64_t>(*n) >= minimum &&
                static_cast<std::uint64_t>(*n) <= maximum, "列表参数超出允许范围");
            out.values[out.count++] = static_cast<std::size_t>(*n);
        }
    }
    std::sort(out.values.begin(), out.values.begin() + static_cast<std::ptrdiff_t>(out.count));
    require(std::adjacent_find(out.values.begin(), out.values.begin() + static_cast<std::ptrdiff_t>(out.count)) ==
        out.values.begin() + static_cast<std::ptrdiff_t>(out.count), "列表参数包含重复值");
    return out;
}
inline void warning(AnalyzerContext& context, std::string code, std::string message) {
    context.report_diagnostic({DiagnosticSeverity::Warning, std::move(code), std::move(message), "analyzer", {}, {}});
}
inline std::string display_name(std::string_view id) {
    constexpr std::pair<std::string_view, std::string_view> labels[]{
        {"total_bytes", "总字节数"}, {"statistics_available", "统计量是否可用"},
        {"unique_byte_values", "不同字节值数量"}, {"entropy_bits_per_byte", "香农熵（比特/字节）"},
        {"min_entropy_bits_per_byte", "最小熵（比特/字节）"}, {"most_frequent_byte", "最高频字节"},
        {"most_frequent_byte_count", "最高频字节次数"}, {"chi_square_statistic", "卡方统计量"},
        {"degrees_of_freedom", "自由度"}, {"expected_frequency", "期望频数"},
        {"p_value_available", "p 值是否可用"}, {"p_value", "p 值"},
        {"byte_frequency", "字节频数分布"}, {"byte", "字节值"}, {"count", "频数"}, {"frequency", "频率"},
        {"lag_summary", "滞后量摘要"}, {"lag", "滞后量"}, {"pair_count", "配对数"}, {"defined", "是否已定义"},
        {"autocorrelation", "自相关"}, {"correlation", "相关系数"},
        {"mutual_information", "互信息"}, {"mutual_information_bits", "互信息（比特）"},
        {"ngram_summary", "N-gram 摘要"}, {"ngram_top", "高频 N-gram"},
        {"n", "窗口字节数"}, {"windows", "窗口总数"}, {"unique_keys", "不同序列数量"},
        {"bytes_hex", "十六进制内容"}, {"block_summary", "数据块摘要"},
        {"block_size", "块大小"}, {"complete_blocks", "完整块数"}, {"unique_blocks", "不同块数"},
        {"tail_bytes", "尾部字节数"}, {"repeated_blocks", "重复数据块"},
        {"fingerprint", "指纹"}, {"first_offset", "首次偏移"}, {"last_offset", "最后偏移"},
        {"occurrence_count", "出现次数"}, {"ratio_available", "压缩比是否可用"},
        {"compression", "压缩结果"}, {"codec", "压缩器"}, {"frame_format", "封装格式"},
        {"compression_level", "压缩级别"}, {"original_size", "原始大小"}, {"compressed_size", "压缩大小"},
        {"compression_ratios", "压缩率"}, {"ratio", "压缩比"}, {"space_saving_percent", "空间节省百分比"}};
    for (const auto& [key, name] : labels) { if (key == id) { return std::string(name); } }
    return std::string(id);
}
inline void metric(AnalyzerResultWriter& writer, std::string id, MetricValue value) {
    auto result = writer.write_metric({id, display_name(id), std::move(value), {}});
    if (!result) { throw MemoryAllocationError(result.error()); }
}
inline ResultColumn column(std::string id, ResultValueType type) { return {id, display_name(id), type, {}}; }
inline void table(AnalyzerResultWriter& writer, std::string id, std::vector<ResultColumn> columns,
                  std::optional<std::uint64_t> rows = {}) {
    auto result = writer.begin_table({id, display_name(id), std::move(columns), rows});
    if (!result) { throw MemoryAllocationError(result.error()); }
}
inline void row(AnalyzerResultWriter& writer, std::initializer_list<MetricValue> values) {
    const ResultRow item{values};
    auto result = writer.write_rows(std::span(&item, 1));
    if (!result) { throw MemoryAllocationError(result.error()); }
}
inline void end(AnalyzerResultWriter& writer) {
    auto result = writer.end_table();
    if (!result) { throw MemoryAllocationError(result.error()); }
}
inline std::string hex(std::span<const std::byte> bytes) {
    constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (const auto b : bytes) {
        const auto n = std::to_integer<unsigned>(b);
        out.push_back(digits[n >> 4]); out.push_back(digits[n & 15]);
    }
    return out;
}
// Kahan accumulation: fixed space and stable across chunk boundaries.
struct Sum {
    long double value{0}, correction{0};
    void add(long double x) noexcept {
        const auto y = x - correction;
        const auto next = value + y;
        correction = (next - value) - y;
        value = next;
    }
};
inline double finite(long double value) {
    const auto result = static_cast<double>(value);
    if (!std::isfinite(result)) { throw MemoryAllocationError(error("分析器结果不是有限数值", ErrorCode::AnalysisFailed)); }
    return result;
}
}
