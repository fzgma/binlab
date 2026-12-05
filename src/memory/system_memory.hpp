#pragma once

#include <cstdint>
#include <expected>

#include <binlab/error.hpp>

namespace binlab {

struct SystemMemoryInfo {
    std::uint64_t total_bytes{0};
    std::uint64_t available_bytes{0};
};

class SystemMemoryProvider {
public:
    virtual ~SystemMemoryProvider() = default;
    [[nodiscard]] virtual std::expected<SystemMemoryInfo, Error> query() const = 0;
};

class NativeSystemMemoryProvider final : public SystemMemoryProvider {
public:
    [[nodiscard]] std::expected<SystemMemoryInfo, Error> query() const override;
};

} // namespace binlab
