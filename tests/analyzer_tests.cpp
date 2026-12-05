#include "analyzer/analyzer.hpp"
#include "analyzer/registry.hpp"
#include "analyzer/types.hpp"
#include "memory/memory.hpp"
#include "test_support.hpp"

#include <binlab/binlab.hpp>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

binlab::Error error(binlab::ErrorCode code, std::string message) {
    return {code, std::move(message), "test.analyzer", "probe", {}};
}

class Provider final : public binlab::SystemMemoryProvider {
public:
    std::expected<binlab::SystemMemoryInfo, binlab::Error> query() const override {
        return binlab::SystemMemoryInfo{8192, 4096};
    }
};

class Reporter final : public binlab::DiagnosticReporter {
public:
    void report(binlab::Diagnostic diagnostic) override { diagnostics.push_back(std::move(diagnostic)); }
    std::vector<binlab::Diagnostic> diagnostics;
};

class Writer final : public binlab::AnalyzerResultWriter {
public:
    bool fail{false};
    std::vector<binlab::ResultMetric> metrics;
    std::size_t rows{0};
    std::optional<binlab::ResultTableDescriptor> table;
    std::expected<void, binlab::Error> write_metric(const binlab::ResultMetric& metric) override {
        if (fail) { return std::unexpected(error(binlab::ErrorCode::AnalysisFailed, "writer rejected")); }
        metrics.push_back(metric);
        return {};
    }
    std::expected<void, binlab::Error> begin_table(const binlab::ResultTableDescriptor& descriptor) override {
        CHECK(!table);
        table = descriptor;
        return {};
    }
    std::expected<void, binlab::Error> write_rows(std::span<const binlab::ResultRow> values) override {
        CHECK(table);
        for (const auto& row : values) {
            const auto valid = binlab::validate_result_row(*table, row);
            if (!valid) { return valid; }
            ++rows;
        }
        return {};
    }
    std::expected<void, binlab::Error> end_table() override {
        CHECK(table);
        table.reset();
        return {};
    }
};

// Test-only lifecycle probe, not a product algorithm or Engine implementation.
class Probe : public binlab::Analyzer {
public:
    bool fail_initialize{false};
    bool fail_consume{false};
    bool throw_consume{false};
    std::uint64_t processed{0};
    bool initialized{false};
    bool finalized{false};
    std::optional<binlab::FinalizeReason> reason;

    std::expected<binlab::AnalyzerPlan, binlab::Error> plan(
        const binlab::AnalyzerConfig& config, const binlab::InputInfo&) const override {
        binlab::AnalyzerPlan result;
        result.estimated_memory = 64;
        if (const auto worker = config.find("worker"); worker != config.end()) {
            const auto* enabled = worker->second.get_if<bool>();
            if (!enabled) {
                return std::unexpected(error(binlab::ErrorCode::InvalidConfiguration, "worker requires bool"));
            }
            if (*enabled) { result.execution_mode = binlab::AnalyzerExecutionMode::WorkerPool; }
        }
        return result;
    }
    std::expected<void, binlab::Error> initialize(
        const binlab::AnalyzerConfig&, binlab::AnalyzerContext& context) override {
        if (fail_initialize) { return std::unexpected(error(binlab::ErrorCode::AnalysisFailed, "initialize")); }
        auto acquired = context.memory().acquire(64);
        if (!acquired) { return std::unexpected(acquired.error()); }
        lease_ = std::move(*acquired);
        initialized = true;
        context.report_diagnostic({binlab::DiagnosticSeverity::Info, "probe.initialized", "ready", "probe", {}, {}});
        return {};
    }
    std::expected<void, binlab::Error> consume(
        const binlab::DataEvent& event, binlab::AnalyzerContext& context) override {
        CHECK(initialized && !finalized);
        if (context.cancellation().stop_requested()) { return std::unexpected(error(binlab::ErrorCode::Cancelled, "cancelled")); }
        if (throw_consume) { throw std::runtime_error("unexpected consume failure"); }
        if (fail_consume) { return std::unexpected(error(binlab::ErrorCode::AnalysisFailed, "consume")); }
        processed += event.bytes.size();
        return {};
    }
    std::expected<void, binlab::Error> finalize(binlab::FinalizeReason why,
        binlab::AnalyzerResultWriter& writer, binlab::AnalyzerContext&) override {
        CHECK(initialized && !finalized);
        reason = why;
        auto result = writer.write_metric({"processed", "Processed", processed, "bytes"});
        if (!result) { return result; }
        result = writer.begin_table({"summary", "Summary", {{"bytes", "Bytes", binlab::ResultValueType::UnsignedInteger, "bytes"}}, 1});
        if (!result) { return result; }
        const std::array rows{binlab::ResultRow{{processed}}};
        result = writer.write_rows(rows);
        if (!result) { return result; }
        result = writer.end_table();
        if (!result) { return result; }
        finalized = true;
        return {};
    }
private:
    binlab::MemoryLease lease_;
};

