#include "execution/coordinator.hpp"

#include <algorithm>
#include <exception>
#include <limits>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace binlab {
namespace {

Error execution_error(ErrorCode code, std::string message, std::optional<std::string> id = {}) {
    return {code, std::move(message), "execution", std::move(id), {}};
}

Error exception_error(const std::exception& exception, const std::string& id) {
    if (const auto* allocation = dynamic_cast<const MemoryAllocationError*>(&exception)) {
        auto error = allocation->error();
        error.analyzer_id = id;
        return error;
    }
    return execution_error(ErrorCode::InternalError, exception.what(), id);
}

std::shared_ptr<const Error> own_error(Error error, const std::string& id) {
    error.analyzer_id = id;
    return std::make_shared<const Error>(std::move(error));
}

} // namespace

AnalyzerSlot::AnalyzerSlot(AnalyzerDescriptor description, const AnalyzerConfig& parameters,
    std::unique_ptr<Analyzer> instance, AnalyzerPlan execution_plan,
    AnalyzerMemoryContext memory_context, std::stop_token stop,
    const InputInfo& input, DiagnosticReporter& diagnostics,
    std::size_t queue_events, std::pmr::memory_resource* resource)
    : descriptor(std::move(description)), config(parameters), analyzer(std::move(instance)),
      plan(execution_plan), memory(std::move(memory_context)), context(memory, stop, input, diagnostics),
      queue(queue_events, resource), retired(queue_events, resource) {}

ExecutionCoordinator::ExecutionCoordinator(std::shared_ptr<TrackedMemoryResource> resource,
    std::pmr::vector<std::shared_ptr<AnalyzerSlot>> slots, const RuntimeOptions& options,
    std::size_t worker_count, std::stop_token cancellation, FailureHandler failure)
    : resource_(std::move(resource)), slots_(std::move(slots)), options_(options),
      worker_count_(worker_count), cancellation_(cancellation), failure_(std::move(failure)),
      shared_budget_(std::make_shared<SharedInputBudget>()), ready_(slots_.size(), resource_.get()),
      pool_(resource_.get()), cancellation_wakeup_(cancellation_, std::function<void()>([this] {
          { const std::lock_guard lock(shared_budget_->mutex); shared_budget_->stopped = true; }
          changed_.notify_all();
          shared_budget_->changed.notify_all();
      })) {
    shared_budget_->limit = options_.shared_input_bytes;
}

ExecutionCoordinator::~ExecutionCoordinator() { stop_and_join(); }

bool ExecutionCoordinator::has_work_locked(const AnalyzerSlot& slot) const noexcept {
    switch (stage_) {
    case Stage::Initializing: return slot.phase == AnalyzerPhase::Pending && slot.analyzer && !slot.result_status;
    case Stage::Consuming: return slot.count != 0 && !slot.consume_failed;
    case Stage::Finalizing: return slot.phase == AnalyzerPhase::Finalizing;
    default: return false;
    }
}

void ExecutionCoordinator::schedule_locked(std::size_t index) {
    auto& slot = *slots_[index];
    if (slot.busy || slot.ready || !has_work_locked(slot)) { return; }
    if (ready_count_ == ready_.size()) { throw std::logic_error("就绪队列内部状态不一致"); }
    ready_[ready_tail_] = index;
    ready_tail_ = (ready_tail_ + 1) % ready_.size();
    ++ready_count_;
    slot.ready = true;
}

std::expected<void, Error> ExecutionCoordinator::initialize() {
    {
        std::unique_lock lock(mutex_);
        if (stage_ != Stage::Idle || slots_.empty()) {
            lock.unlock();
            return std::unexpected(execution_error(ErrorCode::InvalidArgument, "初始化阶段无效"));
        }
        stage_ = Stage::Initializing;
        for (std::size_t i = 0; i < slots_.size(); ++i) {
            if (slots_[i]->analyzer && !slots_[i]->result_status) {
                ++pending_stage_;
                schedule_locked(i);
            }
        }
    }
    const auto started = pool_.start(worker_count_, [this](std::stop_token stop) { worker(stop); },
        [this](std::exception_ptr exception) { worker_exception(exception); });
    if (!started) { return started; }
    changed_.notify_all();
    std::unique_lock lock(mutex_);
    if (!changed_.wait(lock, cancellation_, [&] { return pending_stage_ == 0 || fatal_ || stopping_; }) || cancellation_.stop_requested()) {
        lock.unlock();
        return std::unexpected(execution_error(ErrorCode::Cancelled, "初始化已取消"));
    }
    if (fatal_) { auto failure = fatal_; lock.unlock(); return std::unexpected(*failure); }
    if (stopping_) { lock.unlock(); return std::unexpected(execution_error(ErrorCode::Cancelled, "执行协调器已停止")); }
    const bool runnable = std::any_of(slots_.begin(), slots_.end(), [](const auto& slot) { return slot->initialized; });
    if (!runnable) {
        lock.unlock();
        return std::unexpected(execution_error(ErrorCode::AnalysisFailed, "没有分析器成功初始化"));
    }
    stage_ = Stage::Consuming;
    return {};
}

