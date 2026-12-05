#include <binlab/configuration.hpp>
#include <toml++/toml.hpp>
#include "analyzer/builtin.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <fstream>
#include <limits>
#include <set>
#include <stdexcept>
#include <utility>

namespace binlab {
namespace {
struct Invalid { Error error; };
std::filesystem::path utf8_path(std::string_view text) {
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(text.data()), text.size()));
}
[[noreturn]] void invalid(std::string message) {
    throw Invalid{{ErrorCode::InvalidConfiguration, std::move(message), "configuration", {}, {}}};
}
void need(bool ok, const std::string& message) { if (!ok) { invalid(message); } }
ConfigValue convert(const toml::node& node, const std::string& path, unsigned depth = 0) {
    need(depth < 64, path + "：嵌套深度超过 64");
    if (const auto* v = node.as_boolean()) { return ConfigValue(v->get()); }
    if (const auto* v = node.as_integer()) { return ConfigValue(v->get()); }
    if (const auto* v = node.as_floating_point()) {
        need(std::isfinite(v->get()), path + "：浮点值必须为有限数值"); return ConfigValue(v->get());
    }
    if (const auto* v = node.as_string()) { return ConfigValue(v->get()); }
    if (const auto* array = node.as_array()) {
        ConfigValue::Array out;
        for (const auto& value : *array) { out.push_back(convert(value, path + "[]", depth + 1)); }
        return ConfigValue(std::move(out));
    }
    if (const auto* table = node.as_table()) {
        ConfigValue::Table out;
        for (const auto& [key, value] : *table) { out.emplace(std::string(key.str()), convert(value, path + "." + std::string(key.str()), depth + 1)); }
        return ConfigValue(std::move(out));
    }
    invalid(path + "：不支持 TOML 日期或时间类型；如需文本，请使用带引号的字符串");
}
template<class T> const T& as(const ConfigValue& value, const std::string& path) {
    const auto* result = value.get_if<T>(); need(result != nullptr, path + "：值类型不正确"); return *result;
}
const ConfigValue* find(const ConfigValue::Table& table, std::string_view key) {
    const auto it = table.find(key); return it == table.end() ? nullptr : &it->second;
}
void fields(const ConfigValue::Table& table, std::initializer_list<std::string_view> allowed, const std::string& path) {
    for (const auto& [key, value] : table) {
        static_cast<void>(value);
        need(std::find(allowed.begin(), allowed.end(), key) != allowed.end(), path + "：未知字段 " + key);
    }
}
void merge(ConfigValue::Table& target, const ConfigValue::Table& source) {
    for (const auto& [key, value] : source) {
        auto it = target.find(key);
        if (it != target.end() && it->second.is<ConfigValue::Table>() && value.is<ConfigValue::Table>()) {
            merge(it->second.get<ConfigValue::Table>(), value.get<ConfigValue::Table>());
        } else { target.insert_or_assign(key, value); }
    }
}
void merge(AnalyzerParameters& target, const AnalyzerParameters& source) {
    for (const auto& [id, value] : source) { merge(target[id], value); }
}
std::vector<std::string> strings(const ConfigValue& value, const std::string& path) {
    std::vector<std::string> out;
    for (const auto& item : as<ConfigValue::Array>(value, path)) {
        auto id = as<std::string>(item, path + "[]"); need(!id.empty(), path + "：标识不能为空");
        if (std::find(out.begin(), out.end(), id) == out.end()) { out.push_back(std::move(id)); }
    }
    return out;
}
ConfigValue list(std::initializer_list<std::int64_t> values) {
    ConfigValue::Array out; for (const auto n : values) { out.emplace_back(n); } return ConfigValue(std::move(out));
}
AnalyzerParameters parameters(const ConfigValue& value, const std::string& path) {
    AnalyzerParameters out;
    for (const auto& [id, item] : as<ConfigValue::Table>(value, path)) { out.emplace(id, as<ConfigValue::Table>(item, path + "." + id)); }
    return out;
}
std::uint64_t unsigned_integer(const ConfigValue& value, const std::string& key, bool zero = false) {
    const auto n = as<std::int64_t>(value, key); need(n >= (zero ? 0 : 1), key + "：超出允许范围"); return static_cast<std::uint64_t>(n);
}
void memory(RuntimeOptions& out, const ConfigValue& value) {
    out.memory_limit.reset(); out.memory_percent.reset();
    if (value.is<std::int64_t>()) { out.memory_limit = unsigned_integer(value, "memory_limit", true); return; }
    auto text = as<std::string>(value, "memory_limit");
    text.erase(std::remove_if(text.begin(), text.end(), [](char c) { return c == ' ' || c == '\t'; }), text.end());
    if (text == "auto") { return; }
    std::uint64_t n = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), n);
    need(parsed.ec == std::errc{} && parsed.ptr != text.data(), "memory_limit 配置无效");
    const std::string_view suffix(parsed.ptr, static_cast<std::size_t>(text.data() + text.size() - parsed.ptr));
    if (suffix == "%") { need(n >= 1 && n <= 100, "memory_limit 百分比必须在 1～100 之间"); out.memory_percent = static_cast<unsigned>(n); return; }
    std::uint64_t factor = 1;
    if (suffix == "MiB") { factor = 1024 * 1024; }
    else if (suffix == "GiB") { factor = 1024ULL * 1024 * 1024; }
    else { need(suffix.empty() || suffix == "B", "memory_limit 支持 B、MiB、GiB、% 或 auto"); }
    need(n <= std::numeric_limits<std::uint64_t>::max() / factor, "memory_limit 数值溢出"); out.memory_limit = n * factor;
}
void runtime(RuntimeOptions& out, const ConfigValue::Table& values) {
    const std::map<std::string_view, std::size_t RuntimeOptions::*> sizes{
        {"chunk_bytes", &RuntimeOptions::chunk_bytes}, {"analyzer_queue_bytes", &RuntimeOptions::analyzer_queue_bytes},
        {"analyzer_queue_events", &RuntimeOptions::analyzer_queue_events}, {"shared_input_bytes", &RuntimeOptions::shared_input_bytes},
        {"scheduling_quantum", &RuntimeOptions::scheduling_quantum}, {"result_queue_bytes", &RuntimeOptions::result_queue_bytes},
        {"result_queue_commands", &RuntimeOptions::result_queue_commands}, {"serialization_block_bytes", &RuntimeOptions::serialization_block_bytes},
        {"max_result_record_bytes", &RuntimeOptions::max_result_record_bytes}, {"max_table_columns", &RuntimeOptions::max_table_columns},
        {"max_identifier_bytes", &RuntimeOptions::max_identifier_bytes}, {"max_analyzers", &RuntimeOptions::max_analyzers},
        {"max_diagnostics", &RuntimeOptions::max_diagnostics}, {"max_diagnostic_message_bytes", &RuntimeOptions::max_diagnostic_message_bytes}};
    for (const auto& [key, value] : values) {
        if (key == "memory_limit") { memory(out, value); }
        else if (key == "workers") {
            const auto n = unsigned_integer(value, key); need(n <= std::numeric_limits<std::size_t>::max(), "workers 超出平台容量范围");
            out.workers = static_cast<std::size_t>(n);
        }
        else if (key == "temp_dir") { out.temporary_directory = utf8_path(as<std::string>(value, key)); }
        else {
            const auto it = sizes.find(key); need(it != sizes.end(), "runtime：未知字段 " + key);
            const auto n = unsigned_integer(value, key, key == "max_diagnostics" || key == "max_diagnostic_message_bytes");
            need(n <= std::numeric_limits<std::size_t>::max(), key + "：超出平台容量范围"); out.*(it->second) = static_cast<std::size_t>(n);
        }
    }
    need(out.chunk_bytes <= out.analyzer_queue_bytes && out.chunk_bytes <= out.shared_input_bytes &&
        out.serialization_block_bytes <= out.result_queue_bytes && out.max_result_record_bytes >= 128 &&
        out.max_result_record_bytes <= std::numeric_limits<std::size_t>::max() / 8 &&
        out.max_identifier_bytes <= out.max_result_record_bytes / 8, "运行缓冲区容量配置相互冲突");
}
void validate(const AnalyzerParameters& params) {
    AnalyzerRegistry registry;
    const auto added = register_builtin_analyzers(registry); if (!added) { throw Invalid{added.error()}; } registry.seal();
    for (const auto& [id, values] : params) {
        auto analyzer = registry.create(id); need(analyzer.has_value(), "未知分析器：" + id);
        const auto plan = (*analyzer)->plan(values, {});
        if (!plan) { auto error = plan.error(); error.analyzer_id = id; error.code = ErrorCode::InvalidConfiguration; throw Invalid{std::move(error)}; }
    }
}
struct Set {
    std::string description;
    std::optional<std::string> parent;
    std::vector<std::string> analyses, exclude;
    AnalyzerParameters params;
};
}

