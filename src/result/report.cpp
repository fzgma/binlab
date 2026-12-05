#include <binlab/report.hpp>

#include <array>
#include <cmath>
#include <cstddef>

namespace binlab {

std::optional<ResultValueType> value_type(const MetricValue& value) noexcept {
    if (value.valueless_by_exception()) {
        return std::nullopt;
    }
    constexpr std::array types{
        ResultValueType::Boolean, ResultValueType::Integer,
        ResultValueType::UnsignedInteger, ResultValueType::FloatingPoint,
        ResultValueType::String
    };
    static_assert(types.size() == std::variant_size_v<MetricValue>);
    return types[value.index()];
}

std::expected<void, Error> validate_result_row(
    const ResultTableDescriptor& table, const ResultRow& row) {
    if (table.columns.size() != row.values.size()) {
        return std::unexpected(Error{
            ErrorCode::InvalidArgument, "行单元格数量与表格列数不匹配",
            "result", std::nullopt, std::nullopt});
    }
    for (std::size_t index = 0; index < row.values.size(); ++index) {
        if (value_type(row.values[index]) != table.columns[index].type) {
            return std::unexpected(Error{
                ErrorCode::InvalidArgument, "行单元格类型与列声明不匹配：" + table.columns[index].id,
                "result", std::nullopt, std::nullopt});
        }
        if (const auto* number = std::get_if<double>(&row.values[index]);
            number != nullptr && !std::isfinite(*number)) {
            return std::unexpected(Error{
                ErrorCode::InvalidArgument, "表格单元格不是有限数值：" + table.columns[index].id,
                "result", std::nullopt, std::nullopt});
        }
    }
    return {};
}

} // namespace binlab
