#include <binlab/binlab.hpp>
#include "test_support.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {
using namespace std::string_view_literals;

std::vector<std::byte> bytes(std::string_view text) {
    std::vector<std::byte> result;
    for (const char value : text) {
        result.push_back(std::byte{static_cast<unsigned char>(value)});
    }
    return result;
}

struct Event {
    std::vector<std::byte> bytes;
    std::uint64_t offset;
    binlab::SourceRange range;
};
struct Decoded {
    binlab::InputReadSummary summary;
    std::vector<std::byte> bytes;
    std::vector<Event> events;
};

std::expected<Decoded, binlab::Error> decode(std::span<const std::byte> input,
    binlab::InputFormat format, std::size_t chunk_size) {
    binlab::InputReader reader(std::make_unique<binlab::MemorySource>(input), format, chunk_size);
    Decoded decoded;
    const auto result = reader.read([&](const binlab::DataEvent& event) -> std::expected<void, binlab::Error> {
        CHECK(!event.bytes.empty());
        CHECK(event.bytes.size() <= chunk_size);
        CHECK(event.stream_offset == decoded.bytes.size());
        CHECK(event.source_range.is_valid());
        CHECK(event.source_range.end <= input.size());
        decoded.events.push_back({{event.bytes.begin(), event.bytes.end()}, event.stream_offset, event.source_range});
        decoded.bytes.insert(decoded.bytes.end(), event.bytes.begin(), event.bytes.end());
        return {};
    });
    if (!result) {
        return std::unexpected(result.error());
    }
    decoded.summary = *result;
    return decoded;
}

std::expected<Decoded, binlab::Error> decode(std::string_view input,
    binlab::InputFormat format, std::size_t chunk_size = 3) {
    return decode(bytes(input), format, chunk_size);
}

void binary_chunks() {
    std::vector<std::byte> input;
    for (unsigned int value = 0; value < 256; ++value) {
        input.push_back(std::byte{static_cast<unsigned char>(value)});
    }
    for (std::size_t chunk = 1; chunk <= 260; ++chunk) {
        const auto result = decode(input, binlab::InputFormat::Binary, chunk);
        CHECK(result);
        CHECK(result->bytes == input);
        CHECK(result->summary.raw_bytes == 256 && result->summary.decoded_bytes == 256);
        CHECK(result->summary.source.size_bytes == 256);
        for (const auto& event : result->events) {
            CHECK(event.range.begin == event.offset);
            CHECK(event.range.end == event.offset + event.bytes.size());
        }
    }
}

void encoded_chunks() {
    const std::array examples{
        std::pair{"Zg=="sv, "f"sv}, std::pair{"Zm8="sv, "fo"sv},
        std::pair{"Zm9v"sv, "foo"sv}, std::pair{"Zm9vYg=="sv, "foob"sv},
        std::pair{"Zm9vYmE="sv, "fooba"sv}, std::pair{"Zm9vYmFy"sv, "foobar"sv},
        std::pair{" \tZ m\r9 v\nY m F y\t"sv, "foobar"sv}
    };
    for (const auto& [input, expected] : examples) {
        for (std::size_t chunk = 1; chunk <= input.size() + 2; ++chunk) {
            const auto result = decode(input, binlab::InputFormat::Base64, chunk);
            CHECK(result && result->bytes == bytes(expected));
            CHECK(result->summary.raw_bytes == input.size());
            CHECK(result->summary.decoded_bytes == expected.size());
        }
    }
    const auto input = " 00\t0a\r\nF f 1A 4 1\n"sv;
    const std::vector expected{std::byte{0}, std::byte{10}, std::byte{255}, std::byte{26}, std::byte{65}};
    for (std::size_t chunk = 1; chunk <= input.size() + 2; ++chunk) {
        const auto result = decode(input, binlab::InputFormat::Hex, chunk);
        CHECK(result && result->bytes == expected);
    }
}

void provenance() {
    const auto hex = decode(" A B C D "sv, binlab::InputFormat::Hex, 1);
    CHECK(hex && hex->events.size() == 2);
    CHECK(hex->events[0].range.begin == 1 && hex->events[0].range.end == 4);
    CHECK(hex->events[1].range.begin == 5 && hex->events[1].range.end == 8);
    const auto b64 = decode(" T W F u "sv, binlab::InputFormat::Base64, 1);
    CHECK(b64 && b64->bytes == bytes("Man") && b64->events.size() == 3);
    for (const auto& event : b64->events) {
        CHECK(event.range.begin == 1 && event.range.end == 8);
    }
    const auto padded = decode("Z g = = \r\n"sv, binlab::InputFormat::Base64, 1);
    CHECK(padded && padded->events[0].range.end == 7);
}

