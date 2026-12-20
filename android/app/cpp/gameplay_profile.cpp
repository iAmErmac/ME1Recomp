#include "stdafx.h"
#include "gameplay_profile.h"
#include "kernel/game_build.h"

#include <algorithm>
#include <array>
#include <bit>
#include <ctime>

namespace
{
    using Clock = std::chrono::steady_clock;
    constexpr size_t kReportTicks = 600;
    constexpr uint64_t kTick16_67MsNs = 16'670'000;
    constexpr uint64_t kTick33_33MsNs = 33'330'000;
    enum Stage { Tick, World, Actors, Physics, Viewport, RenderFence,
                 Skeletal, AnimNodes, Pose, LightEnvironment, LightProxy,
                 StaleMesh, StaleAlwaysUpdate, StageCount };
    constexpr const char* kNames[StageCount] = {
        "tick", "world", "actors", "physx", "viewport", "render-fence",
        "skeletal", "anim-nodes", "pose", "light-env", "light-proxy",
        "stale-pose-optional", "stale-always-update"
    };
    struct Timing
    {
        uint64_t calls = 0;
        uint64_t cpuNs = 0;
        Clock::duration wall{};
    };
    bool enabled = false;
    bool details = false;
    thread_local bool sampling = false;
    thread_local size_t sampledTicks = 0;
    thread_local Timing timings[StageCount];
    thread_local std::array<uint64_t, kReportTicks> tickWallNs{};

    // Disc skeletal Tick, 0x824C22B8. Classify at entry without writing flags
    // or changing the guest's later pose decision. Time since render is a
    // proxy for visibility, not proof that gameplay can skip this component.
    bool StaleMeshAtEntry(uint8_t* base, uint32_t mesh)
    {
        const uint32_t world = PPC_LOAD_U32(0x82EAEAB4);
        const uint32_t level = world ? PPC_LOAD_U32(world + 84) : 0;
        const uint32_t actors = level ? PPC_LOAD_U32(level + 60) : 0;
        const uint32_t info = actors ? PPC_LOAD_U32(actors) : 0;
        if (!info || !mesh)
            return false;
        const float now = std::bit_cast<float>(PPC_LOAD_U32(info + 740));
        const float last = std::bit_cast<float>(PPC_LOAD_U32(mesh + 608));
        return last <= now - 1.0f;
    }

    uint64_t CpuTime()
    {
        timespec now{};
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now);
        return uint64_t(now.tv_sec) * 1000000000 + uint64_t(now.tv_nsec);
    }

    template<Stage stage>
    void Measure(PPCContext& ctx, uint8_t* base, PPCFunc* original)
    {
        if (!enabled || (stage >= Skeletal && !sampling))
            return original(ctx, base);
        Stage subset = StageCount;
        if constexpr (stage == Skeletal)
        {
            if (StaleMeshAtEntry(base, ctx.r3.u32))
                subset = (PPC_LOAD_U32(ctx.r3.u32 + 868) & 0x80000000u)
                    ? StaleAlwaysUpdate : StaleMesh;
        }
        const auto start = Clock::now();
        const auto cpu = CpuTime();
        original(ctx, base);
        Timing& timing = timings[stage];
        ++timing.calls;
        const auto elapsedCpu = CpuTime() - cpu;
        timing.cpuNs += elapsedCpu;
        if (subset != StageCount)
        {
            ++timings[subset].calls;
            timings[subset].cpuNs += elapsedCpu;
        }
        const auto wall = Clock::now() - start;
        timing.wall += wall;
        if constexpr (stage == Tick)
        {
            if (timing.calls <= tickWallNs.size())
                tickWallNs[timing.calls - 1] = static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(wall).count());
        }
    }
}

void me1::app::EnableGameplayProfile(bool sampleComponents)
{
    details = sampleComponents;
    enabled = true;
}

void me1::app::RunProfiledTick(PPCContext& ctx, uint8_t* base, PPCFunc* original)
{
    // Sample whole ticks so nested scopes share a denominator. Keep component
    // clock reads out of regular gameplay profiles and off other guest threads.
    if (details && timings[Tick].calls % 17 == 0)
    {
        sampling = true;
        ++sampledTicks;
    }
    Measure<Tick>(ctx, base, original);
    if (details)
        sampling = false;
    if (!enabled || timings[Tick].calls < kReportTicks)
        return;
    const double ticks = double(timings[Tick].calls);
    std::string report;
    for (size_t i = 0; i < Skeletal; ++i)
    {
        const Timing& timing = timings[i];
        report += fmt::format(" {}={:.2f} CPU/{:.2f} wall ms ({} calls)", kNames[i],
            double(timing.cpuNs) / (1e6 * ticks),
            std::chrono::duration<double, std::milli>(timing.wall).count() / ticks, timing.calls);
    }
    std::sort(tickWallNs.begin(), tickWallNs.end());
    const auto percentileNs = [](size_t percentile) {
        // Nearest-rank percentile: ceil(percentile * N) in one-based indexing.
        const size_t rank = (kReportTicks * percentile + 99) / 100;
        return tickWallNs[rank - 1];
    };
    const auto toMilliseconds = [](uint64_t nanoseconds) {
        return double(nanoseconds) / 1e6;
    };
    const size_t over16Ms = std::count_if(tickWallNs.begin(), tickWallNs.end(),
        [](uint64_t nanoseconds) { return nanoseconds > kTick16_67MsNs; });
    const size_t over33Ms = std::count_if(tickWallNs.begin(), tickWallNs.end(),
        [](uint64_t nanoseconds) { return nanoseconds > kTick33_33MsNs; });
    report += fmt::format(" tick-wall p50={:.2f} p95={:.2f} p99={:.2f} ms, >16.67ms={} >33.33ms={}",
        toMilliseconds(percentileNs(50)), toMilliseconds(percentileNs(95)),
        toMilliseconds(percentileNs(99)), over16Ms, over33Ms);
    LOGI("Gameplay profile over {:.0f} ticks, inclusive, per tick:{}", ticks, report);
    if (sampledTicks)
    {
        report.clear();
        for (size_t i = Skeletal; i < StageCount; ++i)
        {
            const Timing& timing = timings[i];
            report += fmt::format(" {}={:.3f} CPU ms ({:.1f} calls)", kNames[i],
                double(timing.cpuNs) / (1e6 * sampledTicks), double(timing.calls) / sampledTicks);
        }
        LOGI("Component profile over {} sampled ticks, inclusive, per tick:{}", sampledTicks, report);
        sampledTicks = 0;
    }
    std::fill(std::begin(timings), std::end(timings), Timing{});
}

GAME_HOOK_ONE(sub_82486A80, Measure<World>)
GAME_HOOK_ONE(sub_82485D78, Measure<Actors>)
GAME_HOOK_ONE(sub_823211F8, Measure<Physics>)
GAME_HOOK_ONE(sub_823C69A8, Measure<Viewport>)
GAME_HOOK_ONE(sub_822FE560, Measure<RenderFence>)
GAME_HOOK_ONE(sub_824C1F48, Measure<Skeletal>)
GAME_HOOK_ONE(sub_824C1D58, Measure<AnimNodes>)
GAME_HOOK_ONE(sub_824C6A40, Measure<Pose>)
GAME_HOOK_ONE(sub_825599C8, Measure<LightEnvironment>)
GAME_HOOK_ONE(sub_82559040, Measure<LightProxy>)
