#pragma once
#include <filesystem>
#include <span>
#include <binlab/export.hpp>
#include "result/result_sink.hpp"

namespace binlab {
[[nodiscard]] std::expected<void, Error> export_results(
    std::span<const CommittedSegment> segments, const TaskReport& report,
    const RuntimeOptions& options, const std::shared_ptr<TrackedMemoryResource>& resource,
    const std::filesystem::path& destination, ExportFormat format, std::stop_token cancellation,
    TextOptions text = {}, std::span<const AnalyzerSelection> selections = {});
}
