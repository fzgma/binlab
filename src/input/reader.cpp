#include <binlab/input/reader.hpp>

#include <limits>
#include <new>
#include <optional>
#include <utility>
#include <vector>

#include "decoder/decoder.hpp"
#include "input/error_helpers.hpp"
#include "memory/memory.hpp"

namespace binlab {

InputReader::InputReader(std::unique_ptr<ByteSource> source, InputFormat format, std::size_t chunk_size,
                         std::pmr::memory_resource* resource)
    : source_(std::move(source)), format_(format), chunk_size_(chunk_size), resource_(resource) {}

std::expected<InputReadSummary, Error> InputReader::read(const DataConsumer& consumer) {
    if (cancelled_.load()) {
        return std::unexpected(detail::cancelled_error());
    }
    if (used_) {
        return std::unexpected(detail::input_error(ErrorCode::InvalidArgument, "InputReader is single-use"));
    }
    used_ = true;
    if (!source_ || !consumer || !resource_ || chunk_size_ == 0) {
        return std::unexpected(detail::input_error(ErrorCode::InvalidArgument,
            "InputReader requires a source, consumer, resource and non-zero chunk size"));
    }
    if (format_ != InputFormat::Binary && format_ != InputFormat::Hex && format_ != InputFormat::Base64) {
        return std::unexpected(detail::input_error(ErrorCode::InvalidArgument, "Unknown input format"));
    }

    InputReadSummary summary{source_->info(), format_, 0, 0};
    const DataConsumer deliver = [this, &consumer](const DataEvent& event) -> std::expected<void, Error> {
        if (cancelled_.load()) {
            return std::unexpected(detail::cancelled_error());
        }
        const auto result = consumer(event);
        if (cancelled_.load()) {
            return std::unexpected(detail::cancelled_error());
        }
        return result;
    };
    // Only catch allocation failures during buffer setup. Exceptions from the
    // consumer remain unexpected and must reach the future Engine boundary.
    std::pmr::vector<std::byte> buffer(resource_);
    std::optional<detail::Decoder> decoder;
    try {
        buffer.resize(chunk_size_);
        decoder.emplace(format_, chunk_size_, deliver, resource_);
    } catch (const MemoryAllocationError& failure) {
        return std::unexpected(failure.error());
    } catch (const std::bad_alloc&) {
        return std::unexpected(detail::input_error(ErrorCode::ResourceExhausted,
            "Cannot allocate input buffers"));
    }
    while (true) {
        if (cancelled_.load()) {
            return std::unexpected(detail::cancelled_error());
        }
        const auto result = source_->read(buffer);
        if (cancelled_.load()) {
            return std::unexpected(detail::cancelled_error());
        }
        if (!result) {
            return std::unexpected(result.error());
        }
        if (result->bytes_read > buffer.size()) {
            return std::unexpected(detail::input_error(ErrorCode::InternalError,
                "ByteSource reported more bytes than the supplied buffer"));
        }
        if (result->bytes_read > std::numeric_limits<std::uint64_t>::max() - summary.raw_bytes) {
            return std::unexpected(detail::input_error(ErrorCode::ReadFailed, "Raw stream offset overflow"));
        }
        summary.raw_bytes += static_cast<std::uint64_t>(result->bytes_read);
        if (result->bytes_read != 0) {
            const auto decoded = decoder->consume(std::span<const std::byte>(buffer.data(), result->bytes_read));
            if (cancelled_.load()) {
                return std::unexpected(detail::cancelled_error());
            }
            if (!decoded) {
                return std::unexpected(decoded.error());
            }
        }
        if (result->eof) {
            break; // Final data above has already been delivered.
        }
        // A zero-byte non-EOF read is retried, never treated as end-of-input.
    }
    if (cancelled_.load()) {
        return std::unexpected(detail::cancelled_error());
    }
    const auto finished = decoder->finish();
    if (cancelled_.load()) {
        return std::unexpected(detail::cancelled_error());
    }
    if (!finished) {
        return std::unexpected(finished.error());
    }
    summary.decoded_bytes = decoder->decoded_bytes();
    if (summary.raw_bytes == 0) {
        return std::unexpected(detail::input_error(ErrorCode::EmptyInput,
            "Empty input (empty file): no source bytes"));
    }
    if (summary.decoded_bytes == 0) {
        return std::unexpected(detail::input_error(ErrorCode::EmptyInput, "Decoded input is empty"));
    }
    if (cancelled_.load()) {
        return std::unexpected(detail::cancelled_error());
    }
    return summary;
}

void InputReader::cancel() noexcept {
    cancelled_.store(true);
    if (source_) {
        source_->cancel();
    }
}

} // namespace binlab