class PartialProbe final : public Probe {
public:
    bool can_finalize_partial() const noexcept override { return true; }
};

std::expected<std::unique_ptr<binlab::Analyzer>, binlab::Error> make_probe() {
    return std::unique_ptr<binlab::Analyzer>(std::make_unique<Probe>());
}

void plans() {
    const binlab::AnalyzerDescriptor descriptor{"probe", "Probe", "test", {}};
    binlab::InputInfo input{{"input", 100}, binlab::InputFormat::Hex, std::nullopt};
    const Probe analyzer;
    const auto plan = analyzer.plan({}, input);
    CHECK(plan && plan->required_passes == 1 && plan->estimated_memory == 64);
    CHECK(binlab::validate_analyzer_plan(descriptor, *plan, input));
    CHECK(!analyzer.initialized && analyzer.processed == 0);
    binlab::AnalyzerConfig config{{"worker", binlab::ConfigValue{true}}};
    const auto worker = analyzer.plan(config, input);
    CHECK(worker && worker->execution_mode == binlab::AnalyzerExecutionMode::WorkerPool);
    CHECK(config.at("worker").get<bool>());
    config.insert_or_assign("worker", binlab::ConfigValue{std::int64_t{1}});
    const auto invalid_config = analyzer.plan(config, input);
    CHECK(!invalid_config && invalid_config.error().code == binlab::ErrorCode::InvalidConfiguration);
    auto invalid = *plan;
    invalid.required_passes = 0;
    CHECK(!binlab::validate_analyzer_plan(descriptor, invalid, input));
    invalid.required_passes = 2;
    const auto multi = binlab::validate_analyzer_plan(descriptor, invalid, input);
    CHECK(!multi && multi.error().code == binlab::ErrorCode::UnsupportedOperation);
    invalid = *plan;
    invalid.execution_mode = static_cast<binlab::AnalyzerExecutionMode>(99);
    CHECK(!binlab::validate_analyzer_plan(descriptor, invalid, input));
    auto requires_size = descriptor;
    requires_size.requirements.requires_known_decoded_size = true;
    CHECK(!binlab::validate_analyzer_plan(requires_size, *plan, input));
    input.decoded_size = 0; // Known zero is distinct from unknown.
    CHECK(binlab::validate_analyzer_plan(requires_size, *plan, input));
    CHECK(!binlab::validate_analyzer_plan({}, *plan, input));
}

void context_and_lifecycle() {
    auto manager = binlab::MemoryManager::create(1024, std::make_shared<Provider>());
    CHECK(manager);
    auto memory = manager->analyzer_context("probe");
    CHECK(memory);
    binlab::InputInfo input{{"input", 3}, binlab::InputFormat::Binary, 3};
    std::stop_source cancellation;
    Reporter reporter;
    binlab::AnalyzerContext context(*memory, cancellation.get_token(), input, reporter);
    CHECK(&context.memory() == &*memory && &context.input_info() == &input);
    CHECK(!context.cancellation().stop_requested());
    context.report_diagnostic({binlab::DiagnosticSeverity::Warning, "probe.fallback", "fallback", "probe", "wrong-id",
        binlab::ErrorOffset{binlab::OffsetKind::DecodedStream, 1}});
    CHECK(reporter.diagnostics[0].analyzer_id == "probe");
    CHECK(reporter.diagnostics[0].offset->kind == binlab::OffsetKind::DecodedStream);
    Writer writer;
    {
        Probe analyzer;
        CHECK(!analyzer.can_finalize_partial());
        CHECK(analyzer.initialize({}, context));
        CHECK(manager->used() == 64 && writer.metrics.empty());
        const std::array data{std::byte{0}, std::byte{10}, std::byte{255}};
        CHECK(analyzer.consume({data, 0, {0, 3}}, context));
        CHECK(analyzer.processed == 3 && writer.metrics.empty());
        CHECK(analyzer.finalize(binlab::FinalizeReason::InputCompleted, writer, context));
        CHECK(analyzer.finalized && analyzer.reason == binlab::FinalizeReason::InputCompleted);
        CHECK(writer.metrics.size() == 1 && std::get<std::uint64_t>(writer.metrics[0].value) == 3 && writer.rows == 1);
    }
    CHECK(manager->used() == 0);
    CHECK(cancellation.request_stop() && context.cancellation().stop_requested());
}

