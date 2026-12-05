#pragma once

#include <expected>
#include <filesystem>
#include <memory>
#include <iosfwd>
#include <stop_token>

#include <binlab/error.hpp>
#include <binlab/export.hpp>
#include <binlab/report.hpp>
#include <binlab/request.hpp>

namespace binlab {
namespace detail { class TaskBuilder; }

// Exclusive, movable task. Destruction requests cancellation and joins its
// asynchronous runner; there are no detached threads. Do not destroy/move the
// object concurrently with other API calls. request_cancel/snapshot are safe
// during execution, and multiple wait() calls return a cached terminal report.
// run/wait return terminal reports for task failure/cancellation; unexpected
// results denote API misuse. If report construction itself fails, wait/run can
// rethrow the preserved unexpected exception from the runner boundary.
class AnalysisTask {
public:
    [[nodiscard]] static std::expected<AnalysisTask, Error> create(AnalysisRequest request);
    ~AnalysisTask();
    AnalysisTask(const AnalysisTask&) = delete;
    AnalysisTask& operator=(const AnalysisTask&) = delete;
    AnalysisTask(AnalysisTask&&) noexcept;
    AnalysisTask& operator=(AnalysisTask&&) noexcept;

    [[nodiscard]] std::expected<void, Error> start();
    [[nodiscard]] std::expected<TaskReport, Error> run();
    [[nodiscard]] std::expected<TaskReport, Error> wait();
    void request_cancel() noexcept;
    [[nodiscard]] TaskSnapshot snapshot() const;
    // Only after a Completed report. Streams committed segments into a sibling
    // temporary file, then atomically replaces destination. Existing output is
    // preserved on failure. Does not change the cached analysis report; retry
    // is allowed. Concurrent exports on one task are serialized. A separate
    // cooperative stop token can cancel export before its atomic commit point;
    // request_cancel() remains a no-op after task completion.
    // TextOptions controls readable previews/detail only for Text export;
    // JSON export and analyzer parameters are unaffected.
    [[nodiscard]] std::expected<void, Error> export_to(
        const std::filesystem::path& destination, ExportFormat format = ExportFormat::Json,
        std::stop_token cancellation = {}, TextOptions text = {}) const;
    // Prepares a complete document before publishing any bytes to the stream.
    // A publication error/cancellation cannot retract already written bytes.
    [[nodiscard]] std::expected<void, Error> export_to(
        std::ostream& destination, ExportFormat format = ExportFormat::Json,
        std::stop_token cancellation = {}, TextOptions text = {}) const;

private:
    friend class detail::TaskBuilder;
    struct Impl;
    explicit AnalysisTask(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

} // namespace binlab
