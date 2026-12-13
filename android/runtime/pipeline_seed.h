// The native renderer's pipeline prewarm list, seeded from a list recorded on a phone and built into
// the profile (pipeline_seed.cpp).
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>

namespace me1::gpu::native
{
    // Before the renderer starts: adds the built-in pipelines to userRoot/cache/nfsmw_nativo_pipelines.bin
    // that aren't in it yet, keeping what the renderer already saved there. Once per built-in list (a
    // stamp next to the file); again if the file is deleted.
    void SeedPipelineList(const std::filesystem::path& userRoot);

    // The same with a given list (the renderer's list part: "NFPL" header and records).
    void MergePipelineSeed(const std::filesystem::path& userRoot, const uint8_t* seedData, size_t seedSize);
}
