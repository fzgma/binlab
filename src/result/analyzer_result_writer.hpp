#pragma once

#include <expected>
#include <span>

#include <binlab/error.hpp>
#include <binlab/report.hpp>

namespace binlab {

// Finalize-only dependency. Transaction control remains an Engine capability;
// an analyzer receives only this restricted interface.
class AnalyzerResultWriter {
public:
    virtual ~AnalyzerResultWriter() = default;
    [[nodiscard]] virtual std::expected<void, Error> write_metric(const ResultMetric& metric) = 0;
    [[nodiscard]] virtual std::expected<void, Error> begin_table(const ResultTableDescriptor& table) = 0;
    [[nodiscard]] virtual std::expected<void, Error> write_rows(std::span<const ResultRow> rows) = 0;
    [[nodiscard]] virtual std::expected<void, Error> end_table() = 0;
};

} // namespace binlab
