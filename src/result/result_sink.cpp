#include "result/result_sink.hpp"

#include <boost/json.hpp>
#include <boost/container/pmr/memory_resource.hpp>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdint>
#include <exception>
#include <limits>
#include <map>
#include <memory_resource>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <system_error>
#include <thread>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <variant>

namespace binlab {
namespace detail {
namespace {

Error result_error(ErrorCode code, std::string message, std::optional<std::string> id = {}) {
    return {code, std::move(message), "result", std::move(id), {}};
}

bool utf8(std::string_view text) noexcept {
    std::size_t i = 0;
    while (i < text.size()) {
        const auto first = static_cast<unsigned char>(text[i++]);
        if (first < 0x80) { continue; }
        std::uint32_t code = 0;
        std::size_t count = 0;
        std::uint32_t minimum = 0;
        if ((first & 0xE0U) == 0xC0U) { code = first & 0x1FU; count = 1; minimum = 0x80; }
        else if ((first & 0xF0U) == 0xE0U) { code = first & 0x0FU; count = 2; minimum = 0x800; }
        else if ((first & 0xF8U) == 0xF0U) { code = first & 0x07U; count = 3; minimum = 0x10000; }
        else { return false; }
        if (count > text.size() - i) { return false; }
        for (std::size_t n = 0; n < count; ++n) {
            const auto continuation = static_cast<unsigned char>(text[i++]);
            if ((continuation & 0xC0U) != 0x80U) { return false; }
            code = (code << 6) | (continuation & 0x3FU);
        }
        if (code < minimum || code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF)) { return false; }
    }
    return true;
}

class JsonMemoryResource final : public boost::container::pmr::memory_resource {
public:
    explicit JsonMemoryResource(std::pmr::memory_resource* resource) : resource_(resource) {}
private:
    void* do_allocate(std::size_t bytes, std::size_t alignment) override { return resource_->allocate(bytes, alignment); }
    void do_deallocate(void* pointer, std::size_t bytes, std::size_t alignment) override {
        resource_->deallocate(pointer, bytes, alignment);
    }
    bool do_is_equal(const boost::container::pmr::memory_resource& other) const noexcept override { return this == &other; }
    std::pmr::memory_resource* resource_;
};

struct CloseFile { void operator()(std::FILE* file) const noexcept { std::fclose(file); } };
using FileHandle = std::unique_ptr<std::FILE, CloseFile>;
using Buffer = std::pmr::vector<char>;
enum class SessionPhase { Pending, Open, Committed, Aborted };

struct ResultSession {
    ResultSession(std::uint64_t number, std::size_t order, std::string_view analyzer,
                  std::pmr::memory_resource* resource)
        : id(number), analyzer_order(order), analyzer_id(analyzer, resource) {}
    std::uint64_t id;
    std::size_t analyzer_order;
    std::pmr::string analyzer_id;
    SessionPhase phase{SessionPhase::Pending}; // Protected by ResultState::mutex.
    AnalysisStatus result_status{AnalysisStatus::Success}; // Published with Commit.
};

enum class CommandKind { Open, Data, Commit, Abort, Close };
struct Command {
    CommandKind kind;
    std::shared_ptr<ResultSession> session;
    Buffer bytes;
    bool preserve{false};
};

struct OpenFile {
    FileHandle handle;
    std::filesystem::path part;
    std::filesystem::path committed;
};

struct Segment {
    std::size_t order;
    std::pmr::string analyzer_id;
    std::filesystem::path path;
    AnalysisStatus status;
};

} // namespace

struct ResultState {
    // Resource ownership precedes all PMR objects; it is destroyed last.
    std::shared_ptr<TrackedMemoryResource> resource;
    RuntimeOptions options;
    ResultSink::FailureHandler failure_handler;
    std::filesystem::path directory;
    bool owns_directory{false};
    mutable std::mutex mutex;
    std::mutex close_mutex;
    std::condition_variable changed;
    std::pmr::vector<std::optional<Command>> queue;
    std::size_t head{0};
    std::size_t tail{0};
    std::size_t count{0};
    std::size_t queued_bytes{0};
    std::uint64_t next_id{0};
    bool cancelled{false};
    bool closing{false};
    bool finished{false};
    std::optional<Error> failure;
    std::pmr::map<std::uint64_t, OpenFile> files; // Writer thread only.
    std::pmr::vector<Segment> segments; // Published only after close/join.
    std::jthread writer_thread;

