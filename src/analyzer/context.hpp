#pragma once

#include <stop_token>

#include <binlab/error.hpp>
#include "analyzer/types.hpp"
#include "memory/memory.hpp"

namespace binlab {

using CancellationToken = std::stop_token;

class DiagnosticReporter {
public:
    virtual ~DiagnosticReporter() = default;
    virtual void report(Diagnostic diagnostic) = 0;
};

// Borrowed task-local services. All referenced services must outlive the context.
// No access to Reader, scheduler, other analyzers or result commit/abort.
class AnalyzerContext {
public:
    AnalyzerContext(AnalyzerMemoryContext& memory, CancellationToken cancellation,
                    const InputInfo& input, DiagnosticReporter& diagnostics);

    [[nodiscard]] AnalyzerMemoryContext& memory() noexcept;
    [[nodiscard]] CancellationToken cancellation() const noexcept;
    [[nodiscard]] const InputInfo& input_info() const noexcept;
    // Binds identity to this analyzer, independent of supplied diagnostic text.
    void report_diagnostic(Diagnostic diagnostic);

private:
    AnalyzerMemoryContext& memory_;
    CancellationToken cancellation_;
    const InputInfo& input_;
    DiagnosticReporter& diagnostics_;
};

} // namespace binlab