void ExecutionCoordinator::worker(std::stop_token stop) noexcept {
    try {
        while (true) {
            std::size_t index = 0;
            Stage stage;
            {
                std::unique_lock lock(mutex_);
                if (!changed_.wait(lock, stop, [&] {
                    return ready_count_ != 0 || stopping_ || cancellation_.stop_requested();
                }) || stopping_ || cancellation_.stop_requested()) { return; }
                index = ready_[ready_head_];
                ready_head_ = (ready_head_ + 1) % ready_.size();
                --ready_count_;
                auto& slot = *slots_[index];
                slot.ready = false;
                if (!has_work_locked(slot)) { continue; }
                slot.busy = true;
                stage = stage_;
            }
            if (stage == Stage::Initializing) { initialize_slot(index); }
            else if (stage == Stage::Consuming) { consume_slot(index); }
            else if (stage == Stage::Finalizing) { finalize_slot(index); }
            {
                const std::lock_guard lock(mutex_);
                slots_[index]->busy = false;
                if (!stopping_ && !cancellation_.stop_requested()) { schedule_locked(index); }
            }
            changed_.notify_all();
        }
    } catch (...) { worker_exception(std::current_exception()); }
}

void ExecutionCoordinator::initialize_slot(std::size_t index) {
    auto& slot = *slots_[index];
    { const std::lock_guard lock(mutex_); slot.phase = AnalyzerPhase::Initializing; }
    std::optional<Error> failure;
    try {
        if (cancellation_.stop_requested()) {
            failure = execution_error(ErrorCode::Cancelled, "分析器初始化已取消", slot.descriptor.id);
        } else {
            const auto result = slot.analyzer->initialize(slot.config, slot.context);
            if (!result) { failure = result.error(); }
        }
    } catch (const std::exception& exception) { failure = exception_error(exception, slot.descriptor.id); }
    catch (...) { failure = execution_error(ErrorCode::InternalError, "初始化时发生未知异常", slot.descriptor.id); }
    auto owned = failure ? own_error(std::move(*failure), slot.descriptor.id) : nullptr;
    {
        const std::lock_guard lock(mutex_);
        if (owned) { record_failure_locked(slot, std::move(owned), false); }
        else { slot.initialized = true; slot.phase = AnalyzerPhase::Running; }
        --pending_stage_;
    }
    release_retired(slot);
    changed_.notify_all();
}

void ExecutionCoordinator::clear_queue_locked(AnalyzerSlot& slot) noexcept {
    while (slot.count != 0) {
        auto& block = slot.queue[slot.head];
        slot.buffered_bytes -= block->bytes.size();
        slot.retired[slot.retired_count++] = std::move(block);
        slot.head = (slot.head + 1) % slot.queue.size();
        --slot.count;
    }
    slot.tail = slot.head;
}

void ExecutionCoordinator::release_retired(AnalyzerSlot& slot) noexcept {
    for (std::size_t i = 0; i < slot.retired_count; ++i) { slot.retired[i].reset(); }
    slot.retired_count = 0;
}

void ExecutionCoordinator::record_failure_locked(AnalyzerSlot& slot, std::shared_ptr<const Error> error, bool partial_safe) {
    slot.error = std::move(error);
    slot.consume_failed = true;
    slot.partial_safe = partial_safe;
    slot.result_status = AnalysisStatus::Failed;
    slot.phase = AnalyzerPhase::Finished;
    clear_queue_locked(slot);
}

