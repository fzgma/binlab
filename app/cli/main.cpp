#include <binlab/binlab.hpp>
#include <CLI/CLI.hpp>
#include <atomic>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <iostream>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <algorithm>
#include <utility>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>
#endif

namespace {
std::filesystem::path utf8_path(std::string_view text) {
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(text.data()), text.size()));
}
std::atomic<bool> interrupted{false};
static_assert(std::atomic<bool>::is_always_lock_free);
extern "C" void interrupt_handler(int) { interrupted.store(true, std::memory_order_relaxed); }
#ifdef _WIN32
struct ConsoleEncoding {
    UINT previous{GetConsoleOutputCP()};
    bool changed{false};
    ConsoleEncoding() {
        DWORD mode = 0;
        const bool console = GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &mode) ||
            GetConsoleMode(GetStdHandle(STD_ERROR_HANDLE), &mode);
        if (console && previous != CP_UTF8) { changed = SetConsoleOutputCP(CP_UTF8) != FALSE; }
    }
    ~ConsoleEncoding() { if (changed) { SetConsoleOutputCP(previous); } }
};
BOOL WINAPI console_handler(DWORD event) {
    if (event != CTRL_C_EVENT && event != CTRL_BREAK_EVENT) { return FALSE; }
    interrupted.store(true, std::memory_order_relaxed); return TRUE;
}
#endif
struct Signals {
    using Handler = void (*)(int);
    Handler previous;
#ifndef _WIN32
    Handler previous_pipe;
#endif
    Signals() : previous(std::signal(SIGINT, interrupt_handler)) {
        interrupted.store(false);
#ifdef _WIN32
        if (!SetConsoleCtrlHandler(console_handler, TRUE)) { throw std::runtime_error("无法注册 Ctrl+C 取消处理器"); }
#else
        previous_pipe = std::signal(SIGPIPE, SIG_IGN);
#endif
    }
    ~Signals() {
        std::signal(SIGINT, previous);
#ifdef _WIN32
        SetConsoleCtrlHandler(console_handler, FALSE);
#else
        std::signal(SIGPIPE, previous_pipe);
#endif
    }
};
std::filesystem::path executable_path(const char* argv0) {
#ifdef _WIN32
    std::vector<wchar_t> buffer(512);
    while (buffer.size() <= 32768) {
        const auto n = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (n == 0) { throw std::runtime_error("无法确定程序所在路径"); }
        if (n < buffer.size()) { return std::filesystem::path(std::wstring(buffer.data(), n)); }
        buffer.resize(buffer.size() * 2);
    }
    static_cast<void>(argv0);
    throw std::runtime_error("程序路径长度超过平台限制");
#else
    std::vector<char> buffer(512);
    while (buffer.size() <= 1024 * 1024) {
        const auto n = ::readlink("/proc/self/exe", buffer.data(), buffer.size());
        if (n < 0) { return std::filesystem::absolute(argv0); }
        if (static_cast<std::size_t>(n) < buffer.size()) { return std::filesystem::path(std::string(buffer.data(), static_cast<std::size_t>(n))); }
        buffer.resize(buffer.size() * 2);
    }
    throw std::runtime_error("程序路径长度超过平台限制");
#endif
}
int error_exit(const binlab::Error& error, bool output = false) {
    std::cerr << "错误 [" << error.component << "]：" << error.message;
    if (error.analyzer_id) { std::cerr << " [" << *error.analyzer_id << ']'; }
    std::cerr << '\n';
    using enum binlab::ErrorCode;
    if (error.code == Cancelled) { return 130; }
    if (output) { return 4; }
    switch (error.code) {
    case InvalidArgument: case InvalidConfiguration: case UnsupportedOperation: return 2;
    case FileNotFound: case FileAccessDenied: case ReadFailed: case EmptyInput: case DecodeFailed: return 3;
    case WriteFailed: case StorageExhausted: case SerializationFailed: return 4;
    case AnalysisFailed: return 1;
    default: return 5;
    }
}
bool terminal(binlab::TaskStatus status) {
    return status == binlab::TaskStatus::Completed || status == binlab::TaskStatus::Failed || status == binlab::TaskStatus::Cancelled;
}
bool interactive_stderr() noexcept {
#ifdef _WIN32
    DWORD mode = 0; return GetConsoleMode(GetStdHandle(STD_ERROR_HANDLE), &mode) != FALSE;
#else
    return ::isatty(STDERR_FILENO) != 0;
#endif
}
class ChineseFormatter final : public CLI::Formatter {
public:
    std::string make_usage(const CLI::App* app, std::string name) const override {
        if (!name.empty()) { name = "用法：" + name; }
        return CLI::Formatter::make_usage(app, std::move(name));
    }
};
void configure_chinese_help(CLI::App& app, const std::shared_ptr<CLI::Formatter>& formatter) {
    app.formatter(formatter);
    app.set_help_flag("-h,--help", "显示此帮助并退出");
    for (auto* option : app.get_options()) { option->group("选项"); }
    for (auto* subcommand : app.get_subcommands({})) {
        subcommand->group("子命令"); configure_chinese_help(*subcommand, formatter);
    }
}
std::string parse_error_message(const CLI::ParseError& error) {
    std::string message = error.what();
    const std::pair<std::string_view, std::string_view> translations[]{
        {"The following arguments were not expected: ", "存在未知或多余参数："},
        {"The following argument was not expected: ", "存在未知或多余参数："},
        {" is required", " 为必填项"}, {"A subcommand", "子命令"},
        {"Could not convert: ", "参数类型转换失败："},
        {"The value ", "参数值 "}, {" is not an allowed value for ", " 不适用于 "},
        {"Expected exactly ", "要求恰好 "}, {"Expected at least ", "要求至少 "},
        {"Requires at least ", "要求至少 "}, {" subcommands", " 个子命令"},
        {" arguments to ", " 个参数，选项为 "}, {", got ", "，实际收到 "},
        {"At least ", "至少 "}, {"At most ", "至多 "}, {" required but received ", " 个参数，实际收到 "},
        {"not in ", "必须属于 "}, {" not allowed", " 不允许"}, {" missing", " 缺失"},
        {"TEXT", "文本"}, {"INT", "整数"}};
    for (const auto& [from, to] : translations) {
        std::size_t position = 0;
        while ((position = message.find(from, position)) != std::string::npos) {
            message.replace(position, from.size(), to); position += to.size();
        }
    }
    return message;
}
}

