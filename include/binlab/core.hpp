#pragma once
#include <binlab/configuration.hpp>
#include <binlab/task.hpp>

namespace binlab {
struct BinLabOptions { std::optional<std::filesystem::path> config_file; };

// Read-only facade; tasks own independent sources, algorithms and resources.
class BinLab {
public:
    [[nodiscard]] static std::expected<BinLab, Error> create(const BinLabOptions& options = {});
    explicit BinLab(Configuration configuration);
    [[nodiscard]] std::expected<EffectiveConfiguration, Error> resolve(const SelectionOptions& options = {}) const;
    [[nodiscard]] std::expected<AnalysisTask, Error> create_task(InputSpec input, const SelectionOptions& options = {}) const;
    [[nodiscard]] std::vector<AnalyzerInfo> available_analyzers() const;
    [[nodiscard]] std::vector<FeatureSetInfo> available_feature_sets() const;
private:
    Configuration configuration_;
};
}
