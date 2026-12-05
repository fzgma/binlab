#pragma once

#include <filesystem>
#include <memory>

#include <binlab/input/byte_source.hpp>

namespace binlab {

// Read-only regular file source. No mappings or whole-file buffering.
class FileSource final : public ByteSource {
public:
    [[nodiscard]] static std::expected<std::unique_ptr<FileSource>, Error> open(
        const std::filesystem::path& path);
    ~FileSource() override;

    [[nodiscard]] std::expected<ReadResult, Error> read(std::span<std::byte> buffer) override;
    [[nodiscard]] SourceInfo info() const override;
    // Best effort: disk I/O already in progress may return before cancellation.
    void cancel() noexcept override;

private:
    struct Impl;
    explicit FileSource(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

} // namespace binlab
