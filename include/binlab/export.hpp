#pragma once

namespace binlab {
// Initial document layout is versioned, not a frozen public JSON schema.
enum class ExportFormat { Json, Text };
// Presentation only. JSON remains complete and ignores this option.
struct TextOptions {
    bool detail{false}; // All generated rows/parameters; never changes top_k.
};
}
