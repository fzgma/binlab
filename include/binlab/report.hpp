#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include <binlab/error.hpp>
#include <binlab/input/types.hpp>

namespace binlab {

// No null/missing alternative. Formal results require finite floating values;
// future receiving boundaries must reject NaN/Infinity without substitution.
using MetricValue = std::variant<bool, std::int64_t, std::uint64_t, double, std::string>;

enum class ResultValueType { Boolean, Integer, UnsignedInteger, FloatingPoint, String };

// nullopt for a variant made valueless by a throwing client-side emplace.
[[nodiscard]] std::optional<ResultValueType> value_type(const MetricValue& value) noexcept;

struct ResultMetric {
    std::string id; // Non-empty, case-sensitive, unique among analyzer metrics.
    std::string name;
    MetricValue value;
    std::optional<std::string> unit;
};

struct ResultColumn {
    std::string id; // Non-empty, case-sensitive, unique within its table.
    std::string name;
    ResultValueType type{ResultValueType::String};
    std::optional<std::string> unit;
};

struct ResultRow {
    std::vector<MetricValue> values;
};

// Schema only: does not accumulate a potentially unbounded table in memory.
// IDs must be non-empty and case-sensitive. Metric and table IDs have separate
// namespaces within an analyzer; column IDs are unique within a table. IDs are
// stable and independent of display names, which may repeat. Future writers
// must validate these schema-level constraints.
struct ResultTableDescriptor {
    std::string id;
    std::string name;
    std::vector<ResultColumn> columns;
    // Actual output row count (not the count before truncation).
    std::optional<std::uint64_t> total_rows; // nullopt unknown, 0 known empty.
};

// Rows are transport values. Validate against the descriptor before accepting
// them: equal cell/column counts, exact types and finite floats. No coercion.
[[nodiscard]] std::expected<void, Error> validate_result_row(
    const ResultTableDescriptor& table, const ResultRow& row);

// Analyzer result status only; not a TaskStatus or an execution state machine.
// Confirmed result vocabulary, independent of future TaskStatus decisions.
enum class AnalysisStatus { Success, Partial, Failed, Skipped, Cancelled };

// CompletedWithErrors remains undecided: Completed + has_analyzer_errors
// expresses isolated analyzer failures without freezing another task status.
enum class TaskStatus { Created, Preparing, Running, Finalizing, Completed, Failed, Cancelled };
enum class AnalyzerPhase { Pending, Initializing, Running, Finalizing, Finished };

struct AnalyzerProgress {
    std::string id;
    AnalyzerPhase phase{AnalyzerPhase::Pending};
    // Fully acknowledged events. A failed event's internal prefix is unknown
    // to the coordinator and is not added to this counter.
    std::uint64_t processed_bytes{0};
    std::optional<AnalysisStatus> result_status;
};

struct TaskSnapshot {
    TaskStatus status{TaskStatus::Created};
    SourceInfo source;
    std::uint64_t raw_bytes{0};
    std::uint64_t decoded_bytes{0};
    // Accepted by the dispatcher, not a sum over analyzers or a claim that
    // every worker has processed these bytes. See per-analyzer progress.
    std::uint64_t dispatched_bytes{0};
    std::vector<AnalyzerProgress> analyzers;
};

struct AnalyzerSummary {
    std::string id;
    std::string name;
    AnalysisStatus status{AnalysisStatus::Skipped};
    std::uint64_t processed_bytes{0};
    std::optional<Error> error;
};

struct TaskReport {
    TaskStatus status{TaskStatus::Created};
    SourceInfo source;
    InputFormat format{InputFormat::Binary};
    std::uint64_t raw_bytes{0};
    std::uint64_t decoded_bytes{0};
    bool has_analyzer_errors{false};
    // Temporary committed segments exist inside the live task. This does not
    // mean a final user-visible JSON file has been exported.
    bool results_available{false};
    std::optional<Error> error;
    std::vector<AnalyzerSummary> analyzers;
    std::vector<Diagnostic> diagnostics;
    std::uint64_t dropped_diagnostics{0};
};

} // namespace binlab
