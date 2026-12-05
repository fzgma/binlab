#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <memory_resource>

#include <binlab/input/byte_source.hpp>

namespace binlab {

struct InputReadSummary {
    SourceInfo source;
    InputFormat format{InputFormat::Binary};
    std::uint64_t raw_bytes{0};
    std::uint64_t decoded_bytes{0};
};

struct InputReadProgress {
    std::uint64_t raw_bytes{0};
    std::uint64_t decoded_bytes{0};
};

using DataConsumer = std::function<std::expected<void, Error>(const DataEvent&)>;

// Single-use, synchronous input chain. Takes exclusive source ownership and
// delivers borrowed events on the calling thread. No Analyzer/task dependency.
// DataConsumer errors stop reading immediately; unexpected exceptions propagate.
// Events delivered before a later error are a valid prefix, not final results.
class InputReader {
public:
    explicit InputReader(std::unique_ptr<ByteSource> source, InputFormat format,
                         std::size_t chunk_size = 64 * 1024,
                         std::pmr::memory_resource* resource = std::pmr::get_default_resource());

    // Not safe to call concurrently/reentrantly. A failed attempt also consumes
    // this reader. Source, consumer and resource must be non-null; chunk_size > 0.
    // The resource must outlive read(). Both input and decoded buffers use it.
    [[nodiscard]] std::expected<InputReadSummary, Error> read(const DataConsumer& consumer);
    // Thread-safe, idempotent; reader must remain alive until read/cancel return.
    void cancel() noexcept;
    // Approximate concurrent counters; totals are authoritative in read().
    [[nodiscard]] InputReadProgress progress() const noexcept;

private:
    std::unique_ptr<ByteSource> source_;
    InputFormat format_;
    std::size_t chunk_size_;
    std::pmr::memory_resource* resource_;
    std::atomic<bool> cancelled_{false};
    bool used_{false};
    std::atomic<std::uint64_t> raw_bytes_{0};
    std::atomic<std::uint64_t> decoded_bytes_{0};
};

} // namespace binlab
