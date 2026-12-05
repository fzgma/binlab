#include "result/text_report.hpp"
#include <binlab/configuration.hpp>
#include "memory/memory.hpp"
#include <boost/json.hpp>
#include <boost/container/pmr/memory_resource.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <tuple>
#include <utility>

namespace binlab::detail {
namespace {
[[noreturn]] void invalid_text() {
    throw MemoryAllocationError({ErrorCode::SerializationFailed, "文本报告包含无效字符或数据", "exporter", {}, {}});
}
struct Character { std::uint32_t code; std::size_t bytes; std::size_t width; };
Character character(std::string_view text, std::size_t pos) {
    const auto first = static_cast<unsigned char>(text[pos]);
    std::uint32_t code = first, minimum = 0; std::size_t bytes = 1;
    if (first >= 0x80) {
        if ((first & 0xE0U) == 0xC0U) { bytes = 2; code = first & 0x1FU; minimum = 0x80; }
        else if ((first & 0xF0U) == 0xE0U) { bytes = 3; code = first & 0x0FU; minimum = 0x800; }
        else if ((first & 0xF8U) == 0xF0U) { bytes = 4; code = first & 0x07U; minimum = 0x10000; }
        else { invalid_text(); }
        if (bytes > text.size() - pos) { invalid_text(); }
        for (std::size_t i = 1; i < bytes; ++i) {
            const auto next = static_cast<unsigned char>(text[pos + i]);
            if ((next & 0xC0U) != 0x80U) { invalid_text(); }
            code = (code << 6) | (next & 0x3FU);
        }
        if (code < minimum || code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF)) { invalid_text(); }
    }
    const bool combining = (code >= 0x300 && code <= 0x36F) || (code >= 0xFE00 && code <= 0xFE0F) || code == 0x200D;
    const bool wide = (code >= 0x1100 && code <= 0x115F) || (code >= 0x2E80 && code <= 0xA4CF) ||
        (code >= 0xAC00 && code <= 0xD7A3) || (code >= 0xF900 && code <= 0xFAFF) ||
        (code >= 0xFE10 && code <= 0xFE6F) || (code >= 0xFF01 && code <= 0xFF60) ||
        (code >= 0xFFE0 && code <= 0xFFE6) || (code >= 0x1F300 && code <= 0x1FAFF) || code >= 0x20000;
    return {code, bytes, combining ? 0U : wide ? 2U : 1U};
}
std::size_t width(std::string_view text) {
    std::size_t result = 0;
    for (std::size_t i = 0; i < text.size();) { const auto c = character(text, i); result += c.width; i += c.bytes; }
    return result;
}
std::size_t take(std::string_view text, std::size_t columns) {
    std::size_t pos = 0, used = 0;
    while (pos < text.size()) {
        const auto c = character(text, pos); if (used + c.width > columns) { break; }
        used += c.width; pos += c.bytes;
    }
    return pos;
}
std::uint64_t uint(const boost::json::value& value) {
    if (value.is_uint64()) { return value.as_uint64(); }
    if (value.is_int64() && value.as_int64() >= 0) { return static_cast<std::uint64_t>(value.as_int64()); }
    invalid_text();
}
std::string_view string(const boost::json::value& value) {
    if (!value.is_string()) { invalid_text(); }
    return {value.as_string().data(), value.as_string().size()};
}
std::string grouped(std::uint64_t value) {
    auto result = std::to_string(value);
    for (std::size_t pos = result.size(); pos > 3;) { pos -= 3; result.insert(pos, ","); }
    return result;
}
std::string decimal(double value, int precision, bool fixed) {
    if (!std::isfinite(value)) { invalid_text(); }
    std::ostringstream out; out.imbue(std::locale::classic());
    if (fixed) { out << std::fixed; }
    out << std::setprecision(precision) << (value == 0 ? 0 : value); return out.str();
}
std::string size_text(std::uint64_t value) {
    constexpr std::array units{"字节", "KiB", "MiB", "GiB", "TiB", "PiB", "EiB"};
    long double scaled = static_cast<long double>(value); std::size_t unit = 0;
    while (scaled >= 1024 && unit + 1 < units.size()) { scaled /= 1024; ++unit; }
    if (unit == 0) { return grouped(value) + " 字节"; }
    return decimal(static_cast<double>(scaled), 2, true) + ' ' + units[unit] + "（" + grouped(value) + " 字节）";
}
std::string offset(std::uint64_t value, unsigned minimum = 8) {
    std::ostringstream out; out.imbue(std::locale::classic());
    out << "0x" << std::uppercase << std::hex << std::setfill('0') << std::setw(static_cast<int>(minimum)) << value;
    return out.str();
}
const char* status(AnalysisStatus value) {
    switch (value) {
    case AnalysisStatus::Success: return "成功";
    case AnalysisStatus::Partial: return "部分成功";
    case AnalysisStatus::Failed: return "失败";
    case AnalysisStatus::Skipped: return "已跳过";
    case AnalysisStatus::Cancelled: return "已取消";
    }
    return "未知";
}
class JsonResource final : public boost::container::pmr::memory_resource {
    std::pmr::memory_resource* resource_;
public:
    explicit JsonResource(std::pmr::memory_resource* resource) : resource_(resource) {}
private:
    void* do_allocate(std::size_t bytes, std::size_t alignment) override { return resource_->allocate(bytes, alignment); }
    void do_deallocate(void* p, std::size_t bytes, std::size_t alignment) override { resource_->deallocate(p, bytes, alignment); }
    bool do_is_equal(const boost::container::pmr::memory_resource& other) const noexcept override { return this == &other; }
};
struct Column {
    std::pmr::string id, name;
    std::size_t index, columns;
    bool numeric;
};
}