void invalid_encodings() {
    for (const auto input : {"0"sv, "0x12"sv, "GG"sv, "AA\v"sv, "AA\f"sv, "AA\0"sv}) {
        for (std::size_t chunk = 1; chunk <= input.size() + 1; ++chunk) {
            const auto result = decode(input, binlab::InputFormat::Hex, chunk);
            CHECK(!result && result.error().code == binlab::ErrorCode::DecodeFailed);
            CHECK(result.error().offset && result.error().offset->kind == binlab::OffsetKind::RawSource);
        }
    }
    for (const auto input : {"A"sv, "AA"sv, "AAA"sv, "=AAA"sv, "A==="sv, "AA=A"sv,
             "AAAA="sv, "Zg==A"sv, "Zg==="sv, "Zg"sv, "_w=="sv, "-w=="sv,
             "Zh=="sv, "Zm9="sv, "Zm9v\v"sv, "Zm9v\f"sv, "Zm9v!"sv}) {
        for (std::size_t chunk = 1; chunk <= input.size() + 1; ++chunk) {
            const auto result = decode(input, binlab::InputFormat::Base64, chunk);
            CHECK(!result && result.error().code == binlab::ErrorCode::DecodeFailed);
        }
    }
    const auto invalid = decode(" \nZg=!"sv, binlab::InputFormat::Base64, 1);
    CHECK(!invalid && invalid.error().offset->value == 5);
    const auto eof = decode(" A "sv, binlab::InputFormat::Hex, 1);
    CHECK(!eof && eof.error().offset->value == 3);
    const auto bits = decode("Zh=="sv, binlab::InputFormat::Base64, 1);
    CHECK(!bits && bits.error().offset->value == 1);
}

void empty_input() {
    for (const auto format : {binlab::InputFormat::Binary, binlab::InputFormat::Hex, binlab::InputFormat::Base64}) {
        const auto result = decode(""sv, format);
        CHECK(!result && result.error().code == binlab::ErrorCode::EmptyInput);
    }
    for (const auto format : {binlab::InputFormat::Hex, binlab::InputFormat::Base64}) {
        const auto result = decode(" \t\r\n"sv, format, 1);
        CHECK(!result && result.error().code == binlab::ErrorCode::EmptyInput);
        CHECK(result.error().message == "Decoded input is empty");
    }
    CHECK(decode(" \t\r\n"sv, binlab::InputFormat::Binary, 1));
}

class TransientSource final : public binlab::ByteSource {
public:
    std::size_t calls{0};
    bool oversized{false};
    bool fail{false};
    std::expected<binlab::ReadResult, binlab::Error> read(std::span<std::byte> buffer) override {
        ++calls;
        if (fail) {
            return std::unexpected(binlab::Error{binlab::ErrorCode::ReadFailed, "injected", "test", {}, {}});
        }
        if (oversized) {
            return binlab::ReadResult{buffer.size() + 1, true};
        }
        if (calls <= 7) {
            return binlab::ReadResult{0, false};
        }
        CHECK(calls == 8); // Reader must not read again after EOF.
        buffer[0] = std::byte{0x0A};
        return binlab::ReadResult{1, true};
    }
    binlab::SourceInfo info() const override { return {"transient", std::nullopt}; }
    void cancel() noexcept override {}
};

void source_contracts() {
    auto source = std::make_unique<TransientSource>();
    const auto* observer = source.get();
    binlab::InputReader reader(std::move(source), binlab::InputFormat::Binary, 2);
    std::size_t received = 0;
    const auto result = reader.read([&](const binlab::DataEvent& event) -> std::expected<void, binlab::Error> {
        received += event.bytes.size();
        CHECK(event.bytes[0] == std::byte{0x0A});
        return {};
    });
    CHECK(result && received == 1 && observer->calls == 8);
    CHECK(!result->source.size_bytes);
    for (const bool oversized : {false, true}) {
        auto broken = std::make_unique<TransientSource>();
        broken->oversized = oversized;
        broken->fail = !oversized;
        binlab::InputReader failing(std::move(broken), binlab::InputFormat::Binary);
        const auto failure = failing.read([](const auto&) -> std::expected<void, binlab::Error> {
            CHECK(false);
            return {};
        });
        CHECK(!failure);
        CHECK(failure.error().code == (oversized ? binlab::ErrorCode::InternalError : binlab::ErrorCode::ReadFailed));
    }
}