std::vector<AnalyzerInfo> available_analyzers() {
    AnalyzerRegistry registry; const auto added = register_builtin_analyzers(registry);
    if (!added) { throw std::runtime_error(added.error().message); } registry.seal();
    std::vector<AnalyzerInfo> result;
    for (const auto& desc : registry.descriptors()) {
        AnalyzerInfo info{desc.id, desc.name, desc.description, {}, "无可配置参数"};
        if (desc.id == "ac" || desc.id == "mi") {
            info.default_parameters.emplace("lags", desc.id == "ac" ? list({1,2,4,8,16,32,64}) : list({1,2,4,8,16,32}));
            info.parameter_help = "lags：1～64 个不重复整数，范围 1～65536";
        } else if (desc.id == "ng" || desc.id == "rbd") {
            const bool gram = desc.id == "ng";
            info.default_parameters.emplace(gram ? "sizes" : "block_sizes", gram ? list({2,3,4}) : list({16,32,64}));
            info.default_parameters.emplace("top_k", ConfigValue(std::int64_t{gram ? 200 : 100}));
            info.parameter_help = gram ? "sizes：1～16 个不重复整数，范围 2～64；top_k：1～100000" : "block_sizes：1～8 个不重复整数，范围 16～1048576；top_k：1～100000";
        } else if (desc.id == "cmp") {
            info.default_parameters.emplace("codecs", ConfigValue(ConfigValue::Array{ConfigValue("zlib"), ConfigValue("zstd")}));
            info.parameter_help = "codecs：从 [\"zlib\", \"zstd\"] 中选择非空、不重复的子集；压缩级别固定";
        }
        result.push_back(std::move(info));
    }
    return result;
}