    ResultState(std::shared_ptr<TrackedMemoryResource> allocation, const RuntimeOptions& settings,
                ResultSink::FailureHandler handler)
        : resource(std::move(allocation)), options(settings), failure_handler(std::move(handler)),
          queue(settings.result_queue_commands, resource.get()), files(resource.get()), segments(resource.get()) {}

    ~ResultState() {
        // The owning ResultSink always joins before dropping this state.
        if (owns_directory) {
            std::error_code ignored;
            std::filesystem::remove_all(directory, ignored);
        }
    }

    void cancel() noexcept {
        { const std::lock_guard lock(mutex); cancelled = true; }
        changed.notify_all();
    }

    std::expected<void, Error> enqueue(Command command) {
        const auto bytes = command.bytes.size();
        if (bytes > options.result_queue_bytes) {
            return std::unexpected(result_error(ErrorCode::InvalidArgument, "结果命令超过队列容量"));
        }
        std::unique_lock lock(mutex);
        changed.wait(lock, [&] {
            return cancelled || failure || finished ||
                (closing && command.kind != CommandKind::Close) ||
                (count < queue.size() && bytes <= options.result_queue_bytes - queued_bytes);
        });
        if (failure) { return std::unexpected(*failure); }
        if (cancelled) { return std::unexpected(result_error(ErrorCode::Cancelled, "结果入队已取消")); }
        if (finished || (closing && command.kind != CommandKind::Close)) {
            return std::unexpected(result_error(ErrorCode::WriteFailed, "结果写入器已关闭"));
        }
        queue[tail].emplace(std::move(command));
        tail = (tail + 1) % queue.size();
        ++count;
        queued_bytes += bytes;
        lock.unlock();
        changed.notify_all();
        return {};
    }

    std::expected<void, Error> wait(const std::shared_ptr<ResultSession>& session, SessionPhase wanted) {
        std::unique_lock lock(mutex);
        changed.wait(lock, [&] {
            return failure || cancelled || finished || session->phase == wanted || session->phase == SessionPhase::Aborted;
        });
        if (failure) { return std::unexpected(*failure); }
        if (cancelled) { return std::unexpected(result_error(ErrorCode::Cancelled, "结果操作已取消")); }
        if (session->phase != wanted) {
            return std::unexpected(result_error(ErrorCode::WriteFailed, "结果事务未完成"));
        }
        return {};
    }

    void set_phase(const std::shared_ptr<ResultSession>& session, SessionPhase phase) {
        { const std::lock_guard lock(mutex); session->phase = phase; }
        changed.notify_all();
    }

    void fail(Error error) noexcept {
        try {
            {
                const std::lock_guard lock(mutex);
                if (!failure) { failure = error; }
                cancelled = true;
            }
            changed.notify_all();
            if (failure_handler) { failure_handler(std::move(error)); }
        } catch (...) { cancel(); }
    }

    void exception_failure(std::exception_ptr exception) noexcept {
        try {
            try { std::rethrow_exception(exception); }
            catch (const MemoryAllocationError& error) { fail(error.error()); }
            catch (const std::bad_alloc&) { fail(result_error(ErrorCode::ResourceExhausted, "结果写入线程内存分配失败")); }
            catch (const std::system_error& error) {
                fail(result_error(error.code() == std::errc::no_space_on_device ? ErrorCode::StorageExhausted : ErrorCode::WriteFailed, error.what()));
            }
            catch (const std::exception& error) { fail(result_error(ErrorCode::InternalError, error.what())); }
            catch (...) { fail(result_error(ErrorCode::InternalError, "结果写入线程发生未知异常")); }
        } catch (...) { cancel(); }
    }