void ExecutionCoordinator::consume_inline(std::size_t index, const DataEvent& event) {
    if (cancellation_.stop_requested()) { return; }
    auto& slot = *slots_[index];
    std::optional<Error> failure;
    bool partial = false;
    try {
        const auto result = slot.analyzer->consume(event, slot.context);
        if (!result) { failure = result.error(); partial = slot.analyzer->can_finalize_partial(); }
    } catch (const std::exception& exception) { failure = exception_error(exception, slot.descriptor.id); }
    catch (...) { failure = execution_error(ErrorCode::InternalError, "数据消费时发生未知异常", slot.descriptor.id); }
    if (!failure && event.bytes.size() > std::numeric_limits<std::uint64_t>::max() - slot.processed_bytes) {
        failure = execution_error(ErrorCode::AnalysisFailed, "已处理字节计数溢出");
        partial = false;
    }
    auto owned = failure ? own_error(std::move(*failure), slot.descriptor.id) : nullptr;
    {
        const std::lock_guard lock(mutex_);
        if (owned) { record_failure_locked(slot, std::move(owned), partial); }
        else { slot.processed_bytes += static_cast<std::uint64_t>(event.bytes.size()); }
    }
    release_retired(slot);
}

void ExecutionCoordinator::consume_slot(std::size_t index) {
    auto& slot = *slots_[index];
    for (std::size_t batch = 0; batch < options_.scheduling_quantum; ++batch) {
        std::shared_ptr<const DataBlock> block;
        {
            const std::lock_guard lock(mutex_);
            if (stopping_ || cancellation_.stop_requested() || slot.count == 0 || slot.consume_failed) { break; }
            block = std::move(slot.queue[slot.head]);
            slot.head = (slot.head + 1) % slot.queue.size();
            --slot.count;
        }
        consume_inline(index, block->event()); // Slot remains busy across the quantum.
        {
            const std::lock_guard lock(mutex_);
            slot.buffered_bytes -= block->bytes.size();
        }
        block.reset();
        changed_.notify_all();
    }
}

std::expected<void, Error> ExecutionCoordinator::dispatch(const DataEvent& event) {
    if (cancellation_.stop_requested()) {
        return std::unexpected(execution_error(ErrorCode::Cancelled, "数据分发已取消"));
    }
    if (event.bytes.empty() || event.bytes.size() > options_.chunk_bytes || !event.source_range.is_valid()) {
        return std::unexpected(execution_error(ErrorCode::InvalidArgument, "分发的数据事件无效"));
    }
    bool workers_need_data = false;
    for (std::size_t i = 0; i < slots_.size(); ++i) {
        bool active;
        {
            std::unique_lock lock(mutex_);
            if (stage_ != Stage::Consuming || stopping_) {
                lock.unlock();
                return std::unexpected(execution_error(ErrorCode::InvalidArgument, "只能在数据消费阶段分发数据"));
            }
            active = slots_[i]->initialized && !slots_[i]->consume_failed;
        }
        if (!active) { continue; }
        if (slots_[i]->plan.execution_mode == AnalyzerExecutionMode::Inline) {
            consume_inline(i, event);
        } else { workers_need_data = true; }
        if (cancellation_.stop_requested()) {
            return std::unexpected(execution_error(ErrorCode::Cancelled, "数据分发已取消"));
        }
    }
    if (!workers_need_data) { return {}; }
    auto permit = InputBufferCredit::acquire(shared_budget_, event.bytes.size(), cancellation_);
    if (!permit) { return std::unexpected(permit.error()); }
    const auto block = std::allocate_shared<DataBlock>(std::pmr::polymorphic_allocator<DataBlock>(resource_.get()),
        std::move(*permit), event, resource_.get());
    for (std::size_t i = 0; i < slots_.size(); ++i) {
        auto& slot = *slots_[i];
        if (slot.plan.execution_mode != AnalyzerExecutionMode::WorkerPool) { continue; }
        std::unique_lock lock(mutex_);
        if (!changed_.wait(lock, cancellation_, [&] {
            return stopping_ || fatal_ || !slot.initialized || slot.consume_failed ||
                (slot.count < slot.queue.size() && event.bytes.size() <= options_.analyzer_queue_bytes - slot.buffered_bytes);
        })) { lock.unlock(); return std::unexpected(execution_error(ErrorCode::Cancelled, "等待输入队列空间时已取消")); }
        if (fatal_) { auto failure = fatal_; lock.unlock(); return std::unexpected(*failure); }
        if (stopping_ || cancellation_.stop_requested()) {
            lock.unlock();
            return std::unexpected(execution_error(ErrorCode::Cancelled, "数据分发已停止"));
        }
        if (!slot.initialized || slot.consume_failed) { continue; }
        slot.queue[slot.tail] = block;
        slot.tail = (slot.tail + 1) % slot.queue.size();
        ++slot.count;
        slot.buffered_bytes += event.bytes.size();
        schedule_locked(i);
        lock.unlock();
        changed_.notify_all();
    }
    return {};
}