struct TextReport::Impl {
    Write write;
    std::pmr::memory_resource* resource;
    TextOptions options;
    const TaskReport& report;
    std::span<const AnalyzerSelection> selections;
    JsonResource json_resource;
    boost::json::storage_ptr storage;
    std::pmr::vector<Column> columns;
    std::pmr::vector<boost::json::array> preview, codecs, ratios;
    std::pmr::vector<std::pmr::string> cells;
    std::pmr::string table_id;
    std::vector<AnalyzerInfo> catalog;
    std::size_t analyzer{0};
    std::uint64_t rows{0}, shown{0}, group_rows{0}, group_shown{0};
    std::optional<std::size_t> group_column, fingerprint_column;
    std::optional<std::uint64_t> group_value;
    bool summary_heading{false}, unique_printed{false}, section{false}, header_printed{false}, cards{false}, shortened{false};

    Impl(Write writer, std::pmr::memory_resource* allocation, TextOptions presentation,
        const TaskReport& result, std::span<const AnalyzerSelection> selected)
        : write(std::move(writer)), resource(allocation), options(presentation), report(result), selections(selected),
          json_resource(resource), storage(&json_resource), columns(resource), preview(resource), codecs(resource),
          ratios(resource), cells(resource), table_id(resource), catalog(available_analyzers()) {}

