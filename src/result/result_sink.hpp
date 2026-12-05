#pragma once

#include <cstddef>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include <binlab/error.hpp>
#include <binlab/request.hpp>
#include "memory/memory.hpp"
#include "result/analyzer_result_writer.hpp"

namespace binlab {

class ResultSink;

// Engine-only control. The analyzer only receives writer(), never this object.
class AnalyzerResultTransaction {
public:
    ~AnalyzerResultTransaction();
    AnalyzerResultTransaction(const AnalyzerResultTransaction&) = delete;
    AnalyzerResultTransaction& operator=(const AnalyzerResultTransaction&) = delete;
    AnalyzerResultTransaction(AnalyzerResultTransaction&&) noexcept;
    AnalyzerResultTransaction& operator=(AnalyzerResultTransaction&&) noexcept;
    [[nodiscard]] AnalyzerResultWriter& writer() noexcept;
    [[nodiscard]] std::expected<void, Error> commit(AnalysisStatus status = AnalysisStatus::Success);
    void abort() noexcept;
private:
    friend class ResultSink;
    struct Impl;
    explicit AnalyzerResultTransaction(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

struct CommittedSegment {
    std::size_t analyzer_order{0};
    std::string analyzer_id;
    std::filesystem::path path; // Private intermediate protocol, never public API.
    AnalysisStatus status{AnalysisStatus::Success};
};

class ResultSink {
public:
    using FailureHandler = std::function<void(Error)>;
    [[nodiscard]] static std::expected<std::unique_ptr<ResultSink>, Error> create(
        std::shared_ptr<TrackedMemoryResource> resource, const RuntimeOptions& options,
        std::stop_token cancellation, FailureHandler failure);
    ~ResultSink();
    ResultSink(const ResultSink&) = delete;
    ResultSink& operator=(const ResultSink&) = delete;

    [[nodiscard]] std::expected<AnalyzerResultTransaction, Error> begin(
        std::string_view analyzer_id, std::size_t analyzer_order);
    // Close joins the writer. keep=true preserves committed segments until sink
    // destruction; a later close(false) also removes already-committed segments.
    [[nodiscard]] std::expected<void, Error> close(bool keep_committed);
    void cancel() noexcept;
    [[nodiscard]] std::optional<Error> failure() const;
    [[nodiscard]] std::expected<std::vector<CommittedSegment>, Error> committed_segments() const;
private:
    struct Impl;
    explicit ResultSink(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

} // namespace binlab
