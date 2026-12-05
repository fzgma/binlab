#pragma once

#include <optional>
#include <string>
#include <utility>

#include <binlab/error.hpp>

namespace binlab::detail {

inline Error input_error(ErrorCode code, std::string message,
                         std::optional<ErrorOffset> offset = std::nullopt) {
    return Error{code, std::move(message), "input", std::nullopt, offset};
}

inline Error cancelled_error() {
    return input_error(ErrorCode::Cancelled, "Input cancelled");
}

} // namespace binlab::detail
