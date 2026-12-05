#include <binlab/task.hpp>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <exception>
#include <functional>
#include <fstream>
#include <ostream>
#include <random>
#include <limits>
#include <memory>
#include <memory_resource>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

#include <binlab/input/reader.hpp>
#include "analyzer/registry.hpp"
#include "analyzer/builtin.hpp"
#include "execution/coordinator.hpp"
#include "memory/memory.hpp"
#include "result/result_sink.hpp"
#include "result/exporter.hpp"
#include "task/diagnostics.hpp"
#include "task/task_builder.hpp"

namespace binlab {
namespace {

Error task_error(ErrorCode code, std::string message) {
    return {code, std::move(message), "task", {}, {}};
}

std::expected<void, Error> validate_request(const AnalysisRequest& request) {
    const auto& options = request.runtime;
    if (options.memory_percent && (options.memory_limit || *options.memory_percent == 0 || *options.memory_percent > 100)) {
        return std::unexpected(task_error(ErrorCode::InvalidConfiguration, "内存百分比无效或与绝对预算冲突"));
    }
    if (!request.input.source || request.analyses.empty() || options.max_analyzers == 0 ||
        request.analyses.size() > options.max_analyzers) {
        return std::unexpected(task_error(ErrorCode::InvalidArgument, "必须提供输入源以及非空且数量受限的分析器列表"));
    }
    if (request.input.format != InputFormat::Binary && request.input.format != InputFormat::Hex && request.input.format != InputFormat::Base64) {
        return std::unexpected(task_error(ErrorCode::InvalidArgument, "未知输入格式"));
    }
    if ((options.workers && *options.workers == 0) || options.chunk_bytes == 0 ||
        options.analyzer_queue_events == 0 || options.scheduling_quantum == 0 ||
        options.analyzer_queue_bytes < options.chunk_bytes || options.shared_input_bytes < options.chunk_bytes ||
        options.result_queue_commands == 0 || options.serialization_block_bytes == 0 ||
        options.result_queue_bytes < options.serialization_block_bytes || options.max_identifier_bytes == 0 ||
        options.max_result_record_bytes < 128 || options.max_result_record_bytes > std::numeric_limits<std::size_t>::max() / 8 ||
        options.max_identifier_bytes > options.max_result_record_bytes / 8) {
        return std::unexpected(task_error(ErrorCode::InvalidConfiguration, "执行、缓冲或结果容量配置无效"));
    }
    std::unordered_set<std::string_view> ids;
    for (const auto& selection : request.analyses) {
        if (selection.id.empty() || selection.id.size() > options.max_identifier_bytes || !ids.emplace(selection.id).second) {
            return std::unexpected(task_error(ErrorCode::InvalidArgument, "分析器标识必须非空、长度受限且唯一"));
        }
    }
    return {};
}

struct TaskRuntime {
    InputInfo input;
    std::stop_source stop;
    std::atomic<bool> user_cancelled{false};
    std::atomic<bool> infrastructure_failed{false};
    std::atomic<TaskStatus> status{TaskStatus::Created};
    std::atomic<std::uint64_t> dispatched_bytes{0};
    std::atomic<std::uint64_t> final_raw_bytes{0};
    std::atomic<std::uint64_t> final_decoded_bytes{0};
    mutable std::mutex error_mutex;
    std::optional<Error> infrastructure_error;
    mutable std::mutex services_mutex;
    // Declaration order keeps resources/log/input alive while slots are freed.
    std::shared_ptr<TrackedMemoryResource> resource;
    std::shared_ptr<detail::DiagnosticLog> diagnostics;
    std::shared_ptr<InputReader> reader;
    std::shared_ptr<ExecutionCoordinator> coordinator;

    void fail(Error error) noexcept {
        infrastructure_failed.store(true);
        try {
            const std::lock_guard lock(error_mutex);
            if (!infrastructure_error) { infrastructure_error = std::move(error); }
        } catch (...) {}
        stop.request_stop(); // Never invoke cancellation callbacks under a lock.
    }

