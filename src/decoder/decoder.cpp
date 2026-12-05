#include "decoder/decoder.hpp"

#include <limits>
#include <optional>
#include <string>
#include <utility>

#include "input/error_helpers.hpp"

namespace binlab::detail {
namespace {

bool is_space(unsigned char value) noexcept {
    return value == ' ' || value == '\t' || value == '\r' || value == '\n';
}

std::optional<unsigned char> hex_digit(unsigned char value) noexcept {
    if (value >= '0' && value <= '9') {
        return static_cast<unsigned char>(value - '0');
    }
    if (value >= 'a' && value <= 'f') {
        return static_cast<unsigned char>(value - 'a' + 10);
    }
    if (value >= 'A' && value <= 'F') {
        return static_cast<unsigned char>(value - 'A' + 10);
    }
    return std::nullopt;
}

std::optional<unsigned char> base64_digit(unsigned char value) noexcept {
    if (value >= 'A' && value <= 'Z') {
        return static_cast<unsigned char>(value - 'A');
    }
    if (value >= 'a' && value <= 'z') {
        return static_cast<unsigned char>(value - 'a' + 26);
    }
    if (value >= '0' && value <= '9') {
        return static_cast<unsigned char>(value - '0' + 52);
    }
    if (value == '+') {
        return 62;
    }
    if (value == '/') {
        return 63;
    }
    if (value == '=') {
        return 64; // Internal padding marker, not an alphabet symbol.
    }
    return std::nullopt;
}

Error decode_error(std::string message, std::uint64_t offset) {
    return Error{ErrorCode::DecodeFailed, std::move(message), "decoder", std::nullopt,
                 ErrorOffset{OffsetKind::RawSource, offset}};
}

} // namespace

Decoder::Decoder(InputFormat format, std::size_t chunk_size, const DataConsumer& consumer,
                 std::pmr::memory_resource* resource)
    : format_(format), chunk_size_(chunk_size), consumer_(consumer), output_(resource) {
    if (format != InputFormat::Binary) {
        output_.reserve(chunk_size);
    }
}

std::expected<void, Error> Decoder::consume(std::span<const std::byte> bytes) {
    if (bytes.size() > std::numeric_limits<std::uint64_t>::max() - raw_offset_) {
        return std::unexpected(input_error(ErrorCode::ReadFailed, "Raw stream offset overflow"));
    }
    const auto begin = raw_offset_;
    raw_offset_ += static_cast<std::uint64_t>(bytes.size());
    if (format_ == InputFormat::Binary) {
        if (bytes.empty()) {
            return {};
        }
        if (bytes.size() > std::numeric_limits<std::uint64_t>::max() - decoded_offset_) {
            return std::unexpected(input_error(ErrorCode::ReadFailed, "Decoded stream offset overflow"));
        }
        const auto result = consumer_(DataEvent{bytes, decoded_offset_, {begin, raw_offset_}});
        if (!result) {
            return result;
        }
        decoded_offset_ += static_cast<std::uint64_t>(bytes.size());
        return {};
    }
    std::uint64_t offset = begin;
    for (const auto byte : bytes) {
        const auto value = std::to_integer<unsigned char>(byte);
        if (!is_space(value)) {
            const auto result = format_ == InputFormat::Hex
                ? consume_hex(value, offset) : consume_base64(value, offset);
            if (!result) {
                return result;
            }
        }
        ++offset;
    }
    return flush();
}

std::expected<void, Error> Decoder::consume_hex(unsigned char value, std::uint64_t offset) {
    const auto digit = hex_digit(value);
    if (!digit) {
        return std::unexpected(decode_error("Invalid Hex character", offset));
    }
    if (pending_size_ == 0) {
        pending_[0] = *digit;
        positions_[0] = offset;
        pending_size_ = 1;
        return {};
    }
    const std::array byte{std::byte{static_cast<unsigned char>((pending_[0] << 4) | *digit)}};
    pending_size_ = 0;
    return append(byte, {positions_[0], offset + 1});
}

std::expected<void, Error> Decoder::consume_base64(unsigned char value, std::uint64_t offset) {
    if (padded_) {
        return std::unexpected(decode_error("Data after Base64 padding", offset));
    }
    const auto digit = base64_digit(value);
    if (!digit) {
        return std::unexpected(decode_error("Invalid Base64 character", offset));
    }
    if ((*digit == 64 && pending_size_ < 2) ||
        (*digit != 64 && pending_size_ == 3 && pending_[2] == 64)) {
        return std::unexpected(decode_error("Invalid Base64 padding position", offset));
    }
    pending_[pending_size_] = *digit;
    positions_[pending_size_] = offset;
    ++pending_size_;
    if (pending_size_ != 4) {
        return {};
    }
    // Strict canonical padding: unused bits must be zero. No padding repair,
    // URL-safe alphabet, token extraction or skipping invalid characters.
    if (pending_[2] == 64 && (pending_[1] & 15U) != 0) {
        return std::unexpected(decode_error("Non-zero Base64 padding bits", positions_[1]));
    }
    if (pending_[2] != 64 && pending_[3] == 64 && (pending_[2] & 3U) != 0) {
        return std::unexpected(decode_error("Non-zero Base64 padding bits", positions_[2]));
    }
    std::array<std::byte, 3> decoded{};
    decoded[0] = std::byte{static_cast<unsigned char>((pending_[0] << 2) | (pending_[1] >> 4))};
    std::size_t count = 1;
    if (pending_[2] != 64) {
        decoded[1] = std::byte{static_cast<unsigned char>(((pending_[1] & 15U) << 4) | (pending_[2] >> 2))};
        count = 2;
        if (pending_[3] != 64) {
            decoded[2] = std::byte{static_cast<unsigned char>(((pending_[2] & 3U) << 6) | pending_[3])};
            count = 3;
        }
    }
    padded_ = count != 3;
    pending_size_ = 0;
    return append(std::span<const std::byte>(decoded.data(), count), {positions_[0], offset + 1});
}

std::expected<void, Error> Decoder::append(std::span<const std::byte> bytes, SourceRange range) {
    for (const auto byte : bytes) {
        if (output_.empty()) {
            output_range_ = range;
        } else {
            output_range_.end = range.end;
        }
        output_.push_back(byte);
        if (output_.size() == chunk_size_) {
            const auto result = flush();
            if (!result) {
                return result;
            }
        }
    }
    return {};
}

std::expected<void, Error> Decoder::flush() {
    if (output_.empty()) {
        return {};
    }
    if (output_.size() > std::numeric_limits<std::uint64_t>::max() - decoded_offset_) {
        return std::unexpected(input_error(ErrorCode::ReadFailed, "Decoded stream offset overflow"));
    }
    const auto result = consumer_(DataEvent{output_, decoded_offset_, output_range_});
    if (!result) {
        return result;
    }
    decoded_offset_ += static_cast<std::uint64_t>(output_.size());
    output_.clear();
    return {};
}

std::expected<void, Error> Decoder::finish() {
    if (pending_size_ != 0) {
        return std::unexpected(decode_error(
            format_ == InputFormat::Hex ? "Incomplete Hex byte at EOF" : "Incomplete Base64 unit at EOF",
            raw_offset_));
    }
    return flush();
}

} // namespace binlab::detail
