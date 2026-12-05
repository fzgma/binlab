#include <binlab/core.hpp>
#include <utility>

namespace binlab
{
    BinLab::BinLab(Configuration configuration) : configuration_(std::move(configuration)) {}
    std::expected<BinLab, Error> BinLab::create(const BinLabOptions &options)
    {
        if (!options.config_file)
        {
            return BinLab(Configuration::defaults());
        }
        auto config = Configuration::load(*options.config_file);
        if (!config)
        {
            return std::unexpected(config.error());
        }
        return BinLab(std::move(*config));
    }
    std::expected<EffectiveConfiguration, Error> BinLab::resolve(const SelectionOptions &options) const
    {
        return configuration_.resolve(options);
    }
    std::expected<AnalysisTask, Error> BinLab::create_task(InputSpec input, const SelectionOptions &options) const
    {
        auto effective = resolve(options);
        if (!effective)
        {
            return std::unexpected(effective.error());
        }
        return AnalysisTask::create({std::move(input), std::move(effective->analyses), std::move(effective->runtime)});
    }
    std::vector<AnalyzerInfo> BinLab::available_analyzers() const { return binlab::available_analyzers(); }
    std::vector<FeatureSetInfo> BinLab::available_feature_sets() const { return configuration_.feature_sets(); }
}