    [[nodiscard]] std::optional<Error> failure() const {
        const std::lock_guard lock(error_mutex);
        return infrastructure_error;
    }
};

std::size_t worker_count(const RuntimeOptions& options, std::size_t analyzers) {
    const auto automatic = std::clamp<std::size_t>(std::thread::hardware_concurrency(), 1, 8);
    return std::min(options.workers.value_or(automatic), analyzers);
}

} // namespace

struct AnalysisTask::Impl {
    AnalysisRequest request;
    std::shared_ptr<const AnalyzerRegistry> registry;
    std::shared_ptr<const SystemMemoryProvider> memory_provider;
    std::shared_ptr<TaskRuntime> runtime;
    std::unique_ptr<ResultSink> retained_results;
    mutable std::mutex gate;
    std::condition_variable completed;
    std::mutex join_mutex;
    mutable std::mutex export_mutex;
    bool started{false};
    bool done{false};
    std::optional<TaskReport> cached_report;
    std::exception_ptr terminal_exception;
    std::jthread runner;

    Impl(AnalysisRequest value, std::shared_ptr<const AnalyzerRegistry> catalog,
         std::shared_ptr<const SystemMemoryProvider> provider)
        : request(std::move(value)), registry(std::move(catalog)), memory_provider(std::move(provider)),
          runtime(std::make_shared<TaskRuntime>()) {
        runtime->input.source = request.input.source->info();
        runtime->input.format = request.input.format;
        if (request.input.format == InputFormat::Binary) { runtime->input.decoded_size = runtime->input.source.size_bytes; }
    }

    ~Impl() {
        cancel();
        const std::lock_guard join_lock(join_mutex);
        if (runner.joinable()) { runner.join(); }
        retained_results.reset();
        runtime->coordinator.reset();
        runtime->reader.reset();
    }

    void cancel() noexcept {
        {
            const std::lock_guard lock(gate);
            if (done) { return; }
            runtime->user_cancelled.store(true);
        }
        runtime->stop.request_stop();
    }

    void stop_execution() noexcept {
        runtime->stop.request_stop();
        std::shared_ptr<ExecutionCoordinator> coordinator;
        {
            const std::lock_guard lock(runtime->services_mutex);
            coordinator = runtime->coordinator;
        }
        if (coordinator) { coordinator->stop_and_join(); }
    }

    void release_input() noexcept {
        std::shared_ptr<InputReader> reader;
        {
            const std::lock_guard lock(runtime->services_mutex);
            reader = std::move(runtime->reader);
            if (reader) {
                const auto progress = reader->progress();
                runtime->final_raw_bytes.store(progress.raw_bytes);
                runtime->final_decoded_bytes.store(progress.decoded_bytes);
            }
        }
        reader.reset(); // Close the source outside the task/services mutexes.
        if (request.input.source) {
            request.input.source->cancel();
            request.input.source.reset();
        }
    }

    [[nodiscard]] TaskReport report_base() const {
        TaskReport report;
        report.source = runtime->input.source;
        report.format = runtime->input.format;
        report.raw_bytes = runtime->final_raw_bytes.load();
        report.decoded_bytes = runtime->final_decoded_bytes.load();
        std::shared_ptr<ExecutionCoordinator> coordinator;
        std::shared_ptr<InputReader> reader;
        std::shared_ptr<detail::DiagnosticLog> diagnostics;
        {
            const std::lock_guard lock(runtime->services_mutex);
            coordinator = runtime->coordinator;
            reader = runtime->reader;
            diagnostics = runtime->diagnostics;
        }
        if (reader) {
            const auto progress = reader->progress();
            report.raw_bytes = progress.raw_bytes;
            report.decoded_bytes = progress.decoded_bytes;
        }
        if (coordinator) { report.analyzers = coordinator->summaries(); }
        else {
            report.analyzers.reserve(request.analyses.size());
            for (const auto& selection : request.analyses) {
                report.analyzers.push_back({selection.id, {}, AnalysisStatus::Skipped, 0, {}});
            }
        }
        if (diagnostics) {
            auto log = diagnostics->snapshot();
            report.diagnostics = std::move(log.first);
            report.dropped_diagnostics = log.second;
        }
        return report;
    }

