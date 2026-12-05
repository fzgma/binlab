#pragma once

#include <string_view>

namespace binlab {

// Project version, not an ABI or result schema compatibility promise.
[[nodiscard]] std::string_view version() noexcept;

} // namespace binlab