void failure_contracts() {
    auto manager = binlab::MemoryManager::create(1024, std::make_shared<Provider>());
    CHECK(manager);
    auto memory = manager->analyzer_context("probe");
    CHECK(memory);
    const binlab::InputInfo input{{"input", {}}, binlab::InputFormat::Binary, {}};
    Reporter reporter;
    std::stop_source cancellation;
    binlab::AnalyzerContext context(*memory, cancellation.get_token(), input, reporter);
    Writer writer;
    const std::array data{std::byte{1}};
    {
        Probe failed;
        failed.fail_initialize = true;
        CHECK(!failed.initialize({}, context) && manager->used() == 0);
    }
    {
        Probe failed;
        CHECK(failed.initialize({}, context));
        failed.fail_consume = true;
        const auto result = failed.consume({data, 0, {0, 1}}, context);
        CHECK(!result && !failed.can_finalize_partial() && !failed.finalized && writer.metrics.empty());
    }
    CHECK(manager->used() == 0);
    {
        PartialProbe partial;
        CHECK(partial.initialize({}, context));
        CHECK(partial.consume({data, 0, {0, 1}}, context));
        partial.fail_consume = true;
        CHECK(!partial.consume({data, 1, {1, 2}}, context));
        CHECK(partial.can_finalize_partial());
        CHECK(partial.finalize(binlab::FinalizeReason::AfterConsumeFailure, writer, context));
        CHECK(partial.reason == binlab::FinalizeReason::AfterConsumeFailure);
    }
    {
        Probe failed;
        CHECK(failed.initialize({}, context));
        failed.throw_consume = true;
        bool threw = false;
        try { static_cast<void>(failed.consume({data, 0, {0, 1}}, context)); }
        catch (const std::runtime_error&) { threw = true; }
        CHECK(threw && !failed.finalized);
    }
    {
        Probe failed;
        CHECK(failed.initialize({}, context));
        Writer failing_writer;
        failing_writer.fail = true;
        CHECK(!failed.finalize(binlab::FinalizeReason::InputCompleted, failing_writer, context));
        CHECK(!failed.finalized && failing_writer.metrics.empty());
    }
    {
        Probe cancelled;
        CHECK(cancelled.initialize({}, context));
        CHECK(cancellation.request_stop());
        const auto result = cancelled.consume({data, 0, {0, 1}}, context);
        CHECK(!result && result.error().code == binlab::ErrorCode::Cancelled && !cancelled.finalized);
    }
    CHECK(manager->used() == 0);
    manager->set_budget(63);
    Probe too_large;
    const auto rejected = too_large.initialize({}, context);
    CHECK(!rejected && rejected.error().code == binlab::ErrorCode::MemoryLimitExceeded);
}

void registry() {
    binlab::AnalyzerRegistry catalog;
    CHECK(!catalog.add({}, make_probe));
    CHECK(!catalog.add({"null", "Null", "", {}}, {}));
    CHECK(catalog.add({"probe", "Probe", "description", {}}, [&catalog] {
        CHECK(catalog.find("probe")); // Factory may call back into registry.
        return make_probe();
    }));
    CHECK(!catalog.add({"probe", "Duplicate", "", {}}, make_probe));
    CHECK(!catalog.create("probe"));
    CHECK(!catalog.find("unknown"));
    auto descriptors = catalog.descriptors();
    CHECK(descriptors.size() == 1 && descriptors[0].description == "description");
    descriptors[0].name = "changed";
    CHECK(catalog.find("probe")->name == "Probe");
    catalog.seal();
    catalog.seal();
    CHECK(!catalog.add({"other", "Other", "", {}}, make_probe));
    auto first = catalog.create("probe");
    auto second = catalog.create("probe");
    CHECK(first && second && first->get() != second->get());
    CHECK(!catalog.create("unknown"));
    std::atomic<bool> failed{false};
    std::vector<std::jthread> threads;
    for (int i = 0; i < 8; ++i) {
        threads.emplace_back([&] {
            for (int call = 0; call < 100; ++call) {
                const auto instance = catalog.create("probe");
                if (!instance || catalog.descriptors().size() != 1) { failed.store(true); }
            }
        });
    }
    threads.clear();
    CHECK(!failed.load());
}

