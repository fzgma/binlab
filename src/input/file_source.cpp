#include <binlab/input/file_source.hpp>

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <system_error>
#include <utility>

#include "input/error_helpers.hpp"

namespace binlab {
namespace {

struct CloseFile {
    void operator()(std::FILE* file) const noexcept { std::fclose(file); }
};
using FileHandle = std::unique_ptr<std::FILE, CloseFile>;

Error open_error(const std::error_code& error) {
    auto code = ErrorCode::ReadFailed;
    if (error == std::errc::no_such_file_or_directory || error == std::errc::not_a_directory) {
        code = ErrorCode::FileNotFound;
    } else if (error == std::errc::permission_denied || error == std::errc::operation_not_permitted) {
        code = ErrorCode::FileAccessDenied;
    }
    return detail::input_error(code, "无法打开输入文件：" + error.message());
}

} // namespace

struct FileSource::Impl {
    FileHandle file;
    SourceInfo info;
    std::atomic<bool> cancelled{false};
    bool eof{false};
};

FileSource::FileSource(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
FileSource::~FileSource() = default;

std::expected<std::unique_ptr<FileSource>, Error> FileSource::open(const std::filesystem::path& path) {
    std::error_code status_error;
    const auto status = std::filesystem::status(path, status_error);
    if (status_error) {
        return std::unexpected(open_error(status_error));
    }
    if (!std::filesystem::exists(status)) {
        return std::unexpected(detail::input_error(ErrorCode::FileNotFound, "输入文件不存在"));
    }
    if (!std::filesystem::is_regular_file(status)) {
        return std::unexpected(detail::input_error(ErrorCode::InvalidArgument, "输入路径不是普通文件"));
    }

    errno = 0;
#ifdef _WIN32
    FileHandle file{_wfopen(path.c_str(), L"rb")};
#else
    FileHandle file{std::fopen(path.c_str(), "rb")};
#endif
    if (!file) {
        return std::unexpected(open_error(std::error_code(errno, std::generic_category())));
    }
    auto impl = std::make_unique<Impl>();
    impl->file = std::move(file);
    std::error_code identity_error;
    impl->info.file_path = std::filesystem::canonical(path, identity_error);
    if (identity_error) { return std::unexpected(open_error(identity_error)); }
    const auto utf8_name = path.u8string();
    impl->info.name.assign(reinterpret_cast<const char*>(utf8_name.data()), utf8_name.size());
    std::error_code size_error;
    const auto size = std::filesystem::file_size(path, size_error);
    if (!size_error && size <= std::numeric_limits<std::uint64_t>::max()) {
        impl->info.size_bytes = static_cast<std::uint64_t>(size);
    }
    return std::unique_ptr<FileSource>(new FileSource(std::move(impl)));
}

std::expected<ReadResult, Error> FileSource::read(std::span<std::byte> buffer) {
    if (impl_->cancelled.load()) {
        return std::unexpected(detail::cancelled_error());
    }
    if (buffer.empty()) {
        return std::unexpected(detail::input_error(ErrorCode::InvalidArgument, "读取缓冲区为空"));
    }
    if (impl_->eof) {
        return ReadResult{0, true};
    }
    errno = 0;
    const auto count = std::fread(buffer.data(), 1, buffer.size(), impl_->file.get());
    const int read_errno = errno;
    if (impl_->cancelled.load()) {
        return std::unexpected(detail::cancelled_error());
    }
    if (std::ferror(impl_->file.get()) != 0) {
        return std::unexpected(detail::input_error(ErrorCode::ReadFailed,
            "读取文件失败：" + std::error_code(read_errno, std::generic_category()).message()));
    }
    impl_->eof = std::feof(impl_->file.get()) != 0;
    return ReadResult{count, impl_->eof};
}

SourceInfo FileSource::info() const { return impl_->info; }
void FileSource::cancel() noexcept { impl_->cancelled.store(true); }

} // namespace binlab
