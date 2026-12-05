#pragma once

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <exception>
#include <functional>
#include <memory>
#include <memory_resource>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

#include <binlab/report.hpp>
#include <binlab/request.hpp>
#include "analyzer/analyzer.hpp"
#include "execution/data_block.hpp"
#include "execution/worker_pool.hpp"
#include "memory/memory.hpp"
#include "result/result_sink.hpp"

namespace binlab {

struct AnalyzerSlot {
    AnalyzerDescriptor descriptor;
    const AnalyzerConfig& config;
    std::unique_ptr<Analyzer> analyzer;
    AnalyzerPlan plan;
    AnalyzerMemoryContext memory;
    AnalyzerContext context;
    std::pmr::vector<std::shared_ptr<const DataBlock>> queue;
    // Preallocated retirement refs let queue failure/drop release payload and
    // allocator state after leaving the scheduling mutex.
    std::pmr::vector<std::shared_ptr<const DataBlock>> retired;
    std::size_t retired_count{0};
    std::size_t head{0};
    std::size_t tail{0};
    std::size_t count{0};
    std::size_t buffered_bytes{0}; // Includes the current consume() block.
    AnalyzerPhase phase{AnalyzerPhase::Pending};
    std::optional<AnalysisStatus> result_status;
    std::shared_ptr<const Error> error;
    std::uint64_t processed_bytes{0};
    bool busy{false};
    bool ready{false};
    bool initialized{false};
    bool consume_failed{false};
    bool partial_safe{false};

    AnalyzerSlot(AnalyzerDescriptor description, const AnalyzerConfig& parameters,
        std::unique_ptr<Analyzer> instance, AnalyzerPlan execution_plan,
        AnalyzerMemoryContext memory_context, std::stop_token stop,
        const InputInfo& input, DiagnosticReporter& diagnostics,
        std::size_t queue_events, std::pmr::memory_resource* resource);
};

// Single producer, fixed workers. All calls into analyzers and all allocation /
// I/O occur outside the scheduling mutex. Slot queues and Ready Queue are rings
// preallocated before execution, so dispatch never allocates under that mutex.
class ExecutionCoordinator {
public:
    using FailureHandler = std::function<void(Error)>;
    ExecutionCoordinator(std::shared_ptr<TrackedMemoryResource> resource,
        std::pmr::vector<std::shared_ptr<AnalyzerSlot>> slots,
        const RuntimeOptions& options, std::size_t worker_count,
        std::stop_token cancellation, FailureHandler failure);
    ~ExecutionCoordinator();
    ExecutionCoordinator(const ExecutionCoordinator&) = delete;
    ExecutionCoordinator& operator=(const ExecutionCoordinator&) = delete;

    [[nodiscard]] std::expected<void, Error> initialize();
    [[nodiscard]] std::expected<void, Error> dispatch(const DataEvent& event);
    [[nodiscard]] std::expected<void, Error> drain();
    [[nodiscard]] std::expected<void, Error> finalize(ResultSink& sink);
    void stop_and_join() noexcept;
    [[nodiscard]] std::vector<AnalyzerProgress> progress() const;
    [[nodiscard]] std::vector<AnalyzerSummary> summaries() const;

private:
    enum class Stage { Idle, Initializing, Consuming, Finalizing, Stopped };
    void schedule_locked(std::size_t index);
    [[nodiscard]] bool has_work_locked(const AnalyzerSlot& slot) const noexcept;
    void worker(std::stop_token stop) noexcept;
    void initialize_slot(std::size_t index);
    void consume_slot(std::size_t index);
    void finalize_slot(std::size_t index);
    void consume_inline(std::size_t index, const DataEvent& event);
    void record_failure_locked(AnalyzerSlot& slot, std::shared_ptr<const Error> error, bool partial_safe);
    void clear_queue_locked(AnalyzerSlot& slot) noexcept;
    void release_retired(AnalyzerSlot& slot) noexcept;
    [[nodiscard]] bool drained_locked() const noexcept;
    void infrastructure_failure(Error error) noexcept;
    void worker_exception(std::exception_ptr exception) noexcept;

    std::shared_ptr<TrackedMemoryResource> resource_;
    std::pmr::vector<std::shared_ptr<AnalyzerSlot>> slots_;
    RuntimeOptions options_;
    std::size_t worker_count_;
    std::stop_token cancellation_;
    FailureHandler failure_;
    std::shared_ptr<SharedInputBudget> shared_budget_;
    mutable std::mutex mutex_;
    std::condition_variable_any changed_;
    std::pmr::vector<std::size_t> ready_;
    std::size_t ready_head_{0};
    std::size_t ready_tail_{0};
    std::size_t ready_count_{0};
    std::size_t pending_stage_{0};
    Stage stage_{Stage::Idle};
    bool stopping_{false};
    std::shared_ptr<const Error> fatal_;
    ResultSink* sink_{nullptr};
    WorkerPool pool_;
    std::stop_callback<std::function<void()>> cancellation_wakeup_;
};

} // namespace binlab