    void open(const std::shared_ptr<ResultSession>& session) {
        const auto stem = "segment-" + std::to_string(session->id);
        auto part = directory / (stem + ".part");
        auto committed = directory / (stem + ".jsonl");
        errno = 0;
#ifdef _WIN32
        std::FILE* raw = nullptr;
        const int open_errno = _wfopen_s(&raw, part.c_str(), L"wb");
        FileHandle handle(raw);
#else
        FileHandle handle(std::fopen(part.c_str(), "wb"));
        const int open_errno = errno;
#endif
        if (!handle) { throw std::system_error(open_errno == 0 ? EIO : open_errno, std::generic_category(), "无法打开结果分段"); }
        if (std::setvbuf(handle.get(), nullptr, _IONBF, 0) != 0) {
            throw std::system_error(EIO, std::generic_category(), "无法关闭结果文件的额外缓冲");
        }
        const auto inserted = files.emplace(session->id, OpenFile{std::move(handle), std::move(part), std::move(committed)});
        if (!inserted.second) { throw std::logic_error("结果事务重复"); }
        set_phase(session, SessionPhase::Open);
    }

    void data(const Command& command) {
        const auto found = files.find(command.session->id);
        if (found == files.end()) { throw std::logic_error("不能在未打开的事务中写入结果"); }
        errno = 0;
        if (std::fwrite(command.bytes.data(), 1, command.bytes.size(), found->second.handle.get()) != command.bytes.size()) {
            throw std::system_error(errno == 0 ? EIO : errno, std::generic_category(), "写入结果失败");
        }
    }

    void commit(const std::shared_ptr<ResultSession>& session) {
        const auto found = files.find(session->id);
        if (found == files.end()) { throw std::logic_error("无法提交未打开的事务"); }
        errno = 0;
        if (std::fflush(found->second.handle.get()) != 0) {
            throw std::system_error(errno == 0 ? EIO : errno, std::generic_category(), "刷新结果文件失败");
        }
        auto* raw = found->second.handle.release();
        if (std::fclose(raw) != 0) {
            throw std::system_error(errno == 0 ? EIO : errno, std::generic_category(), "关闭结果文件失败");
        }
        std::error_code error;
        std::filesystem::rename(found->second.part, found->second.committed, error);
        if (error) { throw std::system_error(error, "提交结果时重命名失败"); }
        segments.push_back({session->analyzer_order,
            std::pmr::string(session->analyzer_id, resource.get()), found->second.committed, session->result_status});
        files.erase(found);
        set_phase(session, SessionPhase::Committed);
    }

    void abort(const std::shared_ptr<ResultSession>& session) {
        const auto found = files.find(session->id);
        if (found != files.end()) {
            found->second.handle.reset();
            std::error_code error;
            std::filesystem::remove(found->second.part, error);
            files.erase(found);
            if (error) { throw std::system_error(error, "结果回滚失败"); }
        }
        set_phase(session, SessionPhase::Aborted);
    }

    void cleanup(bool preserve) noexcept {
        try {
            for (auto& [id, file] : files) {
                static_cast<void>(id);
                file.handle.reset();
                std::error_code error;
                std::filesystem::remove(file.part, error);
                if (error) { fail(result_error(ErrorCode::WriteFailed, "无法删除未提交结果：" + error.message())); }
            }
            files.clear();
            bool discard;
            { const std::lock_guard lock(mutex); discard = !preserve || cancelled || failure.has_value(); }
            if (discard && owns_directory) {
                std::error_code error;
                std::filesystem::remove_all(directory, error);
                if (error) { fail(result_error(ErrorCode::WriteFailed, "无法清理任务结果目录：" + error.message())); }
                else { owns_directory = false; segments.clear(); }
            }
        } catch (...) { cancel(); }
    }

