#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <binlab/config.hpp>
#include <binlab/input/byte_source.hpp>

namespace binlab {

struct InputSpec {
    std::unique_ptr<ByteSource> source;
    InputFormat format{InputFormat::Binary};
};

struct AnalyzerSelection {
    std::string id;
    ConfigValue::Table parameters;
};

// Initial, adjustable implementation defaults, not protocol limits. No shared
// global pool/budget. Limits include queued/in-flight payload as documented.
struct RuntimeOptions {
    std::optional<std::uint64_t> memory_limit;
    // Fixed percentage of available RAM sampled once during preparation.
    // Mutually exclusive with memory_limit; nullopt for both selects auto.
    std::optional<unsigned> memory_percent;
    std::optional<std::size_t> workers;
    std::size_t chunk_bytes{64 * 1024};
    std::size_t analyzer_queue_bytes{4 * 1024 * 1024};
    std::size_t analyzer_queue_events{64};
    std::size_t shared_input_bytes{16 * 1024 * 1024};
    std::size_t scheduling_quantum{4};
    std::size_t result_queue_bytes{1024 * 1024};
    std::size_t result_queue_commands{32};
    std::size_t serialization_block_bytes{64 * 1024};
    std::size_t max_result_record_bytes{1024 * 1024};
    std::size_t max_table_columns{1024};
    std::size_t max_identifier_bytes{256};
    std::size_t max_analyzers{256};
    std::size_t max_diagnostics{256};
    std::size_t max_diagnostic_message_bytes{4096};
    std::optional<std::filesystem::path> temporary_directory;
};

// Low-level effective request. Configuration/BinLab expand TOML and feature
// sets into this representation. A task takes ownership of the source.
struct AnalysisRequest {
    InputSpec input;
    std::vector<AnalyzerSelection> analyses;
    RuntimeOptions runtime;
};

} // namespace binlab
