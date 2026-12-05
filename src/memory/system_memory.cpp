#include "memory/system_memory.hpp"

#include <algorithm>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <system_error>
#endif

namespace binlab {
namespace {

Error system_error(std::string message) {
    return Error{ErrorCode::ReadFailed, std::move(message), "memory.system", std::nullopt, std::nullopt};
}

#ifndef _WIN32
std::optional<std::uint64_t> number(std::string_view text) {
    std::uint64_t value = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) {
        return std::nullopt;
    }
    return value;
}

bool has_option(std::string_view options, std::string_view wanted) {
    while (!options.empty()) {
        const auto end = options.find(',');
        if (options.substr(0, end) == wanted) {
            return true;
        }
        if (end == std::string_view::npos) {
            break;
        }
        options.remove_prefix(end + 1);
    }
    return false;
}

std::string unescape_mount_path(std::string_view value) {
    std::string decoded;
    for (std::size_t i = 0; i < value.size(); ++i) {
        if (value[i] == '\\' && value.size() - i >= 4 &&
            value[i + 1] >= '0' && value[i + 1] <= '7' &&
            value[i + 2] >= '0' && value[i + 2] <= '7' &&
            value[i + 3] >= '0' && value[i + 3] <= '7') {
            const auto code = (value[i + 1] - '0') * 64 + (value[i + 2] - '0') * 8 + value[i + 3] - '0';
            decoded.push_back(static_cast<char>(code));
            i += 3;
        } else {
            decoded.push_back(value[i]);
        }
    }
    return decoded;
}

std::expected<void, Error> apply_cgroup_limits(SystemMemoryInfo& info) {
    std::ifstream membership("/proc/self/cgroup");
    std::ifstream mounts("/proc/self/mountinfo");
    if (!membership || !mounts) {
        return std::unexpected(system_error("Cannot inspect Linux cgroup membership/mounts"));
    }
    std::optional<std::filesystem::path> v2_path;
    std::optional<std::filesystem::path> v1_path;
    std::string line;
    while (std::getline(membership, line)) {
        const auto first = line.find(':');
        const auto second = first == std::string::npos ? first : line.find(':', first + 1);
        if (second == std::string::npos) {
            continue;
        }
        const std::string_view controllers(line.data() + first + 1, second - first - 1);
        if (controllers.empty()) {
            v2_path = line.substr(second + 1);
        } else if (has_option(controllers, "memory")) {
            v1_path = line.substr(second + 1);
        }
    }
    if (membership.bad()) {
        return std::unexpected(system_error("Cannot read Linux cgroup membership"));
    }
    while (std::getline(mounts, line)) {
        const auto separator = line.find(" - ");
        if (separator == std::string::npos) {
            continue;
        }
        std::istringstream after(line.substr(separator + 3));
        std::string type, mount_source, super_options;
        after >> type >> mount_source >> super_options;
        const bool v2 = type == "cgroup2" && v2_path.has_value();
        const bool v1 = type == "cgroup" && has_option(super_options, "memory") && v1_path.has_value();
        if (!v2 && !v1) {
            continue;
        }
        std::istringstream before(line.substr(0, separator));
        std::string mount_id, parent_id, device, root_text, mount_text;
        if (!(before >> mount_id >> parent_id >> device >> root_text >> mount_text)) {
            return std::unexpected(system_error("Invalid Linux cgroup mount record"));
        }
        const auto root = std::filesystem::path(unescape_mount_path(root_text)).lexically_normal();
        const auto mount = std::filesystem::path(unescape_mount_path(mount_text)).lexically_normal();
        const auto member = (v2 ? *v2_path : *v1_path).lexically_normal();
        auto relative = member.lexically_relative(root);
        if (relative.empty() || *relative.begin() == "..") {
            // Namespaced cgroup membership may already be relative to the mount.
            // Only the visible mount can be inspected; never traverse outside it.
            if (member == "/") {
                relative = ".";
            } else {
                continue;
            }
        }
        auto directory = (mount / relative).lexically_normal();
        while (true) {
            const auto limit_path = directory / (v2 ? "memory.max" : "memory.limit_in_bytes");
            const auto usage_path = directory / (v2 ? "memory.current" : "memory.usage_in_bytes");
            std::error_code existence_error;
            const bool exists = std::filesystem::exists(limit_path, existence_error);
            if (existence_error) {
                return std::unexpected(system_error("Cannot inspect cgroup memory limit: " + existence_error.message()));
            }
            if (exists) {
                std::ifstream limit_file(limit_path);
                std::string limit_text;
                if (!(limit_file >> limit_text)) {
                    return std::unexpected(system_error("Cannot read cgroup memory limit"));
                }
                if (limit_text != "max") {
                    const auto limit = number(limit_text);
                    std::ifstream usage_file(usage_path);
                    std::string usage_text;
                    if (!limit || !(usage_file >> usage_text)) {
                        return std::unexpected(system_error("Invalid cgroup memory limit/usage"));
                    }
                    const auto usage = number(usage_text);
                    if (!usage) {
                        return std::unexpected(system_error("Invalid cgroup memory usage"));
                    }
                    info.total_bytes = std::min(info.total_bytes, *limit);
                    info.available_bytes = std::min(info.available_bytes, *usage >= *limit ? 0 : *limit - *usage);
                }
            }
            if (directory == mount) {
                break;
            }
            const auto parent = directory.parent_path();
            if (parent == directory || parent.empty()) {
                return std::unexpected(system_error("Invalid cgroup ancestor path"));
            }
            directory = parent;
        }
    }
    if (mounts.bad()) {
        return std::unexpected(system_error("Cannot read Linux cgroup mount records"));
    }
    return {};
}
#endif

} // namespace

std::expected<SystemMemoryInfo, Error> NativeSystemMemoryProvider::query() const {
#ifdef _WIN32
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    if (!GlobalMemoryStatusEx(&status)) {
        return std::unexpected(system_error("GlobalMemoryStatusEx failed: " +
            std::error_code(static_cast<int>(GetLastError()), std::system_category()).message()));
    }
    return SystemMemoryInfo{status.ullTotalPhys, status.ullAvailPhys};
#else
    std::ifstream file("/proc/meminfo");
    if (!file) {
        return std::unexpected(system_error("Cannot open /proc/meminfo"));
    }
    std::optional<std::uint64_t> total;
    std::optional<std::uint64_t> available;
    std::string line;
    while (std::getline(file, line)) {
        std::istringstream fields(line);
        std::string key, value, unit;
        fields >> key >> value >> unit;
        if (key != "MemTotal:" && key != "MemAvailable:") {
            continue;
        }
        const auto parsed = number(value);
        if (!parsed || unit != "kB" || *parsed > std::numeric_limits<std::uint64_t>::max() / 1024) {
            return std::unexpected(system_error("Invalid physical memory quantity"));
        }
        (key == "MemTotal:" ? total : available) = *parsed * 1024;
    }
    if (file.bad() || !total || !available || *total == 0 || *available > *total) {
        return std::unexpected(system_error("Missing/invalid MemTotal or MemAvailable"));
    }
    SystemMemoryInfo info{*total, *available};
    const auto limited = apply_cgroup_limits(info);
    if (!limited) {
        return std::unexpected(limited.error());
    }
    return info;
#endif
}

} // namespace binlab
