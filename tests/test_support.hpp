#pragma once

#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace test {

inline void check(bool condition, const char* expression, const char* file, int line) {
    if (!condition) {
        throw std::runtime_error(std::string(file) + ':' + std::to_string(line) + ": " + expression);
    }
}

class Suite {
public:
    template<class F>
    void run(std::string_view name, F&& function) {
        ++total_;
        try {
            std::forward<F>(function)();
            std::cout << "PASS " << name << '\n';
        } catch (const std::exception& error) {
            ++failed_;
            std::cerr << "FAIL " << name << ": " << error.what() << '\n';
        } catch (...) {
            ++failed_;
            std::cerr << "FAIL " << name << ": unknown exception\n";
        }
    }
    [[nodiscard]] int result() const {
        std::cout << total_ - failed_ << '/' << total_ << " cases passed\n";
        return failed_ == 0 ? 0 : 1;
    }
private:
    int total_{0};
    int failed_{0};
};

} // namespace test

#define CHECK(...) test::check(static_cast<bool>((__VA_ARGS__)), #__VA_ARGS__, __FILE__, __LINE__)
