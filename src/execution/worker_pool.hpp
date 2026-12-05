#pragma once

#include <cstddef>
#include <expected>
#include <exception>
#include <functional>
#include <memory_resource>
#include <stop_token>
#include <thread>
#include <vector>

#include <binlab/error.hpp>

namespace binlab {

// Fixed-size executor. Scheduling and fairness belong to the coordinator;
// workers do not steal jobs or bind permanently to an analyzer.
class WorkerPool {
public:
    explicit WorkerPool(std::pmr::memory_resource* resource);
    ~WorkerPool();
    WorkerPool(const WorkerPool&) = delete;
    WorkerPool& operator=(const WorkerPool&) = delete;
    [[nodiscard]] std::expected<void, Error> start(
        std::size_t count, const std::function<void(std::stop_token)>& worker,
        const std::function<void(std::exception_ptr)>& failure);
    void stop_and_join() noexcept;

private:
    std::pmr::vector<std::jthread> workers_;
};

} // namespace binlab