void memory_source() {
    auto original = bytes("abc");
    binlab::MemorySource source(std::span<const std::byte>(original), "owned");
    original.assign(3, std::byte{0});
    std::array<std::byte, 2> buffer{};
    CHECK(source.info().name == "owned" && source.info().size_bytes == 3);
    const auto empty_buffer = source.read({});
    CHECK(!empty_buffer && empty_buffer.error().code == binlab::ErrorCode::InvalidArgument);
    const auto first = source.read(buffer);
    CHECK(first && first->bytes_read == 2 && !first->eof);
    CHECK(buffer[0] == std::byte{'a'} && buffer[1] == std::byte{'b'});
    const auto last = source.read(buffer);
    CHECK(last && last->bytes_read == 1 && last->eof && buffer[0] == std::byte{'c'});
    const auto end = source.read(buffer);
    CHECK(end && end->bytes_read == 0 && end->eof);
    source.cancel();
    source.cancel();
    const auto cancelled = source.read(buffer);
    CHECK(!cancelled && cancelled.error().code == binlab::ErrorCode::Cancelled);
}

void file_source(const std::filesystem::path& root) {
    std::filesystem::create_directories(root);
    const auto path = root / std::filesystem::path(u8"样本_输入.bin");
    const std::array<unsigned char, 7> raw{0, 10, 13, 26, 255, 65, 0};
    {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        file.write(reinterpret_cast<const char*>(raw.data()), static_cast<std::streamsize>(raw.size()));
        CHECK(file.good());
    }
    auto source = binlab::FileSource::open(path);
    CHECK(source && (*source)->info().size_bytes == raw.size());
    std::vector<std::byte> collected;
    binlab::InputReader reader(std::move(*source), binlab::InputFormat::Binary, 2);
    const auto result = reader.read([&](const binlab::DataEvent& event) -> std::expected<void, binlab::Error> {
        collected.insert(collected.end(), event.bytes.begin(), event.bytes.end());
        return {};
    });
    CHECK(result && collected.size() == raw.size());
    for (std::size_t i = 0; i < raw.size(); ++i) {
        CHECK(collected[i] == std::byte{raw[i]});
    }
    std::ifstream verify(path, std::ios::binary);
    const std::string unchanged{std::istreambuf_iterator<char>(verify), std::istreambuf_iterator<char>()};
    CHECK(unchanged.size() == raw.size());
    CHECK(std::equal(raw.begin(), raw.end(), unchanged.begin(), [](auto a, char b) {
        return a == static_cast<unsigned char>(b);
    }));
    const auto missing = binlab::FileSource::open(root / "does-not-exist.bin");
    CHECK(!missing && missing.error().code == binlab::ErrorCode::FileNotFound);
    const auto directory = binlab::FileSource::open(root);
    CHECK(!directory && directory.error().code == binlab::ErrorCode::InvalidArgument);
    auto cancel_source = binlab::FileSource::open(path);
    CHECK(cancel_source);
    (*cancel_source)->cancel();
    std::array<std::byte, 1> buffer{};
    const auto cancelled = (*cancel_source)->read(buffer);
    CHECK(!cancelled && cancelled.error().code == binlab::ErrorCode::Cancelled);
    const auto empty_path = root / "empty.bin";
    { std::ofstream empty(empty_path, std::ios::binary | std::ios::trunc); CHECK(empty.good()); }
    auto empty = binlab::FileSource::open(empty_path);
    CHECK(empty && (*empty)->info().size_bytes == 0);
    binlab::InputReader empty_reader(std::move(*empty), binlab::InputFormat::Binary);
    const auto empty_result = empty_reader.read([](const auto&) -> std::expected<void, binlab::Error> { return {}; });
    CHECK(!empty_result && empty_result.error().code == binlab::ErrorCode::EmptyInput);
}

void reader_errors() {
    const binlab::DataConsumer accept = [](const auto&) -> std::expected<void, binlab::Error> { return {}; };
    binlab::InputReader no_source(nullptr, binlab::InputFormat::Binary);
    CHECK(!no_source.read(accept));
    binlab::InputReader no_consumer(std::make_unique<binlab::MemorySource>(bytes("a")), binlab::InputFormat::Binary);
    CHECK(!no_consumer.read({}));
    CHECK(!decode("a"sv, binlab::InputFormat::Binary, 0));
    CHECK(!decode("a"sv, static_cast<binlab::InputFormat>(99), 1));
    binlab::InputReader reader(std::make_unique<binlab::MemorySource>(bytes("abcd")), binlab::InputFormat::Binary, 1);
    std::size_t calls = 0;
    const auto failed = reader.read([&](const auto&) -> std::expected<void, binlab::Error> {
        ++calls;
        CHECK(!reader.read(accept)); // Reentrant use is rejected.
        return std::unexpected(binlab::Error{binlab::ErrorCode::AnalysisFailed, "consumer", "test", {}, {}});
    });
    CHECK(!failed && failed.error().code == binlab::ErrorCode::AnalysisFailed && calls == 1);
    CHECK(!reader.read(accept));
    binlab::InputReader throwing(std::make_unique<binlab::MemorySource>(bytes("a")), binlab::InputFormat::Binary);
    bool propagated = false;
    try {
        static_cast<void>(throwing.read([](const auto&) -> std::expected<void, binlab::Error> {
            throw std::runtime_error("consumer exception");
        }));
    } catch (const std::runtime_error&) { propagated = true; }
    CHECK(propagated);
}

