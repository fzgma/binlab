#include "analyzer/builtin_common.hpp"
#include "analyzer/registry.hpp"
#include <zlib.h>
#include <zstd.h>
#include <exception>

namespace binlab {
namespace {
constexpr std::size_t output_bytes = 64 * 1024;
// Stable Zstd API does not expose custom allocation. Reserve a conservative
// level-3 single-thread context allowance and verify reported context size.
// This is controlled accounting, not an absolute RSS/transient allocation cap.
constexpr std::uint64_t zstd_allowance = 32ULL * 1024 * 1024;
struct alignas(std::max_align_t) Allocation { std::size_t bytes; };
struct CompressionState {
    TrackedMemoryResource resource;
    MemoryLease zstd_reservation;
    std::exception_ptr allocation_failure;
    z_stream zlib{};
    ZSTD_CCtx* zstd{nullptr};
    bool zlib_initialized{false};
    std::pmr::vector<unsigned char> output;
    explicit CompressionState(AnalyzerMemoryContext& memory) : resource(memory), output(&resource) {}
    ~CompressionState() {
        if (zlib_initialized) { deflateEnd(&zlib); }
        ZSTD_freeCCtx(zstd);
    }
    static voidpf allocate(voidpf opaque, uInt count, uInt size) noexcept {
        auto& self = *static_cast<CompressionState*>(opaque);
        try {
            if (size != 0 && count > (std::numeric_limits<std::size_t>::max() - sizeof(Allocation)) / size) { throw std::bad_alloc(); }
            const auto bytes = sizeof(Allocation) + static_cast<std::size_t>(count) * size;
            auto* header = static_cast<Allocation*>(self.resource.allocate(bytes, alignof(Allocation)));
            header->bytes = bytes;
            return header + 1;
        } catch (...) { self.allocation_failure = std::current_exception(); return nullptr; }
    }
    static void deallocate(voidpf opaque, voidpf pointer) noexcept {
        if (!pointer) { return; }
        auto& self = *static_cast<CompressionState*>(opaque);
        auto* header = static_cast<Allocation*>(pointer) - 1;
        self.resource.deallocate(header, header->bytes, alignof(Allocation));
    }
    void check_zlib(int code) {
        if (allocation_failure) { std::rethrow_exception(allocation_failure); }
        if (code != Z_OK && code != Z_STREAM_END) { throw std::runtime_error("zlib 压缩失败：" + std::to_string(code)); }
    }
    void check_zstd(std::size_t code) const {
        if (ZSTD_isError(code)) { throw std::runtime_error(std::string("Zstandard 压缩失败：") + ZSTD_getErrorName(code)); }
        if (ZSTD_sizeof_CCtx(zstd) > zstd_allowance) {
            throw MemoryAllocationError(builtin::error("Zstandard 上下文超过预留内存额度", ErrorCode::MemoryLimitExceeded));
        }
    }
};
class Compression final : public Analyzer {
    static std::pair<bool, bool> codecs(const AnalyzerConfig& config) {
        builtin::keys(config, {"codecs"});
        const auto found = config.find("codecs");
        if (found == config.end()) { return {true, true}; }
        const auto* array = found->second.get_if<ConfigValue::Array>();
        builtin::require(array && !array->empty() && array->size() <= 2, "codecs 必须为 zlib/zstd 的非空子集");
        bool zlib = false, zstd = false;
        for (const auto& item : *array) {
            const auto* name = item.get_if<std::string>();
            builtin::require(name && (*name == "zlib" || *name == "zstd"), "未知压缩器");
            auto& selected = *name == "zlib" ? zlib : zstd;
            builtin::require(!selected, "压缩器选择重复"); selected = true;
        }
        return {zlib, zstd};
    }
public:
    std::expected<AnalyzerPlan, Error> plan(const AnalyzerConfig& config, const InputInfo&) const override {
        try {
            const auto [zlib, zstd] = codecs(config);
            return AnalyzerPlan{AnalyzerExecutionMode::WorkerPool, 1, (zstd ? zstd_allowance : 0) + output_bytes + (zlib ? 512 * 1024 : 0)};
        } catch (const std::invalid_argument& e) { return std::unexpected(builtin::error(e.what())); }
    }
    std::expected<void, Error> initialize(const AnalyzerConfig& config, AnalyzerContext& context) override {
        const auto selected = codecs(config); zlib_enabled_ = selected.first; zstd_enabled_ = selected.second;
        auto state_lease = context.memory().acquire(sizeof(CompressionState));
        if (!state_lease) { return std::unexpected(state_lease.error()); }
        state_lease_ = std::move(*state_lease);
        state_ = std::make_unique<CompressionState>(context.memory());
        auto reservation = context.memory().acquire(zstd_enabled_ ? zstd_allowance : 0);
        if (!reservation) { return std::unexpected(reservation.error()); }
        state_->zstd_reservation = std::move(*reservation);
        state_->output.resize(output_bytes);
        if (zlib_enabled_) {
        state_->zlib.zalloc = &CompressionState::allocate;
        state_->zlib.zfree = &CompressionState::deallocate;
        state_->zlib.opaque = state_.get();
        const auto code = deflateInit(&state_->zlib, Z_DEFAULT_COMPRESSION);
        state_->zlib_initialized = code == Z_OK;
        state_->check_zlib(code);
        }
        if (zstd_enabled_) {
        state_->zstd = ZSTD_createCCtx();
        if (!state_->zstd) { return std::unexpected(builtin::error("无法分配 Zstandard 上下文", ErrorCode::ResourceExhausted)); }
        state_->check_zstd(ZSTD_CCtx_setParameter(state_->zstd, ZSTD_c_compressionLevel, 3));
        state_->check_zstd(ZSTD_CCtx_setParameter(state_->zstd, ZSTD_c_nbWorkers, 0));
        // Unknown content size, one frame, checksum flag left at the codec default.
        state_->check_zstd(ZSTD_CCtx_setPledgedSrcSize(state_->zstd, ZSTD_CONTENTSIZE_UNKNOWN));
        }
        return {};
    }
    std::expected<void, Error> consume(const DataEvent& event, AnalyzerContext& context) override {
        if (event.stream_offset != total_ || event.bytes.size() > std::numeric_limits<std::uint64_t>::max() - total_) {
            return std::unexpected(builtin::error("压缩输入流不连续或计数无效", ErrorCode::AnalysisFailed));
        }
        auto remaining = zlib_enabled_ ? event.bytes : std::span<const std::byte>{};
        while (!remaining.empty()) {
            builtin::check_cancel(context);
            const auto count = std::min(remaining.size(), static_cast<std::size_t>(std::numeric_limits<uInt>::max()));
            state_->zlib.next_in = reinterpret_cast<Bytef*>(const_cast<std::byte*>(remaining.data()));
            state_->zlib.avail_in = static_cast<uInt>(count);
            while (state_->zlib.avail_in != 0) { pump_zlib(Z_NO_FLUSH, context); }
            remaining = remaining.subspan(count);
        }
        ZSTD_inBuffer input{event.bytes.data(), event.bytes.size(), 0};
        if (zstd_enabled_) { while (input.pos < input.size) { static_cast<void>(pump_zstd(input, ZSTD_e_continue, context)); } }
        builtin::increment(total_, static_cast<std::uint64_t>(event.bytes.size()));
        return {};
    }
    std::expected<void, Error> finalize(FinalizeReason, AnalyzerResultWriter& writer, AnalyzerContext& context) override {
        state_->zlib.next_in = nullptr; state_->zlib.avail_in = 0;
        if (zlib_enabled_) { while (pump_zlib(Z_FINISH, context) != Z_STREAM_END) {} }
        ZSTD_inBuffer input{nullptr, 0, 0};
        if (zstd_enabled_) { while (pump_zstd(input, ZSTD_e_end, context) != 0) {} }
        builtin::metric(writer, "total_bytes", total_);
        builtin::metric(writer, "ratio_available", total_ != 0);
        using enum ResultValueType;
        builtin::table(writer, "compression", {builtin::column("codec", String), builtin::column("frame_format", String),
            builtin::column("compression_level", Integer), builtin::column("original_size", UnsignedInteger), builtin::column("compressed_size", UnsignedInteger)}, static_cast<std::uint64_t>(zlib_enabled_) + static_cast<std::uint64_t>(zstd_enabled_));
        if (zlib_enabled_) { builtin::row(writer, {std::string("zlib"), std::string("zlib wrapper stream"), std::int64_t{Z_DEFAULT_COMPRESSION}, total_, zlib_bytes_}); }
        if (zstd_enabled_) { builtin::row(writer, {std::string("zstd"), std::string("Zstandard frame"), std::int64_t{3}, total_, zstd_bytes_}); }
        builtin::end(writer);
        if (total_ != 0) {
            builtin::table(writer, "compression_ratios", {builtin::column("codec", String), builtin::column("ratio", FloatingPoint), builtin::column("space_saving_percent", FloatingPoint)});
            for (const auto& [codec, bytes] : {std::pair{"zlib", zlib_bytes_}, std::pair{"zstd", zstd_bytes_}}) {
                if ((std::string_view(codec) == "zlib" && !zlib_enabled_) || (std::string_view(codec) == "zstd" && !zstd_enabled_)) { continue; }
                const auto ratio = static_cast<long double>(bytes) / static_cast<long double>(total_);
                builtin::row(writer, {std::string(codec), builtin::finite(ratio), builtin::finite((1 - ratio) * 100)});
            }
            builtin::end(writer);
        } else { builtin::warning(context, "cmp.empty", "空输入的压缩比未定义"); }
        return {};
    }
private:
    int pump_zlib(int flush, AnalyzerContext& context) {
        builtin::check_cancel(context);
        const auto before = state_->zlib.avail_in;
        state_->zlib.next_out = state_->output.data();
        state_->zlib.avail_out = static_cast<uInt>(state_->output.size());
        const auto code = deflate(&state_->zlib, flush);
        state_->check_zlib(code);
        const auto produced = state_->output.size() - state_->zlib.avail_out;
        builtin::increment(zlib_bytes_, static_cast<std::uint64_t>(produced));
        if (before == state_->zlib.avail_in && produced == 0 && code != Z_STREAM_END) { throw std::runtime_error("zlib 压缩未产生进展"); }
        return code;
    }
    std::size_t pump_zstd(ZSTD_inBuffer& input, ZSTD_EndDirective directive, AnalyzerContext& context) {
        builtin::check_cancel(context);
        const auto before = input.pos;
        ZSTD_outBuffer output{state_->output.data(), state_->output.size(), 0};
        const auto code = ZSTD_compressStream2(state_->zstd, &output, &input, directive);
        state_->check_zstd(code);
        builtin::increment(zstd_bytes_, static_cast<std::uint64_t>(output.pos));
        if (before == input.pos && output.pos == 0 && (code != 0 || input.pos < input.size)) { throw std::runtime_error("Zstandard 压缩未产生进展"); }
        return code;
    }
    MemoryLease state_lease_;
    bool zlib_enabled_{true}, zstd_enabled_{true};
    std::unique_ptr<CompressionState> state_;
    std::uint64_t total_{0}, zlib_bytes_{0}, zstd_bytes_{0};
};
}
std::expected<void, Error> register_compression_analyzer(AnalyzerRegistry& registry) {
    return registry.add({"cmp", "压缩比", "比较 zlib 与 Zstandard 的流式压缩结果", {}},
        []() -> std::expected<std::unique_ptr<Analyzer>, Error> { return std::make_unique<Compression>(); });
}
}
