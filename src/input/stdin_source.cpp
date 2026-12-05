#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#endif

#include <binlab/input/stdin_source.hpp>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <limits>
#include <string>
#include <system_error>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mutex>
#else
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#endif

#include "input/error_helpers.hpp"

namespace binlab {
namespace {

#ifdef _WIN32
class NativeHandle {
public:
    NativeHandle() = default;
    NativeHandle(const NativeHandle&) = delete;
    NativeHandle& operator=(const NativeHandle&) = delete;
    ~NativeHandle() { reset(); }

    [[nodiscard]] HANDLE get() const noexcept { return handle_; }
    void reset(HANDLE next = nullptr) noexcept {
        if (handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE) {
            CloseHandle(handle_);
        }
        handle_ = next;
    }

private:
    HANDLE handle_{nullptr};
};

Error stdin_error(DWORD code) {
    return detail::input_error(ErrorCode::ReadFailed,
        "Standard input failed: " + std::error_code(static_cast<int>(code), std::system_category()).message());
}
#else
class NativeDescriptor {
public:
    NativeDescriptor() = default;
    NativeDescriptor(const NativeDescriptor&) = delete;
    NativeDescriptor& operator=(const NativeDescriptor&) = delete;
    ~NativeDescriptor() {
        if (descriptor >= 0) {
            ::close(descriptor);
        }
    }

    int descriptor{-1};
};

Error stdin_error(int code) {
    return detail::input_error(ErrorCode::ReadFailed,
        "Standard input failed: " + std::error_code(code, std::generic_category()).message());
}
#endif

} // namespace

struct StdinSource::Impl {
    std::atomic<bool> cancelled{false};
    bool eof{false};
#ifdef _WIN32
    NativeHandle input;
    NativeHandle cancel_event;
    NativeHandle reading_thread;
    std::mutex read_mutex;
    DWORD input_type{FILE_TYPE_UNKNOWN};
    bool is_console{false};
#else
    NativeDescriptor input;
#endif
};

StdinSource::StdinSource(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
StdinSource::~StdinSource() = default;

std::expected<std::unique_ptr<StdinSource>, Error> StdinSource::open() {
    auto impl = std::make_unique<Impl>();
#ifdef _WIN32
    const HANDLE standard_input = GetStdHandle(STD_INPUT_HANDLE);
    if (standard_input == nullptr || standard_input == INVALID_HANDLE_VALUE) {
        return std::unexpected(detail::input_error(ErrorCode::ReadFailed, "Standard input is unavailable"));
    }
    HANDLE duplicate = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), standard_input, GetCurrentProcess(),
                         &duplicate, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
        return std::unexpected(stdin_error(GetLastError()));
    }
    impl->input.reset(duplicate);
    impl->input_type = GetFileType(duplicate);
    if (impl->input_type != FILE_TYPE_DISK && impl->input_type != FILE_TYPE_PIPE &&
        impl->input_type != FILE_TYPE_CHAR) {
        return std::unexpected(detail::input_error(ErrorCode::ReadFailed, "Unsupported standard input handle"));
    }
    DWORD console_mode = 0;
    impl->is_console = GetConsoleMode(duplicate, &console_mode) != FALSE;
    impl->cancel_event.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (impl->cancel_event.get() == nullptr) {
        return std::unexpected(stdin_error(GetLastError()));
    }
#else
    impl->input.descriptor = ::fcntl(STDIN_FILENO, F_DUPFD_CLOEXEC, 0);
    if (impl->input.descriptor < 0) {
        return std::unexpected(stdin_error(errno));
    }
#endif
    return std::unique_ptr<StdinSource>(new StdinSource(std::move(impl)));
}