class BlockingSource final : public binlab::ByteSource {
public:
    std::promise<void> entered;
    std::expected<binlab::ReadResult, binlab::Error> read(std::span<std::byte>) override {
        std::unique_lock lock(mutex_);
        entered.set_value();
        condition_.wait(lock, [&] { return cancelled_; });
        return std::unexpected(binlab::Error{binlab::ErrorCode::Cancelled, "cancelled", "test", {}, {}});
    }
    binlab::SourceInfo info() const override { return {"blocking", {}}; }
    void cancel() noexcept override {
        { const std::lock_guard lock(mutex_); cancelled_ = true; }
        condition_.notify_all();
    }
private:
    std::mutex mutex_;
    std::condition_variable condition_;
    bool cancelled_{false};
};

void cancellation() {
    binlab::InputReader before(std::make_unique<binlab::MemorySource>(bytes("a")), binlab::InputFormat::Binary);
    before.cancel();
    const auto early = before.read([](const auto&) -> std::expected<void, binlab::Error> { CHECK(false); return {}; });
    CHECK(!early && early.error().code == binlab::ErrorCode::Cancelled);
    binlab::InputReader during(std::make_unique<binlab::MemorySource>(bytes("abc")), binlab::InputFormat::Binary, 1);
    std::size_t calls = 0;
    const auto stopped = during.read([&](const auto&) -> std::expected<void, binlab::Error> {
        ++calls;
        during.cancel();
        return {};
    });
    CHECK(!stopped && stopped.error().code == binlab::ErrorCode::Cancelled && calls == 1);
    auto source = std::make_unique<BlockingSource>();
    auto started = source->entered.get_future();
    binlab::InputReader blocked(std::move(source), binlab::InputFormat::Binary);
    std::optional<binlab::ErrorCode> code;
    std::jthread worker([&] {
        const auto result = blocked.read([](const auto&) -> std::expected<void, binlab::Error> { return {}; });
        if (!result) { code = result.error().code; }
    });
    started.wait();
    blocked.cancel();
    worker.join();
    CHECK(code == binlab::ErrorCode::Cancelled);
}

class GeneratedSource final : public binlab::ByteSource {
public:
    std::expected<binlab::ReadResult, binlab::Error> read(std::span<std::byte> buffer) override {
        const auto amount = std::min(buffer.size(), remaining_);
        std::fill_n(buffer.data(), amount, std::byte{0x0A});
        remaining_ -= amount;
        return binlab::ReadResult{amount, remaining_ == 0};
    }
    binlab::SourceInfo info() const override { return {"generated", {}}; }
    void cancel() noexcept override {}
private:
    std::size_t remaining_{8 * 1024 * 1024};
};

void bounded_stream() {
    binlab::InputReader reader(std::make_unique<GeneratedSource>(), binlab::InputFormat::Binary, 97);
    std::uint64_t seen = 0;
    const auto result = reader.read([&](const auto& event) -> std::expected<void, binlab::Error> {
        CHECK(event.bytes.size() <= 97 && event.stream_offset == seen);
        seen += event.bytes.size();
        CHECK(std::all_of(event.bytes.begin(), event.bytes.end(), [](auto b) { return b == std::byte{10}; }));
        return {};
    });
    CHECK(result && seen == 8 * 1024 * 1024);
}

} // namespace

int main(int argc, char** argv) {
    test::Suite suite;
    suite.run("binary all bytes and chunk sizes", binary_chunks);
    suite.run("hex/base64 cross-chunk vectors", encoded_chunks);
    suite.run("chunk provenance and overlapping ranges", provenance);
    suite.run("invalid encodings and offsets", invalid_encodings);
    suite.run("empty raw/decoded inputs", empty_input);
    suite.run("transient reads, EOF and invalid sources", source_contracts);
    suite.run("owned memory source", memory_source);
    suite.run("files, Unicode, unchanged content", [&] { CHECK(argc == 2); file_source(argv[1]); });
    suite.run("callback errors/exceptions and single-use", reader_errors);
    suite.run("cancellation before/during/blocked read", cancellation);
    suite.run("generated bounded stream", bounded_stream);
    return suite.result();
}
