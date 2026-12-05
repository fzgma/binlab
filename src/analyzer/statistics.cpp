#include "analyzer/builtin.hpp"
#include "analyzer/builtin_common.hpp"
#include <boost/math/distributions/chi_squared.hpp>

namespace binlab {
namespace {
class Histogram final : public Analyzer {
public:
    explicit Histogram(unsigned method) : method_(method) {}
    std::expected<AnalyzerPlan, Error> plan(const AnalyzerConfig& config, const InputInfo&) const override {
        if (!config.empty()) { return std::unexpected(builtin::error("此分析器不接受配置参数")); }
        return AnalyzerPlan{AnalyzerExecutionMode::Inline, 1, sizeof(counts_)};
    }
    std::expected<void, Error> initialize(const AnalyzerConfig&, AnalyzerContext& context) override {
        auto lease = context.memory().acquire(sizeof(counts_));
        if (!lease) { return std::unexpected(lease.error()); }
        lease_ = std::move(*lease);
        return {};
    }
    std::expected<void, Error> consume(const DataEvent& event, AnalyzerContext& context) override {
        if (event.stream_offset != total_) { return std::unexpected(builtin::error("输入流不连续", ErrorCode::InvalidArgument)); }
        builtin::increment(total_, static_cast<std::uint64_t>(event.bytes.size()));
        std::size_t tick = 0;
        for (const auto b : event.bytes) {
            if ((tick++ & 4095U) == 0) { builtin::check_cancel(context); }
            builtin::increment(counts_[std::to_integer<unsigned>(b)]);
        }
        return {};
    }
    std::expected<void, Error> finalize(FinalizeReason, AnalyzerResultWriter& writer, AnalyzerContext& context) override {
        using builtin::Sum;
        using builtin::check_cancel;
        using builtin::column;
        using builtin::end;
        using builtin::finite;
        using builtin::metric;
        using builtin::row;
        using builtin::table;
        using builtin::warning;
        using enum ResultValueType;
        metric(writer, "total_bytes", total_);
        metric(writer, "statistics_available", total_ != 0);
        if (total_ == 0) {
            warning(context, "statistics.empty", "空输入的统计量未定义");
            if (method_ == 0) {
                metric(writer, "unique_byte_values", std::uint64_t{0});
                // Frequency is undefined, so omit its column rather than
                // fabricating a numeric value. Counts still have 256 rows.
                table(writer, "byte_frequency", {column("byte", UnsignedInteger), column("count", UnsignedInteger)}, 256);
                for (std::uint64_t i = 0; i < 256; ++i) { row(writer, {i, std::uint64_t{0}}); }
                end(writer);
            }
            return {};
        }
        const auto unique = static_cast<std::uint64_t>(std::count_if(counts_.begin(), counts_.end(), [](auto n) { return n != 0; }));
        if (method_ == 0) {
            metric(writer, "unique_byte_values", unique);
            table(writer, "byte_frequency", {column("byte", UnsignedInteger), column("count", UnsignedInteger), column("frequency", FloatingPoint)}, 256);
            for (std::size_t i = 0; i < counts_.size(); ++i) {
                check_cancel(context);
                row(writer, {static_cast<std::uint64_t>(i), counts_[i], finite(static_cast<long double>(counts_[i]) / static_cast<long double>(total_))});
            }
            end(writer);
        } else if (method_ == 1) {
            Sum entropy;
            for (const auto count : counts_) {
                if (count != 0) { const auto p = static_cast<long double>(count) / static_cast<long double>(total_); entropy.add(-p * std::log2(p)); }
            }
            metric(writer, "unique_byte_values", unique);
            metric(writer, "entropy_bits_per_byte", finite(entropy.value));
        } else if (method_ == 2) {
            const auto best = std::max_element(counts_.begin(), counts_.end());
            metric(writer, "min_entropy_bits_per_byte", finite(-std::log2(static_cast<long double>(*best) / static_cast<long double>(total_))));
            metric(writer, "most_frequent_byte", static_cast<std::uint64_t>(best - counts_.begin()));
            metric(writer, "most_frequent_byte_count", *best);
        } else {
            const auto expected = static_cast<long double>(total_) / 256;
            Sum statistic;
            for (const auto count : counts_) { const auto delta = static_cast<long double>(count) - expected; statistic.add(delta * delta / expected); }
            metric(writer, "chi_square_statistic", finite(statistic.value));
            metric(writer, "degrees_of_freedom", std::uint64_t{255});
            metric(writer, "expected_frequency", finite(expected));
            metric(writer, "p_value_available", total_ >= 1280);
            if (total_ >= 1280) {
                const boost::math::chi_squared_distribution<double> distribution(255);
                metric(writer, "p_value", boost::math::cdf(boost::math::complement(distribution, finite(statistic.value))));
            } else { warning(context, "chi.small_sample", "期望频数小于 5，已省略渐近卡方检验的 p 值"); }
        }
        return {};
    }
private:
    unsigned method_;
    MemoryLease lease_;
    std::array<std::uint64_t, 256> counts_{};
    std::uint64_t total_{0};
};
}

std::expected<void, Error> register_structured_analyzers(AnalyzerRegistry& registry);
std::expected<void, Error> register_compression_analyzer(AnalyzerRegistry& registry);

std::expected<void, Error> register_builtin_analyzers(AnalyzerRegistry& registry) {
    constexpr std::array ids{"freq", "ent", "men", "chi"};
    constexpr std::array names{"字节频数", "香农熵", "最小熵", "卡方检验"};
    for (unsigned i = 0; i < ids.size(); ++i) {
        auto result = registry.add({ids[i], names[i], "使用流式字节直方图计算统计量", {}},
            [i]() -> std::expected<std::unique_ptr<Analyzer>, Error> { return std::make_unique<Histogram>(i); });
        if (!result) { return result; }
    }
    auto result = register_structured_analyzers(registry);
    if (!result) { return result; }
    return register_compression_analyzer(registry);
}
}
