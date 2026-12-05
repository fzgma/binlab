#pragma once

#include <expected>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <binlab/error.hpp>
#include <binlab/request.hpp>

namespace binlab {
using AnalyzerParameters = std::map<std::string, ConfigValue::Table, std::less<>>;

struct SelectionOptions {
    // Mode members first, followed by explicit IDs; duplicates run only once.
    // With neither supplied, use the configuration's default_mode (simple).
    std::optional<std::string> mode;
    std::vector<std::string> analyses;
    AnalyzerParameters parameters;
    ConfigValue::Table runtime; // Explicit per-key overrides; see configuration.md.
};
struct EffectiveConfiguration {
    std::vector<AnalyzerSelection> analyses;
    RuntimeOptions runtime;
};
struct FeatureSetInfo {
    std::string id;
    std::string description;
    std::optional<std::string> parent;
    std::vector<std::string> analyses; // Expanded, excludes already applied.
};
struct AnalyzerInfo {
    std::string id;
    std::string name;
    std::string description;
    ConfigValue::Table default_parameters;
    std::string parameter_help;
};

// Immutable parser-neutral configuration. No implicit filesystem discovery.
// Every declared set and parameter is validated, even if not selected.
class Configuration {
public:
    [[nodiscard]] static Configuration defaults();
    [[nodiscard]] static std::expected<Configuration, Error> parse(
        std::string_view toml, const std::filesystem::path& base_directory = {});
    [[nodiscard]] static std::expected<Configuration, Error> load(const std::filesystem::path& file);
    [[nodiscard]] std::expected<EffectiveConfiguration, Error> resolve(const SelectionOptions& options = {}) const;
    [[nodiscard]] std::vector<FeatureSetInfo> feature_sets() const;
private:
    struct Impl;
    explicit Configuration(std::shared_ptr<const Impl> impl);
    std::shared_ptr<const Impl> impl_;
};

[[nodiscard]] std::vector<AnalyzerInfo> available_analyzers();
// Parses exactly one TOML value (used by --set), without leaking parser types.
[[nodiscard]] std::expected<ConfigValue, Error> parse_config_value(std::string_view text);
}