    void writer() noexcept {
        bool preserve = false;
        try {
            while (true) {
                std::optional<Command> command;
                {
                    std::unique_lock lock(mutex);
                    changed.wait(lock, [&] { return cancelled || failure || count != 0; });
                    if (cancelled || failure) { break; }
                    command = std::move(queue[head]);
                    queue[head].reset();
                    head = (head + 1) % queue.size();
                    --count;
                    queued_bytes -= command->bytes.size();
                }
                changed.notify_all();
                if (command->kind == CommandKind::Close) { preserve = command->preserve; break; }
                switch (command->kind) {
                case CommandKind::Open: open(command->session); break;
                case CommandKind::Data: data(*command); break;
                case CommandKind::Commit: commit(command->session); break;
                case CommandKind::Abort: abort(command->session); break;
                case CommandKind::Close: break;
                }
            }
        } catch (...) { exception_failure(std::current_exception()); }
        cleanup(preserve);
        {
            const std::lock_guard lock(mutex);
            for (auto& command : queue) { command.reset(); }
            count = 0;
            queued_bytes = 0;
            finished = true;
        }
        changed.notify_all();
    }
};

} // namespace detail

struct AnalyzerResultTransaction::Impl final : AnalyzerResultWriter {
    std::shared_ptr<detail::ResultState> state;
    std::shared_ptr<detail::ResultSession> session;
    detail::JsonMemoryResource json_resource;
    boost::json::storage_ptr storage;
    std::pmr::unordered_set<std::pmr::string> metric_ids;
    std::pmr::unordered_set<std::pmr::string> table_ids;
    std::pmr::vector<ResultValueType> column_types;
    std::optional<std::uint64_t> expected_rows;
    std::uint64_t rows{0};
    bool table_open{false};
    bool completed{false};
    std::optional<Error> poison;

    Impl(std::shared_ptr<detail::ResultState> sink, std::shared_ptr<detail::ResultSession> transaction)
        : state(std::move(sink)), session(std::move(transaction)), json_resource(state->resource.get()),
          storage(&json_resource), metric_ids(state->resource.get()), table_ids(state->resource.get()),
          column_types(state->resource.get()) {}

    Error invalid(std::string message) const {
        return detail::result_error(ErrorCode::InvalidArgument, std::move(message), std::string(session->analyzer_id));
    }

    template<class Function>
    std::expected<void, Error> protect(Function&& function) {
        if (poison) { return std::unexpected(*poison); }
        if (completed) { return std::unexpected(invalid("结果事务已结束")); }
        try {
            auto result = function();
            if (!result) { poison = result.error(); }
            return result;
        } catch (const MemoryAllocationError& error) { poison = error.error(); }
        catch (const std::bad_alloc&) { poison = detail::result_error(ErrorCode::ResourceExhausted, "结果内存分配失败"); }
        catch (const std::exception& error) { poison = detail::result_error(ErrorCode::SerializationFailed, error.what()); }
        poison->analyzer_id = std::string(session->analyzer_id);
        return std::unexpected(*poison);
    }

    bool text(std::string_view value, std::size_t cap) const noexcept {
        return value.size() <= cap && detail::utf8(value);
    }
    bool identifier(std::string_view value) const noexcept {
        return !value.empty() && text(value, state->options.max_identifier_bytes);
    }

    boost::json::value value(const MetricValue& input) {
        return std::visit([&](const auto& item) -> boost::json::value {
            using T = std::decay_t<decltype(item)>;
            if constexpr (std::is_same_v<T, std::string>) {
                return boost::json::value(boost::json::string(item, storage));
            } else { return boost::json::value(item, storage); }
        }, input);
    }

    bool valid_value(const MetricValue& input, std::size_t& cost) const {
        if (input.valueless_by_exception()) { return false; }
        std::size_t bytes = sizeof(boost::json::value);
        if (const auto* number = std::get_if<double>(&input); number && !std::isfinite(*number)) { return false; }
        if (const auto* string = std::get_if<std::string>(&input)) {
            if (!text(*string, state->options.max_result_record_bytes) || string->size() >
                std::numeric_limits<std::size_t>::max() - bytes) { return false; }
            bytes += string->size();
        }
        if (bytes > state->options.max_result_record_bytes || cost > state->options.max_result_record_bytes - bytes) { return false; }
        cost += bytes;
        return true;
    }