    std::pmr::string safe(std::string_view value) const {
        std::pmr::string out(resource);
        constexpr char digits[] = "0123456789ABCDEF";
        for (std::size_t pos = 0; pos < value.size();) {
            const auto c = character(value, pos);
            if (c.code == '\n') { out += "\\n"; }
            else if (c.code == '\r') { out += "\\r"; }
            else if (c.code == '\t') { out += "\\t"; }
            else if (c.code < 0x20 || (c.code >= 0x7F && c.code <= 0x9F) ||
                (c.code >= 0x2028 && c.code <= 0x202E) || (c.code >= 0x2066 && c.code <= 0x2069)) {
                out += "\\u";
                for (int shift = 12; shift >= 0; shift -= 4) { out.push_back(digits[(c.code >> shift) & 15]); }
            } else { out.append(value.substr(pos, c.bytes)); }
            pos += c.bytes;
        }
        return out;
    }
    void wrapped(std::string_view value, std::string_view first = "  ", std::string_view continuation = "    ") {
        auto escaped = safe(value); std::string_view left = escaped; bool initial = true;
        do {
            const auto prefix = initial ? first : continuation; write(prefix);
            const auto count = take(left, 100 - std::min<std::size_t>(width(prefix), 90));
            write(left.substr(0, count)); write("\n"); left.remove_prefix(count); initial = false;
        } while (!left.empty());
    }
    void field(std::string_view label, std::string_view value) {
        auto name = safe(label); const auto n = width(name);
        if (n > 24) { wrapped(name); wrapped(value, "    ", "    "); return; }
        write("  "); write(name); write(std::string(n < 24 ? 24 - n : 1, ' '));
        auto text = safe(value); std::string_view left = text;
        const auto count = take(left, 72); write(left.substr(0, count)); write("\n"); left.remove_prefix(count);
        while (!left.empty()) { write("                          "); const auto nbytes = take(left, 72); write(left.substr(0, nbytes)); write("\n"); left.remove_prefix(nbytes); }
    }
    std::pmr::string formatted(std::string_view id, const boost::json::value& value, bool cell = false) const {
        std::pmr::string result(resource);
        if (value.is_bool()) { result = id == "defined" ? (value.as_bool() ? "有效" : "未定义") : (value.as_bool() ? "是" : "否"); }
        else if (value.is_string()) { result = safe(string(value)); }
        else if (value.is_uint64() || value.is_int64()) {
            if (id == "byte" || id == "most_frequent_byte") { result = offset(uint(value), 2); }
            else if (id == "first_offset" || id == "last_offset") { result = offset(uint(value)); }
            else if (value.is_int64() && value.as_int64() < 0) {
                const auto n = value.as_int64(); result = "-" + grouped(static_cast<std::uint64_t>(-(n + 1)) + 1);
            } else { result = grouped(uint(value)); }
        } else if (value.is_double()) {
            const auto n = value.as_double();
            if (id == "frequency" || id == "space_saving_percent") {
                result = decimal(id == "frequency" ? n * 100 : n, options.detail ? 10 : 4, true) + '%';
            } else if (id == "p_value" && n != 0 && std::abs(n) < 0.000001) {
                std::ostringstream out; out.imbue(std::locale::classic());
                out << std::scientific << std::setprecision(options.detail ? 16 : 6) << n; result = out.str();
            } else { result = decimal(n, options.detail ? std::numeric_limits<double>::max_digits10 : 6, !options.detail && std::abs(n) < 1e9); }
            if (!cell && (id == "entropy_bits_per_byte" || id == "min_entropy_bits_per_byte")) { result += " 比特/字节"; }
        } else { invalid_text(); }
        return result;
    }
    void metric(const boost::json::object& object) {
        const auto id = string(object.at("id"));
        if (!options.detail && (id == "total_bytes" || id == "statistics_available" || id == "p_value_available" || id == "ratio_available")) { return; }
        auto name = safe(string(object.at("name")));
        if (id == "entropy_bits_per_byte") { name = "香农熵"; }
        if (id == "min_entropy_bits_per_byte") { name = "最小熵"; }
        field(name, formatted(id, object.at("value")));
    }
    const ConfigValue::Table* selected_parameters() const {
        const auto& id = report.analyzers[analyzer].id;
        const auto found = std::find_if(selections.begin(), selections.end(), [&](const auto& item) { return item.id == id; });
        return found == selections.end() ? nullptr : &found->parameters;
    }
    const AnalyzerInfo* descriptor() const {
        const auto& id = report.analyzers[analyzer].id;
        const auto found = std::find_if(catalog.begin(), catalog.end(), [&](const auto& item) { return item.id == id; });
        return found == catalog.end() ? nullptr : &*found;
    }
    const ConfigValue* parameter(std::string_view key) const {
        if (const auto* selected = selected_parameters()) {
            if (const auto found = selected->find(key); found != selected->end()) { return &found->second; }
        }
        if (const auto* info = descriptor()) {
            if (const auto found = info->default_parameters.find(key); found != info->default_parameters.end()) { return &found->second; }
        }
        return nullptr;
    }
    void config_value(std::pmr::string& out, const ConfigValue& value, unsigned depth = 0) const {
        if (depth >= 64) { invalid_text(); }
        switch (value.type()) {
        case ConfigValue::Type::Boolean: out += value.get<bool>() ? "是" : "否"; break;
        case ConfigValue::Type::Integer: out += std::to_string(value.get<std::int64_t>()); break;
        case ConfigValue::Type::FloatingPoint: out += decimal(value.get<double>(), 17, false); break;
        case ConfigValue::Type::String: out += safe(value.get<std::string>()); break;
        case ConfigValue::Type::Array: {
            bool first = true;
            for (const auto& item : value.get<ConfigValue::Array>()) { if (!first) { out += "、"; } first = false; config_value(out, item, depth + 1); }
            if (first) { out += "空列表"; } break;
        }
        case ConfigValue::Type::Table: {
            bool first = true;
            for (const auto& [key, item] : value.get<ConfigValue::Table>()) {
                if (!first) { out += "；"; } first = false; out += safe(key); out += "："; config_value(out, item, depth + 1);
            }
            if (first) { out += "空配置"; } break;
        }
        }
    }
    void parameters() {
        std::pmr::vector<std::pmr::string> names(resource);
        if (const auto* info = descriptor()) { for (const auto& [name, value] : info->default_parameters) { static_cast<void>(value); names.emplace_back(name); } }
        if (const auto* selected = selected_parameters()) {
            for (const auto& [name, value] : *selected) {
                static_cast<void>(value);
                if (std::none_of(names.begin(), names.end(), [&](const auto& n) { return std::string_view(n) == name; })) { names.emplace_back(name); }
            }
        }
        if (names.empty()) { field("参数", "无可配置参数"); return; }
        for (const auto& name : names) {
            const auto* value = parameter(name); if (!value) { continue; }
            std::pmr::string formatted_value(resource); config_value(formatted_value, *value);
            std::string_view label = name;
            if (name == "lags") { label = "滞后量"; }
            else if (name == "sizes") { label = "窗口字节数"; }
            else if (name == "block_sizes") { label = "块大小（字节）"; }
            else if (name == "top_k") { label = "每组结果上限（top_k）"; }
            else if (name == "codecs") { label = "压缩器"; }
            field(label, formatted_value);
        }
    }
    void set_columns(const boost::json::array& schema) {
        columns.clear(); group_column.reset(); fingerprint_column.reset();
        std::size_t total_width = 2;
        for (std::size_t i = 0; i < schema.size(); ++i) {
            const auto& column = schema[i].as_object(); const auto id = string(column.at("id"));
            if ((table_id == "ngram_top" && id == "n") || (table_id == "repeated_blocks" && id == "block_size")) { group_column = i; continue; }
            if (id == "fingerprint") { fingerprint_column = i; continue; }
            const auto type = string(column.at("type"));
            auto name = safe(string(column.at("name")));
            if (id == "original_size" || id == "compressed_size") { name += "（字节）"; }
            const std::size_t preferred = type == "string" ? 24 : type == "bool" ? 8 : options.detail && type == "double" ? 24 : 14;
            const auto n = std::max(std::min<std::size_t>(width(name), 32), preferred);
            columns.push_back({std::pmr::string(id, resource), std::move(name), i, n, type != "string" && type != "bool"}); total_width += n + 2;
        }
        cards = total_width > 100; header_printed = false;
    }
    void grid_line(bool heading) {
        std::pmr::vector<std::size_t> positions(cells.size(), 0, resource);
        bool more;
        do {
            more = false; write("  ");
            for (std::size_t i = 0; i < cells.size(); ++i) {
                const auto remaining = std::string_view(cells[i]).substr(positions[i]);
                const auto bytes = take(remaining, columns[i].columns); const auto part = remaining.substr(0, bytes);
                const auto padding = columns[i].columns - width(part);
                if (columns[i].numeric && !heading) { write(std::string(padding, ' ')); }
                write(part);
                if (!columns[i].numeric || heading) { write(std::string(padding, ' ')); }
                if (i + 1 != cells.size()) { write("  "); }
                positions[i] += bytes; more = more || positions[i] < cells[i].size();
            }
            write("\n");
        } while (more);
    }
    void header() {
        if (header_printed || cards) { return; }
        cells.clear(); for (const auto& column : columns) { cells.emplace_back(column.name); }
        grid_line(true); write("  ");
        for (std::size_t i = 0; i < columns.size(); ++i) { write(std::string(columns[i].columns, '-')); if (i + 1 != columns.size()) { write("  "); } }
        write("\n"); header_printed = true;
    }
    void display_row(const boost::json::array& values) {
        header(); cells.clear();
        for (const auto& column : columns) {
            auto cell = formatted(column.id, values[column.index], true);
            if (!options.detail && width(cell) > 72) { cell.resize(take(cell, 68)); cell += "…"; shortened = true; }
            cells.push_back(std::move(cell));
        }
        if (cards) {
            write("\n"); wrapped("记录 " + grouped(group_shown + 1));
            for (std::size_t i = 0; i < cells.size(); ++i) { field(columns[i].name, cells[i]); }
        } else { grid_line(false); }
        if (options.detail && fingerprint_column) { field("指纹", formatted("fingerprint", values[*fingerprint_column], true)); }
    }
    void finish_group() {
        if (!group_value) { return; }
        write("\n");
        if (group_shown < group_rows) { wrapped("已显示 " + grouped(group_shown) + " / " + grouped(group_rows) + " 项，使用 --detail 查看本组全部已生成结果。"); }
        else { wrapped("共 " + grouped(group_rows) + " 项。"); }
    }
    void row(const boost::json::array& values) {
        ++rows;
        if (!options.detail && report.analyzers[analyzer].id == "freq" && table_id == "byte_frequency") {
            if (values.size() < 2) { invalid_text(); }
            const auto count = uint(values[1]);
            if (preview.size() == 16 && count < uint(preview.back()[1])) { return; }
            boost::json::array copy(values, storage);
            preview.push_back(std::move(copy));
            std::sort(preview.begin(), preview.end(), [](const auto& a, const auto& b) {
                const auto ac = uint(a[1]), bc = uint(b[1]); return ac != bc ? ac > bc : uint(a[0]) < uint(b[0]);
            });
            if (preview.size() > 16) { preview.pop_back(); } return;
        }
        if (group_column) {
            const auto value = uint(values[*group_column]);
            if (group_value != value) {
                finish_group(); group_value = value; group_rows = 0; group_shown = 0; header_printed = false;
                write("\n"); field(table_id == "ngram_top" ? "窗口字节数" : "块大小（字节）", grouped(value));
            }
            ++group_rows;
        }
        if (options.detail || (group_column ? group_shown < 20 : shown < 20)) { display_row(values); ++shown; ++group_shown; }
    }
    void begin_table(const boost::json::object& object) {
        table_id = string(object.at("id")); rows = shown = group_rows = group_shown = 0; group_value.reset(); preview.clear(); shortened = false;
        if (report.analyzers[analyzer].id == "cmp" && (table_id == "compression" || table_id == "compression_ratios")) { return; }
        write("\n"); wrapped(string(object.at("name"))); set_columns(object.at("columns").as_array());
        if (table_id == "byte_frequency" && !options.detail) { wrapped("出现次数最多的 16 项；次数相同按字节值排序。"); }
        if (fingerprint_column && !options.detail) { wrapped("完整指纹在 --detail 中展示。"); }
    }
    void end_table() {
        if (!options.detail && report.analyzers[analyzer].id == "freq" && table_id == "byte_frequency") {
            for (const auto& values : preview) { display_row(values); ++shown; }
            preview.clear();
        }
        if (group_column) { finish_group(); }
        else if (shown < rows) { wrapped("已显示 " + grouped(shown) + " / " + grouped(rows) + " 项，使用 --detail 查看全部已生成结果。"); }
        else { wrapped(rows == 0 ? "无符合条件的记录。" : "共 " + grouped(rows) + " 项。"); }
        if (shortened) { wrapped("部分长内容已缩略，使用 --detail 查看完整内容。"); }
    }
    void compression() {
        if (codecs.empty()) { return; }
        boost::json::object declaration(storage); declaration["id"] = "compression_comparison"; declaration["name"] = "压缩比较";
        boost::json::array schema(storage);
        for (const auto& [id, name, type] : {std::tuple{"codec", "压缩器", "string"}, {"original_size", "原始大小", "uint64"},
             {"compressed_size", "压缩大小", "uint64"}, {"ratio", "压缩比", "double"}, {"space_saving_percent", "空间节省率", "double"}}) {
            if (ratios.empty() && (std::string_view(id) == "ratio" || std::string_view(id) == "space_saving_percent")) { continue; }
            boost::json::object col(storage); col["id"] = id; col["name"] = name; col["type"] = type; schema.push_back(std::move(col));
        }
        declaration["columns"] = std::move(schema); begin_table(declaration);
        for (const auto& codec : codecs) {
            if (codec.size() < 5) { invalid_text(); }
            boost::json::array values(storage); values.push_back(codec[0]); values.push_back(codec[3]); values.push_back(codec[4]);
            const auto ratio = std::find_if(ratios.begin(), ratios.end(), [&](const auto& item) {
                if (item.size() < 3) { invalid_text(); }
                return item[0] == codec[0];
            });
            if (!ratios.empty()) { if (ratio == ratios.end() || ratio->size() < 3) { invalid_text(); } values.push_back((*ratio)[1]); values.push_back((*ratio)[2]); }
            row(values);
            if (options.detail) {
                field("封装格式", string(codec[1]) == "zlib wrapper stream" ? "zlib 封装流" : "Zstandard 帧");
                field("压缩级别", codec[2].is_int64() && codec[2].as_int64() == -1 ? "默认" : formatted("compression_level", codec[2]));
            }
        }
        end_table(); codecs.clear(); ratios.clear();
    }
};

