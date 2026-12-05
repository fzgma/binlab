#include <binlab/binlab.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>

namespace {

void check(bool condition, const char* expression, int line) {
    if (!condition) {
        throw std::runtime_error(std::string("Line ") + std::to_string(line) + ": " + expression);
    }
}

// Unlike assert(), these checks remain enabled in Release builds.
#define CHECK(...) check(static_cast<bool>((__VA_ARGS__)), #__VA_ARGS__, __LINE__)

void test_errors() {
    const binlab::Error error{binlab::ErrorCode::InvalidArgument, "bad argument", "test",
                              std::string("test-analyzer"),
                              binlab::ErrorOffset{binlab::OffsetKind::RawSource, 42}};
    CHECK(error.code == binlab::ErrorCode::InvalidArgument);
    CHECK(error.message == "bad argument");
    CHECK(error.component == "test");
    CHECK(error.analyzer_id == "test-analyzer");
    CHECK(error.offset && error.offset->value == 42);
    CHECK(error.offset->kind == binlab::OffsetKind::RawSource);
    CHECK(binlab::ErrorCode::InvalidArgument != binlab::ErrorCode::InvalidConfiguration);
    CHECK(binlab::ErrorCode::InternalError != binlab::ErrorCode::InvalidConfiguration);
    const binlab::Error fallback;
    CHECK(fallback.code == binlab::ErrorCode::InternalError);
    CHECK(!fallback.offset && !fallback.analyzer_id);

    const std::expected<int, binlab::Error> success{7};
    const std::expected<int, binlab::Error> failure{std::unexpected(error)};
    CHECK(success && *success == 7);
    CHECK(!failure && failure.error().message == "bad argument");
    const std::expected<void, binlab::Error> done;
    const std::expected<void, binlab::Error> rejected{std::unexpected(error)};
    CHECK(done.has_value());
    CHECK(!rejected && rejected.error().offset->value == 42);

    const binlab::Diagnostic warning{binlab::DiagnosticSeverity::Warning,
        "test.degraded", "fallback used", "test", std::nullopt, std::nullopt};
    CHECK(warning.severity == binlab::DiagnosticSeverity::Warning);
    CHECK(warning.code == "test.degraded");
    CHECK(warning.message == "fallback used");
    CHECK(binlab::DiagnosticSeverity::Info != binlab::DiagnosticSeverity::Error);
    auto contextual = warning;
    contextual.offset = binlab::ErrorOffset{binlab::OffsetKind::DecodedStream, 7};
    CHECK(contextual.offset->kind == binlab::OffsetKind::DecodedStream);
    CHECK(contextual.offset->value == 7);
    const std::array input_codes{binlab::ErrorCode::FileNotFound,
        binlab::ErrorCode::FileAccessDenied, binlab::ErrorCode::ReadFailed,
        binlab::ErrorCode::EmptyInput, binlab::ErrorCode::DecodeFailed,
        binlab::ErrorCode::Cancelled};
    for (std::size_t left = 0; left < input_codes.size(); ++left) {
        for (std::size_t right = left + 1; right < input_codes.size(); ++right) {
            CHECK(input_codes[left] != input_codes[right]);
        }
    }
}

void test_input() {
    CHECK(binlab::InputFormat::Binary != binlab::InputFormat::Hex);
    CHECK(binlab::InputFormat::Base64 != binlab::InputFormat::Hex);
    const binlab::SourceInfo unknown{"stdin", std::nullopt};
    const binlab::SourceInfo empty{"empty", std::uint64_t{0}};
    CHECK(!unknown.size_bytes);
    CHECK(empty.size_bytes && *empty.size_bytes == 0);

    const binlab::SourceRange empty_range{0, 0};
    const binlab::SourceRange valid{4, 9};
    const binlab::SourceRange invalid{9, 4};
    const auto max = std::numeric_limits<std::uint64_t>::max();
    CHECK(empty_range.is_valid() && empty_range.size() == 0);
    CHECK(valid.is_valid() && valid.size() == 5);
    CHECK(!invalid.is_valid() && !invalid.size());
    CHECK(binlab::SourceRange{0, max}.size() == max);
    CHECK(binlab::SourceRange{max, max}.size() == 0);
    CHECK(!binlab::SourceRange{max, 0}.size());

    const std::array bytes{std::byte{0x00}, std::byte{0x0A}, std::byte{0xFF}};
    const binlab::DataEvent event{bytes, 100, {200, 212}};
    CHECK(event.bytes.size() == 3);
    CHECK(event.bytes.data() == bytes.data());
    CHECK(event.bytes[1] == std::byte{0x0A});
    CHECK(event.stream_offset == 100);
    CHECK(event.source_range.size() == 12);
    CHECK(binlab::DataEvent{}.bytes.empty());
    const binlab::ReadResult last_read{3, true};
    CHECK(last_read.bytes_read == 3 && last_read.eof);
}

void test_output() {
    using binlab::MetricValue;
    using binlab::ResultValueType;
    const std::array<MetricValue, 5> values{
        true, std::int64_t{-9}, std::uint64_t{9}, 1.5, std::string("value")};
    const std::array types{ResultValueType::Boolean, ResultValueType::Integer,
        ResultValueType::UnsignedInteger, ResultValueType::FloatingPoint, ResultValueType::String};
    for (std::size_t index = 0; index < values.size(); ++index) {
        CHECK(binlab::value_type(values[index]) == types[index]);
    }
    CHECK(std::get<bool>(values[0]));
    CHECK(std::get<std::int64_t>(values[1]) == -9);
    CHECK(std::get<std::uint64_t>(values[2]) == 9);
    CHECK(std::get<double>(values[3]) == 1.5);
    CHECK(std::get<std::string>(values[4]) == "value");
    const binlab::ResultMetric metric{"byte_count", "Byte count", std::uint64_t{9}, "bytes"};
    CHECK(metric.id != metric.name && metric.unit == "bytes");

    binlab::ResultTableDescriptor table{"summary", "Summary", {}, std::nullopt};
    for (std::size_t index = 0; index < types.size(); ++index) {
        table.columns.push_back({"column_" + std::to_string(index), "Column", types[index], std::nullopt});
    }
    const binlab::ResultRow row{{values.begin(), values.end()}};
    CHECK(binlab::validate_result_row(table, row));
    CHECK(!table.total_rows);
    table.total_rows = 0;
    CHECK(table.total_rows && *table.total_rows == 0);
    auto missing = row;
    missing.values.pop_back();
    const auto rejected = binlab::validate_result_row(table, missing);
    CHECK(!rejected && rejected.error().code == binlab::ErrorCode::InvalidArgument);
    CHECK(rejected.error().component == "result");
    auto extra = row;
    extra.values.push_back(false);
    CHECK(!binlab::validate_result_row(table, extra));
    auto wrong_type = row;
    wrong_type.values[1] = std::uint64_t{9};
    CHECK(!binlab::validate_result_row(table, wrong_type));
    auto floating_row = row;
    for (const double invalid : {std::numeric_limits<double>::quiet_NaN(),
             std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity()}) {
        floating_row.values[3] = invalid;
        const auto invalid_result = binlab::validate_result_row(table, floating_row);
        CHECK(!invalid_result && invalid_result.error().code == binlab::ErrorCode::InvalidArgument);
    }
    for (const double finite : {0.0, -0.0, std::numeric_limits<double>::lowest(),
             std::numeric_limits<double>::max()}) {
        floating_row.values[3] = finite;
        CHECK(binlab::validate_result_row(table, floating_row));
    }
    CHECK(binlab::validate_result_row(binlab::ResultTableDescriptor{}, binlab::ResultRow{}));
    CHECK(binlab::AnalysisStatus::Success != binlab::AnalysisStatus::Partial);
    CHECK(binlab::AnalysisStatus::Failed != binlab::AnalysisStatus::Skipped);
    CHECK(binlab::AnalysisStatus::Cancelled != binlab::AnalysisStatus::Partial);
}

void test_config() {
    using Value = binlab::ConfigValue;
    static_assert(!std::is_default_constructible_v<Value>);
    static_assert(!std::is_convertible_v<bool, Value>);
    static_assert(!std::is_convertible_v<std::int64_t, Value>);
    static_assert(!std::is_constructible_v<Value, unsigned int>);
    static_assert(!std::is_constructible_v<Value, float>);
    static_assert(!std::is_constructible_v<Value, const char*>);
    static_assert(std::is_copy_constructible_v<Value> && std::is_copy_assignable_v<Value>);
    static_assert(std::is_nothrow_move_constructible_v<Value> && std::is_nothrow_move_assignable_v<Value>);

    const Value boolean{true};
    const Value integer{std::int64_t{-123}};
    const Value floating{2.5};
    const Value string{std::string("hello")};
    CHECK(boolean.type() == Value::Type::Boolean && boolean.get<bool>());
    CHECK(integer.type() == Value::Type::Integer && integer.get<std::int64_t>() == -123);
    CHECK(floating.type() == Value::Type::FloatingPoint && floating.get<double>() == 2.5);
    CHECK(string.type() == Value::Type::String && string.get<std::string>() == "hello");
    CHECK(Value{"literal"}.get<std::string>() == "literal");
    CHECK(Value{""}.get<std::string>().empty());
    CHECK(Value{"a\0b"}.get<std::string>() == std::string("a\0b", 3));
    const char raw_text[]{'a', 'b'};
    CHECK(Value{raw_text}.get<std::string>() == "ab");
    CHECK(!integer.is<double>() && !integer.is<bool>());
    CHECK(integer.get_if<double>() == nullptr);
    CHECK(integer.get_if<std::int64_t>() && *integer.get_if<std::int64_t>() == -123);
    bool threw = false;
    try {
        static_cast<void>(integer.get<double>());
    } catch (const std::bad_variant_access&) {
        threw = true;
    }
    CHECK(threw);

    Value array{Value::Array{boolean, integer, string}};
    CHECK(array.type() == Value::Type::Array && array.get<Value::Array>().size() == 3);
    CHECK(Value{Value::Array{}}.get<Value::Array>().empty());
    CHECK(Value{Value::Table{}}.get<Value::Table>().empty());
    Value nested{Value::Table{
        {"enabled", boolean},
        {"analyzer", Value{Value::Table{{"parameters", array}}}}
    }};
    CHECK(nested.type() == Value::Type::Table);
    const auto& parameters = nested.get<Value::Table>().at("analyzer").get<Value::Table>().at("parameters");
    CHECK(parameters.is<Value::Array>());
    CHECK(parameters.get<Value::Array>()[1].get<std::int64_t>() == -123);
    auto copy = nested;
    copy.get<Value::Table>().insert_or_assign("enabled", Value{false});
    CHECK(nested.get<Value::Table>().at("enabled").get<bool>());
    CHECK(!copy.get<Value::Table>().at("enabled").get<bool>());
    auto moved = std::move(copy);
    CHECK(moved.is<Value::Table>());
    array = moved;
    CHECK(array.is<Value::Table>());
    array = Value{std::int64_t{99}};
    CHECK(array.get<std::int64_t>() == 99);
    *array.get_if<std::int64_t>() = 100;
    CHECK(array.get<std::int64_t>() == 100);
    CHECK(array.get_if<bool>() == nullptr);
    CHECK(binlab::version() == "0.1.0");
}

} // namespace

int main() {
    try {
        test_errors();
        test_input();
        test_output();
        test_config();
        std::cout << "All foundation checks passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
