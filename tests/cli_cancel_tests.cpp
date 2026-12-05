#include "test_support.hpp"
#include <chrono>
#include <filesystem>
#include <random>
#include <string>
#include <thread>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#endif

namespace {
struct Temporary {
    std::filesystem::path path;
    Temporary() {
        std::random_device random;
        for (unsigned attempt = 0; attempt < 64; ++attempt) {
            const auto candidate = std::filesystem::temp_directory_path() / ("binlab-cancel-test-" + std::to_string(random()));
            if (std::filesystem::create_directory(candidate)) { path = candidate; return; }
        }
        throw std::runtime_error("Cannot create cancellation test directory");
    }
    ~Temporary() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
};
void cancel_cli(const std::filesystem::path& cli) {
    Temporary temporary;
    const auto output = temporary.path / "must-not-exist.json";
#ifdef _WIN32
    struct Handles {
        HANDLE input_read{nullptr}, input_write{nullptr}, error_read{nullptr}, error_write{nullptr};
        PROCESS_INFORMATION process{};
        bool attached{false}, finished{false};
        ~Handles() {
            if (process.hProcess && !finished) { TerminateProcess(process.hProcess, 99); WaitForSingleObject(process.hProcess, 5000); }
            if (attached) { FreeConsole(); }
            for (const auto handle : {input_read, input_write, error_read, error_write, process.hThread, process.hProcess}) {
                if (handle) { CloseHandle(handle); }
            }
        }
    } state;
    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    CHECK(CreatePipe(&state.input_read, &state.input_write, &security, 0));
    CHECK(CreatePipe(&state.error_read, &state.error_write, &security, 0));
    CHECK(SetHandleInformation(state.input_write, HANDLE_FLAG_INHERIT, 0));
    CHECK(SetHandleInformation(state.error_read, HANDLE_FLAG_INHERIT, 0));
    STARTUPINFOW startup{}; startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW; startup.wShowWindow = SW_HIDE;
    startup.hStdInput = state.input_read; startup.hStdError = state.error_write; startup.hStdOutput = state.error_write;
    std::wstring command = L"\"" + cli.wstring() + L"\" analyze - -a ent --result-format json -o \"" + output.wstring() + L"\"";
    CHECK(CreateProcessW(cli.c_str(), command.data(), nullptr, nullptr, TRUE,
        CREATE_NEW_CONSOLE | CREATE_NEW_PROCESS_GROUP, nullptr, nullptr, &startup, &state.process));
    CloseHandle(state.error_write); state.error_write = nullptr;
    DWORD sent = 0; CHECK(WriteFile(state.input_write, "test", 4, &sent, nullptr)); CHECK(sent == 4);
    bool consumed = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!consumed && std::chrono::steady_clock::now() < deadline) {
        DWORD available = 0; CHECK(PeekNamedPipe(state.input_read, nullptr, 0, nullptr, &available, nullptr)); consumed = available == 0;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(consumed); CloseHandle(state.input_read); state.input_read = nullptr;
    // Attach only this short-lived test process to the hidden child's console.
    FreeConsole(); CHECK(AttachConsole(state.process.dwProcessId)); state.attached = true;
    CHECK(GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, state.process.dwProcessId));
    CHECK(WaitForSingleObject(state.process.hProcess, 10000) == WAIT_OBJECT_0);
    DWORD code = 0; CHECK(GetExitCodeProcess(state.process.hProcess, &code)); state.finished = true;
    CHECK(code == 130);
#else
    int input[2], errors[2]; CHECK(::pipe(input) == 0); CHECK(::pipe(errors) == 0);
    const auto pid = ::fork(); CHECK(pid >= 0);
    if (pid == 0) {
        ::dup2(input[0], STDIN_FILENO); ::dup2(errors[1], STDERR_FILENO);
        ::close(input[0]); ::close(input[1]); ::close(errors[0]); ::close(errors[1]);
        ::execl(cli.c_str(), cli.c_str(), "analyze", "-", "-a", "ent", "--result-format", "json", "-o", output.c_str(), static_cast<char*>(nullptr));
        ::_exit(99);
    }
    ::close(errors[1]);
    struct Child {
        pid_t pid; int input, error, reader; bool finished{false};
        ~Child() { if (!finished) { ::kill(pid, SIGKILL); ::waitpid(pid, nullptr, 0); } ::close(input); ::close(error); if (reader >= 0) { ::close(reader); } }
    } state{pid, input[1], errors[0], input[0]};
    CHECK(::write(input[1], "test", 4) == 4);
    bool consumed = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!consumed && std::chrono::steady_clock::now() < deadline) {
        int available = 0; CHECK(::ioctl(input[0], FIONREAD, &available) == 0); consumed = available == 0;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(consumed); ::close(state.reader); state.reader = -1; CHECK(::kill(pid, SIGINT) == 0);
    int status = 0;
    while (std::chrono::steady_clock::now() < deadline) {
        if (::waitpid(pid, &status, WNOHANG) == pid) { state.finished = true; break; }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(state.finished && WIFEXITED(status) && WEXITSTATUS(status) == 130);
#endif
    CHECK(!std::filesystem::exists(output));
}
}
int main(int argc, char** argv) {
    test::Suite suite;
    suite.run("console interruption cancels blocked stdin and publishes no file", [&] {
        CHECK(argc == 2); cancel_cli(std::filesystem::absolute(argv[1]));
    });
    return suite.result();
}
