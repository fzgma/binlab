#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <memory_resource>
#include <new>
#include <optional>
#include <string>
#include <vector>

#include <binlab/error.hpp>
#include "memory/system_memory.hpp"

namespace binlab {
namespace detail {
struct MemoryState;
struct MemoryAccount;
} // namespace detail

class MemoryManager;
class AnalyzerMemoryContext;
class TrackedMemoryResource;

// A reservation, not an allocation. Shared accounting survives its manager.
class MemoryLease {
public:
    MemoryLease() noexcept = default;
    ~MemoryLease();
    MemoryLease(const MemoryLease&) = delete;
    MemoryLease& operator=(const MemoryLease&) = delete;
    MemoryLease(MemoryLease&& other) noexcept;
    MemoryLease& operator=(MemoryLease&& other) noexcept;

    [[nodiscard]] std::uint64_t bytes() const noexcept { return bytes_; }
    void release() noexcept;

private:
    friend class MemoryManager;
    friend class AnalyzerMemoryContext;
    friend class TrackedMemoryResource;
    [[nodiscard]] static std::expected<MemoryLease, Error> reserve(
        std::shared_ptr<detail::MemoryState> state,
        std::shared_ptr<detail::MemoryAccount> account, std::uint64_t bytes);

    std::shared_ptr<detail::MemoryState> state_;
    std::shared_ptr<detail::MemoryAccount> account_;
    std::uint64_t bytes_{0};
};

struct AnalyzerMemorySnapshot {
    std::string analyzer_id;
    std::uint64_t used{0};
    std::uint64_t peak{0};
};

struct MemorySnapshot {
    SystemMemoryInfo system;
    std::uint64_t budget{0};
    std::uint64_t used{0};
    std::uint64_t available_budget{0};
    std::uint64_t peak{0};
    std::uint64_t infrastructure_used{0};
    bool automatic_budget{true};
    std::vector<AnalyzerMemorySnapshot> analyzers;
};

class MemoryManager {
public:
    // nullopt selects 50% of current available physical memory. An explicit
    // byte budget stays fixed across refreshes. Zero is a valid restrictive cap.
    [[nodiscard]] static std::expected<MemoryManager, Error> create(
        std::optional<std::uint64_t> budget = std::nullopt,
        std::shared_ptr<const SystemMemoryProvider> provider = {});
    MemoryManager(const MemoryManager&) = delete;
    MemoryManager& operator=(const MemoryManager&) = delete;
    MemoryManager(MemoryManager&&) noexcept = default;
    MemoryManager& operator=(MemoryManager&&) noexcept = default;

    [[nodiscard]] std::expected<MemoryLease, Error> acquire(std::uint64_t bytes);
    [[nodiscard]] std::expected<AnalyzerMemoryContext, Error> analyzer_context(std::string id);
    [[nodiscard]] MemorySnapshot current_memory() const;
    [[nodiscard]] std::uint64_t budget() const;
    [[nodiscard]] std::uint64_t used() const;
    [[nodiscard]] std::uint64_t available_budget() const;
    void set_budget(std::optional<std::uint64_t> budget);
    [[nodiscard]] std::expected<void, Error> refresh();

private:
    friend class TrackedMemoryResource;
    explicit MemoryManager(std::shared_ptr<detail::MemoryState> state);
    std::shared_ptr<detail::MemoryState> state_;
};

class AnalyzerMemoryContext {
public:
    AnalyzerMemoryContext(const AnalyzerMemoryContext&) = delete;
    AnalyzerMemoryContext& operator=(const AnalyzerMemoryContext&) = delete;
    AnalyzerMemoryContext(AnalyzerMemoryContext&&) noexcept = default;
    AnalyzerMemoryContext& operator=(AnalyzerMemoryContext&&) noexcept = default;

    [[nodiscard]] std::expected<MemoryLease, Error> acquire(std::uint64_t bytes);
    [[nodiscard]] const std::string& analyzer_id() const noexcept;
    [[nodiscard]] AnalyzerMemorySnapshot current_memory() const;

private:
    friend class MemoryManager;
    friend class TrackedMemoryResource;
    AnalyzerMemoryContext(std::shared_ptr<detail::MemoryState> state,
                          std::shared_ptr<detail::MemoryAccount> account);
    std::shared_ptr<detail::MemoryState> state_;
    std::shared_ptr<detail::MemoryAccount> account_;
};

// PMR uses exceptions by contract; analyzers can translate this typed failure
// back into expected. No implicit allocation outside the configured budget.
class MemoryAllocationError final : public std::bad_alloc {
public:
    explicit MemoryAllocationError(Error error);
    [[nodiscard]] const char* what() const noexcept override;
    [[nodiscard]] const Error& error() const noexcept { return error_; }
private:
    Error error_;
};

// Charges actual upstream bytes, including allocation header/alignment padding.
// The upstream and this resource must outlive containers using the resource.
class TrackedMemoryResource final : public std::pmr::memory_resource {
public:
    explicit TrackedMemoryResource(MemoryManager& manager,
        std::pmr::memory_resource* upstream = std::pmr::get_default_resource());
    explicit TrackedMemoryResource(AnalyzerMemoryContext& context,
        std::pmr::memory_resource* upstream = std::pmr::get_default_resource());
    TrackedMemoryResource(const TrackedMemoryResource&) = delete;
    TrackedMemoryResource& operator=(const TrackedMemoryResource&) = delete;

private:
    void* do_allocate(std::size_t bytes, std::size_t alignment) override;
    void do_deallocate(void* pointer, std::size_t bytes, std::size_t alignment) override;
    [[nodiscard]] bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override;
    std::shared_ptr<detail::MemoryState> state_;
    std::shared_ptr<detail::MemoryAccount> account_;
    std::pmr::memory_resource* upstream_;
};

} // namespace binlab
