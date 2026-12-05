#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <string>

#include <binlab/config.hpp>
#include <binlab/error.hpp>
#include <binlab/input/types.hpp>

namespace binlab {

using AnalyzerConfig = ConfigValue::Table;

struct InputInfo {
    SourceInfo source;
    InputFormat format{InputFormat::Binary};
    // Raw source size cannot be substituted for decoded size of Hex/Base64.
    std::optional<std::uint64_t> decoded_size;
};

struct AnalyzerRequirements {
    bool requires_known_decoded_size{false};
};

struct AnalyzerDescriptor {
    std::string id;
    std::string name;
    std::string description;
    AnalyzerRequirements requirements;
};

enum class AnalyzerExecutionMode { Inline, WorkerPool };

struct AnalyzerPlan {
    AnalyzerExecutionMode execution_mode{AnalyzerExecutionMode::Inline};
    std::uint32_t required_passes{1};
    std::optional<std::uint64_t> estimated_memory;
};

enum class FinalizeReason { InputCompleted, AfterConsumeFailure };

// First release is single-pass. Estimates are advisory, not reservations.
[[nodiscard]] std::expected<void, Error> validate_analyzer_plan(
    const AnalyzerDescriptor& descriptor, const AnalyzerPlan& plan, const InputInfo& input);

} // namespace binlab