    std::expected<void, Error> emit(const boost::json::value& record) {
        boost::json::serializer serializer(storage);
        serializer.reset(&record);
        bool newline_sent = false;
        std::size_t serialized_bytes = 0;
        while (!serializer.done() || !newline_sent) {
            detail::Buffer buffer(state->resource.get());
            buffer.resize(state->options.serialization_block_bytes);
            std::size_t used = 0;
            if (!serializer.done()) {
                const auto view = serializer.read(buffer.data(), buffer.size());
                if (view.empty() && !serializer.done()) { return std::unexpected(invalid("序列化器未产生进展")); }
                if (view.data() != buffer.data()) { std::copy(view.begin(), view.end(), buffer.begin()); }
                used = view.size();
            }
            if (serializer.done() && used < buffer.size()) { buffer[used++] = '\n'; newline_sent = true; }
            buffer.resize(used);
            if (used > state->options.max_result_record_bytes ||
                serialized_bytes > state->options.max_result_record_bytes - used) {
                return std::unexpected(invalid("序列化后的结果记录超过字节限制"));
            }
            serialized_bytes += used;
            const auto result = state->enqueue({detail::CommandKind::Data, session, std::move(buffer), false});
            if (!result) { return result; }
        }
        return {};
    }

    std::expected<void, Error> write_metric(const ResultMetric& metric) override {
        return protect([&]() -> std::expected<void, Error> {
            std::size_t cost = 0;
            if (!identifier(metric.id) || !text(metric.name, state->options.max_identifier_bytes) ||
                (metric.unit && !text(*metric.unit, state->options.max_identifier_bytes)) ||
                !valid_value(metric.value, cost)) { return std::unexpected(invalid("指标元数据或数值无效")); }
            if (!metric_ids.emplace(metric.id).second) { return std::unexpected(invalid("指标标识重复")); }
            boost::json::object object(storage);
            object["event"] = "metric";
            object["id"] = metric.id;
            object["name"] = metric.name;
            object["value"] = value(metric.value);
            if (metric.unit) { object["unit"] = *metric.unit; }
            return emit(boost::json::value(std::move(object)));
        });
    }

    std::expected<void, Error> begin_table(const ResultTableDescriptor& table) override {
        return protect([&]() -> std::expected<void, Error> {
            if (table_open || !identifier(table.id) || !text(table.name, state->options.max_identifier_bytes) ||
                table.columns.size() > state->options.max_table_columns) {
                return std::unexpected(invalid("表格声明无效"));
            }
            if (!table_ids.emplace(table.id).second) { return std::unexpected(invalid("表格标识重复")); }
            std::pmr::unordered_set<std::pmr::string> ids(state->resource.get());
            boost::json::array columns(storage);
            std::size_t cost = table.id.size() + table.name.size();
            column_types.clear();
            for (const auto& column : table.columns) {
                if (!identifier(column.id) || !text(column.name, state->options.max_identifier_bytes) ||
                    (column.unit && !text(*column.unit, state->options.max_identifier_bytes)) ||
                    !ids.emplace(column.id).second) { return std::unexpected(invalid("表格列无效或重复")); }
                const auto bytes = column.id.size() + column.name.size() + (column.unit ? column.unit->size() : 0) + 128;
                if (bytes > state->options.max_result_record_bytes || cost > state->options.max_result_record_bytes - bytes) {
                    return std::unexpected(invalid("表格结构超过单条记录大小限制"));
                }
                cost += bytes;
                const char* type = nullptr;
                switch (column.type) {
                case ResultValueType::Boolean: type = "bool"; break;
                case ResultValueType::Integer: type = "int64"; break;
                case ResultValueType::UnsignedInteger: type = "uint64"; break;
                case ResultValueType::FloatingPoint: type = "double"; break;
                case ResultValueType::String: type = "string"; break;
                }
                if (!type) { return std::unexpected(invalid("列类型无效")); }
                boost::json::object description(storage);
                description["id"] = column.id;
                description["name"] = column.name;
                description["type"] = type;
                if (column.unit) { description["unit"] = *column.unit; }
                columns.push_back(std::move(description));
                column_types.push_back(column.type);
            }
            boost::json::object object(storage);
            object["event"] = "table_begin";
            object["id"] = table.id;
            object["name"] = table.name;
            object["columns"] = std::move(columns);
            if (table.total_rows) { object["total_rows"] = *table.total_rows; }
            expected_rows = table.total_rows;
            rows = 0;
            table_open = true;
            return emit(boost::json::value(std::move(object)));
        });
    }