    void terminal_status(TaskReport& report, std::optional<Error> failure) const {
        if (runtime->user_cancelled.load()) {
            report.status = TaskStatus::Cancelled;
            report.error = failure ? std::move(failure) : std::optional<Error>(task_error(ErrorCode::Cancelled, "任务已取消"));
            report.results_available = false;
            for (auto& summary : report.analyzers) { summary.status = AnalysisStatus::Cancelled; }
        } else if (failure || runtime->infrastructure_failed.load()) {
            report.status = TaskStatus::Failed;
            report.error = failure ? std::move(failure) : std::optional<Error>(task_error(ErrorCode::InternalError, "任务基础设施执行失败"));
            report.results_available = false;
            for (auto& summary : report.analyzers) {
                if (summary.status == AnalysisStatus::Success || summary.status == AnalysisStatus::Partial ||
                    (summary.status == AnalysisStatus::Skipped && summary.processed_bytes != 0)) {
                    summary.status = AnalysisStatus::Failed;
                }
            }
        } else { report.status = TaskStatus::Completed; }
        report.has_analyzer_errors = std::any_of(report.analyzers.begin(), report.analyzers.end(), [](const auto& summary) {
            return summary.status == AnalysisStatus::Failed || summary.status == AnalysisStatus::Partial;
        });
    }

    [[nodiscard]] std::expected<std::pmr::vector<std::shared_ptr<AnalyzerSlot>>, Error> prepare_slots(
        MemoryManager& memory, const std::shared_ptr<TrackedMemoryResource>& resource,
        detail::DiagnosticLog& diagnostics) {
        std::pmr::vector<std::shared_ptr<AnalyzerSlot>> slots(resource.get());
        slots.reserve(request.analyses.size());
        for (const auto& selection : request.analyses) {
            if (runtime->stop.stop_requested()) {
                return std::unexpected(task_error(ErrorCode::Cancelled, "任务准备已取消"));
            }
            auto descriptor = registry->find(selection.id);
            if (!descriptor) { return std::unexpected(task_error(ErrorCode::InvalidArgument, "未知分析器标识：" + selection.id)); }
            auto context = memory.analyzer_context(selection.id);
            if (!context) { return std::unexpected(context.error()); }
            std::unique_ptr<Analyzer> instance;
            AnalyzerPlan plan;
            std::optional<Error> failure;
            try {
                auto created = registry->create(selection.id);
                if (!created) { failure = created.error(); }
                else {
                    instance = std::move(*created);
                    const auto proposed = instance->plan(selection.parameters, runtime->input);
                    if (!proposed) { failure = proposed.error(); }
                    else {
                        plan = *proposed;
                        const auto valid = validate_analyzer_plan(*descriptor, plan, runtime->input);
                        if (!valid) { failure = valid.error(); }
                    }
                }
            } catch (const MemoryAllocationError& exception) { failure = exception.error(); }
            catch (const std::exception& exception) { failure = task_error(ErrorCode::InternalError, exception.what()); }
            catch (...) { failure = task_error(ErrorCode::InternalError, "分析器准备时发生未知异常"); }
            const auto events = !failure && plan.execution_mode == AnalyzerExecutionMode::WorkerPool
                ? request.runtime.analyzer_queue_events : 0;
            auto slot = std::allocate_shared<AnalyzerSlot>(std::pmr::polymorphic_allocator<AnalyzerSlot>(resource.get()),
                std::move(*descriptor), selection.parameters, std::move(instance), plan, std::move(*context),
                runtime->stop.get_token(), runtime->input, diagnostics, events, resource.get());
            if (failure) {
                failure->analyzer_id = selection.id;
                slot->error = std::make_shared<const Error>(std::move(*failure));
                slot->phase = AnalyzerPhase::Finished;
                slot->result_status = AnalysisStatus::Failed;
            }
            slots.push_back(std::move(slot));
        }
        return slots;
    }

