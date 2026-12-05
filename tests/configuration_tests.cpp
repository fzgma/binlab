#include <binlab/binlab.hpp>
#include "test_support.hpp"
#include <algorithm>
#include <filesystem>
#include <sstream>

namespace {
const binlab::AnalyzerSelection& analyzer(const binlab::EffectiveConfiguration& config, std::string_view id) {
    const auto found = std::find_if(config.analyses.begin(), config.analyses.end(), [&](const auto& item) { return item.id == id; });
    CHECK(found != config.analyses.end()); return *found;
}
}
int main() {
    test::Suite suite;
    suite.run("defaults and mode plus explicit stable union", [] {
        const auto defaults = binlab::Configuration::defaults();
        const auto simple = defaults.resolve(); CHECK(simple && simple->analyses.size() == 4);
        CHECK(simple->analyses[0].id == "freq");
        binlab::SelectionOptions selection; selection.mode = "simple"; selection.analyses = {"ent", "ng", "ng", "ac"};
        const auto union_result = defaults.resolve(selection); CHECK(union_result && union_result->analyses.size() == 6);
        CHECK(union_result->analyses[4].id == "ng" && union_result->analyses[5].id == "ac");
        selection.mode.reset(); const auto explicit_only = defaults.resolve(selection); CHECK(explicit_only && explicit_only->analyses.size() == 3);
        CHECK(explicit_only->analyses[0].id == "ent");
    });
    suite.run("inheritance excludes and per-key overrides", [] {
        auto config = binlab::Configuration::parse(R"(
default_mode = "custom"
[parameters.ng]
top_k = 40
sizes = [2, 5]
[feature_sets.custom]
extends = "simple"
analyses = ["ng", "ent"]
exclude = ["chi"]
[feature_sets.custom.parameters.ng]
top_k = 12
)"); CHECK(config);
        binlab::SelectionOptions selection;
        selection.parameters["ng"].emplace("top_k", binlab::ConfigValue(std::int64_t{3}));
        const auto resolved = config->resolve(selection); CHECK(resolved && resolved->analyses.size() == 4);
        const auto& ng = analyzer(*resolved, "ng");
        CHECK(ng.parameters.at("top_k").get<std::int64_t>() == 3);
        CHECK(ng.parameters.at("sizes").get<binlab::ConfigValue::Array>()[1].get<std::int64_t>() == 5);
        selection.parameters["ng"].emplace("sizes", binlab::ConfigValue(binlab::ConfigValue::Array{binlab::ConfigValue(std::int64_t{8})}));
        const auto replaced = config->resolve(selection); CHECK(replaced);
        CHECK(analyzer(*replaced, "ng").parameters.at("sizes").get<binlab::ConfigValue::Array>().size() == 1);
    });
    suite.run("reject unknown, cyclic, multilevel and unused bad configuration", [] {
        for (const auto* text : {
            "unknown = 3", "[runtime]\nworkers = 0", "[runtime]\nworkers = true", "[parameters.nope]\na = 1",
            "[feature_sets.a]\nextends = 'b'\n[feature_sets.b]\nextends = 'a'",
            "[feature_sets.a]\nextends = 'simple'\n[feature_sets.b]\nextends = 'a'",
            "[feature_sets.a]\nextends = ['simple','full']",
            "[feature_sets.a]\nanalyses = ['unknown']",
            "[feature_sets.a]\nanalyses = ['ent']\n[feature_sets.a.parameters.ng]\ntop_k = 0",
            "[parameters.ac]\nlags = [1,1]", "[parameters.ng]\ntop_k = 2.0",
            "[feature_sets.simple]\nanalyses = ['ent']", "[parameters.cmp]\ncodecs = []",
            "[parameters.cmp]\ncodecs = ['zstd','zstd']", "[runtime]\nwhen = 2026-12-05",
            "[parameters.ng]\ntop_k = inf"}) {
            const auto invalid = binlab::Configuration::parse(text); CHECK(!invalid && invalid.error().code == binlab::ErrorCode::InvalidConfiguration);
        }
    });
    suite.run("runtime precedence paths memory syntax and values", [] {
        const auto base = std::filesystem::absolute("configuration-test");
        auto config = binlab::Configuration::parse("[runtime]\nmemory_limit = '25%'\nworkers = 2\ntemp_dir = 'temporary'", base); CHECK(config);
        auto resolved = config->resolve(); CHECK(resolved && resolved->runtime.memory_percent == 25);
        CHECK(resolved->runtime.temporary_directory == base / "temporary");
        binlab::SelectionOptions selection; selection.runtime.emplace("memory_limit", binlab::ConfigValue("4 GiB"));
        selection.runtime.emplace("workers", binlab::ConfigValue(std::int64_t{3}));
        resolved = config->resolve(selection); CHECK(resolved && resolved->runtime.workers == 3);
        CHECK(resolved->runtime.memory_limit == 4ULL * 1024 * 1024 * 1024 && !resolved->runtime.memory_percent);
        selection.runtime.insert_or_assign("memory_limit", binlab::ConfigValue("auto"));
        resolved = config->resolve(selection); CHECK(resolved && !resolved->runtime.memory_limit && !resolved->runtime.memory_percent);
        CHECK(binlab::parse_config_value("{ nested = [1, true, 'text'] }"));
        CHECK(!binlab::parse_config_value("1\nother=2")); CHECK(!binlab::parse_config_value("2026-12-05"));
    });
    suite.run("facade codec subset and prepared ostream export", [] {
        auto config = binlab::Configuration::parse("[parameters.cmp]\ncodecs = ['zlib']"); CHECK(config);
        binlab::BinLab app(std::move(*config)); CHECK(app.available_analyzers().size() == 9); CHECK(app.available_feature_sets().size() == 2);
        binlab::InputSpec input; input.source = std::make_unique<binlab::MemorySource>(std::vector<std::byte>(4096, std::byte{42}));
        binlab::SelectionOptions selection; selection.analyses = {"cmp"};
        selection.runtime.emplace("memory_limit", binlab::ConfigValue("100%"));
        auto task = app.create_task(std::move(input), selection); CHECK(task);
        auto report = task->run(); CHECK(report && report->status == binlab::TaskStatus::Completed && !report->has_analyzer_errors);
        std::ostringstream output; CHECK(task->export_to(output));
        CHECK(output.str().find("zlib wrapper stream") != std::string::npos);
        CHECK(output.str().find("Zstandard frame") == std::string::npos);
        std::ostringstream cancelled; std::stop_source stop; stop.request_stop();
        const auto aborted = task->export_to(cancelled, binlab::ExportFormat::Text, stop.get_token());
        CHECK(!aborted && aborted.error().code == binlab::ErrorCode::Cancelled); CHECK(cancelled.str().empty());
    });
    return suite.result();
}