void factory_failures() {
    binlab::AnalyzerRegistry catalog;
    CHECK(catalog.add({"null", "", "", {}}, []() -> std::expected<std::unique_ptr<binlab::Analyzer>, binlab::Error> {
        return std::unique_ptr<binlab::Analyzer>{};
    }));
    CHECK(catalog.add({"failed", "", "", {}}, []() -> std::expected<std::unique_ptr<binlab::Analyzer>, binlab::Error> {
        return std::unexpected(error(binlab::ErrorCode::AnalysisFailed, "factory error"));
    }));
    CHECK(catalog.add({"throw", "", "", {}}, []() -> std::expected<std::unique_ptr<binlab::Analyzer>, binlab::Error> {
        throw std::runtime_error("factory exception");
    }));
    catalog.seal();
    const auto null = catalog.create("null");
    CHECK(!null && null.error().code == binlab::ErrorCode::InternalError);
    const auto failed = catalog.create("failed");
    CHECK(!failed && failed.error().message == "factory error");
    bool propagated = false;
    try { static_cast<void>(catalog.create("throw")); }
    catch (const std::runtime_error&) { propagated = true; }
    CHECK(propagated);
}

void isolated_managers() {
    auto first = binlab::MemoryManager::create(64, std::make_shared<Provider>());
    auto second = binlab::MemoryManager::create(64, std::make_shared<Provider>());
    CHECK(first && second);
    auto a = first->analyzer_context("probe");
    auto b = second->analyzer_context("probe");
    CHECK(a && b);
    auto lease = a->acquire(64);
    CHECK(lease && first->used() == 64 && second->used() == 0 && b->current_memory().used == 0);
}

std::vector<std::byte> bytes(std::string_view text) {
    std::vector<std::byte> result;
    for (const char value : text) { result.push_back(std::byte{static_cast<unsigned char>(value)}); }
    return result;
}

void input_memory_analyzer() {
    const std::array<std::pair<binlab::InputFormat, std::vector<std::byte>>, 3> examples{{
        {binlab::InputFormat::Binary, {std::byte{0}, std::byte{10}, std::byte{255}, std::byte{65}}},
        {binlab::InputFormat::Hex, bytes("00 0a ff 41")},
        {binlab::InputFormat::Base64, bytes("AAr/QQ==")}
    }};
    for (const auto& [format, encoded] : examples) {
        for (const std::size_t chunk : {std::size_t{1}, std::size_t{2}, std::size_t{3}, std::size_t{64}}) {
            auto manager = binlab::MemoryManager::create(512, std::make_shared<Provider>());
            CHECK(manager);
            auto memory = manager->analyzer_context("probe");
            CHECK(memory);
            const binlab::InputInfo info{{"memory", encoded.size()}, format, std::nullopt};
            Reporter reporter;
            binlab::AnalyzerContext context(*memory, {}, info, reporter);
            Writer writer;
            binlab::AnalyzerRegistry catalog;
            CHECK(catalog.add({"probe", "Probe", "", {}}, make_probe));
            catalog.seal();
            auto instance = catalog.create("probe");
            CHECK(instance);
            const auto plan = (*instance)->plan({}, info);
            CHECK(plan && binlab::validate_analyzer_plan(*catalog.find("probe"), *plan, info));
            CHECK((*instance)->initialize({}, context));
            binlab::TrackedMemoryResource infrastructure(*manager);
            binlab::InputReader reader(std::make_unique<binlab::MemorySource>(encoded), format, chunk, &infrastructure);
            const auto result = reader.read([&](const auto& event) {
                CHECK(manager->current_memory().infrastructure_used >= chunk);
                return (*instance)->consume(event, context);
            });
            CHECK(result && result->decoded_bytes == 4 && writer.metrics.empty());
            CHECK(manager->current_memory().infrastructure_used == 0);
            CHECK((*instance)->finalize(binlab::FinalizeReason::InputCompleted, writer, context));
            CHECK(std::get<std::uint64_t>(writer.metrics[0].value) == 4 && writer.rows == 1);
            instance->reset();
            CHECK(manager->used() == 0);
        }
    }
}