TextReport::TextReport(Write write, std::pmr::memory_resource* resource, TextOptions options,
    const TaskReport& report, std::span<const AnalyzerSelection> selections)
    : impl_(std::make_unique<Impl>(std::move(write), resource, options, report, selections)) {}
TextReport::~TextReport() = default;
void TextReport::overview() {
    auto& p = *impl_; p.write("BinLab 分析报告\n\n");
    p.field("输入来源", p.report.source.name); p.field("输入大小", size_text(p.report.raw_bytes));
    p.field("输入编码", p.report.format == InputFormat::Binary ? "原始二进制" : p.report.format == InputFormat::Hex ? "十六进制" : "Base64");
    if (p.report.format != InputFormat::Binary || p.options.detail) { p.field("解码后大小", size_text(p.report.decoded_bytes)); }
    const auto successes = std::count_if(p.report.analyzers.begin(), p.report.analyzers.end(), [](const auto& a) { return a.status == AnalysisStatus::Success; });
    p.field("分析结果", static_cast<std::size_t>(successes) == p.report.analyzers.size() ?
        "全部成功，共 " + grouped(p.report.analyzers.size()) + " 项" :
        "共 " + grouped(p.report.analyzers.size()) + " 项，成功 " + grouped(static_cast<std::uint64_t>(successes)) + " 项，其他状态见详情");
}
void TextReport::summary_metric(std::string_view analyzer, const boost::json::object& object) {
    auto& p = *impl_; const auto id = string(object.at("id"));
    const bool selected = id == "unique_byte_values" || (analyzer == "ent" && id == "entropy_bits_per_byte") ||
        (analyzer == "men" && (id == "min_entropy_bits_per_byte" || id == "most_frequent_byte" || id == "most_frequent_byte_count")) ||
        (analyzer == "chi" && (id == "chi_square_statistic" || id == "p_value" || id == "p_value_available"));
    if (!selected || (id == "unique_byte_values" && std::exchange(p.unique_printed, true))) { return; }
    if (id == "p_value_available" && object.at("value").as_bool()) { return; }
    if (!p.summary_heading) { p.write("\n统计摘要\n"); p.summary_heading = true; }
    if (id == "p_value_available") { p.field("p 值", "未提供（期望频数小于 5）"); }
    else { p.metric(object); }
}
void TextReport::begin_analyzer(std::size_t index) {
    auto& p = *impl_; p.analyzer = index; const auto& summary = p.report.analyzers[index];
    p.section = p.options.detail || summary.status != AnalysisStatus::Success || (summary.id != "ent" && summary.id != "men" && summary.id != "chi");
    if (!p.section) { return; }
    p.write("\n"); p.wrapped(summary.name, "", "  ");
    if (summary.status != AnalysisStatus::Success || p.options.detail) { p.field("状态", status(summary.status)); }
    if (p.options.detail) {
        p.field("已处理范围", summary.processed_bytes == 0 ? "未处理数据" :
            offset(0) + " ～ " + offset(summary.processed_bytes - 1) + "（" + grouped(summary.processed_bytes) + " 字节，含首尾）");
        p.parameters();
    }
    if (summary.error) { p.field("错误", summary.error->message); }
    if (summary.id == "ng" || summary.id == "rbd") {
        if (const auto* top = p.parameter("top_k")) {
            std::pmr::string value(p.resource); p.config_value(value, *top);
            p.wrapped("按 top_k=" + std::string(value) + " 为每组生成结果；展示范围不代表全部统计键。");
        }
    }
}
void TextReport::event(std::string_view kind, const boost::json::object& object) {
    auto& p = *impl_; if (!p.section) { return; }
    if (kind == "metric") { p.metric(object); }
    else if (kind == "table_begin") { p.begin_table(object); }
    else if (kind == "table_row") {
        const auto& values = object.at("values").as_array();
        if (p.report.analyzers[p.analyzer].id == "cmp" && (p.table_id == "compression" || p.table_id == "compression_ratios")) {
            auto& target = p.table_id == "compression" ? p.codecs : p.ratios;
            if (target.size() >= 2) { invalid_text(); } target.emplace_back(values, p.storage);
        } else { p.row(values); }
    } else if (kind == "table_end" && !(p.report.analyzers[p.analyzer].id == "cmp" && (p.table_id == "compression" || p.table_id == "compression_ratios"))) { p.end_table(); }
}
void TextReport::end_analyzer() {
    auto& p = *impl_; if (p.section && p.report.analyzers[p.analyzer].id == "cmp") { p.compression(); }
    for (const auto& diagnostic : p.report.diagnostics) {
        if (diagnostic.analyzer_id != p.report.analyzers[p.analyzer].id || (!p.options.detail && diagnostic.severity == DiagnosticSeverity::Info)) { continue; }
        p.wrapped(p.report.analyzers[p.analyzer].name + "：" +
            (diagnostic.severity == DiagnosticSeverity::Info ? "说明：" : diagnostic.severity == DiagnosticSeverity::Warning ? "警告：" : "错误：") + diagnostic.message);
    }
}
void TextReport::finish() {
    auto& p = *impl_;
    for (const auto& diagnostic : p.report.diagnostics) {
        const bool bound = diagnostic.analyzer_id && std::any_of(p.report.analyzers.begin(), p.report.analyzers.end(), [&](const auto& a) { return a.id == *diagnostic.analyzer_id; });
        if (!bound && (p.options.detail || diagnostic.severity != DiagnosticSeverity::Info)) { p.wrapped("任务诊断：" + diagnostic.message); }
    }
    if (p.report.dropped_diagnostics) { p.field("已丢弃诊断数量", grouped(p.report.dropped_diagnostics)); }
}
}