std::expected<ReadResult, Error> StdinSource::read(std::span<std::byte> buffer) {
    if (impl_->cancelled.load()) {
        return std::unexpected(detail::cancelled_error());
    }
    if (buffer.empty()) {
        return std::unexpected(detail::input_error(ErrorCode::InvalidArgument, "Empty read buffer"));
    }
    if (impl_->eof) {
        return ReadResult{0, true};
    }
#ifdef _WIN32
    DWORD request = static_cast<DWORD>(std::min(buffer.size(),
        static_cast<std::size_t>(std::numeric_limits<DWORD>::max())));
    while (true) {
        if (impl_->cancelled.load()) {
            return std::unexpected(detail::cancelled_error());
        }
        if (impl_->input_type == FILE_TYPE_PIPE) {
            DWORD available = 0;
            if (!PeekNamedPipe(impl_->input.get(), nullptr, 0, nullptr, &available, nullptr)) {
                const auto error = GetLastError();
                if (impl_->cancelled.load()) {
                    return std::unexpected(detail::cancelled_error());
                }
                if (error == ERROR_BROKEN_PIPE || error == ERROR_HANDLE_EOF) {
                    impl_->eof = true;
                    return ReadResult{0, true};
                }
                return std::unexpected(stdin_error(error));
            }
            if (available == 0) {
                if (WaitForSingleObject(impl_->cancel_event.get(), 10) == WAIT_FAILED) {
                    return std::unexpected(stdin_error(GetLastError()));
                }
                continue;
            }
            request = std::min(request, available);
        } else if (impl_->is_console) {
            const HANDLE handles[]{impl_->cancel_event.get(), impl_->input.get()};
            const auto wait_result = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
            if (wait_result == WAIT_OBJECT_0) {
                return std::unexpected(detail::cancelled_error());
            }
            if (wait_result != WAIT_OBJECT_0 + 1) {
                return std::unexpected(stdin_error(GetLastError()));
            }
        }

        // Keep a real thread handle for best-effort interruption of native
        // blocking console/disk reads. Never hold this mutex during ReadFile.
        {
            const std::lock_guard lock(impl_->read_mutex);
            if (impl_->cancelled.load()) {
                return std::unexpected(detail::cancelled_error());
            }
            HANDLE thread_handle = nullptr;
            if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(),
                                 &thread_handle, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
                return std::unexpected(stdin_error(GetLastError()));
            }
            impl_->reading_thread.reset(thread_handle);
        }
        DWORD count = 0;
        BOOL success = FALSE;
        DWORD native_error = ERROR_SUCCESS;
        if (!impl_->cancelled.load()) {
            success = ReadFile(impl_->input.get(), buffer.data(), request, &count, nullptr);
            native_error = success ? ERROR_SUCCESS : GetLastError();
            if (!success && native_error == ERROR_MORE_DATA && count != 0) {
                success = TRUE; // Preserve the prefix of a message-mode pipe.
            }
        }
        {
            const std::lock_guard lock(impl_->read_mutex);
            impl_->reading_thread.reset();
        }
        if (impl_->cancelled.load()) {
            return std::unexpected(detail::cancelled_error());
        }
        if (!success) {
            if (native_error == ERROR_BROKEN_PIPE || native_error == ERROR_HANDLE_EOF) {
                impl_->eof = true;
                return ReadResult{0, true};
            }
            return std::unexpected(stdin_error(native_error));
        }
        impl_->eof = count == 0;
        return ReadResult{static_cast<std::size_t>(count), impl_->eof};
    }
#else
    const auto request = std::min(buffer.size(),
        static_cast<std::size_t>(std::numeric_limits<ssize_t>::max()));
    while (true) {
        if (impl_->cancelled.load()) {
            return std::unexpected(detail::cancelled_error());
        }
        pollfd descriptor{impl_->input.descriptor, POLLIN, 0};
        // Finite readiness wait permits cancellation without another thread,
        // changing descriptor flags or closing a handle in use.
        const int ready = ::poll(&descriptor, 1, 25);
        if (impl_->cancelled.load()) {
            return std::unexpected(detail::cancelled_error());
        }
        if (ready < 0) {
            const int error = errno;
            if (error == EINTR) {
                continue;
            }
            return std::unexpected(stdin_error(error));
        }
        if (ready == 0) {
            continue;
        }
        if ((descriptor.revents & POLLNVAL) != 0) {
            return std::unexpected(stdin_error(EBADF));
        }
        if ((descriptor.revents & POLLERR) != 0) {
            return std::unexpected(stdin_error(EIO));
        }
        if ((descriptor.revents & (POLLIN | POLLHUP)) == 0) {
            continue;
        }
        const auto count = ::read(impl_->input.descriptor, buffer.data(), request);
        const int error = errno;
        if (impl_->cancelled.load()) {
            return std::unexpected(detail::cancelled_error());
        }
        if (count < 0) {
            if (error == EINTR || error == EAGAIN || error == EWOULDBLOCK) {
                continue;
            }
            return std::unexpected(stdin_error(error));
        }
        impl_->eof = count == 0;
        return ReadResult{static_cast<std::size_t>(count), impl_->eof};
    }
#endif
}

SourceInfo StdinSource::info() const { return SourceInfo{"stdin", std::nullopt}; }

void StdinSource::cancel() noexcept {
    impl_->cancelled.store(true);
#ifdef _WIN32
    SetEvent(impl_->cancel_event.get());
    const std::lock_guard lock(impl_->read_mutex);
    if (impl_->reading_thread.get() != nullptr) {
        // Some devices cannot cancel an outstanding operation; the result is
        // still discarded and reported as Cancelled when the read returns.
        CancelSynchronousIo(impl_->reading_thread.get());
    }
#endif
}

} // namespace binlab
