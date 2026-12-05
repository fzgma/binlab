#pragma once

#include <expected>
#include <memory>

#include <binlab/request.hpp>
#include <binlab/task.hpp>
#include "analyzer/registry.hpp"
#include "memory/system_memory.hpp"

namespace binlab::detail {

// Internal construction seam for the built-in catalog and later Engine tests.
// Registry must be sealed. It is not an external plugin-registration API.
class TaskBuilder {
public:
    [[nodiscard]] static std::expected<AnalysisTask, Error> create(
        AnalysisRequest request, std::shared_ptr<const AnalyzerRegistry> registry,
        std::shared_ptr<const SystemMemoryProvider> memory_provider = {});
};

} // namespace binlab::detail
