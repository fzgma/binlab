#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace binlab {

// Initial foundation categories; the complete taxonomy and numeric values are
// not frozen. Add module-specific codes when their error contracts are defined.
enum class ErrorCode {
    InvalidArgument,
    InvalidConfiguration,
    InternalError,
    FileNotFound,
    FileAccessDenied,
    ReadFailed,
    EmptyInput, // Raw input empty or valid decoding produces no bytes.
    DecodeFailed,
    Cancelled,
    MemoryLimitExceeded,
    ResourceExhausted,
    AnalysisFailed,
    UnsupportedOperation,
    SerializationFailed,
    WriteFailed,
    StorageExhausted
};

enum class OffsetKind { RawSource, DecodedStream };

// Keeping coordinate and value together prevents an unqualified offset.
struct ErrorOffset {
    OffsetKind kind;
    std::uint64_t value;
};

struct Error {
    ErrorCode code{ErrorCode::InternalError};
    std::string message;
    std::string component;
    std::optional<std::string> analyzer_id;
    std::optional<ErrorOffset> offset;
};

enum class DiagnosticSeverity { Info, Warning, Error };

struct Diagnostic {
    DiagnosticSeverity severity{DiagnosticSeverity::Info};
    // Namespaced, machine-readable identifier, independent of display text.
    // Diagnostic codes need not correspond one-to-one to ErrorCode.
    std::string code;
    std::string message;
    std::string component;
    std::optional<std::string> analyzer_id;
    std::optional<ErrorOffset> offset;
};

} // namespace binlab
