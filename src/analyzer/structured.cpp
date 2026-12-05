#include "analyzer/builtin_common.hpp"
#include "analyzer/registry.hpp"
#include <xxhash.h>
#include <memory_resource>
#include <unordered_map>

namespace binlab {
namespace {
using builtin::check_cancel;
using builtin::column;
using builtin::end;
using builtin::finite;
using builtin::increment;
using builtin::metric;
using builtin::row;
using builtin::table;
using enum ResultValueType;

struct PairSums { builtin::Sum x, y, product; };
struct LagState {
    TrackedMemoryResource resource;
    std::pmr::vector<std::byte> history;
    std::pmr::vector<std::uint64_t> joint;
    std::array<PairSums, 64> pairs{};
    explicit LagState(AnalyzerMemoryContext& memory) : resource(memory), history(&resource), joint(&resource) {}
};
class LagAnalyzer final : public Analyzer {
public:
    explicit LagAnalyzer(bool mutual) : mutual_(mutual) {}
    builtin::Sizes parameters(const AnalyzerConfig& config) const {
        builtin::keys(config, {"lags"});
        return builtin::sizes(config, "lags", mutual_ ? std::initializer_list<std::size_t>{1,2,4,8,16,32}
            : std::initializer_list<std::size_t>{1,2,4,8,16,32,64}, 64, 1, 65536);
    }
    std::expected<AnalyzerPlan, Error> plan(const AnalyzerConfig& config, const InputInfo&) const override {
        try {
            const auto lags = parameters(config);
            return AnalyzerPlan{AnalyzerExecutionMode::WorkerPool, 1,
                sizeof(LagState) + lags.values[lags.count - 1] + (mutual_ ? lags.count * 65536ULL * 8 : 0)};
        } catch (const std::invalid_argument& e) { return std::unexpected(builtin::error(e.what())); }
    }
    std::expected<void, Error> initialize(const AnalyzerConfig& config, AnalyzerContext& context) override {
        lags_ = parameters(config);
        auto lease = context.memory().acquire(sizeof(LagState));
        if (!lease) { return std::unexpected(lease.error()); }
        lease_ = std::move(*lease);
        state_ = std::make_unique<LagState>(context.memory());
        state_->history.resize(lags_.values[lags_.count - 1]);
        if (mutual_) { state_->joint.resize(lags_.count * 65536); }
        return {};
    }
    std::expected<void, Error> consume(const DataEvent& event, AnalyzerContext& context) override {
        if (event.stream_offset != total_ || event.bytes.size() > std::numeric_limits<std::uint64_t>::max() - total_) {
            return std::unexpected(builtin::error("流偏移或字节计数无效", ErrorCode::AnalysisFailed));
        }
        for (const auto b : event.bytes) {
            if ((total_ & 4095U) == 0) { check_cancel(context); }
            const auto y = std::to_integer<unsigned>(b);
            for (std::size_t j = 0; j < lags_.count; ++j) {
                const auto lag = lags_.values[j];
                if (total_ < lag) { continue; }
                const auto x = std::to_integer<unsigned>(state_->history[static_cast<std::size_t>((total_ - lag) % state_->history.size())]);
                if (mutual_) { increment(state_->joint[j * 65536 + x * 256 + y]); }
                else {
                    const auto a = static_cast<long double>(x) - 128;
                    const auto c = static_cast<long double>(y) - 128;
                    state_->pairs[j].x.add(a); state_->pairs[j].y.add(c); state_->pairs[j].product.add(a * c);
                }
            }
            state_->history[static_cast<std::size_t>(total_ % state_->history.size())] = b;
            increment(total_);
            const auto delta = static_cast<long double>(y) - mean_;
            mean_ += delta / static_cast<long double>(total_);
            variance_.add(delta * (static_cast<long double>(y) - mean_));
        }
        return {};
    }
    std::expected<void, Error> finalize(FinalizeReason, AnalyzerResultWriter& writer, AnalyzerContext& context) override {
        metric(writer, "total_bytes", total_);
        table(writer, "lag_summary", {column("lag", UnsignedInteger), column("pair_count", UnsignedInteger), column("defined", Boolean)}, lags_.count);
        for (std::size_t j = 0; j < lags_.count; ++j) {
            const auto lag = lags_.values[j];
            const auto count = total_ > lag ? total_ - lag : 0;
            const bool defined = count != 0 && (mutual_ || variance_.value > 0);
            row(writer, {static_cast<std::uint64_t>(lag), count, defined});
            if (!defined) { builtin::warning(context, "lag.undefined", "滞后量 " + std::to_string(lag) + "：没有有效配对或全局方差为零，已省略未定义的数值行"); }
        }
        end(writer);
        table(writer, mutual_ ? "mutual_information" : "autocorrelation", {column("lag", UnsignedInteger), column("pair_count", UnsignedInteger),
            column(mutual_ ? "mutual_information_bits" : "correlation", FloatingPoint)});
        for (std::size_t j = 0; j < lags_.count; ++j) {
            check_cancel(context);
            const auto lag = lags_.values[j];
            if (total_ <= lag || (!mutual_ && variance_.value <= 0)) { continue; }
            const auto count = total_ - lag;
            long double answer = 0;
            if (mutual_) {
                std::array<std::uint64_t, 256> left{}, right{};
                const auto* matrix = state_->joint.data() + j * 65536;
                for (std::size_t x = 0; x < 256; ++x) {
                    for (std::size_t y = 0; y < 256; ++y) { increment(left[x], matrix[x * 256 + y]); increment(right[y], matrix[x * 256 + y]); }
                }
                builtin::Sum sum;
                for (std::size_t x = 0; x < 256; ++x) {
                    check_cancel(context);
                    for (std::size_t y = 0; y < 256; ++y) {
                        const auto n = matrix[x * 256 + y];
                        if (n != 0) {
                            const auto p = static_cast<long double>(n) / static_cast<long double>(count);
                            sum.add(p * std::log2((static_cast<long double>(n) * static_cast<long double>(count)) /
                                (static_cast<long double>(left[x]) * static_cast<long double>(right[y]))));
                        }
                    }
                }
                answer = std::max(0.0L, sum.value);
            } else {
                const auto centered_mean = mean_ - 128;
                const auto& sums = state_->pairs[j];
                answer = (sums.product.value - centered_mean * (sums.x.value + sums.y.value) +
                    static_cast<long double>(count) * centered_mean * centered_mean) / variance_.value;
            }
            row(writer, {static_cast<std::uint64_t>(lag), count, finite(answer)});
        }
        end(writer);
        return {};
    }
private:
    bool mutual_;
    builtin::Sizes lags_;
    MemoryLease lease_;
    std::unique_ptr<LagState> state_;
    std::uint64_t total_{0};
    long double mean_{0};
    builtin::Sum variance_;
};

using Gram = std::array<std::byte, 64>;
struct GramHash { std::size_t operator()(const Gram& key) const noexcept { return static_cast<std::size_t>(XXH3_64bits(key.data(), key.size())); } };
struct GramIndex {
    std::size_t size;
    std::uint64_t windows{0};
    std::pmr::unordered_map<Gram, std::uint64_t, GramHash> counts;
    GramIndex(std::size_t n, std::pmr::memory_resource* resource) : size(n), counts(resource) {}
};
struct GramState {
    TrackedMemoryResource resource;
    std::pmr::vector<GramIndex> indexes;
    explicit GramState(AnalyzerMemoryContext& memory) : resource(memory), indexes(&resource) {}
};
// Keeps only K output references. Counting maps remain exact and untruncated.
template<class Map, class Compare, class Filter>
auto top(const Map& map, std::size_t k, std::pmr::memory_resource* resource, Compare better, Filter include, AnalyzerContext& context) {
    using Entry = typename Map::value_type;
    std::pmr::vector<const Entry*> selected(resource);
    selected.reserve(std::min(k, map.size()));
    for (const auto& entry : map) {
        check_cancel(context);
        if (!include(entry)) { continue; }
        if (selected.size() < k) { selected.push_back(&entry); std::push_heap(selected.begin(), selected.end(), better); }
        else if (better(&entry, selected.front())) {
            std::pop_heap(selected.begin(), selected.end(), better); selected.back() = &entry;
            std::push_heap(selected.begin(), selected.end(), better);
        }
    }
    std::sort(selected.begin(), selected.end(), better);
    return selected;
}
class Ngram final : public Analyzer {
    static builtin::Sizes parameters(const AnalyzerConfig& config) {
        builtin::keys(config, {"sizes", "top_k"});
        static_cast<void>(builtin::integer(config, "top_k", 200, 1, 100000));
        return builtin::sizes(config, "sizes", {2,3,4}, 16, 2, 64);
    }
public:
    std::expected<AnalyzerPlan, Error> plan(const AnalyzerConfig& config, const InputInfo&) const override {
        try { static_cast<void>(parameters(config)); return AnalyzerPlan{AnalyzerExecutionMode::WorkerPool, 1, {}}; }
        catch (const std::invalid_argument& e) { return std::unexpected(builtin::error(e.what())); }
    }
    std::expected<void, Error> initialize(const AnalyzerConfig& config, AnalyzerContext& context) override {
        const auto sizes = parameters(config);
        top_k_ = static_cast<std::size_t>(builtin::integer(config, "top_k", 200, 1, 100000));
        auto lease = context.memory().acquire(sizeof(GramState) + sizeof(history_));
        if (!lease) { return std::unexpected(lease.error()); }
        lease_ = std::move(*lease);
        state_ = std::make_unique<GramState>(context.memory());
        state_->indexes.reserve(sizes.count);
        for (std::size_t i = 0; i < sizes.count; ++i) { state_->indexes.emplace_back(sizes.values[i], &state_->resource); }
        return {};
    }
    std::expected<void, Error> consume(const DataEvent& event, AnalyzerContext& context) override {
        if (event.stream_offset != total_) { return std::unexpected(builtin::error("N-gram 输入流不连续", ErrorCode::AnalysisFailed)); }
        for (const auto b : event.bytes) {
            if ((total_ & 4095U) == 0) { check_cancel(context); }
            increment(total_);
            history_[static_cast<std::size_t>((total_ - 1) % 64)] = b;
            for (auto& index : state_->indexes) {
                if (total_ < index.size) { continue; }
                Gram key{};
                for (std::size_t j = 0; j < index.size; ++j) { key[j] = history_[static_cast<std::size_t>((total_ - index.size + j) % 64)]; }
                increment(index.counts[key]); increment(index.windows);
            }
        }
        return {};
    }
    std::expected<void, Error> finalize(FinalizeReason, AnalyzerResultWriter& writer, AnalyzerContext& context) override {
        metric(writer, "total_bytes", total_);
        table(writer, "ngram_summary", {column("n", UnsignedInteger), column("windows", UnsignedInteger), column("unique_keys", UnsignedInteger)}, state_->indexes.size());
        for (const auto& index : state_->indexes) { row(writer, {static_cast<std::uint64_t>(index.size), index.windows, static_cast<std::uint64_t>(index.counts.size())}); }
        end(writer);
        table(writer, "ngram_top", {column("n", UnsignedInteger), column("bytes_hex", String), column("count", UnsignedInteger), column("frequency", FloatingPoint)});
        for (const auto& index : state_->indexes) {
            const auto best = top(index.counts, top_k_, &state_->resource, [](auto* a, auto* b) {
                return a->second != b->second ? a->second > b->second : a->first < b->first;
            }, [](const auto&) { return true; }, context);
            for (const auto* entry : best) {
                row(writer, {static_cast<std::uint64_t>(index.size), builtin::hex(std::span(entry->first.data(), index.size)),
                    entry->second, finite(static_cast<long double>(entry->second) / static_cast<long double>(index.windows))});
            }
        }
        end(writer); return {};
    }
private:
    MemoryLease lease_;
    std::unique_ptr<GramState> state_;
    Gram history_{};
    std::uint64_t total_{0};
    std::size_t top_k_{200};
};

struct FingerprintHash {
    std::size_t operator()(const XXH128_hash_t& h) const noexcept { return static_cast<std::size_t>(h.low64 ^ h.high64); }
};
struct FingerprintEqual {
    bool operator()(const XXH128_hash_t& a, const XXH128_hash_t& b) const noexcept { return a.low64 == b.low64 && a.high64 == b.high64; }
};
struct BlockEntry {
    std::pmr::vector<std::byte> bytes;
    std::uint64_t first, last, count{1};
    BlockEntry(std::span<const std::byte> data, std::uint64_t offset, std::pmr::memory_resource* resource)
        : bytes(data.begin(), data.end(), resource), first(offset), last(offset) {}
};
struct BlockIndex {
    std::size_t size;
    std::uint64_t blocks{0};
    std::pmr::vector<std::byte> pending;
    std::pmr::unordered_multimap<XXH128_hash_t, BlockEntry, FingerprintHash, FingerprintEqual> entries;
    BlockIndex(std::size_t n, std::pmr::memory_resource* resource) : size(n), pending(resource), entries(resource) { pending.reserve(n); }
};
struct BlockState {
    TrackedMemoryResource resource;
    std::pmr::vector<BlockIndex> indexes;
    explicit BlockState(AnalyzerMemoryContext& memory) : resource(memory), indexes(&resource) {}
};
class RepeatedBlocks final : public Analyzer {
    static builtin::Sizes parameters(const AnalyzerConfig& config) {
        builtin::keys(config, {"block_sizes", "top_k"});
        static_cast<void>(builtin::integer(config, "top_k", 100, 1, 100000));
        return builtin::sizes(config, "block_sizes", {16,32,64}, 8, 16, 1024 * 1024);
    }
public:
    std::expected<AnalyzerPlan, Error> plan(const AnalyzerConfig& config, const InputInfo&) const override {
        try { static_cast<void>(parameters(config)); return AnalyzerPlan{AnalyzerExecutionMode::WorkerPool, 1, {}}; }
        catch (const std::invalid_argument& e) { return std::unexpected(builtin::error(e.what())); }
    }
    std::expected<void, Error> initialize(const AnalyzerConfig& config, AnalyzerContext& context) override {
        const auto sizes = parameters(config);
        top_k_ = static_cast<std::size_t>(builtin::integer(config, "top_k", 100, 1, 100000));
        auto lease = context.memory().acquire(sizeof(BlockState));
        if (!lease) { return std::unexpected(lease.error()); }
        lease_ = std::move(*lease);
        state_ = std::make_unique<BlockState>(context.memory());
        state_->indexes.reserve(sizes.count);
        for (std::size_t i = 0; i < sizes.count; ++i) { state_->indexes.emplace_back(sizes.values[i], &state_->resource); }
        return {};
    }
    std::expected<void, Error> consume(const DataEvent& event, AnalyzerContext& context) override {
        if (event.stream_offset != total_ || event.bytes.size() > std::numeric_limits<std::uint64_t>::max() - total_) {
            return std::unexpected(builtin::error("重复块输入流不连续或计数无效", ErrorCode::AnalysisFailed));
        }
        for (auto& index : state_->indexes) {
            auto remaining = event.bytes;
            while (!remaining.empty()) {
                check_cancel(context);
                const auto n = std::min(index.size - index.pending.size(), remaining.size());
                index.pending.insert(index.pending.end(), remaining.begin(), remaining.begin() + static_cast<std::ptrdiff_t>(n));
                remaining = remaining.subspan(n);
                if (index.pending.size() != index.size) { continue; }
                const auto hash = XXH3_128bits(index.pending.data(), index.pending.size());
                const auto [first, last] = index.entries.equal_range(hash);
                auto found = std::find_if(first, last, [&](const auto& entry) { return entry.second.bytes == index.pending; });
                const auto offset = index.blocks * static_cast<std::uint64_t>(index.size);
                if (found == last) { index.entries.emplace(hash, BlockEntry(index.pending, offset, &state_->resource)); }
                else { increment(found->second.count); found->second.last = offset; }
                increment(index.blocks); index.pending.clear();
            }
        }
        increment(total_, static_cast<std::uint64_t>(event.bytes.size())); return {};
    }
    std::expected<void, Error> finalize(FinalizeReason, AnalyzerResultWriter& writer, AnalyzerContext& context) override {
        metric(writer, "total_bytes", total_);
        table(writer, "block_summary", {column("block_size", UnsignedInteger), column("complete_blocks", UnsignedInteger),
            column("unique_blocks", UnsignedInteger), column("tail_bytes", UnsignedInteger)}, state_->indexes.size());
        for (const auto& index : state_->indexes) {
            row(writer, {static_cast<std::uint64_t>(index.size), index.blocks, static_cast<std::uint64_t>(index.entries.size()), static_cast<std::uint64_t>(index.pending.size())});
        }
        end(writer);
        table(writer, "repeated_blocks", {column("block_size", UnsignedInteger), column("fingerprint", String), column("first_offset", UnsignedInteger),
            column("last_offset", UnsignedInteger), column("occurrence_count", UnsignedInteger)});
        for (const auto& index : state_->indexes) {
            const auto best = top(index.entries, top_k_, &state_->resource, [](auto* a, auto* b) {
                return a->second.count != b->second.count ? a->second.count > b->second.count : a->second.first < b->second.first;
            }, [](const auto& entry) { return entry.second.count >= 2; }, context);
            for (const auto* entry : best) {
                XXH128_canonical_t canonical{}; XXH128_canonicalFromHash(&canonical, entry->first);
                row(writer, {static_cast<std::uint64_t>(index.size), builtin::hex(std::as_bytes(std::span(canonical.digest))),
                    entry->second.first, entry->second.last, entry->second.count});
            }
        }
        end(writer); return {};
    }
private:
    MemoryLease lease_;
    std::unique_ptr<BlockState> state_;
    std::uint64_t total_{0};
    std::size_t top_k_{100};
};
}

std::expected<void, Error> register_structured_analyzers(AnalyzerRegistry& registry) {
    auto result = registry.add({"ac", "自相关", "基于全局均值计算归一化自相关", {}},
        []() -> std::expected<std::unique_ptr<Analyzer>, Error> { return std::make_unique<LagAnalyzer>(false); });
    if (!result) { return result; }
    result = registry.add({"mi", "互信息", "使用精确配对频数计算指定滞后量的互信息", {}},
        []() -> std::expected<std::unique_ptr<Analyzer>, Error> { return std::make_unique<LagAnalyzer>(true); });
    if (!result) { return result; }
    result = registry.add({"ng", "N-gram 统计", "精确统计可重叠的连续 N 字节窗口", {}},
        []() -> std::expected<std::unique_ptr<Analyzer>, Error> { return std::make_unique<Ngram>(); });
    if (!result) { return result; }
    return registry.add({"rbd", "重复块检测", "使用 XXH3-128 索引和完整内容比较，检测对齐的重复块", {}},
        []() -> std::expected<std::unique_ptr<Analyzer>, Error> { return std::make_unique<RepeatedBlocks>(); });
}
}
