// Seeds the native renderer's pipeline prewarm list (pipeline_seed.h).
//
// The renderer keeps a list of every pipeline it has created, and at startup a low-priority thread
// creates them again into the Vulkan cache before the game asks for them (native-renderer,
// nfsmw_nativo_pipelines_precalentar). On a fresh install that list is empty, so for about a minute
// after each first load every new pipeline is compiled while the game waits (17-22 fps instead of 30
// on a new phone, 2026-12-12). A list recorded while playing is built into the profile and merged
// into the renderer's file before it starts; the renderer then prewarms it from the title screen on.
//
// The list holds no game data: pipeline state keys, formats, and fingerprints of the shaders in the
// phone-built shader library. A record whose shaders don't match the library (another numbering, or
// another GPU's depth format or dynamic-state mode) is skipped by the renderer, which then drops it
// from the file; nothing is created wrongly.
#include "stdafx.h"

#include "pipeline_seed.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_set>
#include <vector>

#include "log.h"
#include "text.h"

#if defined(ME1_PIPELINE_SEED_FILE)
// The recorded list, as the renderer writes its list part ("NFPL" header and records).
__asm__(".section .rodata.me1_pipeline_seed,\"a\",%progbits\n"
        ".balign 16\n"
        ".global me1_pipeline_seed_begin\n"
        ".hidden me1_pipeline_seed_begin\n"
        "me1_pipeline_seed_begin:\n"
        ".incbin \"" ME1_PIPELINE_SEED_FILE "\"\n"
        ".global me1_pipeline_seed_end\n"
        ".hidden me1_pipeline_seed_end\n"
        "me1_pipeline_seed_end:\n"
        ".previous\n");
extern "C" const uint8_t me1_pipeline_seed_begin[];
extern "C" const uint8_t me1_pipeline_seed_end[];
#endif

namespace me1::gpu::native
{
    namespace
    {
        // cache/nfsmw_nativo_pipelines.bin (native-renderer/src/nfsmw_nativo_dibujos.cpp,
        // LeerFicheroPipelines and EscribirFicheroPipelines): "NFPC", version 1, the list's and the
        // cache's sizes (u32, u32, u64, u64), then the list, then the vkGetPipelineCacheData blob.
        // The list (CargarListaPipelines): "NFPL", version 1, record size, record count (four u32),
        // then the records, each starting with its 80-byte pipeline key (ClavePipeline).
        constexpr const char* kFileName = "nfsmw_nativo_pipelines.bin";
        constexpr const char* kStampName = "me1_pipeline_seed.stamp";
        constexpr uint32_t kFileMagic = 0x4350464Eu; // "NFPC"
        constexpr uint32_t kFileVersion = 1;
        constexpr size_t kFileHeader = 2 * sizeof(uint32_t) + 2 * sizeof(uint64_t);
        constexpr uint32_t kListMagic = 0x4C50464Eu; // "NFPL"
        constexpr uint32_t kListVersion = 1;
        constexpr size_t kListHeader = 4 * sizeof(uint32_t);
        constexpr size_t kKeyBytes = 80;
        // kMaxRegistrosLista: the renderer throws a longer list away whole.
        constexpr size_t kMaxRecords = 4096;

        struct List
        {
            uint32_t recordSize = 0;
            uint32_t count = 0;
            const uint8_t* records = nullptr;
        };

        bool ParseList(const uint8_t* data, size_t size, List& list)
        {
            if (size < kListHeader)
                return false;
            uint32_t header[4];
            std::memcpy(header, data, sizeof(header));
            if (header[0] != kListMagic || header[1] != kListVersion || header[2] < kKeyBytes ||
                header[3] > kMaxRecords || size != kListHeader + size_t(header[2]) * header[3])
                return false;
            list = { header[2], header[3], data + kListHeader };
            return true;
        }

        uint64_t Fnv1a(const uint8_t* data, size_t size)
        {
            uint64_t hash = 0xCBF29CE484222325ull;
            for (size_t i = 0; i < size; ++i)
                hash = (hash ^ data[i]) * 0x100000001B3ull;
            return hash;
        }

        std::vector<uint8_t> ReadAll(const std::filesystem::path& path)
        {
            std::vector<uint8_t> data;
            std::ifstream file(path, std::ios::binary | std::ios::ate);
            const std::streamoff size = file ? std::streamoff(file.tellg()) : 0;
            if (size > 0 && size < (std::streamoff(256) << 20))
            {
                data.resize(size_t(size));
                file.seekg(0);
                if (!file.read(reinterpret_cast<char*>(data.data()), std::streamsize(size)))
                    data.clear();
            }
            return data;
        }

