#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory_resource>
#include <span>
#include <vector>

#include <binlab/input/reader.hpp>

namespace binlab::detail {

// Stateful, single-pass decoder; internal API, independent of concrete sources.
// Holds at most one unfinished encoding unit and one bounded output chunk.
class Decoder {
public:
    Decoder(InputFormat format, std::size_t chunk_size, const DataConsumer& consumer,
            std::pmr::memory_resource* resource);

    [[nodiscard]] std::expected<void, Error> consume(std::span<const std::byte> bytes);
    [[nodiscard]] std::expected<void, Error> finish();
    [[nodiscard]] std::uint64_t decoded_bytes() const noexcept { return decoded_offset_; }

private:
    [[nodiscard]] std::expected<void, Error> consume_hex(unsigned char value, std::uint64_t offset);
    [[nodiscard]] std::expected<void, Error> consume_base64(unsigned char value, std::uint64_t offset);
    [[nodiscard]] std::expected<void, Error> append(std::span<const std::byte> bytes, SourceRange range);
    [[nodiscard]] std::expected<void, Error> flush();

    InputFormat format_;
    std::size_t chunk_size_;
    const DataConsumer& consumer_;
    std::uint64_t raw_offset_{0};
    std::uint64_t decoded_offset_{0};
    std::array<unsigned char, 4> pending_{};
    std::array<std::uint64_t, 4> positions_{};
    std::size_t pending_size_{0};
    bool padded_{false};
    std::pmr::vector<std::byte> output_;
    SourceRange output_range_;
};

} // namespace binlab::detail
