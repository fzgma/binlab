#pragma once

#include <memory>

#include <binlab/input/byte_source.hpp>

namespace binlab {

// Duplicates the native stdin handle/descriptor; does not close process stdin.
// Do not read stdin through other APIs while this source is active. Source
// destruction must not overlap read/cancel. Redirected bytes bypass text mode.
class StdinSource final : public ByteSource {
public:
    [[nodiscard]] static std::expected<std::unique_ptr<StdinSource>, Error> open();
    ~StdinSource() override;

    [[nodiscard]] std::expected<ReadResult, Error> read(std::span<std::byte> buffer) override;
    [[nodiscard]] SourceInfo info() const override;
    void cancel() noexcept override;

private:
    struct Impl;
    explicit StdinSource(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

} // namespace binlab