    std::expected<void, Error> write_rows(std::span<const ResultRow> batch) override {
        return protect([&]() -> std::expected<void, Error> {
            if (!table_open) { return std::unexpected(invalid("不能在未打开表格时写入行")); }
            for (const auto& row : batch) {
                if (row.values.size() != column_types.size() || rows == std::numeric_limits<std::uint64_t>::max() ||
                    (expected_rows && rows >= *expected_rows)) { return std::unexpected(invalid("表格行数无效")); }
                std::size_t cost = 0;
                boost::json::array values(storage);
                for (std::size_t i = 0; i < row.values.size(); ++i) {
                    if (value_type(row.values[i]) != column_types[i] || !valid_value(row.values[i], cost)) {
                        return std::unexpected(invalid("表格单元格数量、类型或数值无效"));
                    }
                    values.push_back(value(row.values[i]));
                }
                boost::json::object object(storage);
                object["event"] = "table_row";
                object["values"] = std::move(values);
                const auto result = emit(boost::json::value(std::move(object)));
                if (!result) { return result; }
                ++rows;
            }
            return {};
        });
    }

    std::expected<void, Error> end_table() override {
        return protect([&]() -> std::expected<void, Error> {
            if (!table_open || (expected_rows && rows != *expected_rows)) {
                return std::unexpected(invalid("表格未完成或实际行数与 total_rows 不一致"));
            }
            boost::json::object object(storage);
            object["event"] = "table_end";
            object["rows"] = rows;
            const auto result = emit(boost::json::value(std::move(object)));
            if (result) { table_open = false; column_types.clear(); }
            return result;
        });
    }

    void abort() noexcept {
        if (completed) { return; }
        completed = true;
        try {
            const auto result = state->enqueue({detail::CommandKind::Abort, session, detail::Buffer(state->resource.get()), false});
            if (result) { static_cast<void>(state->wait(session, detail::SessionPhase::Aborted)); }
        } catch (...) { state->cancel(); }
    }
};

