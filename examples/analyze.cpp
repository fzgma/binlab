#include <binlab/binlab.hpp>
#include <iostream>
#include <utility>

int main(int argc, char** argv) {
    if (argc != 3) { std::cerr << "用法：binlab_api_example 输入文件 输出文件.json\n"; return 2; }
    auto application = binlab::BinLab::create();
    if (!application) { std::cerr << application.error().message << '\n'; return 2; }
    auto source = binlab::FileSource::open(argv[1]);
    if (!source) { std::cerr << source.error().message << '\n'; return 3; }
    binlab::SelectionOptions selection; selection.mode = "simple";
    auto task = application->create_task({std::move(*source), binlab::InputFormat::Binary}, selection);
    if (!task) { std::cerr << task.error().message << '\n'; return 2; }
    auto report = task->run();
    if (!report || report->status != binlab::TaskStatus::Completed) { return 5; }
    const auto output = task->export_to(argv[2]);
    if (!output) { std::cerr << output.error().message << '\n'; return 4; }
    return report->has_analyzer_errors ? 1 : 0;
}