bool ExecutionCoordinator::drained_locked() const noexcept {
    return std::all_of(slots_.begin(), slots_.end(), [](const auto& slot) {
        return !slot->busy && slot->count == 0;
    });
}

std::expected<void, Error> ExecutionCoordinator::drain() {
    std::unique_lock lock(mutex_);
    if (!changed_.wait(lock, cancellation_, [&] { return drained_locked() || fatal_ || stopping_; }) || cancellation_.stop_requested()) {
        lock.unlock();
        return std::unexpected(execution_error(ErrorCode::Cancelled, "排空队列已取消"));
    }
    if (fatal_) { auto failure = fatal_; lock.unlock(); return std::unexpected(*failure); }
    if (stopping_) { lock.unlock(); return std::unexpected(execution_error(ErrorCode::Cancelled, "执行协调器已停止")); }
    return {};
}

std::expected<void, Error> ExecutionCoordinator::finalize(ResultSink& sink) {
    const auto drained = drain();
    if (!drained) { return drained; }
    {
        std::unique_lock lock(mutex_);
        if (stage_ != Stage::Consuming) {
            lock.unlock();
            return std::unexpected(execution_error(ErrorCode::InvalidArgument, "最终化阶段无效"));
        }
        sink_ = &sink;
        stage_ = Stage::Finalizing;
        pending_stage_ = 0;
        for (std::size_t i = 0; i < slots_.size(); ++i) {
            auto& slot = *slots_[i];
            if (slot.initialized && (!slot.consume_failed || slot.partial_safe)) {
                slot.phase = AnalyzerPhase::Finalizing;
                ++pending_stage_;
                schedule_locked(i);
            }
        }
    }
    changed_.notify_all();
    std::unique_lock lock(mutex_);
    if (!changed_.wait(lock, cancellation_, [&] { return pending_stage_ == 0 || fatal_ || stopping_; }) || cancellation_.stop_requested()) {
        lock.unlock();
        return std::unexpected(execution_error(ErrorCode::Cancelled, "最终化已取消"));
    }
    if (fatal_) { auto failure = fatal_; lock.unlock(); return std::unexpected(*failure); }
    if (stopping_) { lock.unlock(); return std::unexpected(execution_error(ErrorCode::Cancelled, "执行协调器已停止")); }
    return {};
}

void ExecutionCoordinator::finalize_slot(std::size_t index) {
    auto& slot = *slots_[index];
    std::optional<Error> failure;
    bool committed = false;
    try {
        if (!cancellation_.stop_requested()) {
            auto transaction = sink_->begin(slot.descriptor.id, index);
            if (!transaction) { failure = transaction.error(); }
            else if (cancellation_.stop_requested()) { transaction->abort(); }
            else {
                const auto reason = slot.consume_failed ? FinalizeReason::AfterConsumeFailure : FinalizeReason::InputCompleted;
                auto result = slot.analyzer->finalize(reason, transaction->writer(), slot.context);
                if (result && !cancellation_.stop_requested()) {
                    result = transaction->commit(slot.consume_failed ? AnalysisStatus::Partial : AnalysisStatus::Success);
                }
                if (!result) { failure = result.error(); }
                else { committed = !cancellation_.stop_requested(); }
                if (!committed) { transaction->abort(); }
            }
        }
    } catch (const std::exception& exception) { failure = exception_error(exception, slot.descriptor.id); }
    catch (...) { failure = execution_error(ErrorCode::InternalError, "最终化时发生未知异常", slot.descriptor.id); }
    auto owned = failure ? own_error(std::move(*failure), slot.descriptor.id) : nullptr;
    {
        const std::lock_guard lock(mutex_);
        if (owned) { record_failure_locked(slot, std::move(owned), false); }
        else if (committed) {
            slot.result_status = slot.consume_failed ? AnalysisStatus::Partial : AnalysisStatus::Success;
            slot.phase = AnalyzerPhase::Finished;
        } else { slot.result_status = AnalysisStatus::Cancelled; slot.phase = AnalyzerPhase::Finished; }
        --pending_stage_;
    }
    release_retired(slot);
    changed_.notify_all();
}

