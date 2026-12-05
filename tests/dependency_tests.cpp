#include <catch2/catch_test_macros.hpp>
#include <CLI/CLI.hpp>
#include <toml++/toml.hpp>
#include <boost/json.hpp>
#include <boost/math/distributions/chi_squared.hpp>
#include <zlib.h>
#include <zstd.h>
#include <xxhash.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <memory>
#include <string>

TEST_CASE("CLI11 parses an integer and toml++ preserves configuration types", "[dependencies]") {
    CLI::App app;
    int count = 0;
    app.add_option("--count", count);
    const char* arguments[]{"dependency-test", "--count", "7"};
    app.parse(3, arguments);
    REQUIRE(count == 7);
    const auto config = toml::parse("count = 7\nenabled = true\n");
    REQUIRE(config["count"].is_integer());
    REQUIRE(config["count"].value_or(0) == count);
    REQUIRE(config["enabled"].value_or(false));
}

TEST_CASE("Boost JSON serialization is incremental and Math provides upper-tail CDF", "[dependencies]") {
    const boost::json::value original = {{"count", 7}, {"enabled", true}};
    boost::json::serializer serializer;
    serializer.reset(&original);
    std::string serialized;
    std::array<char, 7> buffer{};
    while (!serializer.done()) {
        const auto part = serializer.read(buffer.data(), buffer.size());
        serialized.append(part.data(), part.size());
    }
    REQUIRE(boost::json::parse(serialized) == original);
    const boost::math::chi_squared_distribution<double> distribution(255);
    REQUIRE(boost::math::cdf(boost::math::complement(distribution, 0.0)) == 1.0);
    const auto tail = boost::math::cdf(boost::math::complement(distribution, 1000.0));
    REQUIRE(std::isfinite(tail));
    REQUIRE(tail >= 0.0);
    REQUIRE(tail < 1e-20);
}

TEST_CASE("zlib stream round-trip spans input chunks", "[dependencies]") {
    const std::string input = std::string(2048, 'A') + std::string(2048, 'B');
    std::array<unsigned char, 8192> compressed{};
    struct Stream {
        z_stream value{};
        bool active{false};
        ~Stream() { if (active) { deflateEnd(&value); } }
    } stream;
    REQUIRE(deflateInit(&stream.value, Z_DEFAULT_COMPRESSION) == Z_OK);
    stream.active = true;
    stream.value.next_out = compressed.data();
    stream.value.avail_out = static_cast<uInt>(compressed.size());
    stream.value.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(input.data()));
    stream.value.avail_in = 2048;
    REQUIRE(deflate(&stream.value, Z_NO_FLUSH) == Z_OK);
    REQUIRE(stream.value.avail_in == 0);
    stream.value.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(input.data() + 2048));
    stream.value.avail_in = 2048;
    REQUIRE(deflate(&stream.value, Z_FINISH) == Z_STREAM_END);
    std::array<unsigned char, 4096> restored{};
    uLongf restored_size = static_cast<uLongf>(restored.size());
    REQUIRE(uncompress(restored.data(), &restored_size, compressed.data(), stream.value.total_out) == Z_OK);
    REQUIRE(restored_size == input.size());
    REQUIRE(std::memcmp(restored.data(), input.data(), input.size()) == 0);
}

TEST_CASE("Zstandard uses single-threaded streaming compression", "[dependencies]") {
    const std::string input = std::string(2048, 'A') + std::string(2048, 'B');
    const std::unique_ptr<ZSTD_CStream, decltype(&ZSTD_freeCStream)> stream(ZSTD_createCStream(), &ZSTD_freeCStream);
    REQUIRE(stream);
    REQUIRE_FALSE(ZSTD_isError(ZSTD_initCStream(stream.get(), 3)));
    REQUIRE_FALSE(ZSTD_isError(ZSTD_CCtx_setParameter(stream.get(), ZSTD_c_nbWorkers, 0)));
    std::array<char, 8192> compressed{};
    ZSTD_outBuffer output{compressed.data(), compressed.size(), 0};
    ZSTD_inBuffer first{input.data(), 2048, 0};
    while (first.pos < first.size) {
        REQUIRE_FALSE(ZSTD_isError(ZSTD_compressStream2(stream.get(), &output, &first, ZSTD_e_continue)));
        REQUIRE(output.pos < output.size);
    }
    ZSTD_inBuffer second{input.data() + 2048, 2048, 0};
    std::size_t remaining = 1;
    while (remaining != 0) {
        remaining = ZSTD_compressStream2(stream.get(), &output, &second, ZSTD_e_end);
        REQUIRE_FALSE(ZSTD_isError(remaining));
        REQUIRE(output.pos < output.size);
    }
    REQUIRE(second.pos == second.size);
    std::array<char, 4096> restored{};
    const auto size = ZSTD_decompress(restored.data(), restored.size(), compressed.data(), output.pos);
    REQUIRE_FALSE(ZSTD_isError(size));
    REQUIRE(size == input.size());
    REQUIRE(std::memcmp(restored.data(), input.data(), size) == 0);
}

TEST_CASE("XXH3-128 streaming matches a one-shot hash", "[dependencies]") {
    const std::string input{"binary\0input\xff", 13};
    const std::unique_ptr<XXH3_state_t, decltype(&XXH3_freeState)> state(XXH3_createState(), &XXH3_freeState);
    REQUIRE(state);
    REQUIRE(XXH3_128bits_reset(state.get()) == XXH_OK);
    REQUIRE(XXH3_128bits_update(state.get(), input.data(), 3) == XXH_OK);
    REQUIRE(XXH3_128bits_update(state.get(), input.data() + 3, input.size() - 3) == XXH_OK);
    const auto direct = XXH3_128bits(input.data(), input.size());
    const auto streamed = XXH3_128bits_digest(state.get());
    REQUIRE(direct.low64 == streamed.low64);
    REQUIRE(direct.high64 == streamed.high64);
}
