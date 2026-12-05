#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include <binlab/error.hpp>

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

} // namespace binlab