struct Configuration::Impl {
    std::string default_mode{"simple"};
    std::map<std::string, Set, std::less<>> sets;
    AnalyzerParameters globals;
    ConfigValue::Table runtime_values;
    Impl() {
        sets.emplace("simple", Set{"基础字节统计", {}, {"freq","ent","men","chi"}, {}, {}});
        sets.emplace("full", Set{"全部内置分析器", {}, {"freq","ent","men","chi","ac","mi","ng","rbd","cmp"}, {}, {}});
        for (auto& info : available_analyzers()) { globals.emplace(std::move(info.id), std::move(info.default_parameters)); }
    }
    Set expand(const std::string& name) const {
        const auto it = sets.find(name); need(it != sets.end(), "未知分析集合：" + name);
        Set result = it->second;
        if (result.parent) {
            const auto parent = sets.find(*result.parent);
            need(parent != sets.end(), "未知父集合：" + *result.parent);
            need(!parent->second.parent, "分析集合只允许一层继承，发现循环或多层继承：" + name);
            Set combined = parent->second;
            for (const auto& id : result.analyses) {
                if (std::find(combined.analyses.begin(), combined.analyses.end(), id) == combined.analyses.end()) { combined.analyses.push_back(id); }
            }
            combined.exclude.insert(combined.exclude.end(), result.exclude.begin(), result.exclude.end());
            merge(combined.params, result.params); combined.description = result.description; combined.parent = result.parent;
            result = std::move(combined);
        }
        std::erase_if(result.analyses, [&](const auto& id) { return std::find(result.exclude.begin(), result.exclude.end(), id) != result.exclude.end(); });
        return result;
    }
};
Configuration::Configuration(std::shared_ptr<const Impl> impl) : impl_(std::move(impl)) {}
Configuration Configuration::defaults() { return Configuration(std::make_shared<Impl>()); }