void ExecutionCoordinator::infrastructure_failure(Error error) noexcept {
    try {
        auto owned = std::make_shared<const Error>(error);
        {
            const std::lock_guard lock(mutex_);
            if (!fatal_) { fatal_ = std::move(owned); }
            stopping_ = true;
        }
        { const std::lock_guard lock(shared_budget_->mutex); shared_budget_->stopped = true; }
        changed_.notify_all();
        shared_budget_->changed.notify_all();
        if (failure_) { failure_(std::move(error)); }
    } catch (...) {
        { const std::lock_guard lock(mutex_); stopping_ = true; }
        { const std::lock_guard lock(shared_budget_->mutex); shared_budget_->stopped = true; }
        changed_.notify_all();
        shared_budget_->changed.notify_all();
    }
}

void ExecutionCoordinator::worker_exception(std::exception_ptr exception) noexcept {
    try {
        try { std::rethrow_exception(exception); }
        catch (const MemoryAllocationError& error) { infrastructure_failure(error.error()); }
        catch (const std::bad_alloc&) { infrastructure_failure(execution_error(ErrorCode::ResourceExhausted, "工作线程内存分配失败")); }
        catch (const std::system_error& error) { infrastructure_failure(execution_error(ErrorCode::ResourceExhausted, error.what())); }
        catch (const std::exception& error) { infrastructure_failure(execution_error(ErrorCode::InternalError, error.what())); }
        catch (...) { infrastructure_failure(execution_error(ErrorCode::InternalError, "工作线程发生未知异常")); }
    } catch (...) {
        { const std::lock_guard lock(mutex_); stopping_ = true; }
        { const std::lock_guard lock(shared_budget_->mutex); shared_budget_->stopped = true; }
        changed_.notify_all();
        shared_budget_->changed.notify_all();
    }
}

void ExecutionCoordinator::stop_and_join() noexcept {
    {
        const std::lock_guard lock(mutex_);
        stopping_ = true;
        stage_ = Stage::Stopped;
    }
    { const std::lock_guard lock(shared_budget_->mutex); shared_budget_->stopped = true; }
    shared_budget_->changed.notify_all();
    changed_.notify_all();
    pool_.stop_and_join();
    {
        const std::lock_guard lock(mutex_);
        for (auto& slot : slots_) {
            clear_queue_locked(*slot);
            slot->buffered_bytes = 0;
            slot->busy = false;
            slot->ready = false;
            if (!slot->result_status && slot->phase != AnalyzerPhase::Pending) {
                slot->result_status = AnalysisStatus::Failed;
                slot->phase = AnalyzerPhase::Finished;
            }
        }
        ready_count_ = 0;
    }
    // Retain lightweight summaries, not algorithm working memory, after finish.
    // There are no executing workers and snapshots do not inspect these fields.
    for (auto& slot : slots_) {
        release_retired(*slot);
        slot->analyzer.reset();
        std::pmr::vector<std::shared_ptr<const DataBlock>> empty(resource_.get());
        slot->queue.swap(empty);
        std::pmr::vector<std::shared_ptr<const DataBlock>> retired(resource_.get());
        slot->retired.swap(retired);
    }
}

std::vector<AnalyzerProgress> ExecutionCoordinator::progress() const {
    std::vector<AnalyzerProgress> result;
    result.reserve(slots_.size());
    for (const auto& slot : slots_) {
        result.push_back({slot->descriptor.id, AnalyzerPhase::Pending, 0, {}});
    }
    const std::lock_guard lock(mutex_);
    for (std::size_t i = 0; i < slots_.size(); ++i) {
        result[i].phase = slots_[i]->phase;
        result[i].processed_bytes = slots_[i]->processed_bytes;
        result[i].result_status = slots_[i]->result_status;
    }
    return result;
}

std::vector<AnalyzerSummary> ExecutionCoordinator::summaries() const {
    std::vector<AnalyzerSummary> result;
    result.reserve(slots_.size());
    std::vector<std::shared_ptr<const Error>> errors(slots_.size());
    for (const auto& slot : slots_) {
        result.push_back({slot->descriptor.id, slot->descriptor.name, AnalysisStatus::Skipped, 0, {}});
    }
    {
        const std::lock_guard lock(mutex_);
        for (std::size_t i = 0; i < slots_.size(); ++i) {
            result[i].status = slots_[i]->result_status.value_or(AnalysisStatus::Skipped);
            result[i].processed_bytes = slots_[i]->processed_bytes;
            errors[i] = slots_[i]->error;
        }
    }
    for (std::size_t i = 0; i < errors.size(); ++i) { if (errors[i]) { result[i].error = *errors[i]; } }
    return result;
}

} // namespace binlab