AnalyzerResultTransaction::AnalyzerResultTransaction(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
AnalyzerResultTransaction::~AnalyzerResultTransaction() { abort(); }
AnalyzerResultTransaction::AnalyzerResultTransaction(AnalyzerResultTransaction&&) noexcept = default;
AnalyzerResultTransaction& AnalyzerResultTransaction::operator=(AnalyzerResultTransaction&& other) noexcept {
    if (this != &other) { abort(); impl_ = std::move(other.impl_); }
    return *this;
}
AnalyzerResultWriter& AnalyzerResultTransaction::writer() noexcept { return *impl_; }
void AnalyzerResultTransaction::abort() noexcept { if (impl_) { impl_->abort(); } }

std::expected<void, Error> AnalyzerResultTransaction::commit(AnalysisStatus status) {
    if (!impl_) { return std::unexpected(detail::result_error(ErrorCode::InvalidArgument, "事务所有权已移出")); }
    auto result = impl_->protect([&]() -> std::expected<void, Error> {
        if (impl_->table_open) { return std::unexpected(impl_->invalid("提交时仍有未关闭的表格")); }
        if (status != AnalysisStatus::Success && status != AnalysisStatus::Partial) {
            return std::unexpected(impl_->invalid("只能提交成功或部分成功的结果事务"));
        }
        boost::json::object object(impl_->storage);
        object["event"] = "analyzer_end";
        object["status"] = status == AnalysisStatus::Partial ? "partial" : "success";
        return impl_->emit(boost::json::value(std::move(object)));
    });
    if (result) {
        impl_->session->result_status = status;
        result = impl_->state->enqueue({detail::CommandKind::Commit, impl_->session,
            detail::Buffer(impl_->state->resource.get()), false});
    }
    if (result) { result = impl_->state->wait(impl_->session, detail::SessionPhase::Committed); }
    if (result) { impl_->completed = true; }
    else { impl_->poison = result.error(); }
    return result;
}

struct ResultSink::Impl {
    std::shared_ptr<detail::ResultState> state;
    std::stop_callback<std::function<void()>> cancellation;
    Impl(std::shared_ptr<detail::ResultState> core, std::stop_token token)
        : state(std::move(core)), cancellation(token, std::function<void()>([weak = std::weak_ptr(state)] {
            if (const auto locked = weak.lock()) { locked->cancel(); }
        })) {}
};

ResultSink::ResultSink(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
ResultSink::~ResultSink() {
    cancel();
    try { static_cast<void>(close(false)); } catch (...) {}
}

std::expected<std::unique_ptr<ResultSink>, Error> ResultSink::create(
    std::shared_ptr<TrackedMemoryResource> resource, const RuntimeOptions& options,
    std::stop_token cancellation, FailureHandler failure) {
    if (!resource || options.result_queue_commands == 0 || options.result_queue_bytes == 0 ||
        options.serialization_block_bytes == 0 || options.serialization_block_bytes > options.result_queue_bytes ||
        options.max_identifier_bytes == 0 || options.max_result_record_bytes < 128 ||
        options.max_result_record_bytes > std::numeric_limits<std::size_t>::max() / 8 ||
        options.max_identifier_bytes > options.max_result_record_bytes / 8 || options.max_analyzers == 0) {
        return std::unexpected(detail::result_error(ErrorCode::InvalidConfiguration, "结果写入容量配置无效"));
    }
    auto state = std::make_shared<detail::ResultState>(std::move(resource), options, std::move(failure));
    std::error_code error;
    const auto parent = options.temporary_directory ? *options.temporary_directory : std::filesystem::temp_directory_path(error);
    if (error || !std::filesystem::is_directory(parent, error)) {
        return std::unexpected(detail::result_error(ErrorCode::WriteFailed, "结果临时目录的父目录不可用"));
    }
    std::random_device random;
    for (unsigned attempt = 0; attempt < 64; ++attempt) {
        const auto name = "binlab-" + std::to_string(random()) + '-' + std::to_string(random());
        state->directory = parent / name;
        if (std::filesystem::create_directory(state->directory, error)) { state->owns_directory = true; break; }
        if (error && error != std::errc::file_exists) {
            return std::unexpected(detail::result_error(ErrorCode::WriteFailed, "无法创建结果目录：" + error.message()));
        }
        error.clear();
    }
    if (!state->owns_directory) {
        return std::unexpected(detail::result_error(ErrorCode::WriteFailed, "无法创建名称唯一的结果目录"));
    }
    std::filesystem::permissions(state->directory, std::filesystem::perms::owner_all,
                                 std::filesystem::perm_options::replace, error);
    if (error) { return std::unexpected(detail::result_error(ErrorCode::WriteFailed, "无法设置结果目录权限：" + error.message())); }
    auto sink = std::unique_ptr<ResultSink>(new ResultSink(std::make_unique<Impl>(state, cancellation)));
    try { state->writer_thread = std::jthread([state] { state->writer(); }); }
    catch (const std::system_error& exception) {
        return std::unexpected(detail::result_error(ErrorCode::ResourceExhausted, exception.what()));
    }
    return sink;
}

std::expected<AnalyzerResultTransaction, Error> ResultSink::begin(std::string_view analyzer_id, std::size_t analyzer_order) {
    auto state = impl_->state;
    if (analyzer_id.empty() || analyzer_id.size() > state->options.max_identifier_bytes || !detail::utf8(analyzer_id)) {
        return std::unexpected(detail::result_error(ErrorCode::InvalidArgument, "结果分析器标识无效"));
    }
    std::uint64_t id;
    {
        const std::lock_guard lock(state->mutex);
        if (state->next_id == std::numeric_limits<std::uint64_t>::max() || state->next_id >= state->options.max_analyzers) {
            return std::unexpected(detail::result_error(ErrorCode::ResourceExhausted, "结果事务标识溢出"));
        }
        id = state->next_id++;
    }
    auto session = std::allocate_shared<detail::ResultSession>(
        std::pmr::polymorphic_allocator<detail::ResultSession>(state->resource.get()),
        id, analyzer_order, analyzer_id, state->resource.get());
    auto result = state->enqueue({detail::CommandKind::Open, session, detail::Buffer(state->resource.get()), false});
    if (!result) { return std::unexpected(result.error()); }
    result = state->wait(session, detail::SessionPhase::Open);
    if (!result) { return std::unexpected(result.error()); }
    std::unique_ptr<AnalyzerResultTransaction::Impl> transaction_state;
    try { transaction_state = std::make_unique<AnalyzerResultTransaction::Impl>(state, session); }
    catch (...) {
        try {
            const auto aborted = state->enqueue({detail::CommandKind::Abort, session, detail::Buffer(state->resource.get()), false});
            if (aborted) { static_cast<void>(state->wait(session, detail::SessionPhase::Aborted)); }
        } catch (...) { state->cancel(); }
        throw;
    }
    AnalyzerResultTransaction transaction(std::move(transaction_state));
    result = transaction.impl_->protect([&]() -> std::expected<void, Error> {
        boost::json::object object(transaction.impl_->storage);
        object["event"] = "analyzer_begin";
        object["protocol"] = 1;
        object["analyzer_id"] = boost::json::string(analyzer_id, transaction.impl_->storage);
        return transaction.impl_->emit(boost::json::value(std::move(object)));
    });
    if (!result) { return std::unexpected(result.error()); }
    return transaction;
}

void ResultSink::cancel() noexcept { impl_->state->cancel(); }

std::expected<void, Error> ResultSink::close(bool keep_committed) {
    auto state = impl_->state;
    const std::lock_guard close_lock(state->close_mutex);
    bool finished;
    { const std::lock_guard lock(state->mutex); finished = state->finished; state->closing = true; }
    state->changed.notify_all();
    if (state->writer_thread.joinable()) {
        if (!finished) {
            const auto result = state->enqueue({detail::CommandKind::Close, {}, detail::Buffer(state->resource.get()), keep_committed});
            if (!result) { state->cancel(); }
        }
        state->writer_thread.join();
    }
    if (!keep_committed) { state->cleanup(false); }
    const std::lock_guard lock(state->mutex);
    if (state->failure) { return std::unexpected(*state->failure); }
    if (state->cancelled && keep_committed) {
        return std::unexpected(detail::result_error(ErrorCode::Cancelled, "已提交的临时结果已取消"));
    }
    return {};
}

std::optional<Error> ResultSink::failure() const {
    const std::lock_guard lock(impl_->state->mutex);
    return impl_->state->failure;
}

std::expected<std::vector<CommittedSegment>, Error> ResultSink::committed_segments() const {
    auto state = impl_->state;
    const std::lock_guard close_lock(state->close_mutex);
    {
        const std::lock_guard lock(state->mutex);
        if (!state->finished || state->cancelled || state->failure) {
            return std::unexpected(detail::result_error(ErrorCode::InvalidArgument, "结果不可用"));
        }
    }
    std::vector<CommittedSegment> result;
    result.reserve(state->segments.size());
    for (const auto& segment : state->segments) {
        result.push_back({segment.order, std::string(segment.analyzer_id), segment.path, segment.status});
    }
    std::sort(result.begin(), result.end(), [](const auto& left, const auto& right) { return left.analyzer_order < right.analyzer_order; });
    return result;
}

} // namespace binlab
