#include "result/exporter.hpp"
#include "result/text_report.hpp"
#include <boost/json.hpp>
#include <boost/container/pmr/memory_resource.hpp>
#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <limits>
#include <memory_resource>
#include <random>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <unordered_set>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace binlab {
namespace {
Error export_error(ErrorCode code, std::string message) { return {code, std::move(message), "exporter", {}, {}}; }
[[noreturn]] void malformed(const char* message) { throw MemoryAllocationError(export_error(ErrorCode::SerializationFailed, message)); }
void require(bool value, const char* message) { if (!value) { malformed(message); } }
void check_cancel(std::stop_token token) {
    if (token.stop_requested()) { throw MemoryAllocationError(export_error(ErrorCode::Cancelled, "导出已在发布前取消")); }
}
bool valid_utf8(std::string_view value) noexcept {
    std::size_t i = 0;
    while (i < value.size()) {
        const auto first = static_cast<unsigned char>(value[i++]);
        if (first < 0x80) { continue; }
        std::uint32_t code = 0, minimum = 0; unsigned remaining = 0;
        if ((first & 0xE0U) == 0xC0U) { code = first & 0x1FU; minimum = 0x80; remaining = 1; }
        else if ((first & 0xF0U) == 0xE0U) { code = first & 0x0FU; minimum = 0x800; remaining = 2; }
        else if ((first & 0xF8U) == 0xF0U) { code = first & 0x07U; minimum = 0x10000; remaining = 3; }
        else { return false; }
        if (remaining > value.size() - i) { return false; }
        while (remaining-- != 0) {
            const auto next = static_cast<unsigned char>(value[i++]);
            if ((next & 0xC0U) != 0x80U) { return false; }
            code = (code << 6) | (next & 0x3FU);
        }
        if (code < minimum || code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF)) { return false; }
    }
    return true;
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

class AtomicOutput {
    std::filesystem::path target_, temporary_;
    bool owns_temporary_{false};
    std::stop_token cancellation_;
#ifdef _WIN32
    HANDLE file_{INVALID_HANDLE_VALUE};
    static std::error_code last_error() { return {static_cast<int>(GetLastError()), std::system_category()}; }
#else
    int file_{-1};
    static std::error_code last_error() { return {errno, std::generic_category()}; }
#endif
public:
    AtomicOutput(std::filesystem::path target, std::stop_token cancellation) : target_(std::move(target)), cancellation_(cancellation) {
        std::random_device random;
        for (unsigned attempt = 0; attempt < 64; ++attempt) {
            check_cancel(cancellation_);
            temporary_ = target_.parent_path() / (".binlab-" + std::to_string(random()) + '-' + std::to_string(random()) + ".tmp");
#ifdef _WIN32
            file_ = CreateFileW(temporary_.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file_ != INVALID_HANDLE_VALUE) { owns_temporary_ = true; return; }
            const auto error = last_error();
            if (error.value() != ERROR_FILE_EXISTS && error.value() != ERROR_ALREADY_EXISTS) { throw std::system_error(error, "无法创建导出临时文件"); }
#else
            file_ = ::open(temporary_.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
            if (file_ >= 0) { owns_temporary_ = true; return; }
            const auto error = last_error();
            if (error != std::errc::file_exists) { throw std::system_error(error, "无法创建导出临时文件"); }
#endif
        }
        throw std::runtime_error("无法创建名称唯一的导出临时文件");
    }
    AtomicOutput(const AtomicOutput&) = delete;
    AtomicOutput& operator=(const AtomicOutput&) = delete;
    ~AtomicOutput() {
#ifdef _WIN32
        if (file_ != INVALID_HANDLE_VALUE) { CloseHandle(file_); }
#else
        if (file_ >= 0) { ::close(file_); }
#endif
        if (owns_temporary_) { std::error_code ignored; std::filesystem::remove(temporary_, ignored); }
    }
    void write(std::string_view text) {
        while (!text.empty()) {
            check_cancel(cancellation_);
#ifdef _WIN32
            const auto count = static_cast<DWORD>(std::min<std::size_t>(text.size(), std::numeric_limits<DWORD>::max()));
            DWORD written = 0;
            if (!WriteFile(file_, text.data(), count, &written, nullptr)) { throw std::system_error(last_error(), "写入导出文件失败"); }
            if (written == 0) { throw std::runtime_error("导出写入未产生进展"); }
            text.remove_prefix(written);
#else
            const auto count = std::min<std::size_t>(text.size(), static_cast<std::size_t>(std::numeric_limits<ssize_t>::max()));
            const auto written = ::write(file_, text.data(), count);
            if (written < 0) { if (errno == EINTR) { continue; } throw std::system_error(last_error(), "写入导出文件失败"); }
            if (written == 0) { throw std::runtime_error("导出写入未产生进展"); }
            text.remove_prefix(static_cast<std::size_t>(written));
#endif
        }
    }
    void commit() {
        check_cancel(cancellation_);
#ifdef _WIN32
        if (!FlushFileBuffers(file_)) { throw std::system_error(last_error(), "刷新导出文件失败"); }
        const auto file = file_; file_ = INVALID_HANDLE_VALUE;
        if (!CloseHandle(file)) { throw std::system_error(last_error(), "关闭导出文件失败"); }
        check_cancel(cancellation_);
        if (!MoveFileExW(temporary_.c_str(), target_.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            throw std::system_error(last_error(), "原子替换导出文件失败");
        }
#else
        while (::fsync(file_) != 0) { if (errno != EINTR) { throw std::system_error(last_error(), "刷新导出文件失败"); } }
        const auto file = file_; file_ = -1;
        if (::close(file) != 0) { throw std::system_error(last_error(), "关闭导出文件失败"); }
        check_cancel(cancellation_);
        if (::rename(temporary_.c_str(), target_.c_str()) != 0) { throw std::system_error(last_error(), "原子替换导出文件失败"); }
#endif
        owns_temporary_ = false;
    }
};

class Lines {
    struct Closer { void operator()(std::FILE* f) const noexcept { std::fclose(f); } };
    std::unique_ptr<std::FILE, Closer> file_;
    std::pmr::vector<char> buffer_;
    std::size_t position_{0}, length_{0}, limit_;
public:
    Lines(const std::filesystem::path& path, std::size_t limit, std::pmr::memory_resource* resource)
        : buffer_(64 * 1024, resource), limit_(limit) {
#ifdef _WIN32
        std::FILE* raw = nullptr;
        const auto code = _wfopen_s(&raw, path.c_str(), L"rb");
        file_.reset(raw);
        if (!file_) { throw MemoryAllocationError(export_error(ErrorCode::ReadFailed, "无法读取结果分段：" + std::error_code(code == 0 ? EIO : code, std::generic_category()).message())); }
#else
        file_.reset(std::fopen(path.c_str(), "rb"));
        if (!file_) { throw MemoryAllocationError(export_error(ErrorCode::ReadFailed, "无法读取结果分段：" + std::error_code(errno, std::generic_category()).message())); }
#endif
        if (std::setvbuf(file_.get(), nullptr, _IONBF, 0) != 0) { throw std::runtime_error("无法设置结果分段读取器"); }
    }
    bool next(std::pmr::string& line) {
        line.clear();
        while (true) {
            if (position_ == length_) {
                length_ = std::fread(buffer_.data(), 1, buffer_.size(), file_.get()); position_ = 0;
                if (length_ == 0) {
                    if (std::ferror(file_.get())) { throw MemoryAllocationError(export_error(ErrorCode::ReadFailed, "读取结果分段失败")); }
                    require(line.empty(), "JSONL 记录被截断"); return false;
                }
            }
            const auto begin = buffer_.begin() + static_cast<std::ptrdiff_t>(position_);
            const auto finish = buffer_.begin() + static_cast<std::ptrdiff_t>(length_);
            const auto newline = std::find(begin, finish, '\n');
            const auto count = static_cast<std::size_t>(newline - begin);
            // Cap includes the mandatory newline and prevents growing a whole file.
            require(count < limit_ && line.size() <= limit_ - count - 1, "JSONL 记录超过配置的大小限制");
            line.append(buffer_.data() + position_, count); position_ += count;
            if (newline != finish) { ++position_; require(!line.empty(), "JSONL 记录为空"); return true; }
        }
    }
};

std::string_view text(const boost::json::object& object, std::string_view key) {
    const auto* v = object.if_contains(boost::json::string_view(key.data(), key.size()));
    require(v && v->is_string(), "JSONL 字符串字段缺失或无效");
    const auto& s = v->as_string(); return {s.data(), s.size()};
}
void metadata(const boost::json::object& object, std::size_t limit) {
    const auto id = text(object, "id");
    require(!id.empty() && id.size() <= limit && text(object, "name").size() <= limit, "结果元数据无效");
    if (const auto* unit = object.if_contains("unit")) {
        require(unit->is_string() && unit->as_string().size() <= limit, "结果单位无效");
    }
}
std::uint64_t number(const boost::json::value& value) {
    if (value.is_uint64()) { return value.as_uint64(); }
    require(value.is_int64() && value.as_int64() >= 0, "JSONL 无符号整数无效");
    return static_cast<std::uint64_t>(value.as_int64());
}
const char* status_name(AnalysisStatus status) {
    switch (status) {
    case AnalysisStatus::Success: return "success";
    case AnalysisStatus::Partial: return "partial";
    case AnalysisStatus::Failed: return "failed";
    case AnalysisStatus::Skipped: return "skipped";
    case AnalysisStatus::Cancelled: return "cancelled";
    }
    return "unknown";
}

// Every pass validates event ordering, schemas, row types/counts, and terminal
// identity. Neither a complete segment nor a complete table is materialized.
template<class Consumer>
void scan(const CommittedSegment& segment, const RuntimeOptions& options,
          std::pmr::memory_resource* resource, std::stop_token cancellation, Consumer consume) {
    JsonResource json_resource(resource);
    boost::json::storage_ptr storage(&json_resource);
    Lines reader(segment.path, options.max_result_record_bytes, resource);
    std::pmr::string line(resource);
    std::pmr::vector<unsigned> types(resource);
    std::pmr::unordered_set<std::pmr::string> metrics(resource), tables(resource);
    bool begun = false, ended = false, in_table = false;
    std::optional<std::uint64_t> expected;
    std::uint64_t rows = 0;
    while (reader.next(line)) {
        check_cancel(cancellation);
        boost::system::error_code error;
        boost::json::parse_options parse_options;
        parse_options.max_depth = 32;
        auto record = boost::json::parse(boost::json::string_view(line.data(), line.size()), error, storage, parse_options);
        require(!error && record.is_object() && !ended, "JSONL 记录无效或末尾存在多余数据");
        auto& object = record.as_object();
        const auto event = text(object, "event");
        if (!begun) {
            require(event == "analyzer_begin" && text(object, "analyzer_id") == segment.analyzer_id &&
                object.if_contains("protocol") && number(object.at("protocol")) == 1, "analyzer_begin 记录无效");
            begun = true;
        } else if (event == "metric") {
            metadata(object, options.max_identifier_bytes);
            const auto id = text(object, "id"); static_cast<void>(text(object, "name"));
            require(!id.empty() && metrics.emplace(id).second && object.if_contains("value"), "指标无效或重复");
            const auto& v = object.at("value");
            require(v.is_bool() || v.is_int64() || v.is_uint64() || v.is_string() || (v.is_double() && std::isfinite(v.as_double())), "指标数值无效");
        } else if (event == "table_begin") {
            metadata(object, options.max_identifier_bytes);
            const auto id = text(object, "id"); static_cast<void>(text(object, "name"));
            const auto* columns = object.if_contains("columns");
            require(!in_table && !id.empty() && tables.emplace(id).second && columns && columns->is_array() &&
                columns->as_array().size() <= options.max_table_columns, "table_begin 记录无效");
            types.clear(); rows = 0; expected.reset(); in_table = true;
            if (const auto* total = object.if_contains("total_rows")) { expected = number(*total); }
            std::pmr::unordered_set<std::pmr::string> ids(resource);
            for (const auto& item : columns->as_array()) {
                require(item.is_object(), "列定义无效");
                const auto& col = item.as_object(); const auto name = text(col, "id");
                metadata(col, options.max_identifier_bytes);
                require(!name.empty() && ids.emplace(name).second, "列标识为空或重复");
                static_cast<void>(text(col, "name")); const auto type = text(col, "type");
                constexpr std::array<std::string_view, 5> names{"bool", "int64", "uint64", "double", "string"};
                const auto found = std::find(names.begin(), names.end(), type);
                require(found != names.end(), "列类型无效");
                types.push_back(static_cast<unsigned>(found - names.begin()));
            }
        } else if (event == "table_row") {
            const auto* values = object.if_contains("values");
            require(in_table && values && values->is_array() && values->as_array().size() == types.size() &&
                rows != std::numeric_limits<std::uint64_t>::max() && (!expected || rows < *expected), "表格行无效");
            for (std::size_t i = 0; i < types.size(); ++i) {
                const auto& v = values->as_array()[i]; bool valid = false;
                switch (types[i]) {
                case 0: valid = v.is_bool(); break;
                // JSON has no signed/unsigned distinction for nonnegative integers.
                case 1: valid = v.is_int64() || (v.is_uint64() && v.as_uint64() <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())); break;
                case 2: valid = v.is_uint64() || (v.is_int64() && v.as_int64() >= 0); break;
                case 3: valid = v.is_double() && std::isfinite(v.as_double()); break;
                case 4: valid = v.is_string(); break;
                }
                require(valid, "JSONL 行数值类型与列声明不匹配");
            }
            ++rows;
        } else if (event == "table_end") {
            require(in_table && object.if_contains("rows") && number(object.at("rows")) == rows && (!expected || *expected == rows), "table_end 记录无效");
            in_table = false;
        } else if (event == "analyzer_end") {
            require(!in_table && text(object, "status") == status_name(segment.status), "analyzer_end 记录无效"); ended = true;
        } else { malformed("存在未预期的 JSONL 事件"); }
        consume(event, object, storage);
    }
    require(begun && ended && !in_table, "分析器结果分段不完整");
}

class Document {
    AtomicOutput& output_;
    JsonResource resource_;
    boost::json::storage_ptr storage_;
    std::pmr::vector<char> buffer_;
    std::pmr::vector<char> pending_;
    std::stop_token cancellation_;
public:
    Document(AtomicOutput& output, std::pmr::memory_resource* resource, std::size_t block, std::stop_token cancellation)
        : output_(output), resource_(resource), storage_(&resource_), buffer_(block, resource), pending_(resource), cancellation_(cancellation) {
        pending_.reserve(block);
    }
    std::stop_token cancellation() const noexcept { return cancellation_; }
    void flush() { output_.write({pending_.data(), pending_.size()}); pending_.clear(); }
    void raw(std::string_view value) {
        check_cancel(cancellation_);
        while (!value.empty()) {
            const auto count = std::min(value.size(), buffer_.size() - pending_.size());
            pending_.insert(pending_.end(), value.begin(), value.begin() + static_cast<std::ptrdiff_t>(count));
            value.remove_prefix(count);
            if (pending_.size() == buffer_.size()) { flush(); }
        }
    }
    void json(const boost::json::value& value) {
        boost::json::serializer serializer(storage_); serializer.reset(&value);
        while (!serializer.done()) {
            const auto part = serializer.read(buffer_.data(), buffer_.size());
            require(!part.empty() || serializer.done(), "导出序列化器未产生进展");
            raw({part.data(), part.size()});
        }
    }
    void string(std::string_view value) {
        require(valid_utf8(value), "报告元数据包含无效 UTF-8");
        json(boost::json::value(boost::json::string(boost::json::string_view(value.data(), value.size()), storage_)));
    }
    void uint(std::uint64_t n) { json(boost::json::value(n)); }
};

const char* error_name(ErrorCode code) {
    switch (code) {
    case ErrorCode::InvalidArgument: return "InvalidArgument";
    case ErrorCode::InvalidConfiguration: return "InvalidConfiguration";
    case ErrorCode::InternalError: return "InternalError";
    case ErrorCode::FileNotFound: return "FileNotFound";
    case ErrorCode::FileAccessDenied: return "FileAccessDenied";
    case ErrorCode::ReadFailed: return "ReadFailed";
    case ErrorCode::EmptyInput: return "EmptyInput";
    case ErrorCode::DecodeFailed: return "DecodeFailed";
    case ErrorCode::Cancelled: return "Cancelled";
    case ErrorCode::MemoryLimitExceeded: return "MemoryLimitExceeded";
    case ErrorCode::ResourceExhausted: return "ResourceExhausted";
    case ErrorCode::AnalysisFailed: return "AnalysisFailed";
    case ErrorCode::UnsupportedOperation: return "UnsupportedOperation";
    case ErrorCode::SerializationFailed: return "SerializationFailed";
    case ErrorCode::WriteFailed: return "WriteFailed";
    case ErrorCode::StorageExhausted: return "StorageExhausted";
    }
    return "Unknown";
}
void error_json(Document& out, const Error& error) {
    out.raw("{\"code\":"); out.string(error_name(error.code));
    out.raw(",\"message\":"); out.string(error.message);
    out.raw(",\"component\":"); out.string(error.component);
    if (error.analyzer_id) { out.raw(",\"analyzer_id\":"); out.string(*error.analyzer_id); }
    if (error.offset) {
        out.raw(",\"offset\":{\"kind\":"); out.string(error.offset->kind == OffsetKind::RawSource ? "raw_source" : "decoded_stream");
        out.raw(",\"value\":"); out.uint(error.offset->value); out.raw("}");
    }
    out.raw("}");
}

void json_document(Document& out, std::span<const CommittedSegment> segments, const TaskReport& report,
                   const RuntimeOptions& options, std::pmr::memory_resource* resource) {
    out.raw("{\"schema_version\":1,\"source\":"); out.string(report.source.name);
    out.raw(",\"input_format\":"); out.string(report.format == InputFormat::Binary ? "binary" : report.format == InputFormat::Hex ? "hex" : "base64");
    out.raw(",\"source_size\":"); if (report.source.size_bytes) { out.uint(*report.source.size_bytes); } else { out.raw("null"); }
    out.raw(",\"raw_bytes\":"); out.uint(report.raw_bytes);
    out.raw(",\"decoded_bytes\":"); out.uint(report.decoded_bytes);
    out.raw(",\"has_analyzer_errors\":"); out.raw(report.has_analyzer_errors ? "true" : "false");
    out.raw(",\"analyses\":[");
    bool first_analyzer = true;
    for (std::size_t i = 0; i < report.analyzers.size(); ++i) {
        const auto& summary = report.analyzers[i];
        if (!first_analyzer) { out.raw(","); } first_analyzer = false;
        out.raw("{\"id\":"); out.string(summary.id); out.raw(",\"name\":"); out.string(summary.name);
        out.raw(",\"status\":"); out.string(status_name(summary.status));
        out.raw(",\"processed_bytes\":"); out.uint(summary.processed_bytes);
        if (summary.error) { out.raw(",\"error\":"); error_json(out, *summary.error); }
        const auto found = std::find_if(segments.begin(), segments.end(), [i](const auto& s) { return s.analyzer_order == i; });
        require((found != segments.end()) == (summary.status == AnalysisStatus::Success || summary.status == AnalysisStatus::Partial), "已提交分段缺失或存在多余分段");
        out.raw(",\"metrics\":["); bool first_metric = true;
        if (found != segments.end()) {
            require(found->analyzer_id == summary.id && found->status == summary.status, "结果分段与摘要不匹配");
            scan(*found, options, resource, out.cancellation(), [&](std::string_view event, boost::json::object& object, auto) {
                if (event == "metric") {
                    if (!first_metric) { out.raw(","); } first_metric = false;
                    object.erase("event"); out.json(boost::json::value(std::move(object)));
                }
            });
        }
        out.raw("],\"tables\":["); bool first_table = true, first_row = true;
        if (found != segments.end()) {
            scan(*found, options, resource, out.cancellation(), [&](std::string_view event, boost::json::object& object, auto) {
                if (event == "table_begin") {
                    if (!first_table) { out.raw(","); } first_table = false; first_row = true;
                    out.raw("{\"id\":"); out.json(object.at("id")); out.raw(",\"name\":"); out.json(object.at("name"));
                    out.raw(",\"columns\":"); out.json(object.at("columns")); out.raw(",\"total_rows\":");
                    if (const auto* total = object.if_contains("total_rows")) { out.json(*total); } else { out.raw("null"); }
                    out.raw(",\"rows\":[");
                } else if (event == "table_row") {
                    if (!first_row) { out.raw(","); } first_row = false; out.json(object.at("values"));
                } else if (event == "table_end") { out.raw("],\"actual_rows\":"); out.json(object.at("rows")); out.raw("}"); }
            });
        }
        out.raw("]}");
    }
    out.raw("],\"diagnostics\":["); bool first = true;
    for (const auto& diagnostic : report.diagnostics) {
        if (!first) { out.raw(","); } first = false;
        out.raw("{\"severity\":"); out.string(diagnostic.severity == DiagnosticSeverity::Info ? "info" : diagnostic.severity == DiagnosticSeverity::Warning ? "warning" : "error");
        out.raw(",\"code\":"); out.string(diagnostic.code); out.raw(",\"message\":"); out.string(diagnostic.message);
        out.raw(",\"component\":"); out.string(diagnostic.component);
        if (diagnostic.analyzer_id) { out.raw(",\"analyzer_id\":"); out.string(*diagnostic.analyzer_id); }
        if (diagnostic.offset) {
            out.raw(",\"offset\":{\"kind\":"); out.string(diagnostic.offset->kind == OffsetKind::RawSource ? "raw_source" : "decoded_stream");
            out.raw(",\"value\":"); out.uint(diagnostic.offset->value); out.raw("}");
        }
        out.raw("}");
    }
    out.raw("],\"dropped_diagnostics\":"); out.uint(report.dropped_diagnostics); out.raw("}\n");
}
void text_document(Document& out, std::span<const CommittedSegment> segments, const TaskReport& report,
                   const RuntimeOptions& options, std::pmr::memory_resource* resource, TextOptions text_options,
                   std::span<const AnalyzerSelection> selections) {
    detail::TextReport renderer([&](std::string_view value) { out.raw(value); }, resource, text_options, report, selections);
    renderer.overview();
    // Summary and body are separate streaming passes; neither stores a table.
    for (const auto& segment : segments) {
        scan(segment, options, resource, out.cancellation(), [&](std::string_view event, const boost::json::object& object, auto) {
            if (event == "metric") { renderer.summary_metric(segment.analyzer_id, object); }
        });
    }
    for (std::size_t i = 0; i < report.analyzers.size(); ++i) {
        const auto& summary = report.analyzers[i];
        const auto found = std::find_if(segments.begin(), segments.end(), [i](const auto& s) { return s.analyzer_order == i; });
        require((found != segments.end()) == (summary.status == AnalysisStatus::Success || summary.status == AnalysisStatus::Partial), "已提交分段缺失或存在多余分段");
        renderer.begin_analyzer(i);
        if (found != segments.end()) {
            require(found->analyzer_id == summary.id && found->status == summary.status, "结果分段与摘要不匹配");
            scan(*found, options, resource, out.cancellation(), [&](std::string_view event, const boost::json::object& object, auto) {
                renderer.event(event, object);
            });
        }
        renderer.end_analyzer();
    }
    renderer.finish();
}
}

std::expected<void, Error> export_results(std::span<const CommittedSegment> segments, const TaskReport& report,
    const RuntimeOptions& options, const std::shared_ptr<TrackedMemoryResource>& resource,
    const std::filesystem::path& destination, ExportFormat format, std::stop_token cancellation,
    TextOptions text_options, std::span<const AnalyzerSelection> selections) {
    if (!resource || report.status != TaskStatus::Completed || destination.empty() || destination.filename().empty() ||
        options.serialization_block_bytes == 0 || options.max_result_record_bytes < 128 ||
        (format != ExportFormat::Json && format != ExportFormat::Text)) {
        return std::unexpected(export_error(ErrorCode::InvalidArgument, "导出要求任务已完成、目标路径有效且输出格式受支持"));
    }
    try {
        check_cancel(cancellation);
        const auto target = std::filesystem::absolute(destination).lexically_normal();
        if (report.source.file_path) {
            const auto source = std::filesystem::weakly_canonical(*report.source.file_path);
            if (std::filesystem::weakly_canonical(target) == source ||
                (std::filesystem::exists(target) && std::filesystem::equivalent(target, source))) {
                return std::unexpected(export_error(ErrorCode::InvalidArgument, "输出目标指向原始输入文件，禁止覆盖"));
            }
        }
        std::pmr::unordered_set<std::size_t> orders(resource.get());
        for (const auto& segment : segments) {
            require(segment.analyzer_order < report.analyzers.size() && orders.insert(segment.analyzer_order).second,
                "结果分段顺序无效或重复");
        }
        AtomicOutput output(target, cancellation);
        Document document(output, resource.get(), options.serialization_block_bytes, cancellation);
        if (format == ExportFormat::Json) { json_document(document, segments, report, options, resource.get()); }
        else { text_document(document, segments, report, options, resource.get(), text_options, selections); }
        document.flush();
        output.commit();
        return {};
    } catch (const MemoryAllocationError& e) { return std::unexpected(e.error()); }
    catch (const std::bad_alloc&) { return std::unexpected(export_error(ErrorCode::ResourceExhausted, "导出器内存分配失败")); }
    catch (const std::system_error& e) {
        return std::unexpected(export_error(e.code() == std::errc::no_space_on_device ? ErrorCode::StorageExhausted : ErrorCode::WriteFailed, e.what()));
    } catch (const std::exception& e) { return std::unexpected(export_error(ErrorCode::SerializationFailed, e.what())); }
}
}