void input_buffer_budget() {
    auto manager = binlab::MemoryManager::create(1024, std::make_shared<Provider>());
    CHECK(manager);
    binlab::TrackedMemoryResource resource(*manager);
    const binlab::DataConsumer accept = [](const auto&) -> std::expected<void, binlab::Error> { return {}; };
    manager->set_budget(1);
    binlab::InputReader rejected(std::make_unique<binlab::MemorySource>(bytes("00")), binlab::InputFormat::Hex, 4, &resource);
    const auto result = rejected.read(accept);
    CHECK(!result && result.error().code == binlab::ErrorCode::MemoryLimitExceeded && manager->used() == 0);
    // Exactly enough for the input buffer, not for the additional decode buffer.
    manager->set_budget(1024);
    void* one = resource.allocate(4, alignof(std::byte));
    const auto one_buffer = manager->used();
    resource.deallocate(one, 4, alignof(std::byte));
    manager->set_budget(one_buffer);
    binlab::InputReader partial(std::make_unique<binlab::MemorySource>(bytes("00")), binlab::InputFormat::Hex, 4, &resource);
    const auto failed = partial.read(accept);
    CHECK(!failed && failed.error().code == binlab::ErrorCode::MemoryLimitExceeded && manager->used() == 0);
    manager->set_budget(1024);
    binlab::InputReader cancelled(std::make_unique<binlab::MemorySource>(bytes("000102")), binlab::InputFormat::Hex, 1, &resource);
    const auto stopped = cancelled.read([&](const auto&) -> std::expected<void, binlab::Error> {
        cancelled.cancel();
        return {};
    });
    CHECK(!stopped && stopped.error().code == binlab::ErrorCode::Cancelled && manager->used() == 0);
    binlab::InputReader throwing(std::make_unique<binlab::MemorySource>(bytes("00")), binlab::InputFormat::Hex, 1, &resource);
    bool propagated = false;
    try {
        static_cast<void>(throwing.read([](const auto&) -> std::expected<void, binlab::Error> {
            throw binlab::MemoryAllocationError(error(binlab::ErrorCode::MemoryLimitExceeded, "consumer"));
        }));
    } catch (const binlab::MemoryAllocationError&) { propagated = true; }
    CHECK(propagated && manager->used() == 0);
}

void failed_input_has_no_results() {
    auto manager = binlab::MemoryManager::create(512, std::make_shared<Provider>());
    CHECK(manager);
    auto memory = manager->analyzer_context("probe");
    CHECK(memory);
    const binlab::InputInfo info{{"memory", 4}, binlab::InputFormat::Hex, {}};
    Reporter reporter;
    binlab::AnalyzerContext context(*memory, {}, info, reporter);
    Writer writer;
    auto analyzer = std::make_unique<Probe>();
    CHECK(analyzer->initialize({}, context));
    binlab::InputReader reader(std::make_unique<binlab::MemorySource>(bytes("00X1")), binlab::InputFormat::Hex, 1);
    const auto result = reader.read([&](const auto& event) { return analyzer->consume(event, context); });
    CHECK(!result && result.error().code == binlab::ErrorCode::DecodeFailed);
    CHECK(analyzer->processed == 1 && !analyzer->finalized && writer.metrics.empty());
    analyzer.reset();
    CHECK(manager->used() == 0);
}

} // namespace

int main(int argc, char** argv) {
    test::Suite suite;
    if (argc == 2 && std::string_view(argv[1]) == "integration") {
        suite.run("input -> memory-backed lifecycle -> writer interface", input_memory_analyzer);
        suite.run("failed input prefix produces no formal result", failed_input_has_no_results);
        suite.run("input buffers use budget and roll back on errors", input_buffer_budget);
    } else {
        suite.run("plans/config/input requirements", plans);
        suite.run("restricted context/diagnostics/lifecycle", context_and_lifecycle);
        suite.run("initialization/consume/finalize failure contracts", failure_contracts);
        suite.run("sealed registry and isolated factories", registry);
        suite.run("factory errors/null/exceptions", factory_failures);
        suite.run("task-local memory separation", isolated_managers);
    }
    return suite.result();
}
