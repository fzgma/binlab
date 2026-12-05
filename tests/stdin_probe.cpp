#include <binlab/binlab.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace {

int fixture(std::string_view kind, const std::filesystem::path& path) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (kind == "binary") {
        const std::array<unsigned char, 6> bytes{0, 10, 13, 26, 255, 65};
        file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    } else if (kind == "hex") {
        file << " 00\t0A\r\n0d 1A fF41\n";
    } else if (kind == "base64") {
        file << " A A o N\r\nG v9B\t";
    } else if (kind == "white") {
        file << " \t\r\n";
    } else if (kind == "invalid") {
        file << "TQ=";
    } else if (kind != "empty") {
        return 1;
    }
    return file.good() ? 0 : 1;
}

int blocked_cancel() {
#ifdef _WIN32
    HANDLE read_handle = nullptr;
    HANDLE write_handle = nullptr;
    if (!CreatePipe(&read_handle, &write_handle, nullptr, 0)) { return 1; }
    const HANDLE previous = GetStdHandle(STD_INPUT_HANDLE);
    if (!SetStdHandle(STD_INPUT_HANDLE, read_handle)) {
        CloseHandle(read_handle); CloseHandle(write_handle); return 1;
    }
    auto source = binlab::StdinSource::open();
    SetStdHandle(STD_INPUT_HANDLE, previous);
    CloseHandle(read_handle);
#else
    int pipe_handles[2]{};
    if (::pipe(pipe_handles) != 0) { return 1; }
    const int previous = ::dup(STDIN_FILENO);
    if (previous < 0 || ::dup2(pipe_handles[0], STDIN_FILENO) < 0) { return 1; }
    auto source = binlab::StdinSource::open();
    ::dup2(previous, STDIN_FILENO);
    ::close(previous);
    ::close(pipe_handles[0]);
#endif
    int result = 1;
    if (source) {
        std::promise<void> entered;
        auto started = entered.get_future();
        std::optional<binlab::ErrorCode> code;
        std::jthread worker([&] {
            std::array<std::byte, 2> buffer{};
            entered.set_value();
            const auto read = (*source)->read(buffer);
            if (!read) { code = read.error().code; }
        });
        started.wait();
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        (*source)->cancel();
        worker.join();
        result = code == binlab::ErrorCode::Cancelled ? 0 : 1;
    }
#ifdef _WIN32
    CloseHandle(write_handle);
#else
    ::close(pipe_handles[1]);
#endif
    return result;
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 4 && std::string_view(argv[1]) == "--fixture") {
        return fixture(argv[2], argv[3]);
    }
    if (argc != 2) { return 1; }
    const std::string_view mode(argv[1]);
    if (mode == "blocked-cancel") { return blocked_cancel(); }
    auto source = binlab::StdinSource::open();
    if (!source) { std::cerr << source.error().message; return 1; }
    if ((*source)->info().size_bytes) { return 1; }
    if (mode == "cancel") {
        (*source)->cancel();
        (*source)->cancel();
        std::array<std::byte, 1> buffer{};
        const auto result = (*source)->read(buffer);
        return !result && result.error().code == binlab::ErrorCode::Cancelled ? 0 : 1;
    }
    auto format = binlab::InputFormat::Binary;
    if (mode == "hex") { format = binlab::InputFormat::Hex; }
    else if (mode == "base64") { format = binlab::InputFormat::Base64; }
    binlab::InputReader reader(std::move(*source), format, 2);
    const auto result = reader.read([](const auto& event) -> std::expected<void, binlab::Error> {
        constexpr std::string_view digits = "0123456789abcdef";
        for (const auto byte : event.bytes) {
            const auto value = std::to_integer<unsigned int>(byte);
            std::cout << digits[value >> 4] << digits[value & 15];
        }
        return {};
    });
    if (!result) {
        if (result.error().code == binlab::ErrorCode::EmptyInput) { std::cout << "EmptyInput"; return 2; }
        if (result.error().code == binlab::ErrorCode::DecodeFailed) { std::cout << "DecodeFailed"; return 3; }
        std::cerr << result.error().message;
        return 1;
    }
    return 0;
}
