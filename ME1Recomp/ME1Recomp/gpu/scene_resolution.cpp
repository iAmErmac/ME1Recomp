#include "stdafx.h"
#include "gpu/scene_resolution.h"
#include "kernel/game_build.h"

namespace
{
    using namespace me1::gpu;

    bool lowSceneResolution = false;

    // Disc addresses and UI scaling follow the Russian edition analysis in Mass Effect NX.
    void CreateViewport(PPCContext& ctx, uint8_t* base, PPCFunc* original)
    {
        if (lowSceneResolution)
        {
            ctx.r6.u64 = kLowSceneWidth;
            ctx.r7.u64 = kLowSceneHeight;
            LOGT("Internal resolution: game viewport {}x{}", ctx.r6.u32, ctx.r7.u32);
        }
        original(ctx, base);
    }

    void CreateDevice(PPCContext& ctx, uint8_t* base, PPCFunc* original)
    {
        if (lowSceneResolution && ctx.r4.u32)
        {
            PPC_STORE_U32(ctx.r4.u32, kLowSceneWidth);
            PPC_STORE_U32(ctx.r4.u32 + 4, kLowSceneHeight);
        }
        original(ctx, base);
    }

    void CreateBackBuffer(PPCContext& ctx, uint8_t* base, PPCFunc* original)
    {
        // Leave other render targets and the game's full-size front buffer alone.
        if (lowSceneResolution && ctx.lr == 0x826E62B4)
        {
            ctx.r3.u64 = kLowSceneWidth;
            ctx.r4.u64 = kLowSceneHeight;
            LOGT("Internal resolution: D3D back buffer {}x{}", ctx.r3.u32, ctx.r4.u32);
        }
        original(ctx, base);
    }

    void DrawScaleformQuad(PPCContext& ctx, uint8_t* base, PPCFunc* original)
    {
        if (lowSceneResolution && ctx.lr == 0x8223CE7C)
        {
            ctx.r5.u64 = kLowSceneWidth;
            ctx.r6.u64 = kLowSceneHeight;
        }
        original(ctx, base);
    }

    void ProjectHudMarker(PPCContext& ctx, uint8_t* base, PPCFunc* original)
    {
        const uint32_t point = ctx.r3.u32;
        original(ctx, base);
        if (lowSceneResolution && point)
        {
            PPCRegister y{};
            y.u32 = PPC_LOAD_U32(point + 4);
            y.f32 = float(double(y.f32) * (720.0 / kLowSceneHeight));
            PPC_STORE_U32(point + 4, y.u32);
        }
    }
}

void me1::gpu::EnableLowSceneResolution()
{
    lowSceneResolution = true;
    LOGI("Internal resolution: {}x{} enabled", kLowSceneWidth, kLowSceneHeight);
}

bool me1::gpu::LowSceneResolutionEnabled()
{
    return lowSceneResolution;
}

bool ME1KeepSceneTargets(PPCRegister& width, PPCRegister& height)
{
    return lowSceneResolution && width.u32 >= kLowSceneWidth && height.u32 >= kLowSceneHeight;
}

void ME1SceneTargetWidth(PPCRegister& width)
{
    if (lowSceneResolution)
        width.u64 = kLowSceneWidth;
}

void ME1SceneTargetHeight(PPCRegister& height)
{
    if (lowSceneResolution)
        height.u64 = kLowSceneHeight;
}

void ME1ScaleformViewportSize(PPCRegister& width, PPCRegister& height)
{
    if (lowSceneResolution)
    {
        width.u64 = kLowSceneWidth;
        height.u64 = kLowSceneHeight;
    }
}

GAME_HOOK_ONE(sub_826E5858, CreateViewport)
GAME_HOOK_ONE(sub_82234B88, CreateDevice)
GAME_HOOK_ONE(sub_82224488, CreateBackBuffer)
GAME_HOOK_ONE(sub_823CFCA8, DrawScaleformQuad)
GAME_HOOK_ONE(sub_827C10E8, ProjectHudMarker)
