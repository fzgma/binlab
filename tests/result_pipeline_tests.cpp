#include <binlab/binlab.hpp>
#include <boost/json.hpp>
#include "memory/memory.hpp"
#include "result/exporter.hpp"
#include "result/result_sink.hpp"
#include "test_support.hpp"

#include <array>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>

namespace {
struct Directory {
    std::filesystem::path path;
    Directory() {
        std::random_device random;
        for (unsigned attempt = 0; attempt < 64; ++attempt) {
            path = std::filesystem::temp_directory_path() / ("binlab-result-test-" + std::to_string(random()));
            if (std::filesystem::create_directory(path)) { return; }
        }
        throw std::runtime_error("Cannot create test directory");
    }
    ~Directory() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
};
std::string read(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary);
    CHECK(stream);
    return {std::istreambuf_iterator<char>(stream), {}};
}
binlab::AnalysisRequest request(const std::filesystem::path& parent) {
    binlab::AnalysisRequest value;
    std::vector<std::byte> bytes;
    for (unsigned repeat = 0; repeat < 5; ++repeat) {
        for (unsigned b = 0; b < 256; ++b) { bytes.push_back(static_cast<std::byte>(b)); }
    }
    value.input.source = std::make_unique<binlab::MemorySource>(std::move(bytes));
    for (const auto id : {"freq", "ent", "men", "chi", "ac", "mi", "ng", "rbd", "cmp"}) { value.analyses.push_back({id, {}}); }
    value.runtime.temporary_directory = parent;
    value.runtime.chunk_bytes = 7;
    value.runtime.serialization_block_bytes = 31;
    value.runtime.result_queue_commands = 2;
    value.runtime.result_queue_bytes = 62;
    return value;
}
}