        // Through a temporary file and a rename, as the renderer writes it.
        bool WriteAll(const std::filesystem::path& path, const std::vector<uint8_t>& data)
        {
            std::filesystem::path temporary = path;
            temporary += ".tmp";
            {
                std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
                if (!file || !file.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size())))
                    return false;
            }
            std::error_code error;
            std::filesystem::rename(temporary, path, error);
            if (error)
            {
                std::filesystem::remove(path, error);
                std::filesystem::rename(temporary, path, error);
            }
            return !error;
        }

        template <typename T>
        void Append(std::vector<uint8_t>& out, const T& value)
        {
            const auto* bytes = reinterpret_cast<const uint8_t*>(&value);
            out.insert(out.end(), bytes, bytes + sizeof(T));
        }
    }

    void SeedPipelineList(const std::filesystem::path& userRoot)
    {
#if defined(ME1_PIPELINE_SEED_FILE)
        MergePipelineSeed(userRoot, me1_pipeline_seed_begin,
            size_t(me1_pipeline_seed_end - me1_pipeline_seed_begin));
#else
        (void)userRoot;
#endif
    }

    void MergePipelineSeed(const std::filesystem::path& userRoot, const uint8_t* seedData, size_t seedSize)
    {
        List seed;
        if (!ParseList(seedData, seedSize, seed))
        {
            LOGW("Pipeline seed: the built-in list is damaged ({} bytes), not used", seedSize);
            return;
        }

        const std::filesystem::path folder = userRoot / "cache";
        const std::filesystem::path path = folder / kFileName;
        const std::filesystem::path stampPath = folder / kStampName;
        char stamp[17];
        std::snprintf(stamp, sizeof(stamp), "%016llx", static_cast<unsigned long long>(Fnv1a(seedData, seedSize)));

        std::error_code error;
        const bool haveFile = std::filesystem::exists(path, error);
        if (haveFile)
        {
            std::ifstream stampFile(stampPath);
            std::string done;
            if (std::getline(stampFile, done) && done == stamp)
                return;
        }

        // What the renderer saved: its list, then its Vulkan cache, which is kept as it is. A file the
        // renderer couldn't read either (damaged, another version) is replaced: it would start from
        // scratch anyway.
        const std::vector<uint8_t> existing = haveFile ? ReadAll(path) : std::vector<uint8_t>();
        List own;
        const uint8_t* cache = nullptr;
        size_t cacheSize = 0;
        if (existing.size() >= kFileHeader)
        {
            uint32_t magic = 0;
            uint32_t version = 0;
            uint64_t listSize = 0;
            uint64_t blobSize = 0;
            std::memcpy(&magic, existing.data(), 4);
            std::memcpy(&version, existing.data() + 4, 4);
            std::memcpy(&listSize, existing.data() + 8, 8);
            std::memcpy(&blobSize, existing.data() + 16, 8);
            if (magic == kFileMagic && version == kFileVersion && listSize <= existing.size() &&
                blobSize <= existing.size() && kFileHeader + listSize + blobSize == existing.size())
            {
                const uint8_t* list = existing.data() + kFileHeader;
                // A list in another format than the built-in one was written by this renderer, so the
                // built-in list is the outdated one: leave the file alone.
                if (listSize != 0 && (!ParseList(list, size_t(listSize), own) || own.recordSize != seed.recordSize))
                {
                    LOGW("Pipeline seed: the renderer's list has another format than the built-in one, not used");
                    return;
                }
                cache = list + listSize;
                cacheSize = size_t(blobSize);
            }
        }

        // The renderer's own records first (it prewarms in list order), then the built-in ones it lacks.
        std::unordered_set<std::string_view> keys;
        std::vector<uint8_t> list;
        list.reserve(kListHeader + size_t(seed.recordSize) * (own.count + seed.count));
        list.resize(kListHeader);
        uint32_t count = 0;
        const auto add = [&](const uint8_t* record) {
            if (count >= kMaxRecords ||
                !keys.emplace(reinterpret_cast<const char*>(record), kKeyBytes).second)
                return false;
            list.insert(list.end(), record, record + seed.recordSize);
            ++count;
            return true;
        };
        for (uint32_t i = 0; i < own.count; ++i)
            add(own.records + size_t(i) * own.recordSize);
        uint32_t added = 0;
        for (uint32_t i = 0; i < seed.count; ++i)
            added += add(seed.records + size_t(i) * seed.recordSize) ? 1 : 0;
        const uint32_t header[4] = { kListMagic, kListVersion, seed.recordSize, count };
        std::memcpy(list.data(), header, sizeof(header));

        std::vector<uint8_t> file;
        file.reserve(kFileHeader + list.size() + cacheSize);
        Append(file, kFileMagic);
        Append(file, kFileVersion);
        Append(file, uint64_t(list.size()));
        Append(file, uint64_t(cacheSize));
        file.insert(file.end(), list.begin(), list.end());
        if (cacheSize)
            file.insert(file.end(), cache, cache + cacheSize);

        std::filesystem::create_directories(folder, error);
        if (added && !WriteAll(path, file))
        {
            LOGW("Pipeline seed: could not write {}", Utf8(path));
            return;
        }
        std::ofstream(stampPath, std::ios::trunc) << stamp << '\n';
        LOGI("Pipeline seed: {} of the {} built-in pipelines added to the prewarm list ({} there before, {} KB of "
             "Vulkan cache kept)",
            added, seed.count, own.count, cacheSize >> 10);
    }
}