std::expected<Configuration, Error> Configuration::parse(std::string_view input, const std::filesystem::path& base) {
    try {
        need(input.size() <= 4 * 1024 * 1024, "配置大小超过 4 MiB");
        const auto parsed = toml::parse(input);
        const auto root = convert(parsed, "config").get<ConfigValue::Table>();
        fields(root, {"default_mode", "runtime", "parameters", "feature_sets"}, "config");
        auto impl = std::make_shared<Impl>();
        if (const auto* v = find(root, "default_mode")) { impl->default_mode = as<std::string>(*v, "default_mode"); }
        if (const auto* v = find(root, "parameters")) { merge(impl->globals, parameters(*v, "parameters")); }
        validate(impl->globals);
        if (const auto* v = find(root, "runtime")) {
            impl->runtime_values = as<ConfigValue::Table>(*v, "runtime");
            if (auto it = impl->runtime_values.find("temp_dir"); it != impl->runtime_values.end()) {
                auto path = utf8_path(as<std::string>(it->second, "runtime.temp_dir"));
                if (path.is_relative()) { path = (base.empty() ? std::filesystem::current_path() : base) / path; }
                const auto utf8 = path.lexically_normal().u8string();
                it->second = ConfigValue(std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size()));
            }
            RuntimeOptions options; runtime(options, impl->runtime_values);
        }
        if (const auto* v = find(root, "feature_sets")) {
            for (const auto& [name, item] : as<ConfigValue::Table>(*v, "feature_sets")) {
                need(!name.empty(), "分析集合名称为空");
                const std::string definition_path = "feature_sets." + name;
                const auto& definition = as<ConfigValue::Table>(item, definition_path);
                fields(definition, {"description", "extends", "analyses", "exclude", "parameters"}, "feature_sets." + name);
                const bool builtin = name == "simple" || name == "full";
                Set set = builtin ? impl->sets.at(name) : Set{};
                if (const auto* value = find(definition, "description")) { set.description = as<std::string>(*value, name + ".description"); }
                if (const auto* value = find(definition, "extends")) { need(!builtin, "内置分析集合的成员固定，请使用自定义集合修改成员"); set.parent = as<std::string>(*value, name + ".extends"); }
                if (const auto* value = find(definition, "analyses")) {
                    const auto ids = strings(*value, name + ".analyses");
                    need(!builtin || ids == set.analyses, "内置分析集合的成员固定，请使用自定义集合修改成员"); set.analyses = ids;
                }
                if (const auto* value = find(definition, "exclude")) { need(!builtin, "内置分析集合的成员固定，请使用自定义集合修改成员"); set.exclude = strings(*value, name + ".exclude"); }
                if (const auto* value = find(definition, "parameters")) { set.params = parameters(*value, name + ".parameters"); }
                impl->sets.insert_or_assign(name, std::move(set));
            }
        }
        for (const auto& [name, set] : impl->sets) {
            for (const auto& id : set.analyses) { need(impl->globals.contains(id), name + "：未知分析器 " + id); }
            for (const auto& id : set.exclude) { need(impl->globals.contains(id), name + "：排除列表包含未知分析器 " + id); }
            auto params = impl->globals; merge(params, set.params); validate(params);
            const auto expanded = impl->expand(name);
            auto inherited = impl->globals; merge(inherited, expanded.params); validate(inherited);
            need(!expanded.analyses.empty(), name + "：排除后分析集合为空");
        }
        need(impl->sets.contains(impl->default_mode), "default_mode 指定了未知集合：" + impl->default_mode);
        return Configuration(std::move(impl));
    } catch (const Invalid& e) { return std::unexpected(e.error); }
    catch (const toml::parse_error& e) { return std::unexpected(Error{ErrorCode::InvalidConfiguration,
        "TOML 语法错误，请检查第 " + std::to_string(e.source().begin.line) + " 行、第 " +
        std::to_string(e.source().begin.column) + " 列附近的配置", "configuration", {}, {}}); }
}
std::expected<Configuration, Error> Configuration::load(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) { return std::unexpected(Error{ErrorCode::InvalidConfiguration, "无法打开配置文件", "configuration", {}, {}}); }
    std::string text; std::array<char, 8192> buffer{};
    while (file) {
        file.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        text.append(buffer.data(), static_cast<std::size_t>(file.gcount()));
        if (text.size() > 4 * 1024 * 1024) { return std::unexpected(Error{ErrorCode::InvalidConfiguration, "配置大小超过 4 MiB", "configuration", {}, {}}); }
    }
    if (!file.eof()) { return std::unexpected(Error{ErrorCode::InvalidConfiguration, "读取配置文件失败", "configuration", {}, {}}); }
    return parse(text, std::filesystem::absolute(path).parent_path());
}
std::expected<EffectiveConfiguration, Error> Configuration::resolve(const SelectionOptions& options) const {
    try {
        std::vector<std::string> ids; AnalyzerParameters params = impl_->globals;
        if (options.mode || options.analyses.empty()) {
            const auto set = impl_->expand(options.mode.value_or(impl_->default_mode)); ids = set.analyses; merge(params, set.params);
        }
        for (const auto& id : options.analyses) { if (std::find(ids.begin(), ids.end(), id) == ids.end()) { ids.push_back(id); } }
        merge(params, options.parameters); validate(params);
        EffectiveConfiguration result;
        auto runtime_values = impl_->runtime_values; merge(runtime_values, options.runtime); runtime(result.runtime, runtime_values);
        need(!ids.empty() && ids.size() <= result.runtime.max_analyzers, "分析器选择为空或超过数量限制");
        for (const auto& id : ids) {
            need(params.contains(id), "未知分析器：" + id);
            need(id.size() <= result.runtime.max_identifier_bytes, "分析器标识长度超过配置限制");
            result.analyses.push_back({id, params.at(id)});
        }
        return result;
    } catch (const Invalid& e) { return std::unexpected(e.error); }
}
std::vector<FeatureSetInfo> Configuration::feature_sets() const {
    std::vector<FeatureSetInfo> result;
    for (const auto& [id, set] : impl_->sets) { result.push_back({id, set.description, set.parent, impl_->expand(id).analyses}); }
    return result;
}
std::expected<ConfigValue, Error> parse_config_value(std::string_view input) {
    try {
        need(input.size() <= 1024 * 1024, "覆盖参数值超过 1 MiB");
        const auto parsed = toml::parse("value = " + std::string(input));
        need(parsed.size() == 1 && parsed.contains("value"), "参数覆盖必须恰好包含一个 TOML 值");
        return convert(*parsed.get("value"), "override");
    } catch (const Invalid& e) { return std::unexpected(e.error); }
    catch (const toml::parse_error& e) { return std::unexpected(Error{ErrorCode::InvalidConfiguration,
        "覆盖参数值不是合法 TOML，请检查第 " + std::to_string(e.source().begin.line) + " 行、第 " +
        std::to_string(e.source().begin.column) + " 列附近的内容", "configuration", {}, {}}); }
}
}
