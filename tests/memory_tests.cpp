#include "memory/memory.hpp"
#include "memory/system_memory.hpp"
#include "test_support.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <memory_resource>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

class Provider final : public binlab::SystemMemoryProvider {
public:
    std::uint64_t total{1000};
    std::uint64_t available{800};
    bool fail{false};
    std::expected<binlab::SystemMemoryInfo, binlab::Error> query() const override {
        if (fail) {
            return std::unexpected(binlab::Error{binlab::ErrorCode::ReadFailed, "injected", "test.memory", {}, {}});
        }
        return binlab::SystemMemoryInfo{total, available};
    }
};

void default_and_refresh() {
    const auto provider = std::make_shared<Provider>();
    auto manager = binlab::MemoryManager::create(std::nullopt, provider);
    CHECK(manager && manager->budget() == 400 && manager->used() == 0);
    CHECK(manager->current_memory().automatic_budget);
    auto lease = manager->acquire(300);
    CHECK(lease && manager->available_budget() == 100);
    provider->available = 200;
    CHECK(manager->refresh());
    CHECK(manager->budget() == 100 && manager->used() == 300 && manager->available_budget() == 0);
    const auto rejected = manager->acquire(1);
    CHECK(!rejected && rejected.error().code == binlab::ErrorCode::MemoryLimitExceeded);
    CHECK(manager->acquire(0));
    lease->release();
    CHECK(manager->used() == 0 && manager->available_budget() == 100);
    provider->available = 800;
    CHECK(manager->refresh() && manager->budget() == 400);
    manager->set_budget(123);
    provider->available = 40;
    CHECK(manager->refresh() && manager->budget() == 123);
    CHECK(!manager->current_memory().automatic_budget);
    manager->set_budget(std::nullopt);
    CHECK(manager->budget() == 20);
    const auto before = manager->current_memory();
    provider->fail = true;
    const auto failed = manager->refresh();
    CHECK(!failed && failed.error().message == "injected");
    CHECK(manager->budget() == before.budget && manager->current_memory().system.available_bytes == 40);
    CHECK(!binlab::MemoryManager::create(100, provider));
    provider->fail = false;
    provider->available = provider->total + 1;
    CHECK(!binlab::MemoryManager::create(std::nullopt, provider));
}

void lease_accounting() {
    auto manager = binlab::MemoryManager::create(256, std::make_shared<Provider>());
    CHECK(manager);
    auto first = manager->analyzer_context("a");
    auto second = manager->analyzer_context("b");
    CHECK(first && second && !manager->analyzer_context(""));
    auto a = first->acquire(80);
    auto b = second->acquire(90);
    auto infra = manager->acquire(20);
    CHECK(a && b && infra && manager->used() == 190);
    CHECK(first->current_memory().used == 80 && second->current_memory().used == 90);
    auto failed = first->acquire(100);
    CHECK(!failed && failed.error().analyzer_id == "a");
    auto same = manager->analyzer_context("a");
    CHECK(same && same->current_memory().used == 80);
    binlab::MemoryLease moved = std::move(*a);
    CHECK(a->bytes() == 0 && moved.bytes() == 80 && manager->used() == 190);
    moved = std::move(*b); // Returns the old 80, then owns b's 90.
    CHECK(manager->used() == 110 && first->current_memory().used == 0);
    moved.release();
    moved.release();
    CHECK(manager->used() == 20);
    const auto snapshot = manager->current_memory();
    CHECK(snapshot.peak == 190 && snapshot.infrastructure_used == 20 && snapshot.analyzers.size() == 2);
    CHECK(snapshot.analyzers[0].analyzer_id == "a" && snapshot.analyzers[0].peak == 80);
    infra->release();
    CHECK(manager->used() == 0);
}

void lifetime_and_limits() {
    binlab::MemoryLease surviving;
    std::optional<binlab::AnalyzerMemoryContext> context;
    {
        auto manager = binlab::MemoryManager::create(10, std::make_shared<Provider>());
        CHECK(manager);
        auto made = manager->analyzer_context("retained");
        CHECK(made);
        context.emplace(std::move(*made));
        auto lease = context->acquire(10);
        CHECK(lease);
        surviving = std::move(*lease);
    }
    CHECK(context->current_memory().used == 10);
    surviving.release();
    CHECK(context->current_memory().used == 0);
    const auto provider = std::make_shared<Provider>();
    provider->total = std::numeric_limits<std::uint64_t>::max();
    provider->available = provider->total;
    auto manager = binlab::MemoryManager::create(provider->total, provider);
    CHECK(manager);
    auto all = manager->acquire(provider->total);
    CHECK(all && manager->used() == provider->total && manager->available_budget() == 0);
    CHECK(!manager->acquire(1));
    all->release();
    manager->set_budget(0);
    CHECK(manager->acquire(0) && !manager->acquire(1));
}

class ThrowingResource final : public std::pmr::memory_resource {
private:
    void* do_allocate(std::size_t, std::size_t) override { throw std::bad_alloc(); }
    void do_deallocate(void*, std::size_t, std::size_t) override { CHECK(false); }
    bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override { return this == &other; }
};

