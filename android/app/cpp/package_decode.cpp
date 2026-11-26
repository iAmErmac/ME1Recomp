#include "stdafx.h"
#include "package_decode.h"

#include "kernel/memory.h"

extern "C"
{
#include <libavutil/lzo.h>
}

namespace me1::app
{
    namespace
    {
        using namespace kernel;
        using Clock = std::chrono::steady_clock;
        enum class Mode { Original, Profile, Verify, Native };

        constexpr uint32_t kBlockSize = 128 * 1024;
        constexpr uint32_t kMaxCompressedSize = kBlockSize + kBlockSize / 16 + 64 + 3;
        constexpr uint32_t kSyncPackageReadReturn = 0x8250D24C;
        constexpr uint32_t kAsyncPackageReadReturn = 0x82561188;

        Mode mode = Mode::Original;
        std::atomic<bool> collectStartupStats{false};
        std::atomic<uint64_t> calls{0}, fastCalls{0}, verifiedCalls{0}, mismatches{0};
        std::atomic<uint64_t> inputBytes{0}, originalNs{0}, nativeNs{0};

        // Normalize physical aliases before checking whether buffers overlap.
        uint64_t MemoryOffset(uint32_t address)
        {
            return IsPhysicalAddress(address) ?
                (uint64_t{1} << 32) + PhysicalAddressOf(address) : address;
        }

        bool IsContiguous(uint32_t address, uint32_t length)
        {
            if (address < 0x10000 || !length || uint64_t(address) + length > (uint64_t{1} << 32))
                return false;
            return (address >> 29) == ((address + length - 1) >> 29);
        }

        bool Overlap(uint32_t a, uint32_t aSize, uint32_t b, uint32_t bSize)
        {
            const uint64_t aOffset = MemoryOffset(a);
            const uint64_t bOffset = MemoryOffset(b);
            return aOffset < bOffset + bSize && bOffset < aOffset + aSize;
        }

        bool CanUseNative(uint32_t input, uint32_t inputSize, uint32_t output, uint32_t outputSizeAddress,
            uint32_t savedRegisters)
        {
            return inputSize >= 3 && inputSize <= kMaxCompressedSize && IsContiguous(input, inputSize) &&
                IsContiguous(output, kBlockSize) && !Overlap(input, inputSize, output, kBlockSize) &&
                !Overlap(input, inputSize, outputSizeAddress, 4) && !Overlap(input, inputSize, savedRegisters, 16) &&
                !Overlap(output, kBlockSize, outputSizeAddress, 4) && !Overlap(output, kBlockSize, savedRegisters, 16);
        }

        void DecodePackage(PPCContext& ctx, uint8_t* base, PPCFunc* original)
        {
            if (mode == Mode::Original ||
                (ctx.lr != kSyncPackageReadReturn && ctx.lr != kAsyncPackageReadReturn))
                return original(ctx, base);

            const bool measure = collectStartupStats.load(std::memory_order_relaxed);
            const uint32_t input = ctx.r3.u32;
            const uint32_t inputSize = ctx.r4.u32;
            const uint32_t output = ctx.r5.u32;
            const uint32_t outputSizeAddress = ctx.r6.u32;
            const uint32_t savedRegisters = ctx.r1.u32 - 16;
            if (measure)
            {
                calls.fetch_add(1, std::memory_order_relaxed);
                inputBytes.fetch_add(inputSize, std::memory_order_relaxed);
            }

            // FFmpeg requires padding. Decode into scratch so a rejected stream
            // can go through the original without changing any guest memory.
            static thread_local std::array<uint8_t, kMaxCompressedSize + AV_LZO_INPUT_PADDING> paddedInput;
            static thread_local std::array<uint8_t, kBlockSize + AV_LZO_OUTPUT_PADDING> decoded;
            int decodedSize = -1;
            if (mode != Mode::Profile && CanUseNative(input, inputSize, output, outputSizeAddress, savedRegisters))
            {
                const auto start = measure ? Clock::now() : Clock::time_point{};
                memcpy(paddedInput.data(), base + input, inputSize);
                memset(paddedInput.data() + inputSize, 0, AV_LZO_INPUT_PADDING);
                int inputRemaining = int(inputSize);
                int outputRemaining = kBlockSize;
                if (paddedInput[inputSize - 3] == 17 && paddedInput[inputSize - 2] == 0 &&
                    paddedInput[inputSize - 1] == 0 &&
                    av_lzo1x_decode(decoded.data(), &outputRemaining, paddedInput.data(), &inputRemaining) == 0 &&
                    inputRemaining == 0)
                    decodedSize = kBlockSize - outputRemaining;
                if (measure)
                    nativeNs.fetch_add(std::chrono::nanoseconds(Clock::now() - start).count(),
                        std::memory_order_relaxed);
            }

            if (decodedSize >= 0 && mode == Mode::Native)
            {
                // Preserve the two guest stack stores and the result from the original.
                *g_memory.Translate<be<uint64_t>>(savedRegisters) = ctx.r30.u64;
                *g_memory.Translate<be<uint64_t>>(savedRegisters + 8) = ctx.r31.u64;
                memcpy(base + output, decoded.data(), size_t(decodedSize));
                *g_memory.Translate<be<uint32_t>>(outputSizeAddress) = uint32_t(decodedSize);
                ctx.r3.u64 = 0;
                if (measure)
                    fastCalls.fetch_add(1, std::memory_order_relaxed);
                return;
            }

            const auto start = measure ? Clock::now() : Clock::time_point{};
            original(ctx, base);
            if (measure)
                originalNs.fetch_add(std::chrono::nanoseconds(Clock::now() - start).count(), std::memory_order_relaxed);
            if (decodedSize >= 0 && mode == Mode::Verify)
            {
                if (measure)
                    verifiedCalls.fetch_add(1, std::memory_order_relaxed);
                if (ctx.r3.u64 || uint32_t(*g_memory.Translate<be<uint32_t>>(outputSizeAddress)) != uint32_t(decodedSize) ||
                    memcmp(base + output, decoded.data(), size_t(decodedSize)) != 0)
                {
                    if (mismatches.fetch_add(1, std::memory_order_relaxed) == 0)
                        LOGE("Native package decompression differed from the guest LZO decoder");
                }
            }
        }
    }

    void ConfigurePackageDecode(std::string_view option)
    {
        if (IsTitleUpdate())
            return;
        if (option == "profile")
            mode = Mode::Profile;
        else if (option == "verify")
            mode = Mode::Verify;
        else if (option == "native")
            mode = Mode::Native;
        else
        {
            LOGW("-package-lzo requires profile, verify, or native");
            return;
        }
        collectStartupStats.store(true, std::memory_order_relaxed);
    }

    void ReportStartupPackageDecode()
    {
        if (!collectStartupStats.load(std::memory_order_relaxed))
            return;
        collectStartupStats.store(false, std::memory_order_relaxed);
        LOGI("Startup LZO: {} calls, {} fast, {} verified, {} differences, {:.1f} MiB input, "
            "{:.1f} ms original, {:.1f} ms native",
            calls.load(), fastCalls.load(), verifiedCalls.load(), mismatches.load(),
            double(inputBytes.load()) / (1024 * 1024), double(originalNs.load()) / 1e6, double(nativeNs.load()) / 1e6);
    }
}

GAME_HOOK_ONE(sub_827D3388, me1::app::DecodePackage)