    [[nodiscard]] TaskReport execute_pipeline() {
        runtime->status.store(TaskStatus::Preparing);
        if (runtime->stop.stop_requested()) {
            auto report = report_base();
            terminal_status(report, {});
            return report;
        }
        auto budget = request.runtime.memory_limit;
        if (request.runtime.memory_percent) {
            const NativeSystemMemoryProvider native;
            const auto system = memory_provider ? memory_provider->query() : native.query();
            if (!system) { auto report = report_base(); terminal_status(report, system.error()); return report; }
            const auto percent = *request.runtime.memory_percent;
            budget = (system->available_bytes / 100) * percent + ((system->available_bytes % 100) * percent) / 100;
        }
        auto memory = MemoryManager::create(budget, memory_provider);
        if (!memory) {
            auto report = report_base(); terminal_status(report, memory.error()); return report;
        }
        auto resource = std::make_shared<TrackedMemoryResource>(*memory);
        auto diagnostics = std::make_shared<detail::DiagnosticLog>(resource, request.runtime.max_diagnostics,
            request.runtime.max_diagnostic_message_bytes, request.runtime.max_identifier_bytes);
        {
            const std::lock_guard lock(runtime->services_mutex);
            runtime->resource = resource;
            runtime->diagnostics = diagnostics;
        }
        auto slots = prepare_slots(*memory, resource, *diagnostics);
        if (!slots) { auto report = report_base(); terminal_status(report, slots.error()); return report; }
        if (runtime->stop.stop_requested()) {
            auto report = report_base(); terminal_status(report, {}); return report;
        }
        const auto failure_handler = [weak = std::weak_ptr(runtime)](Error failure) {
            if (const auto state = weak.lock()) { state->fail(std::move(failure)); }
        };
        auto sink = ResultSink::create(resource, request.runtime, runtime->stop.get_token(), failure_handler);
        if (!sink) { auto report = report_base(); terminal_status(report, sink.error()); return report; }
        auto coordinator = std::make_shared<ExecutionCoordinator>(resource, std::move(*slots), request.runtime,
            worker_count(request.runtime, request.analyses.size()), runtime->stop.get_token(), failure_handler);
        // Workers may borrow the sink during finalize. On stack unwinding,
        // cancel and join them before the local sink is destroyed, even though
        // runtime/snapshots may retain another coordinator reference.
        struct PipelineGuard {
            std::stop_source& stop;
            ExecutionCoordinator& coordinator;
            bool active{true};
            ~PipelineGuard() {
                if (active) {
                    stop.request_stop();
                    coordinator.stop_and_join();
                }
            }
        } pipeline_guard{runtime->stop, *coordinator};
        auto reader = std::make_shared<InputReader>(std::move(request.input.source), request.input.format,
            request.runtime.chunk_bytes, resource.get());
        std::stop_callback reader_cancel(runtime->stop.get_token(), [reader] { reader->cancel(); });
        {
            const std::lock_guard lock(runtime->services_mutex);
            runtime->coordinator = coordinator;
            runtime->reader = reader;
        }

        std::optional<Error> failure;
        const auto initialized = coordinator->initialize();
        if (!initialized) { failure = initialized.error(); }
        if (!failure && !runtime->stop.stop_requested()) {
            runtime->status.store(TaskStatus::Running);
            const auto input = reader->read([&](const DataEvent& event) -> std::expected<void, Error> {
                auto result = coordinator->dispatch(event);
                if (result) {
                    runtime->dispatched_bytes.store(event.stream_offset + static_cast<std::uint64_t>(event.bytes.size()));
                }
                return result;
            });
            if (!input) { failure = input.error(); }
        }
        if (!failure && !runtime->stop.stop_requested()) {
            runtime->status.store(TaskStatus::Finalizing);
            const auto finalized = coordinator->finalize(**sink);
            if (!finalized) { failure = finalized.error(); }
        }
        if (failure) { runtime->fail(*failure); }
        coordinator->stop_and_join();
        pipeline_guard.active = false;
        const bool keep = !failure && !runtime->stop.stop_requested();
        const auto closed = (*sink)->close(keep);
        if (!closed) { runtime->fail(closed.error()); failure = closed.error(); }
        if (const auto infrastructure = runtime->failure()) { failure = infrastructure; }
        auto report = report_base();
        terminal_status(report, std::move(failure));
        if (report.status == TaskStatus::Completed) {
            const auto segments = (*sink)->committed_segments();
            if (!segments) {
                terminal_status(report, segments.error());
                static_cast<void>((*sink)->close(false));
            } else {
                report.results_available = !segments->empty();
                retained_results = std::move(*sink);
            }
        } else { static_cast<void>((*sink)->close(false)); }
        return report;
    }

