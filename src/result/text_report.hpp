#pragma once
#include <boost/json/fwd.hpp>
#include <functional>
#include <memory>
#include <memory_resource>
#include <span>
#include <string_view>
#include <binlab/export.hpp>
#include <binlab/report.hpp>
#include <binlab/request.hpp>

namespace binlab::detail {
// Bounded presentation state: one schema/current row, at most 16 frequency
// preview rows and two codec summaries. No complete table is buffered.
class TextReport {
public:
    using Write = std::function<void(std::string_view)>;
    TextReport(Write write, std::pmr::memory_resource* resource, TextOptions options,
        const TaskReport& report, std::span<const AnalyzerSelection> selections);
    ~TextReport();
    TextReport(const TextReport&) = delete;
    TextReport& operator=(const TextReport&) = delete;
    void overview();
    void summary_metric(std::string_view analyzer, const boost::json::object& object);
    void begin_analyzer(std::size_t index);
    void event(std::string_view kind, const boost::json::object& object);
    void end_analyzer();
    void finish();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
