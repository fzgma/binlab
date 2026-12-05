#include "analyzer/context.hpp"
#include "analyzer/registry.hpp"
#include "analyzer/types.hpp"

#include <utility>

namespace binlab {
namespace {

Error analyzer_error(ErrorCode code, std::string message, std::string id) {
    return Error{code, std::move(message), "analyzer", std::move(id), std::nullopt};
}

} // namespace

std::expected<void, Error> validate_analyzer_plan(
    const AnalyzerDescriptor& descriptor, const AnalyzerPlan& plan, const InputInfo& input) {
    if (descriptor.id.empty()) {
        return std::unexpected(analyzer_error(ErrorCode::InvalidArgument, "Empty analyzer ID", descriptor.id));
    }
    if (plan.execution_mode != AnalyzerExecutionMode::Inline &&
        plan.execution_mode != AnalyzerExecutionMode::WorkerPool) {
        return std::unexpected(analyzer_error(ErrorCode::InvalidConfiguration, "Invalid execution mode", descriptor.id));
    }
    if (plan.required_passes == 0) {
        return std::unexpected(analyzer_error(ErrorCode::InvalidConfiguration, "Zero analysis passes", descriptor.id));
    }
    if (plan.required_passes != 1) {
        return std::unexpected(analyzer_error(ErrorCode::UnsupportedOperation, "First release is single-pass", descriptor.id));
    }
    if (descriptor.requirements.requires_known_decoded_size && !input.decoded_size) {
        return std::unexpected(analyzer_error(ErrorCode::UnsupportedOperation, "Decoded input size is required", descriptor.id));
    }
    return {};
}

AnalyzerContext::AnalyzerContext(AnalyzerMemoryContext& memory, CancellationToken cancellation,
    const InputInfo& input, DiagnosticReporter& diagnostics)
    : memory_(memory), cancellation_(cancellation), input_(input), diagnostics_(diagnostics) {}

AnalyzerMemoryContext& AnalyzerContext::memory() noexcept { return memory_; }
CancellationToken AnalyzerContext::cancellation() const noexcept { return cancellation_; }
const InputInfo& AnalyzerContext::input_info() const noexcept { return input_; }

void AnalyzerContext::report_diagnostic(Diagnostic diagnostic) {
    diagnostic.analyzer_id = memory_.analyzer_id();
    diagnostics_.report(std::move(diagnostic));
}

std::expected<void, Error> AnalyzerRegistry::add(AnalyzerDescriptor descriptor, AnalyzerFactory factory) {
    const std::lock_guard lock(mutex_);
    if (sealed_) {
        return std::unexpected(analyzer_error(ErrorCode::InvalidConfiguration, "Registry is sealed", descriptor.id));
    }
    if (descriptor.id.empty() || !factory) {
        return std::unexpected(analyzer_error(ErrorCode::InvalidArgument, "Descriptor ID and factory are required", descriptor.id));
    }
    if (entries_.contains(descriptor.id)) {
        return std::unexpected(analyzer_error(ErrorCode::InvalidArgument, "Duplicate analyzer ID", descriptor.id));
    }
    const auto id = descriptor.id;
    entries_.emplace(id, Entry{std::move(descriptor), std::move(factory)});
    return {};
}

void AnalyzerRegistry::seal() {
    const std::lock_guard lock(mutex_);
    sealed_ = true;
}

std::vector<AnalyzerDescriptor> AnalyzerRegistry::descriptors() const {
    const std::lock_guard lock(mutex_);
    std::vector<AnalyzerDescriptor> result;
    result.reserve(entries_.size());
    for (const auto& [id, entry] : entries_) {
        static_cast<void>(id);
        result.push_back(entry.descriptor);
    }
    return result;
}

std::optional<AnalyzerDescriptor> AnalyzerRegistry::find(std::string_view id) const {
    const std::lock_guard lock(mutex_);
    const auto found = entries_.find(id);
    return found == entries_.end() ? std::nullopt : std::optional(found->second.descriptor);
}

std::expected<std::unique_ptr<Analyzer>, Error> AnalyzerRegistry::create(std::string_view id) const {
    AnalyzerFactory factory;
    {
        const std::lock_guard lock(mutex_);
        if (!sealed_) {
            return std::unexpected(analyzer_error(ErrorCode::InvalidConfiguration, "Seal registry before instance creation", std::string(id)));
        }
        const auto found = entries_.find(id);
        if (found == entries_.end()) {
            return std::unexpected(analyzer_error(ErrorCode::InvalidArgument, "Unknown analyzer ID", std::string(id)));
        }
        factory = found->second.factory;
    }
    auto instance = factory(); // Never call user factory under a registry lock.
    if (instance && !*instance) {
        return std::unexpected(analyzer_error(ErrorCode::InternalError, "Analyzer factory returned null", std::string(id)));
    }
    return instance;
}

} // namespace binlab
