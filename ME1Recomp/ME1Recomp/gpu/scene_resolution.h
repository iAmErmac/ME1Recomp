#pragma once

#include <cstdint>

namespace me1::gpu
{
    inline constexpr uint32_t kLowSceneWidth = 960;
    inline constexpr uint32_t kLowSceneHeight = 544;

    // Set before the guest starts. Only the standalone disc build opts in.
    void EnableLowSceneResolution();
    bool LowSceneResolutionEnabled();
}