int main(int argc, char** argv) {
#ifdef _WIN32
    ConsoleEncoding console_encoding;
#endif
    CLI::App app{"BinLab 流式二进制分析工具"};
    app.set_version_flag("-v,--version", "BinLab " + std::string(binlab::version()), "显示程序版本并退出");
    auto* version = app.add_subcommand("version", "显示版本和编译器信息");
    auto* analyzers = app.add_subcommand("analyzers", "查询内置分析器")->require_subcommand(1);
    auto* list = analyzers->add_subcommand("list", "列出可用分析器");
    auto* info = analyzers->add_subcommand("info", "查看分析器说明和参数");
    std::string analyzer_id;
    info->add_option("id", analyzer_id, "分析器稳定标识，例如 ng")->required();
    auto* config = app.add_subcommand("config", "配置管理")->require_subcommand(1);
    auto* validate = config->add_subcommand("validate", "验证 TOML 中的全部分析集合和参数");
    std::string validate_path;
    validate->add_option("file,-c,--config", validate_path, "待验证的 TOML 配置文件")->required();
    auto* analyze = app.add_subcommand("analyze", "分析文件；输入为 '-' 时读取标准输入");
    std::string input, config_path, mode, input_format = "binary", output = "-", result_format = "text", memory_limit, temp_dir;
    std::vector<std::string> ids, overrides;
    std::int64_t workers = 0;
    bool quiet = false, detail = false;
    analyze->add_option("input", input, "输入文件路径，或 '-' 表示标准输入")->required();
    analyze->add_option("-c,--config", config_path, "指定 TOML 配置文件");
    auto* mode_option = analyze->add_option("-m,--mode", mode, "分析集合；与 --analyze 合并去重，默认 simple");
    analyze->add_option("-a,--analyze", ids, "分析器标识列表，逗号分隔，保留顺序并去重")->delimiter(',');
    analyze->add_option("--set", overrides, "覆盖分析器参数，例如 ng.top_k=10");
    analyze->add_option("--input-format", input_format, "输入编码：binary、hex 或 base64，默认 binary")->type_name("文本")->check(CLI::IsMember({"binary", "hex", "base64"}));
    analyze->add_option("-o,--output", output, "输出文件；'-' 表示标准输出，默认 '-'");
    analyze->add_option("--result-format", result_format, "结果格式：text 或 json，默认 text")->type_name("文本")->check(CLI::IsMember({"text", "json"}));
    auto* memory_option = analyze->add_option("--memory-limit", memory_limit, "内存预算：auto、字节数、MiB、GiB 或百分比");
    auto* workers_option = analyze->add_option("--workers", workers, "工作线程数量上限");
    auto* temp_option = analyze->add_option("--temp-dir", temp_dir, "已存在的临时文件父目录");
    analyze->add_flag("-q,--quiet", quiet, "不显示进度；诊断仍写入标准错误");
    analyze->add_flag("--detail", detail, "完整展示 Text 的已生成结果和参数，长内容换行；不改变 top_k 或 JSON");
    auto formatter = std::make_shared<ChineseFormatter>();
    for (const auto& [key, value] : std::initializer_list<std::pair<std::string, std::string>>{
        {"Usage", "用法"}, {"OPTIONS", "选项"}, {"POSITIONALS", "位置参数"},
        {"SUBCOMMAND", "子命令"}, {"SUBCOMMANDS", "子命令"}, {"REQUIRED", "必填"},
        {"TEXT", "文本"}, {"INT", "整数"}, {"UINT", "非负整数"}, {"FLOAT", "实数"},
        {"Needs", "需要"}, {"Excludes", "互斥"}, {"Env", "环境变量"}}) { formatter->label(key, value); }
    formatter->enable_description_formatting(false);
    configure_chinese_help(app, formatter);
    try {
        argv = app.ensure_utf8(argv);
        app.parse(argc, argv);
        if (version->parsed() || argc == 1) {
            std::cout << "BinLab " << binlab::version() << '\n';
            if (version->parsed()) {
#ifdef __GNUC__
                std::cout << "编译器：GCC " << __VERSION__ << '\n';
#elif defined(_MSC_VER)
                std::cout << "编译器：MSVC " << _MSC_VER << '\n';
#endif
            }
            return 0;
        }
        if (list->parsed() || info->parsed()) {
            bool found = false;
            for (const auto& item : binlab::available_analyzers()) {
                if (info->parsed() && item.id != analyzer_id) { continue; }
                found = true; std::cout << item.id << "\t" << item.name << '\n';
                if (info->parsed()) { std::cout << item.description << '\n' << item.parameter_help << '\n'; }
            }
            if (!found) { std::cerr << "未知分析器：" << analyzer_id << '\n'; return 2; }
            return 0;
        }
        if (validate->parsed()) {
            const auto loaded = binlab::Configuration::load(utf8_path(validate_path));
            if (!loaded) { return error_exit(loaded.error()); }
            std::cout << "配置验证通过，共 " << loaded->feature_sets().size() << " 个分析集合\n"; return 0;
        }
        if (!analyze->parsed()) { std::cout << app.help(); return 0; }
        binlab::BinLabOptions options;
        if (!config_path.empty()) { options.config_file = utf8_path(config_path); }
        else {
            const auto default_config = executable_path(argv[0]).parent_path() / "binlab.toml";
            if (std::filesystem::exists(default_config)) { options.config_file = default_config; }
        }
        auto application = binlab::BinLab::create(options);
        if (!application) { return error_exit(application.error()); }
        binlab::SelectionOptions selection;
        if (mode_option->count()) { selection.mode = mode; }
        selection.analyses = std::move(ids);
        if (memory_option->count()) { selection.runtime.emplace("memory_limit", binlab::ConfigValue(memory_limit)); }
        if (workers_option->count()) { selection.runtime.emplace("workers", binlab::ConfigValue(workers)); }
        if (temp_option->count()) { selection.runtime.emplace("temp_dir", binlab::ConfigValue(temp_dir)); }
        for (const auto& override : overrides) {
            const auto dot = override.find('.'), equal = override.find('=');
            if (dot == std::string::npos || equal == std::string::npos || dot == 0 || equal <= dot + 1) {
                std::cerr << "--set 格式应为 分析器.参数=TOML值，例如 ng.top_k=10\n"; return 2;
            }
            auto value = binlab::parse_config_value(std::string_view(override).substr(equal + 1));
            if (!value) { return error_exit(value.error()); }
            selection.parameters[override.substr(0, dot)].insert_or_assign(override.substr(dot + 1, equal - dot - 1), std::move(*value));
        }
        // Validate before opening/reading input; the Core owns all merge rules.
        const auto effective = application->resolve(selection);
        if (!effective) { return error_exit(effective.error()); }
        binlab::InputSpec source;
        source.format = input_format == "binary" ? binlab::InputFormat::Binary : input_format == "hex" ? binlab::InputFormat::Hex : binlab::InputFormat::Base64;
        if (input == "-") {
            auto stdin_source = binlab::StdinSource::open(); if (!stdin_source) { return error_exit(stdin_source.error()); }
            source.source = std::move(*stdin_source);
        } else {
            auto file_source = binlab::FileSource::open(utf8_path(input)); if (!file_source) { return error_exit(file_source.error()); }
            source.source = std::move(*file_source);
        }
        auto task = application->create_task(std::move(source), selection);
        if (!task) { return error_exit(task.error()); }
        Signals signals;
        const bool progress = !quiet && interactive_stderr();
        const auto started = task->start(); if (!started) { return error_exit(started.error()); }
        while (true) {
            if (interrupted.load()) { task->request_cancel(); }
            const auto snapshot = task->snapshot();
            if (progress) { std::cerr << "\r已读取 " << snapshot.raw_bytes << " 字节；已解码 " << snapshot.decoded_bytes << " 字节" << std::flush; }
            if (terminal(snapshot.status)) { break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        if (progress) { std::cerr << '\n'; }
        const auto report = task->wait(); if (!report) { return error_exit(report.error()); }
        for (const auto& diagnostic : report->diagnostics) {
            const auto owner = std::find_if(report->analyzers.begin(), report->analyzers.end(), [&](const auto& a) { return diagnostic.analyzer_id == a.id; });
            const char* severity = diagnostic.severity == binlab::DiagnosticSeverity::Info ? "说明" : diagnostic.severity == binlab::DiagnosticSeverity::Warning ? "警告" : "错误";
            std::cerr << severity;
            if (owner != report->analyzers.end()) { std::cerr << "（" << owner->name << "）"; }
            std::cerr << "：" << diagnostic.message << '\n';
        }
        if (report->dropped_diagnostics) { std::cerr << "已丢弃的诊断数量：" << report->dropped_diagnostics << '\n'; }
        for (const auto& summary : report->analyzers) { if (summary.error) { std::cerr << summary.name << "：" << summary.error->message << '\n'; } }
        if (report->status == binlab::TaskStatus::Cancelled || interrupted.load()) { return 130; }
        if (report->status != binlab::TaskStatus::Completed) {
            return report->error ? error_exit(*report->error) : 5;
        }
        std::stop_source export_cancel;
        std::jthread monitor([&](std::stop_token stop) {
            while (!stop.stop_requested()) {
                if (interrupted.load()) { export_cancel.request_stop(); return; }
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
        });
        const auto format = result_format == "json" ? binlab::ExportFormat::Json : binlab::ExportFormat::Text;
        if (output == "-") {
#ifdef _WIN32
            if (_setmode(_fileno(stdout), _O_BINARY) == -1) { std::cerr << "无法设置标准输出模式\n"; return 4; }
#endif
        }
        const auto exported = output == "-" ? task->export_to(std::cout, format, export_cancel.get_token(), {detail}) :
            task->export_to(utf8_path(output), format, export_cancel.get_token(), {detail});
        if (!exported) { return error_exit(exported.error(), true); }
        return report->has_analyzer_errors ? 1 : 0;
    } catch (const CLI::ParseError& e) {
        if (e.get_exit_code() == 0) { return app.exit(e); }
        std::cerr << "命令行参数错误：" << parse_error_message(e) << "\n使用 --help 查看帮助。\n";
        return 2;
    }
    catch (const std::exception& e) { std::cerr << "内部错误：" << e.what() << '\n'; return 5; }
}
