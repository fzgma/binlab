#include <binlab/input/memory_source.hpp>

#include <algorithm>
#include <cstdint>
#include <utility>

#include "input/error_helpers.hpp"

namespace binlab {

MemorySource::MemorySource(std::vector<std::byte> bytes, std::string name)
    : bytes_(std::move(bytes)), name_(std::move(name)) {}

MemorySource::MemorySource(std::span<const std::byte> bytes, std::string name)
    : bytes_(bytes.begin(), bytes.end()), name_(std::move(name)) {}

std::expected<ReadResult, Error> MemorySource::read(std::span<std::byte> buffer) {
    if (cancelled_.load()) {
        return std::unexpected(detail::cancelled_error());
    }
    if (buffer.empty()) {
        return std::unexpected(detail::input_error(ErrorCode::InvalidArgument, "Empty read buffer"));
    }
    const auto count = std::min(buffer.size(), bytes_.size() - position_);
    if (count != 0) {
        std::copy_n(bytes_.data() + position_, count, buffer.data());
    }
    position_ += count;
    if (cancelled_.load()) {
        return std::unexpected(detail::cancelled_error());
    }
    return ReadResult{count, position_ == bytes_.size()};
}

SourceInfo MemorySource::info() const {
    return SourceInfo{name_, static_cast<std::uint64_t>(bytes_.size())};
}

void MemorySource::cancel() noexcept { cancelled_.store(true); }

} // namespace binlab