    void execute_and_publish() noexcept {
        try {
            TaskReport report;
            try { report = execute_pipeline(); }
            catch (const MemoryAllocationError& exception) {
                stop_execution(); report = report_base(); terminal_status(report, exception.error());
            } catch (const std::bad_alloc&) {
                stop_execution(); report = report_base(); terminal_status(report, task_error(ErrorCode::ResourceExhausted, "任务内存分配失败"));
            } catch (const std::exception& exception) {
                stop_execution(); report = report_base(); terminal_status(report, task_error(ErrorCode::InternalError, exception.what()));
            } catch (...) {
                stop_execution(); report = report_base(); terminal_status(report, task_error(ErrorCode::InternalError, "任务发生未知异常"));
            }
            release_input();
            {
                // Completion and user cancellation are serialized. Cancellation
                // before publication removes every committed temporary segment.
                const std::lock_guard lock(gate);
                if (runtime->user_cancelled.load()) {
                    if (retained_results) {
                        const auto cleanup = retained_results->close(false);
                        if (!cleanup) { report.error = cleanup.error(); }
                        retained_results.reset();
                    }
                    terminal_status(report, report.error);
                }
                runtime->status.store(report.status);
                cached_report = std::move(report);
                done = true;
            }
        } catch (...) {
            // If even the bounded report cannot be allocated, preserve the
            // unexpected exception for wait/run instead of escaping a thread.
            stop_execution();
            release_input();
            retained_results.reset();
            const auto exception = std::current_exception();
            {
                const std::lock_guard lock(gate);
                terminal_exception = exception;
                runtime->status.store(runtime->user_cancelled.load() ? TaskStatus::Cancelled : TaskStatus::Failed);
                done = true;
            }
        }
        completed.notify_all();
    }

