#pragma once
#include <expected>
#include <binlab/error.hpp>
#include "analyzer/registry.hpp"

namespace binlab {
// Populates a fresh internal catalog; no shared analyzer instances.
[[nodiscard]] std::expected<void, Error> register_builtin_analyzers(AnalyzerRegistry& registry);
}
