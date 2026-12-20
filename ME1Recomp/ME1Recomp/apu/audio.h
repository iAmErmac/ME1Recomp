#pragma once
// Host side of the XAudio render driver and the XMA context pool. Frames the game's XAudio2
// submits are queued here for a host audio backend to consume. XMA decoding is in
// xma_decoder.cpp; ME1_XMA=fake (or an FFmpeg without the xmaframes decoder) gives silence.

#include <cstdint>

namespace me1::apu
{
    constexpr uint32_t kFrameChannels = 6;
    constexpr uint32_t kFrameChannelSamples = 256; // 256 samples at 48 kHz = 5.333 ms
    constexpr uint32_t kFrameSampleCount = kFrameChannels * kFrameChannelSamples;

    // Pops the oldest queued frame into out. Layout is channel-major, host-endian floats:
    // channel c, sample s is at out[c * kFrameChannelSamples + s]. Returns false when empty.
    bool PopFrame(float* out6x256);

    // (SoD) Allocates the XMA context array and publishes its address in the APU register
    // State of Decay's XMA library reads at startup. Call before the guest starts.
    void InitializeXmaHardware();

    uint32_t QueuedFrames();

    // The host output tells how many frames its device took in one request. The queue the render
    // worker fills is sized from the largest one seen: a device that pulls in big portions (the
    // shared AAudio stream on Android 13 handhelds) would otherwise drain a short queue in one go
    // and play silence for the rest, while the worker, finding the queue full in between, skipped
    // frames for good.
    void NoteDeviceRequest(uint32_t frames);
}
