#pragma once

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <memory_resource>
#include <mutex>
#include <stop_token>
#include <utility>
#include <vector>

#include <binlab/error.hpp>
#include <binlab/input/types.hpp>

namespace binlab {

struct SharedInputBudget {
    std::mutex mutex;
    std::condition_variable_any changed;
    std::size_t limit{0};
    std::size_t used{0};
    bool stopped{false};
};

class InputBufferCredit {
public:
    InputBufferCredit() = default;
    InputBufferCredit(const InputBufferCredit&) = delete;
    InputBufferCredit& operator=(const InputBufferCredit&) = delete;
    InputBufferCredit(InputBufferCredit&& other) noexcept
        : state_(std::move(other.state_)), bytes_(std::exchange(other.bytes_, 0)) {}
    ~InputBufferCredit() {
        if (state_) {
            { const std::lock_guard lock(state_->mutex); state_->used -= bytes_; }
            state_->changed.notify_all();
        }
    }
    [[nodiscard]] static std::expected<InputBufferCredit, Error> acquire(
        std::shared_ptr<SharedInputBudget> state, std::size_t bytes, std::stop_token token) {
        std::unique_lock lock(state->mutex);
        if (bytes > state->limit) {
            return std::unexpected(Error{ErrorCode::InvalidConfiguration, "输入块超过共享缓冲区容量", "execution", {}, {}});
        }
        if (!state->changed.wait(lock, token, [&] { return state->stopped || bytes <= state->limit - state->used; }) ||
            state->stopped || token.stop_requested()) {
            return std::unexpected(Error{ErrorCode::Cancelled, "等待输入缓冲额度时已取消", "execution", {}, {}});
        }
        InputBufferCredit credit;
        state->used += bytes;
        credit.state_ = std::move(state);
        credit.bytes_ = bytes;
        return credit;
    }
private:
    std::shared_ptr<SharedInputBudget> state_;
    std::size_t bytes_{0};
};

struct DataBlock {
    // Payload memory is charged once, regardless of the number of queue refs.
    InputBufferCredit credit;
    std::pmr::vector<std::byte> bytes;
    std::uint64_t stream_offset;
    SourceRange source_range;

    DataBlock(InputBufferCredit permit, const DataEvent& event, std::pmr::memory_resource* resource)
        : credit(std::move(permit)), bytes(event.bytes.begin(), event.bytes.end(), resource),
          stream_offset(event.stream_offset), source_range(event.source_range) {}
    [[nodiscard]] DataEvent event() const noexcept { return {bytes, stream_offset, source_range}; }
};

} // namespace binlab
