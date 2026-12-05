#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>

namespace binlab {

// Binary preserves every byte, including 0x0A. Hex/Base64 decoders
// ignore only ASCII space, Tab, CR and LF; none of these imply record boundaries.
enum class InputFormat { Binary, Hex, Base64 };

struct SourceInfo {
    std::string name; // Display label, not necessarily a filesystem path.
    std::optional<std::uint64_t> size_bytes; // Raw size; nullopt means unknown.
    // File sources expose a resolved identity so output cannot replace input.
    // Custom sources wrapping files should supply this too; name is only a label.
    std::optional<std::filesystem::path> file_path{};
};

// Half-open raw source byte range [begin, end), at chunk granularity.
// Hex/Base64 ranges do not provide a per-decoded-byte SourceMap.
// Covers the full encoding units contributing to this event (including Base64
// padding), possibly including whitespace between them. Carried units may start
// in a previous read. Adjacent ranges need not be contiguous or disjoint.
struct SourceRange {
    std::uint64_t begin{0};
    std::uint64_t end{0};

    [[nodiscard]] constexpr bool is_valid() const noexcept { return begin <= end; }
    // Invalid ranges have no size; subtraction never wraps.
    [[nodiscard]] constexpr std::optional<std::uint64_t> size() const noexcept {
        if (!is_valid()) {
            return std::nullopt;
        }
        return end - begin;
    }
};

// Describes a successful read, not a read error. Reads return
// expected<ReadResult, Error>; bytes_read must fit the supplied buffer.
// eof is independent of bytes_read (a final non-empty read can also reach EOF).
// Consumers retry zero-byte non-EOF reads, checking cancellation before retry.
// On EOF, process any returned bytes, then stop reading. Zero cumulative raw
// bytes is EmptyInput; whitespace-only Hex/Base64 also yields EmptyInput after
// valid decoding.
struct ReadResult {
    std::size_t bytes_read{0};
    bool eof{false};
};

struct DataEvent {
    // Borrowed view. Valid only during the synchronous consumer callback.
    // Copying DataEvent does NOT extend the buffer lifetime. Retention requires
    // copying the bytes into owned storage; future async queues must own buffers.
    std::span<const std::byte> bytes;
    // Continuous decoded stream offset, NOT a raw input offset.
    std::uint64_t stream_offset{0};
    SourceRange source_range;
    // First release is single-pass; no pass_index or seek/reopen API.
};

} // namespace binlab
