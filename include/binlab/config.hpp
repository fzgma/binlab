#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace binlab {

// Parser-neutral, owning recursive value. No null or TOML date/time alternatives.
// Future TOML parsing must reject native date/time values with
// InvalidConfiguration and identify the key/type. Quoted text stays a string.
// Construction is explicit and exact: use int64_t for integer literals and
// double for floating point. This prevents accidental bool/numeric conversions.
class ConfigValue {
public:
    using Array = std::vector<ConfigValue>;
    using Table = std::map<std::string, ConfigValue, std::less<>>;
    using Storage = std::variant<bool, std::int64_t, double, std::string, Array, Table>;
    enum class Type { Boolean, Integer, FloatingPoint, String, Array, Table };

    template<class T>
    static constexpr bool supported_type =
        std::same_as<T, bool> || std::same_as<T, std::int64_t> ||
        std::same_as<T, double> || std::same_as<T, std::string> ||
        std::same_as<T, Array> || std::same_as<T, Table>;

    // Deliberately no default constructor: there is no implicit null value.
    template<class T> requires supported_type<T>
    explicit ConfigValue(T value) : storage_(std::move(value)) {}

    // Preserve embedded NUL bytes and non-terminated arrays; omit only a
    // trailing terminator when present (as with string literals).
    template<std::size_t N>
    explicit ConfigValue(const char (&value)[N])
        : storage_(std::string(value, value[N - 1] == '\0' ? N - 1 : N)) {}

    ConfigValue(const ConfigValue&) = default;
    ConfigValue(ConfigValue&&) noexcept = default;
    ConfigValue& operator=(const ConfigValue&) = default;
    ConfigValue& operator=(ConfigValue&&) noexcept = default;
    ~ConfigValue() = default;

    [[nodiscard]] Type type() const noexcept {
        return static_cast<Type>(storage_.index()); // Same order as Storage.
    }

    template<class T> requires supported_type<T>
    [[nodiscard]] bool is() const noexcept { return std::holds_alternative<T>(storage_); }

    template<class T> requires supported_type<T>
    [[nodiscard]] const T* get_if() const noexcept { return std::get_if<T>(&storage_); }

    template<class T> requires supported_type<T>
    [[nodiscard]] T* get_if() noexcept { return std::get_if<T>(&storage_); }

    // Wrong typed access is a caller programming error: throws bad_variant_access.
    // Untrusted configuration should use is/get_if before extraction.
    template<class T> requires supported_type<T>
    [[nodiscard]] const T& get() const { return std::get<T>(storage_); }

    template<class T> requires supported_type<T>
    [[nodiscard]] T& get() { return std::get<T>(storage_); }

private:
    Storage storage_;
};

} // namespace binlab