    std::expected<TaskReport, Error> wait() {
        std::optional<TaskReport> report;
        std::exception_ptr exception;
        {
            std::unique_lock lock(gate);
            if (!started) { return std::unexpected(task_error(ErrorCode::InvalidArgument, "任务尚未启动")); }
            completed.wait(lock, [&] { return done; });
            exception = terminal_exception;
            if (cached_report) { report = *cached_report; }
        }
        {
            const std::lock_guard join_lock(join_mutex);
            if (runner.joinable()) { runner.join(); }
        }
        if (exception) { std::rethrow_exception(exception); }
        if (!report) { return std::unexpected(task_error(ErrorCode::InternalError, "缺少任务终态报告")); }
        return std::move(*report);
    }
};

AnalysisTask::AnalysisTask(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
AnalysisTask::~AnalysisTask() = default;
AnalysisTask::AnalysisTask(AnalysisTask&&) noexcept = default;
AnalysisTask& AnalysisTask::operator=(AnalysisTask&&) noexcept = default;

std::expected<AnalysisTask, Error> detail::TaskBuilder::create(AnalysisRequest request,
    std::shared_ptr<const AnalyzerRegistry> registry, std::shared_ptr<const SystemMemoryProvider> provider) {
    const auto valid = validate_request(request);
    if (!valid) { return std::unexpected(valid.error()); }
    if (!registry || !registry->is_sealed()) {
        return std::unexpected(task_error(ErrorCode::InvalidConfiguration, "任务要求使用已封存的分析器目录"));
    }
    if (registry->descriptors().empty()) {
        return std::unexpected(task_error(ErrorCode::UnsupportedOperation, "分析器目录中没有已注册的工厂"));
    }
    for (const auto& selection : request.analyses) {
        const auto descriptor = registry->find(selection.id);
        if (!descriptor) { return std::unexpected(task_error(ErrorCode::InvalidArgument, "未知分析器标识：" + selection.id)); }
        if (descriptor->name.size() > request.runtime.max_identifier_bytes) {
            return std::unexpected(task_error(ErrorCode::InvalidArgument, "分析器显示名称超过元数据长度限制"));
        }
    }
    return AnalysisTask(std::make_unique<AnalysisTask::Impl>(std::move(request), std::move(registry), std::move(provider)));
}

std::expected<AnalysisTask, Error> AnalysisTask::create(AnalysisRequest request) {
    auto registry = std::make_shared<AnalyzerRegistry>();
    const auto populated = register_builtin_analyzers(*registry);
    if (!populated) { return std::unexpected(populated.error()); }
    registry->seal();
    return detail::TaskBuilder::create(std::move(request), std::move(registry));
}

std::expected<void, Error> AnalysisTask::start() {
    if (!impl_) { return std::unexpected(task_error(ErrorCode::InvalidArgument, "任务所有权已移出")); }
    std::unique_lock lock(impl_->gate);
    if (impl_->started) { return std::unexpected(task_error(ErrorCode::InvalidArgument, "任务只能启动一次")); }
    impl_->started = true;
    try { impl_->runner = std::jthread([implementation = impl_.get()] { implementation->execute_and_publish(); }); }
    catch (const std::system_error& exception) {
        impl_->done = true;
        impl_->runtime->status.store(TaskStatus::Failed);
        impl_->terminal_exception = std::current_exception();
        try {
            const auto failure = task_error(ErrorCode::ResourceExhausted, exception.what());
            TaskReport report = impl_->report_base();
            impl_->terminal_status(report, failure);
            impl_->cached_report = std::move(report);
            impl_->runtime->status.store(impl_->cached_report->status);
            std::expected<void, Error> result = std::unexpected(failure);
            impl_->terminal_exception = {};
            lock.unlock();
            impl_->completed.notify_all();
            return result;
        } catch (...) {
            impl_->terminal_exception = std::current_exception();
            if (lock.owns_lock()) { lock.unlock(); }
            impl_->completed.notify_all();
            throw;
        }
    } catch (...) {
        impl_->terminal_exception = std::current_exception();
        impl_->runtime->status.store(TaskStatus::Failed);
        impl_->done = true;
        lock.unlock();
        impl_->completed.notify_all();
        throw;
    }
    return {};
}

std::expected<TaskReport, Error> AnalysisTask::run() {
    if (!impl_) { return std::unexpected(task_error(ErrorCode::InvalidArgument, "任务所有权已移出")); }
    {
        const std::lock_guard lock(impl_->gate);
        if (impl_->started) { return std::unexpected(task_error(ErrorCode::InvalidArgument, "任务只能启动一次")); }
        impl_->started = true;
    }
    impl_->execute_and_publish();
    return impl_->wait();
}

std::expected<TaskReport, Error> AnalysisTask::wait() {
    if (!impl_) { return std::unexpected(task_error(ErrorCode::InvalidArgument, "任务所有权已移出")); }
    return impl_->wait();
}

void AnalysisTask::request_cancel() noexcept { if (impl_) { impl_->cancel(); } }

std::expected<void, Error> AnalysisTask::export_to(const std::filesystem::path& destination, ExportFormat format,
    std::stop_token cancellation, TextOptions text) const {
    if (!impl_) { return std::unexpected(task_error(ErrorCode::InvalidArgument, "任务所有权已移出")); }
    const std::lock_guard export_lock(impl_->export_mutex);
    {
        // Completion freezes segments. File I/O never holds the control gate.
        const std::lock_guard lock(impl_->gate);
        if (!impl_->done || !impl_->cached_report || impl_->cached_report->status != TaskStatus::Completed || !impl_->retained_results) {
            return std::unexpected(task_error(ErrorCode::InvalidArgument, "导出要求任务已完成"));
        }
    }
    const auto segments = impl_->retained_results->committed_segments();
    if (!segments) { return std::unexpected(segments.error()); }
    return export_results(*segments, *impl_->cached_report, impl_->request.runtime, impl_->runtime->resource,
        destination, format, cancellation, text, impl_->request.analyses);
}

std::expected<void, Error> AnalysisTask::export_to(std::ostream& destination, ExportFormat format,
    std::stop_token cancellation, TextOptions text) const {
    if (!impl_) { return std::unexpected(task_error(ErrorCode::InvalidArgument, "任务所有权已移出")); }
    struct Temporary {
        std::filesystem::path directory;
        ~Temporary() { if (!directory.empty()) { std::error_code ignored; std::filesystem::remove_all(directory, ignored); } }
    } temporary;
    try {
        const auto parent = impl_->request.runtime.temporary_directory.value_or(std::filesystem::temp_directory_path());
        std::random_device random;
        for (unsigned attempt = 0; attempt < 64 && temporary.directory.empty(); ++attempt) {
            const auto candidate = parent / ("binlab-publish-" + std::to_string(random()) + '-' + std::to_string(random()));
            if (std::filesystem::create_directory(candidate)) { temporary.directory = candidate; }
        }
        if (temporary.directory.empty()) { return std::unexpected(task_error(ErrorCode::WriteFailed, "无法创建流输出准备目录")); }
        std::filesystem::permissions(temporary.directory, std::filesystem::perms::owner_all,
            std::filesystem::perm_options::replace);
        const auto file = temporary.directory / "prepared-output";
        const auto prepared = export_to(file, format, cancellation, text);
        if (!prepared) { return prepared; }
        std::ifstream input(file, std::ios::binary);
        if (!input) { return std::unexpected(task_error(ErrorCode::ReadFailed, "无法重新打开准备好的输出文件")); }
        std::pmr::vector<char> buffer(64 * 1024, impl_->runtime->resource.get());
        while (input) {
            if (cancellation.stop_requested()) { return std::unexpected(task_error(ErrorCode::Cancelled, "流输出发布已取消")); }
            input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
            if (input.gcount() > 0) { destination.write(buffer.data(), input.gcount()); }
            if (!destination) { return std::unexpected(task_error(ErrorCode::WriteFailed, "流输出发布失败")); }
        }
        if (!input.eof()) { return std::unexpected(task_error(ErrorCode::ReadFailed, "读取准备好的输出文件失败")); }
        destination.flush();
        if (!destination) { return std::unexpected(task_error(ErrorCode::WriteFailed, "刷新输出流失败")); }
        return {};
    } catch (const MemoryAllocationError& e) { return std::unexpected(e.error()); }
    catch (const std::bad_alloc&) { return std::unexpected(task_error(ErrorCode::ResourceExhausted, "流导出内存分配失败")); }
    catch (const std::exception& e) { return std::unexpected(task_error(ErrorCode::WriteFailed, e.what())); }
}

TaskSnapshot AnalysisTask::snapshot() const {
    if (!impl_) { TaskSnapshot empty; empty.status = TaskStatus::Failed; return empty; }
    const auto runtime = impl_->runtime;
    TaskSnapshot snapshot;
    snapshot.status = runtime->status.load();
    snapshot.source = runtime->input.source;
    snapshot.dispatched_bytes = runtime->dispatched_bytes.load();
    std::shared_ptr<ExecutionCoordinator> coordinator;
    std::shared_ptr<InputReader> reader;
    {
        const std::lock_guard lock(runtime->services_mutex);
        coordinator = runtime->coordinator;
        reader = runtime->reader;
        if (!reader) {
            snapshot.raw_bytes = runtime->final_raw_bytes.load();
            snapshot.decoded_bytes = runtime->final_decoded_bytes.load();
        }
    }
    if (reader) {
        const auto progress = reader->progress();
        snapshot.raw_bytes = progress.raw_bytes;
        snapshot.decoded_bytes = progress.decoded_bytes;
    }
    if (coordinator) { snapshot.analyzers = coordinator->progress(); }
    else {
        snapshot.analyzers.reserve(impl_->request.analyses.size());
        for (const auto& selection : impl_->request.analyses) {
            snapshot.analyzers.push_back({selection.id, AnalyzerPhase::Pending, 0, {}});
        }
    }
    const bool terminal = snapshot.status == TaskStatus::Completed || snapshot.status == TaskStatus::Failed || snapshot.status == TaskStatus::Cancelled;
    if (terminal) {
        for (auto& analyzer : snapshot.analyzers) {
            analyzer.phase = AnalyzerPhase::Finished;
            if (snapshot.status == TaskStatus::Cancelled) { analyzer.result_status = AnalysisStatus::Cancelled; }
            else if (!analyzer.result_status) { analyzer.result_status = AnalysisStatus::Skipped; }
            else if (snapshot.status == TaskStatus::Failed &&
                     (*analyzer.result_status == AnalysisStatus::Success || *analyzer.result_status == AnalysisStatus::Partial)) {
                analyzer.result_status = AnalysisStatus::Failed;
            }
        }
    }
    return snapshot;
}

} // namespace binlab
