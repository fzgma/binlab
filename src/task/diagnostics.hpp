#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <memory_resource>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <binlab/error.hpp>
#include "analyzer/context.hpp"
#include "memory/memory.hpp"

namespace binlab::detail {

// Bounded task-local diagnostics. Overflow/allocation failure increments an
// explicit drop count instead of recursively emitting another diagnostic.
class DiagnosticLog final : public DiagnosticReporter {
public:
    DiagnosticLog(std::shared_ptr<TrackedMemoryResource> resource, std::size_t limit,
                  std::size_t message_limit, std::size_t identifier_limit)
        : resource_(std::move(resource)), entries_(resource_.get()), limit_(limit),
          message_limit_(message_limit), identifier_limit_(identifier_limit) {}

    void report(Diagnostic diagnostic) override {
        const std::lock_guard lock(mutex_);
        if (entries_.size() >= limit_) { drop(); return; }
        try {
            entries_.emplace_back(diagnostic, message_limit_, identifier_limit_, resource_.get());
        } catch (const std::bad_alloc&) { drop(); }
    }

    [[nodiscard]] std::pair<std::vector<Diagnostic>, std::uint64_t> snapshot() const {
        const std::lock_guard lock(mutex_);
        std::vector<Diagnostic> result;
        result.reserve(entries_.size());
        for (const auto& entry : entries_) {
            result.push_back({entry.severity, std::string(entry.code), std::string(entry.message),
                std::string(entry.component), entry.analyzer_id ? std::optional<std::string>(std::string(*entry.analyzer_id)) : std::nullopt,
                entry.offset});
        }
        return {std::move(result), dropped_};
    }

private:
    static std::string_view prefix(std::string_view text, std::size_t maximum) noexcept {
        auto end = std::min(text.size(), maximum);
        // Preserve a UTF-8 boundary when truncating valid UTF-8 text.
        if (end < text.size()) {
            while (end != 0 && (static_cast<unsigned char>(text[end]) & 0xC0U) == 0x80U) { --end; }
        }
        return text.substr(0, end);
    }

    struct Entry {
        DiagnosticSeverity severity;
        std::pmr::string code;
        std::pmr::string message;
        std::pmr::string component;
        std::optional<std::pmr::string> analyzer_id;
        std::optional<ErrorOffset> offset;

        Entry(const Diagnostic& input, std::size_t message_limit, std::size_t identifier_limit,
              std::pmr::memory_resource* resource)
            : severity(input.severity), code(prefix(input.code, identifier_limit), resource),
              message(prefix(input.message, message_limit), resource),
              component(prefix(input.component, identifier_limit), resource), offset(input.offset) {
            if (input.analyzer_id) { analyzer_id.emplace(prefix(*input.analyzer_id, identifier_limit), resource); }
        }
    };

    void drop() noexcept { if (dropped_ != std::numeric_limits<std::uint64_t>::max()) { ++dropped_; } }
    std::shared_ptr<TrackedMemoryResource> resource_;
    std::pmr::vector<Entry> entries_;
    mutable std::mutex mutex_;
    std::size_t limit_;
    std::size_t message_limit_;
    std::size_t identifier_limit_;
    std::uint64_t dropped_{0};
};

} // namespace binlab::detail