int main() {
    test::Suite suite;
    suite.run("all builtins through task, transactional JSONL and JSON/Text export", [] {
        Directory directory;
        auto task = binlab::AnalysisTask::create(request(directory.path)); CHECK(task);
        const auto report = task->run(); CHECK(report);
        CHECK(report->status == binlab::TaskStatus::Completed);
        CHECK(!report->has_analyzer_errors); CHECK(report->results_available);
        const auto target = directory.path / "report.json";
        { std::ofstream old(target); old << "previous file"; }
        CHECK(task->export_to(target));
        const auto document = boost::json::parse(read(target));
        const auto& analyses = document.at("analyses").as_array(); CHECK(analyses.size() == 9);
        CHECK(analyses[0].at("id").as_string() == "freq");
        CHECK(analyses[8].at("id").as_string() == "cmp");
        CHECK(analyses[0].at("tables").as_array()[0].at("rows").as_array().size() == 256);
        CHECK(task->export_to(directory.path / "report.txt", binlab::ExportFormat::Text));
        const auto preview = read(directory.path / "report.txt");
        CHECK(preview.find("BinLab 分析报告") != std::string::npos);
        CHECK(preview.find("16 / 256") != std::string::npos);
        CHECK(preview.find("entropy_bits_per_byte") == std::string::npos);
        CHECK(task->export_to(directory.path / "detail.txt", binlab::ExportFormat::Text, {}, {true}));
        const auto detailed = read(directory.path / "detail.txt");
        CHECK(detailed.find("共 256 项") != std::string::npos);
        CHECK(detailed.find("已处理范围") != std::string::npos);
        CHECK(detailed.find("每组结果上限") != std::string::npos);
        CHECK(detailed.find("--detail 查看") == std::string::npos);
        CHECK(task->export_to(directory.path / "detail.json", binlab::ExportFormat::Json, {}, {true}));
        CHECK(read(directory.path / "detail.json") == read(target));
        std::stop_source cancellation; cancellation.request_stop();
        const auto previous = read(target);
        const auto cancelled = task->export_to(target, binlab::ExportFormat::Json, cancellation.get_token());
        CHECK(!cancelled && cancelled.error().code == binlab::ErrorCode::Cancelled);
        CHECK(read(target) == previous);
        CHECK(task->export_to(target));
        const auto again = task->wait(); CHECK(again && again->status == report->status);
    });
    suite.run("async task and original input protection", [] {
        Directory directory;
        const auto input = directory.path / "input.bin";
        { std::ofstream file(input, std::ios::binary); file << "abc\nabc"; }
        auto source = binlab::FileSource::open(input); CHECK(source);
        binlab::AnalysisRequest value;
        value.input.source = std::move(*source); value.analyses = {{"ent", {}}};
        value.runtime.temporary_directory = directory.path;
        auto task = binlab::AnalysisTask::create(std::move(value)); CHECK(task);
        CHECK(task->start()); const auto report = task->wait(); CHECK(report);
        CHECK(report->status == binlab::TaskStatus::Completed);
        const auto protected_output = task->export_to(input);
        CHECK(!protected_output && protected_output.error().code == binlab::ErrorCode::InvalidArgument);
        CHECK(read(input) == "abc\nabc");
        CHECK(task->export_to(directory.path / "safe.json"));
    });
    suite.run("transaction adapter allocation, rollback and corrupted segment rejection", [] {
        Directory directory;
        auto manager = binlab::MemoryManager::create(8 * 1024 * 1024); CHECK(manager);
        auto resource = std::make_shared<binlab::TrackedMemoryResource>(*manager);
        binlab::RuntimeOptions options; options.temporary_directory = directory.path;
        options.serialization_block_bytes = 13;
        auto sink = binlab::ResultSink::create(resource, options, {}, {}); CHECK(sink);
        {
            auto transaction = (*sink)->begin("aborted", 1); CHECK(transaction);
            CHECK(transaction->writer().write_metric({"text", "Text", std::string(2048, 'x'), {}}));
            transaction->abort();
        }
        {
            auto transaction = (*sink)->begin("committed", 0); CHECK(transaction);
            CHECK(transaction->writer().write_metric({"number", "Number", std::uint64_t{42}, {}}));
            CHECK(transaction->commit());
        }
        CHECK((*sink)->close(true));
        const auto segments = (*sink)->committed_segments(); CHECK(segments && segments->size() == 1);
        binlab::TaskReport report; report.status = binlab::TaskStatus::Completed;
        report.analyzers.push_back({"committed", "Committed", binlab::AnalysisStatus::Success, 0, {}});
        const auto target = directory.path / "result.json";
        CHECK(binlab::export_results(*segments, report, options, resource, target, binlab::ExportFormat::Json, {}));
        const auto previous = read(target);
        { std::ofstream corrupt(segments->at(0).path, std::ios::binary | std::ios::trunc); corrupt << "{\"event\":\"analyzer_begin\"}"; }
        const auto invalid = binlab::export_results(*segments, report, options, resource, target, binlab::ExportFormat::Json, {});
        CHECK(!invalid && invalid.error().code == binlab::ErrorCode::SerializationFailed);
        CHECK(read(target) == previous);
        CHECK((*sink)->close(false)); sink->reset();
        CHECK(manager->used() == 0);
    });
    suite.run("detailed text wraps long UTF-8 cells without truncation or terminal controls", [] {
        Directory directory;
        auto manager = binlab::MemoryManager::create(8 * 1024 * 1024); CHECK(manager);
        auto resource = std::make_shared<binlab::TrackedMemoryResource>(*manager);
        binlab::RuntimeOptions options; options.temporary_directory = directory.path;
        auto sink = binlab::ResultSink::create(resource, options, {}, {}); CHECK(sink);
        std::string value; for (unsigned i = 0; i < 200; ++i) { value += "汉"; }
        value += "\n\x1b[31m";
        {
            auto transaction = (*sink)->begin("custom", 0); CHECK(transaction);
            CHECK(transaction->writer().write_metric({"p_value", "p 值", 1e-30, {}}));
            CHECK(transaction->writer().begin_table({"long_rows", "长内容", {
                {"content", "内容", binlab::ResultValueType::String, {}},
                {"count", "数量", binlab::ResultValueType::UnsignedInteger, {}}}, 1}));
            const binlab::ResultRow row{{value, std::uint64_t{1234567}}};
            CHECK(transaction->writer().write_rows(std::span(&row, 1)));
            CHECK(transaction->writer().end_table()); CHECK(transaction->commit());
        }
        CHECK((*sink)->close(true));
        const auto segments = (*sink)->committed_segments(); CHECK(segments);
        binlab::TaskReport report; report.status = binlab::TaskStatus::Completed;
        report.analyzers.push_back({"custom", "自定义结果", binlab::AnalysisStatus::Success, 0, {}});
        const auto preview_file = directory.path / "preview.txt", detail_file = directory.path / "detail.txt";
        CHECK(binlab::export_results(*segments, report, options, resource, preview_file, binlab::ExportFormat::Text, {}));
        CHECK(binlab::export_results(*segments, report, options, resource, detail_file, binlab::ExportFormat::Text, {}, {true}));
        const auto preview = read(preview_file), detail = read(detail_file);
        CHECK(preview.find("已缩略") != std::string::npos);
        CHECK(detail.find("已缩略") == std::string::npos);
        CHECK(detail.find("1,234,567") != std::string::npos);
        CHECK(detail.find('\x1b') == std::string::npos);
        std::size_t count = 0;
        for (std::size_t pos = 0; (pos = detail.find("汉", pos)) != std::string::npos; pos += std::string_view("汉").size()) { ++count; }
        CHECK(count == 200);
        CHECK(detail.find("e-30") != std::string::npos);
        CHECK((*sink)->close(false)); sink->reset(); CHECK(manager->used() == 0);
    });
    return suite.result();
}
