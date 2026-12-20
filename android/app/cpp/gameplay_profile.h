#pragma once

namespace me1::app
{
    void EnableGameplayProfile(bool sampleComponents);
    void RunProfiledTick(PPCContext& ctx, uint8_t* base, PPCFunc* original);
}
