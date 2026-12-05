#pragma once

#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <binlab/error.hpp>
#include "analyzer/analyzer.hpp"
#include "analyzer/types.hpp"

namespace binlab {

using AnalyzerFactory = std::function<std::expected<std::unique_ptr<Analyzer>, Error>()>;

// Internal catalog: populated during preparation, explicitly sealed before
// instance creation. Stores descriptors/factories, never runtime instances.
// No process-global registry or external plugin registration API.
class AnalyzerRegistry {
public:
    [[nodiscard]] std::expected<void, Error> add(AnalyzerDescriptor descriptor, AnalyzerFactory factory);
    void seal();
    [[nodiscard]] bool is_sealed() const;
    [[nodiscard]] std::vector<AnalyzerDescriptor> descriptors() const;
    [[nodiscard]] std::optional<AnalyzerDescriptor> find(std::string_view id) const;
    [[nodiscard]] std::expected<std::unique_ptr<Analyzer>, Error> create(std::string_view id) const;

private:
    struct Entry {
        AnalyzerDescriptor descriptor;
        AnalyzerFactory factory;
    };
    mutable std::mutex mutex_;
    std::map<std::string, Entry, std::less<>> entries_;
    bool sealed_{false};
};

} // namespace binlab
