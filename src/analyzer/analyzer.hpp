#pragma once

#include <expected>

#include <binlab/error.hpp>
#include <binlab/input/types.hpp>
#include "analyzer/context.hpp"
#include "analyzer/types.hpp"
#include "result/analyzer_result_writer.hpp"

namespace binlab {

// One instance per task. Engine must serialize lifecycle calls; analyzers do not
// start threads. plan() must not read input/allocate large runtime state.
class Analyzer {
public:
    Analyzer() = default;
    virtual ~Analyzer() = default;
    Analyzer(const Analyzer&) = delete;
    Analyzer& operator=(const Analyzer&) = delete;

    [[nodiscard]] virtual std::expected<AnalyzerPlan, Error> plan(
        const AnalyzerConfig& config, const InputInfo& input) const = 0;
    [[nodiscard]] virtual std::expected<void, Error> initialize(
        const AnalyzerConfig& config, AnalyzerContext& context) = 0;
    [[nodiscard]] virtual std::expected<void, Error> consume(
        const DataEvent& event, AnalyzerContext& context) = 0;
    [[nodiscard]] virtual bool can_finalize_partial() const noexcept { return false; }
    [[nodiscard]] virtual std::expected<void, Error> finalize(
        FinalizeReason reason, AnalyzerResultWriter& writer, AnalyzerContext& context) = 0;
};

} // namespace binlab
