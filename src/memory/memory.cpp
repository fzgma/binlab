#include "memory/memory.hpp"

#include <algorithm>
#include <limits>
#include <map>
#include <mutex>
#include <stdexcept>
#include <utility>

namespace binlab {
namespace detail {

struct MemoryAccount {
    std::string id;
    std::uint64_t used{0};
    std::uint64_t peak{0};
};

struct MemoryState {
    mutable std::mutex mutex;
    std::mutex refresh_mutex;
    std::shared_ptr<const SystemMemoryProvider> provider;
    SystemMemoryInfo system;
    std::optional<std::uint64_t> fixed_budget;
    std::uint64_t budget{0};
    std::uint64_t used{0};
    std::uint64_t peak{0};
    std::uint64_t infrastructure_used{0};
    std::map<std::string, std::shared_ptr<MemoryAccount>, std::less<>> accounts;
};

} // namespace detail
namespace {

Error memory_error(ErrorCode code, std::string message,
                   const std::shared_ptr<detail::MemoryAccount>& account = {}) {
    return Error{code, std::move(message), "memory",
                 account ? std::optional<std::string>(account->id) : std::nullopt, std::nullopt};
}

std::uint64_t available(const detail::MemoryState& state) noexcept {
    return state.used >= state.budget ? 0 : state.budget - state.used;
}

bool valid_system_info(const SystemMemoryInfo& info) noexcept {
    return info.total_bytes != 0 && info.available_bytes <= info.total_bytes;
}

struct AllocationHeader {
    MemoryLease lease;
    void* raw;
    std::size_t total;
    std::size_t alignment;
};

} // namespace

std::expected<MemoryLease, Error> MemoryLease::reserve(
    std::shared_ptr<detail::MemoryState> state,
    std::shared_ptr<detail::MemoryAccount> account, std::uint64_t bytes) {
    const std::lock_guard lock(state->mutex);
    if (bytes > available(*state)) {
        return std::unexpected(memory_error(ErrorCode::MemoryLimitExceeded, "Memory budget exceeded", account));
    }
    MemoryLease lease;
    lease.state_ = std::move(state);
    lease.account_ = std::move(account);
    lease.bytes_ = bytes;
    lease.state_->used += bytes;
    lease.state_->peak = std::max(lease.state_->peak, lease.state_->used);
    if (lease.account_) {
        lease.account_->used += bytes;
        lease.account_->peak = std::max(lease.account_->peak, lease.account_->used);
    } else {
        lease.state_->infrastructure_used += bytes;
    }
    return lease;
}

MemoryLease::~MemoryLease() { release(); }
MemoryLease::MemoryLease(MemoryLease&& other) noexcept
    : state_(std::move(other.state_)), account_(std::move(other.account_)),
      bytes_(std::exchange(other.bytes_, 0)) {}

MemoryLease& MemoryLease::operator=(MemoryLease&& other) noexcept {
    if (this != &other) {
        release();
        state_ = std::move(other.state_);
        account_ = std::move(other.account_);
        bytes_ = std::exchange(other.bytes_, 0);
    }
    return *this;
}

void MemoryLease::release() noexcept {
    if (state_) {
        {
            const std::lock_guard lock(state_->mutex);
            state_->used -= bytes_;
            if (account_) {
                account_->used -= bytes_;
            } else {
                state_->infrastructure_used -= bytes_;
            }
        }
        state_.reset();
        account_.reset();
        bytes_ = 0;
    }
}

MemoryManager::MemoryManager(std::shared_ptr<detail::MemoryState> state) : state_(std::move(state)) {}

std::expected<MemoryManager, Error> MemoryManager::create(
    std::optional<std::uint64_t> budget, std::shared_ptr<const SystemMemoryProvider> provider) {
    if (!provider) {
        provider = std::make_shared<NativeSystemMemoryProvider>();
    }
    const auto system = provider->query();
    if (!system) {
        return std::unexpected(system.error());
    }
    if (!valid_system_info(*system)) {
        return std::unexpected(memory_error(ErrorCode::InvalidConfiguration, "Invalid physical memory information"));
    }
    auto state = std::make_shared<detail::MemoryState>();
    state->provider = std::move(provider);
    state->system = *system;
    state->fixed_budget = budget;
    state->budget = budget.value_or(system->available_bytes / 2);
    return MemoryManager(std::move(state));
}

std::expected<MemoryLease, Error> MemoryManager::acquire(std::uint64_t bytes) {
    return MemoryLease::reserve(state_, {}, bytes);
}

std::expected<AnalyzerMemoryContext, Error> MemoryManager::analyzer_context(std::string id) {
    if (id.empty()) {
        return std::unexpected(memory_error(ErrorCode::InvalidArgument, "Analyzer memory ID must not be empty"));
    }
    const std::lock_guard lock(state_->mutex);
    auto found = state_->accounts.find(id);
    if (found == state_->accounts.end()) {
        auto account = std::make_shared<detail::MemoryAccount>();
        account->id = std::move(id);
        found = state_->accounts.emplace(account->id, std::move(account)).first;
    }
    return AnalyzerMemoryContext(state_, found->second);
}

MemorySnapshot MemoryManager::current_memory() const {
    const std::lock_guard lock(state_->mutex);
    MemorySnapshot snapshot{state_->system, state_->budget, state_->used, available(*state_),
        state_->peak, state_->infrastructure_used, !state_->fixed_budget.has_value(), {}};
    snapshot.analyzers.reserve(state_->accounts.size());
    for (const auto& [id, account] : state_->accounts) {
        snapshot.analyzers.push_back({id, account->used, account->peak});
    }
    return snapshot;
}

std::uint64_t MemoryManager::budget() const {
    const std::lock_guard lock(state_->mutex);
    return state_->budget;
}

std::uint64_t MemoryManager::used() const {
    const std::lock_guard lock(state_->mutex);
    return state_->used;
}

std::uint64_t MemoryManager::available_budget() const {
    const std::lock_guard lock(state_->mutex);
    return available(*state_);
}

void MemoryManager::set_budget(std::optional<std::uint64_t> budget) {
    const std::lock_guard lock(state_->mutex);
    state_->fixed_budget = budget;
    state_->budget = budget.value_or(state_->system.available_bytes / 2);
}

std::expected<void, Error> MemoryManager::refresh() {
    const std::lock_guard refresh_lock(state_->refresh_mutex);
    const auto system = state_->provider->query(); // No accounting lock during OS I/O.
    if (!system) {
        return std::unexpected(system.error());
    }
    if (!valid_system_info(*system)) {
        return std::unexpected(memory_error(ErrorCode::InvalidConfiguration, "Invalid physical memory information"));
    }
    const std::lock_guard lock(state_->mutex);
    state_->system = *system;
    state_->budget = state_->fixed_budget.value_or(system->available_bytes / 2);
    return {};
}

AnalyzerMemoryContext::AnalyzerMemoryContext(std::shared_ptr<detail::MemoryState> state,
    std::shared_ptr<detail::MemoryAccount> account) : state_(std::move(state)), account_(std::move(account)) {}

std::expected<MemoryLease, Error> AnalyzerMemoryContext::acquire(std::uint64_t bytes) {
    return MemoryLease::reserve(state_, account_, bytes);
}

const std::string& AnalyzerMemoryContext::analyzer_id() const noexcept { return account_->id; }

AnalyzerMemorySnapshot AnalyzerMemoryContext::current_memory() const {
    const std::lock_guard lock(state_->mutex);
    return {account_->id, account_->used, account_->peak};
}

MemoryAllocationError::MemoryAllocationError(Error error) : error_(std::move(error)) {}
const char* MemoryAllocationError::what() const noexcept { return error_.message.c_str(); }

TrackedMemoryResource::TrackedMemoryResource(MemoryManager& manager, std::pmr::memory_resource* upstream)
    : state_(manager.state_), upstream_(upstream) {
    if (upstream == nullptr) {
        throw std::invalid_argument("Null upstream memory resource");
    }
}

TrackedMemoryResource::TrackedMemoryResource(AnalyzerMemoryContext& context, std::pmr::memory_resource* upstream)
    : state_(context.state_), account_(context.account_), upstream_(upstream) {
    if (upstream == nullptr) {
        throw std::invalid_argument("Null upstream memory resource");
    }
}

void* TrackedMemoryResource::do_allocate(std::size_t bytes, std::size_t alignment) {
    const auto effective_alignment = std::max(alignment, alignof(AllocationHeader));
    const auto overhead = sizeof(AllocationHeader) + effective_alignment - 1;
    if (effective_alignment > std::numeric_limits<std::size_t>::max() - sizeof(AllocationHeader) + 1 ||
        bytes > std::numeric_limits<std::size_t>::max() - overhead) {
        throw MemoryAllocationError(memory_error(ErrorCode::ResourceExhausted, "Allocation size overflow", account_));
    }
    const auto total = bytes + overhead;
    auto lease = MemoryLease::reserve(state_, account_, static_cast<std::uint64_t>(total));
    if (!lease) {
        throw MemoryAllocationError(std::move(lease.error()));
    }
    void* raw = nullptr;
    try {
        raw = upstream_->allocate(total, effective_alignment);
    } catch (const std::bad_alloc&) {
        throw MemoryAllocationError(memory_error(ErrorCode::ResourceExhausted, "Physical allocation failed", account_));
    }
    void* data = static_cast<std::byte*>(raw) + sizeof(AllocationHeader);
    auto space = total - sizeof(AllocationHeader);
    if (std::align(effective_alignment, bytes, data, space) == nullptr) {
        upstream_->deallocate(raw, total, effective_alignment);
        throw MemoryAllocationError(memory_error(ErrorCode::ResourceExhausted, "Cannot align allocation", account_));
    }
    auto* header = reinterpret_cast<AllocationHeader*>(static_cast<std::byte*>(data) - sizeof(AllocationHeader));
    std::construct_at(header, AllocationHeader{std::move(*lease), raw, total, effective_alignment});
    return data;
}

void TrackedMemoryResource::do_deallocate(void* pointer, std::size_t, std::size_t) {
    auto* header = std::launder(reinterpret_cast<AllocationHeader*>(
        static_cast<std::byte*>(pointer) - sizeof(AllocationHeader)));
    const auto total = header->total;
    const auto alignment = header->alignment;
    void* raw = header->raw;
    auto lease = std::move(header->lease);
    std::destroy_at(header);
    upstream_->deallocate(raw, total, alignment);
    // Credit is returned after the actual allocation has been freed.
}

bool TrackedMemoryResource::do_is_equal(const std::pmr::memory_resource& other) const noexcept {
    return this == &other;
}

} // namespace binlab
