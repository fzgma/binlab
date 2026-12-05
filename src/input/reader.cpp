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
        return std::unexpected(detail::input_error(ErrorCode::InvalidArgument, "输入读取器只能使用一次"));
    }
    used_ = true;
    if (!source_ || !consumer || !resource_ || chunk_size_ == 0) {
        return std::unexpected(detail::input_error(ErrorCode::InvalidArgument,
            "输入读取器需要输入源、消费者、内存资源以及非零的块大小"));
    }
    if (format_ != InputFormat::Binary && format_ != InputFormat::Hex && format_ != InputFormat::Base64) {
        return std::unexpected(detail::input_error(ErrorCode::InvalidArgument, "未知输入格式"));
    }

    InputReadSummary summary{source_->info(), format_, 0, 0};
    const DataConsumer deliver = [this, &consumer](const DataEvent& event) -> std::expected<void, Error> {
        if (cancelled_.load()) {
            return std::unexpected(detail::cancelled_error());
        }
        decoded_bytes_.store(event.stream_offset + static_cast<std::uint64_t>(event.bytes.size()));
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
            "无法分配输入缓冲区"));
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
                "字节源报告的读取量超过缓冲区容量"));
        }
        if (result->bytes_read > std::numeric_limits<std::uint64_t>::max() - summary.raw_bytes) {
            return std::unexpected(detail::input_error(ErrorCode::ReadFailed, "原始输入流偏移溢出"));
        }
        summary.raw_bytes += static_cast<std::uint64_t>(result->bytes_read);
        raw_bytes_.store(summary.raw_bytes);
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
            "空文件：未读取到任何输入字节"));
    }
    if (summary.decoded_bytes == 0) {
        return std::unexpected(detail::input_error(ErrorCode::EmptyInput, "解码后的输入为空"));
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

InputReadProgress InputReader::progress() const noexcept {
    return {raw_bytes_.load(), decoded_bytes_.load()};
}

} // namespace binlab