void controlled_allocations() {
    auto manager = binlab::MemoryManager::create(64 * 1024, std::make_shared<Provider>());
    CHECK(manager);
    auto context = manager->analyzer_context("pmr");
    CHECK(context);
    binlab::TrackedMemoryResource resource(*context);
    {
        std::pmr::vector<int> values(&resource);
        values.resize(100, 7);
        CHECK(context->current_memory().used >= 100 * sizeof(int));
        const auto before = manager->used();
        manager->set_budget(before);
        bool rejected = false;
        try { values.resize(10000); }
        catch (const binlab::MemoryAllocationError& error) {
            rejected = error.error().code == binlab::ErrorCode::MemoryLimitExceeded && error.error().analyzer_id == "pmr";
        }
        CHECK(rejected && values.size() == 100 && values[0] == 7 && manager->used() == before);
        manager->set_budget(64 * 1024);
        std::pmr::unordered_map<int, int> map(&resource);
        for (int i = 0; i < 64; ++i) { map.emplace(i, i * 2); }
        CHECK(map.at(30) == 60);
    }
    CHECK(manager->used() == 0);
    void* pointer = resource.allocate(19, 256);
    CHECK(reinterpret_cast<std::uintptr_t>(pointer) % 256 == 0);
    CHECK(manager->used() >= 19);
    resource.deallocate(pointer, 19, 256);
    CHECK(manager->used() == 0);
    pointer = resource.allocate(0, 8);
    CHECK(pointer != nullptr);
    resource.deallocate(pointer, 0, 8);
    CHECK(manager->used() == 0);
    ThrowingResource upstream;
    binlab::TrackedMemoryResource failing(*context, &upstream);
    bool allocation_failed = false;
    try { static_cast<void>(failing.allocate(16, 8)); }
    catch (const binlab::MemoryAllocationError& error) {
        allocation_failed = error.error().code == binlab::ErrorCode::ResourceExhausted;
    }
    CHECK(allocation_failed && manager->used() == 0);
    bool overflow = false;
    try { static_cast<void>(resource.allocate(std::numeric_limits<std::size_t>::max(), 8)); }
    catch (const binlab::MemoryAllocationError& error) {
        overflow = error.error().code == binlab::ErrorCode::ResourceExhausted;
    }
    CHECK(overflow && manager->used() == 0);
    bool bad_upstream = false;
    try { binlab::TrackedMemoryResource invalid(*manager, nullptr); }
    catch (const std::invalid_argument&) { bad_upstream = true; }
    CHECK(bad_upstream);
    binlab::TrackedMemoryResource infrastructure(*manager);
    pointer = infrastructure.allocate(8, 8);
    CHECK(manager->current_memory().infrastructure_used >= 8);
    infrastructure.deallocate(pointer, 8, 8);
    CHECK(manager->used() == 0);
}

void concurrent_accounting() {
    auto manager = binlab::MemoryManager::create(256, std::make_shared<Provider>());
    CHECK(manager);
    std::atomic<bool> broken{false};
    std::vector<std::jthread> workers;
    for (int index = 0; index < 8; ++index) {
        workers.emplace_back([&, index] {
            auto context = manager->analyzer_context("worker-" + std::to_string(index));
            if (!context) { broken.store(true); return; }
            binlab::TrackedMemoryResource resource(*context);
            for (int iteration = 0; iteration < 1000; ++iteration) {
                auto lease = context->acquire(64);
                if (!lease && lease.error().code != binlab::ErrorCode::MemoryLimitExceeded) { broken.store(true); }
                const auto snapshot = manager->current_memory();
                std::uint64_t sum = snapshot.infrastructure_used;
                for (const auto& account : snapshot.analyzers) { sum += account.used; }
                if (sum != snapshot.used || snapshot.used > snapshot.budget) { broken.store(true); }
                try {
                    void* pointer = resource.allocate(8, 8);
                    resource.deallocate(pointer, 8, 8);
                } catch (const binlab::MemoryAllocationError& error) {
                    if (error.error().code != binlab::ErrorCode::MemoryLimitExceeded) { broken.store(true); }
                }
            }
        });
    }
    workers.clear(); // Join before checking the final accounting state.
    CHECK(!broken.load() && manager->used() == 0);
    CHECK(manager->current_memory().analyzers.size() == 8 && manager->current_memory().peak <= 256);
}

void native_memory() {
    binlab::NativeSystemMemoryProvider provider;
    const auto snapshot = provider.query();
    CHECK(snapshot && snapshot->total_bytes > 0 && snapshot->available_bytes <= snapshot->total_bytes);
    auto manager = binlab::MemoryManager::create();
    CHECK(manager);
    const auto state = manager->current_memory();
    CHECK(state.budget == state.system.available_bytes / 2);
}

} // namespace

int main() {
    test::Suite suite;
    suite.run("automatic/fixed budgets and refresh failure", default_and_refresh);
    suite.run("global/per-analyzer accounting and moves", lease_accounting);
    suite.run("lease lifetime, zero cap and overflow boundary", lifetime_and_limits);
    suite.run("PMR allocation/alignment/rollback", controlled_allocations);
    suite.run("concurrent budgets and consistent snapshots", concurrent_accounting);
    suite.run("native physical memory provider", native_memory);
    return suite.result();
}
