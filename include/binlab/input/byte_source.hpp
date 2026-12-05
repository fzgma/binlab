#pragma once

#include <expected>
#include <span>

#include <binlab/error.hpp>
#include <binlab/input/types.hpp>

namespace binlab {

// Confirmed direction: architecture 12.4, with expected<ReadResult, Error> read,
// info() and cancel(). Core takes ownership. First release has file, memory and
// stdin sources, with no network support.
// cancel() is idempotent, noexcept, callable from another thread and should
// unblock read where possible. Reads after cancellation return Cancelled.
// Concurrent read/read is not required to be supported.
class ByteSource {
public:
    virtual ~ByteSource() = default;

    // A non-empty destination is required. Zero bytes without EOF is transient;
    // callers retry after checking cancellation. EOF may accompany final data.
    [[nodiscard]] virtual std::expected<ReadResult, Error> read(
        std::span<std::byte> buffer) = 0;
    [[nodiscard]] virtual SourceInfo info() const = 0;
    virtual void cancel() noexcept = 0;
};

} // namespace binlab
