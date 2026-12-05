#pragma once

#include <atomic>
#include <cstddef>
#include <span>
#include <string>
#include <vector>

#include <binlab/input/byte_source.hpp>

namespace binlab {

// Owns its bytes. The span constructor copies; the vector constructor can move.
// No lifetime dependency on the caller's original buffer.
class MemorySource final : public ByteSource {
public:
    explicit MemorySource(std::vector<std::byte> bytes, std::string name = "memory");
    explicit MemorySource(std::span<const std::byte> bytes, std::string name = "memory");

    [[nodiscard]] std::expected<ReadResult, Error> read(std::span<std::byte> buffer) override;
    [[nodiscard]] SourceInfo info() const override;
    void cancel() noexcept override;

private:
    std::vector<std::byte> bytes_;
    std::string name_;
    std::size_t position_{0};
    std::atomic<bool> cancelled_{false};
};

} // namespace binlab
