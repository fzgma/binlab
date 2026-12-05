#include "execution/worker_pool.hpp"

#include <exception>
#include <string>
#include <system_error>

namespace binlab {

WorkerPool::WorkerPool(std::pmr::memory_resource* resource) : workers_(resource) {}
WorkerPool::~WorkerPool() { stop_and_join(); }

std::expected<void, Error> WorkerPool::start(
    std::size_t count, const std::function<void(std::stop_token)>& worker,
    const std::function<void(std::exception_ptr)>& failure) {
    if (count == 0 || !workers_.empty() || !worker || !failure) {
        return std::unexpected(Error{ErrorCode::InvalidArgument, "工作线程池启动参数无效", "execution", {}, {}});
    }
    try {
        workers_.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            workers_.emplace_back([worker, failure](std::stop_token stop) noexcept {
                try { worker(stop); }
                catch (...) { try { failure(std::current_exception()); } catch (...) {} }
            });
        }
    } catch (const std::system_error& error) {
        // Cancel cooperative lifecycle calls before joining partial startup.
        try { failure(std::current_exception()); } catch (...) {}
        stop_and_join();
        return std::unexpected(Error{ErrorCode::ResourceExhausted, error.what(), "execution", {}, {}});
    } catch (...) {
        try { failure(std::current_exception()); } catch (...) {}
        stop_and_join();
        throw;
    }
    return {};
}

void WorkerPool::stop_and_join() noexcept {
    for (auto& worker : workers_) { worker.request_stop(); }
    workers_.clear(); // jthread joins; all stop requests precede the first join.
}

} // namespace binlab
