// The app's entry point: ME1Recomp's main.cpp as an SDL3 Android application.
// SDL's Java side starts this on its own thread, which becomes Xenia's UI thread: the
// window is SDL's, the presenter paints into its surface, gamepads and audio are SDL's,
// and the recompiled main thread runs on a thread of its own with a stack as deep as the
// guest's. No launcher, no mods, no ImGui overlays yet (app_stubs.cpp).
//
// Arguments from GameActivity: the install folder (game/ and userdata/ in it) and the
// options below; ME1_* environment overrides as in the headless build.
//   --vulkan-driver=<abs path>   a Vulkan HAL driver (a Turnip build) through the private
//                                loader instead of the phone's own
//   --native-lib-dir=<dir>       the app's native library directory (libvkdriverhook.so)
#include "stdafx.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <charconv>
#include <cerrno>
#include <csignal>
#include <dlfcn.h>
#include <link.h>
#include <pthread.h>
#include <ucontext.h>
#include <unistd.h>

#include "apu/audio.h"
#include "apu/audio_output.h"
#include "content/content.h"
#include "gpu/scene_resolution.h"
#include "gpu/video.h"
#include "gpu/xenia_host.h"
#include "xenia/base/cvar.h"
#include "input/input.h"
#include "kernel/function.h"
#include "kernel/game_build.h"
#include "kernel/game_exit.h"
#include "kernel/memory.h"
#include "kernel/module.h"
#include "kernel/thread.h"
#include "kernel/title_update.h"
#include "kernel/vfs.h"
#include "profiler.h"
#include "settings.h"
#include "text.h"

#include "sdl_window.h"
#include "gameplay_profile.h"
#include "package_decode.h"
#include "vulkan_private_loader.h"
#include "xenia_host_android.h"

DECLARE_string(dao_gpu_renderer);

using namespace me1::kernel;
namespace fs = std::filesystem;

// mftb: the 360 timebase runs at 49.875 MHz.
uint64_t PPCQueryTimebase() noexcept
{
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    const uint64_t ns = uint64_t(ts.tv_sec) * 1000000000ull + uint64_t(ts.tv_nsec);
    return (ns / 1000000000ull) * 49875000ull + (ns % 1000000000ull) * 49875000ull / 1000000000ull;
}

namespace me1
{
    void ReportStub(const char* name, PPCContext& ctx)
    {
        static std::mutex mutex;
        static std::unordered_map<std::string, uint32_t> counts;
        uint32_t count;
        {
            std::lock_guard lock(mutex);
            count = ++counts[name];
        }
        if (count <= 3 || log::FullTraceEnabled())
        {
            LOGW("Unimplemented import {} ({:08X}, {:08X}, {:08X}, {:08X}) lr {:08X}{}", name, ctx.r3.u32, ctx.r4.u32,
                ctx.r5.u32, ctx.r6.u32, uint32_t(ctx.lr), count == 3 ? " (further calls muted)" : "");
        }
    }
}

namespace
{
    // Indirect calls to addresses without a recompiled function land here.
    PPC_FUNC(UnknownIndirectCall)
    {
        LOGE("Indirect call to unrecompiled address {:08X} (lr {:08X})", ctx.ctr.u32, uint32_t(ctx.lr));
        _exit(2);
    }

    // The game library's load address, for offsets llvm-symbolizer can take against the
    // unstripped libgame.so.
    uintptr_t LibraryBase()
    {
        Dl_info info{};
        if (dladdr(reinterpret_cast<void*>(&LibraryBase), &info) && info.dli_fbase)
            return uintptr_t(info.dli_fbase);
        return 0;
    }

    // A fault: writes to pages the GPU watches are retried; anything else is logged, then
    // the default action (a tombstone).
    void CrashHandler(int signal, siginfo_t* info, void* uctx)
    {
        const auto* address = static_cast<const uint8_t*>(info ? info->si_addr : nullptr);
        if (signal == SIGSEGV && address && g_memory.IsGuest(address) &&
            me1::gpu::HandleWatchedWrite(const_cast<uint8_t*>(address), true))
            return;
        if (g_memory.IsGuest(address))
            LOGE("Guest access violation (signal {}) at guest {:08X}", signal, g_memory.ToGuest(address));
        else
            LOGE("Host fault (signal {}) at {:p}", signal, static_cast<const void*>(address));
#if defined(__aarch64__)
        if (uctx)
        {
            const auto& mc = static_cast<ucontext_t*>(uctx)->uc_mcontext;
            const uintptr_t base = LibraryBase();
            LOGE("  host pc +{:X} lr +{:X} (libgame.so offsets); x0 {:X} x1 {:X} x19 {:X} x20 {:X}",
                uintptr_t(mc.pc) - base, uintptr_t(mc.regs[30]) - base, uintptr_t(mc.regs[0]),
                uintptr_t(mc.regs[1]), uintptr_t(mc.regs[19]), uintptr_t(mc.regs[20]));
            const auto* ctx = reinterpret_cast<const PPCContext*>(mc.regs[19]);
            if (ctx && (uintptr_t(ctx) & 0x3F) == 0 && !g_memory.IsGuest(reinterpret_cast<const uint8_t*>(ctx)))
                LOGE("  x19 as PPCContext: lr {:08X} ctr {:08X} r1 {:08X} r3 {:08X} r4 {:08X}", uint32_t(ctx->lr),
                    ctx->ctr.u32, ctx->r1.u32, ctx->r3.u32, ctx->r4.u32);
        }
#endif
        if (PPCContext* ctx = CurrentContext())
            LOGE("  guest lr {:08X} ctr {:08X} r1 {:08X} r3 {:08X}", uint32_t(ctx->lr), ctx->ctr.u32, ctx->r1.u32,
                ctx->r3.u32);
        if (GuestThread* thread = GuestThread::Current())
            LOGE("  thread {} last import {} lr {:08X}", thread->threadId, thread->lastImport ? thread->lastImport : "-",
                thread->lastImportLr);
        ::signal(signal, SIG_DFL);
        raise(signal);
    }

    struct Options
    {
        fs::path installRoot;
        bool flatGameRoot = false;
        std::string vulkanDriver;
        std::string nativeLibDir;
    };

    std::string pendingSave;
    bool disableCharacterShadows = false;
    bool skipIntroLogos = false;
    std::optional<int> launchFrameRate;

    void ReadMovieConfig(PPCContext& ctx, uint8_t* base, PPCFunc* original)
    {
        // The disc's logo initializer reads StartupMovie here. Reading the empty
        // key uses GetArray's normal missing-key path and leaves the loader movie alone.
        constexpr uint32_t kStartupMovieLookupReturn = 0x8223BA14;
        constexpr uint32_t kStartupMovieKey = 0x820C6194;
        constexpr uint32_t kEmptyString = 0x820C2EB8;
        if (skipIntroLogos && ctx.lr == kStartupMovieLookupReturn && ctx.r5.u32 == kStartupMovieKey)
        {
            ctx.r5.u64 = kEmptyString;
            LOGI("Skipping startup logo movies");
        }
        original(ctx, base);
    }

    bool profileReady = false;
    std::chrono::steady_clock::time_point startAttempts;

    // The title screen's UnrealScript thunk calls this after Start to load the profile.
    void ProfileLoaded(PPCContext& ctx, uint8_t* base, PPCFunc* original)
    {
        constexpr uint32_t kTitleSignInReturn = 0x8290FFFC;
        const bool titleSignIn = !pendingSave.empty() && ctx.lr == kTitleSignInReturn;
        original(ctx, base);
        if (titleSignIn)
        {
            profileReady = true;
            me1::input::SetStartupStart(false);
        }
    }

    // The disc's FExec interface accepts guest UTF-16 text. Only issue fixed
    // port commands and validated save names after the engine tick returns.
    bool RunStartupCommand(PPCContext& ctx, uint32_t engine, uint32_t output, std::string_view command)
    {
        constexpr uint32_t kEngineFExecOffset = 60;
        constexpr uint32_t kGameEngineExec = 0x825E3248;
        const uint32_t address = KernelAlloc(uint32_t((command.size() + 1) * sizeof(u16)));
        if (!address)
        {
            LOGW("Could not allocate a guest startup command");
            return false;
        }
        auto* text = g_memory.Translate<u16>(address);
        for (size_t i = 0; i < command.size(); ++i)
            text[i] = uint8_t(command[i]);
        text[command.size()] = 0;

        PPCContext call = ctx;
        call.r1.u32 = (ctx.r1.u32 - 0x100) & ~15u;
        *g_memory.Translate<u32>(call.r1.u32) = ctx.r1.u32;
        call.r3.u64 = engine + kEngineFExecOffset;
        call.r4.u64 = address;
        call.r5.u64 = output;
        g_memory.Call(kGameEngineExec, call);
        KernelFree(address);
        return call.r3.u32 != 0;
    }

    void LoadAtStartup(PPCContext& ctx, uint8_t* base, PPCFunc* original)
    {
        me1::app::RunProfiledTick(ctx, base, original);
        me1::app::ReportStartupPackageDecode();
        if (pendingSave.empty() && !disableCharacterShadows)
            return;
        constexpr uint32_t kEngineGlobal = 0x82EAEA3C;
        constexpr uint32_t kLogGlobal = 0x82E624D4;
        const uint32_t engine = *g_memory.Translate<u32>(kEngineGlobal);
        const uint32_t output = *g_memory.Translate<u32>(kLogGlobal);
        if (disableCharacterShadows && engine && output)
        {
            disableCharacterShadows = false;
            if (!RunStartupCommand(ctx, engine, output, "set DynamicLightEnvironmentComponent bCastShadows False"))
                LOGW("The game did not handle -no-character-shadows");
            else
                LOGI("Character shadow override accepted");
        }
        if (pendingSave.empty())
            return;
        if (!profileReady)
        {
            // Wait for the title world, then pass Start through the game's normal input
            // path. The title can begin polling after its transition animation.
            constexpr uint32_t kWorldGlobal = 0x82EAEAB4;
            const uint32_t world = *g_memory.Translate<u32>(kWorldGlobal);
            const uint32_t level = world ? uint32_t(*g_memory.Translate<u32>(world + 84)) : 0;
            if (!level || !*g_memory.Translate<u32>(level + 60))
            {
                me1::input::SetStartupStart(false);
                return;
            }
            using namespace std::chrono;
            const auto now = steady_clock::now();
            if (startAttempts == steady_clock::time_point{})
                startAttempts = now;
            const auto elapsed = duration_cast<milliseconds>(now - startAttempts);
            if (elapsed < seconds(15))
                me1::input::SetStartupStart(elapsed % seconds(1) < milliseconds(200));
            else
            {
                me1::input::SetStartupStart(false);
                LOGW("Startup save '{}': title sign-in did not complete", pendingSave);
                pendingSave.clear();
            }
            return;
        }
        if (!engine || !output)
            return;
        const std::string package = std::exchange(pendingSave, {});
        LOGI("Requesting startup save '{}'", package);
        if (!RunStartupCommand(ctx, engine, output, "loadgame " + package + " DevId=1"))
            LOGW("The game did not handle the startup save '{}'", package);
    }

    Options ParseOptions(int argc, char** argv)
    {
        Options options;
        for (int i = 1; i < argc; i++)
        {
            const std::string_view arg = argv[i];
            if (arg == "--flat-game-root")
                options.flatGameRoot = true;
            else if (arg.starts_with("--vulkan-driver="))
                options.vulkanDriver = arg.substr(16);
            else if (arg.starts_with("--native-lib-dir="))
                options.nativeLibDir = arg.substr(17);
            else if (!arg.starts_with("--"))
                options.installRoot = fs::path(std::string(arg));
        }
        if (options.installRoot.empty())
        {
            if (const char* external = SDL_GetAndroidExternalStoragePath())
                options.installRoot = fs::path(external) /
                    (options.flatGameRoot ? "MassEffect1" : "dao");
        }
        return options;
    }

    constexpr std::string_view kLaunchWhitespace = " \t\f\v";

    size_t LaunchTokenEnd(std::string_view text, size_t pos)
    {
        char quote = 0;
        for (; pos < text.size(); ++pos)
        {
            const char c = text[pos];
            if (quote)
            {
                if (c == quote)
                    quote = 0;
            }
            else if (c == '\'' || c == '"')
                quote = c;
            else if (kLaunchWhitespace.find(c) != std::string_view::npos)
                break;
        }
        return quote ? std::string_view::npos : pos;
    }

    std::optional<int> ParseLaunchFrameRate(std::string_view text)
    {
        int rate = -1;
        const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), rate);
        if (error != std::errc{} || end != text.data() + text.size() ||
            std::ranges::find(std::begin(me1::kFrameRates), std::end(me1::kFrameRates), rate) == std::end(me1::kFrameRates))
            return std::nullopt;
        return rate;
    }

    void ConfigureStartupSave(std::string package, std::string_view guestArgs, const fs::path& userRoot)
    {
        if (package.size() >= 2 && (package.front() == '"' || package.front() == '\'') &&
            package.front() == package.back())
            package = package.substr(1, package.size() - 2);
        if (package.size() > 42 || !me1::content::IsContentName(package) ||
            package.find('=') != std::string::npos ||
            std::any_of(package.begin(), package.end(), [](unsigned char c) { return c > 0x7E; }))
        {
            LOGW("Invalid -loadgame package name in commandline.txt");
            return;
        }
        if (IsTitleUpdate() || (!guestArgs.empty() && guestArgs.front() != '-'))
        {
            LOGW("-loadgame requires the disc build's normal title startup");
            return;
        }
        const fs::path folder = me1::content::ContentFolder(userRoot, me1::content::kTitleId,
            me1::content::kContentSave) / package;
        std::error_code error;
        if (!me1::IsPlainFolder(folder) || !fs::is_regular_file(folder / "state.sav", error))
        {
            LOGW("Startup save '{}' is unavailable", package);
            return;
        }
        pendingSave = std::move(package);
    }

    std::string ReadPortLaunchOptions(std::string_view launchArgs, const fs::path& userRoot)
    {
        std::string guestArgs;
        std::string package;
        std::optional<bool> developer;
        bool profileGameplay = false;
        bool profileComponents = false;
        bool loadRequested = false;
        bool loadValid = true;
        const auto setLaunchFrameRate = [](std::string_view value) {
            if (const auto rate = ParseLaunchFrameRate(value))
                launchFrameRate = *rate;
            else
                LOGW("-refreshrate requires one of 30, 60, 72, 90, 120, 144, 165, 185, 240, or 0");
        };
        for (size_t pos = launchArgs.find_first_not_of(kLaunchWhitespace); pos != launchArgs.npos;
            pos = launchArgs.find_first_not_of(kLaunchWhitespace, pos))
        {
            const size_t end = LaunchTokenEnd(launchArgs, pos);
            const auto token = launchArgs.substr(pos, end - pos);
            pos = end;
            if (token == "-skipintro")
            {
                if (IsTitleUpdate())
                    LOGW("-skipintro requires the supported disc build");
                else
                    skipIntroLogos = true;
            }
            else if (token == "-profile-gameplay" || token == "-profile-components")
            {
                profileGameplay = true;
                profileComponents |= token == "-profile-components";
            }
            else if (token == "-no-character-shadows")
            {
                if (IsTitleUpdate())
                    LOGW("-no-character-shadows requires the supported disc build");
                else
                    disableCharacterShadows = true;
            }
            else if (token == "-internal-res")
            {
                const size_t value = launchArgs.find_first_not_of(kLaunchWhitespace, pos);
                if (value == launchArgs.npos || launchArgs[value] == '-')
                {
                    LOGW("-internal-res requires 960x544");
                    continue;
                }
                pos = LaunchTokenEnd(launchArgs, value);
                if (launchArgs.substr(value, pos - value) != "960x544")
                    LOGW("-internal-res requires 960x544");
                else if (IsTitleUpdate())
                    LOGW("-internal-res requires the supported disc build");
                else
                    me1::gpu::EnableLowSceneResolution();
            }
            else if (token == "-showfps")
            {
                // Consumed by the standalone Java activity; do not pass the launcher-only
                // overlay switch or its optional display mode into the guest command line.
                const size_t value = launchArgs.find_first_not_of(kLaunchWhitespace, pos);
                if (value != launchArgs.npos && launchArgs[value] != '-')
                    pos = LaunchTokenEnd(launchArgs, value);
            }
            else if (token.starts_with("-showfps="))
            {
                // The standalone Java activity parses the optional display mode.
            }
            else if (token == "-package-lzo")
            {
                const size_t value = launchArgs.find_first_not_of(kLaunchWhitespace, pos);
                if (value == launchArgs.npos || launchArgs[value] == '-')
                {
                    LOGW("-package-lzo requires profile, verify, or native");
                    continue;
                }
                pos = LaunchTokenEnd(launchArgs, value);
                me1::app::ConfigurePackageDecode(launchArgs.substr(value, pos - value));
            }
            else if (token == "-developer")
            {
                const size_t value = launchArgs.find_first_not_of(kLaunchWhitespace, pos);
                if (value == launchArgs.npos || launchArgs[value] == '-')
                {
                    LOGW("-developer requires 0 or 1");
                    continue;
                }
                pos = LaunchTokenEnd(launchArgs, value);
                const auto setting = launchArgs.substr(value, pos - value);
                if (setting == "0" || setting == "1")
                    developer = setting == "1";
                else
                    LOGW("-developer requires 0 or 1");
            }
            else if (token == "-refreshrate")
            {
                const size_t value = launchArgs.find_first_not_of(kLaunchWhitespace, pos);
                if (value == launchArgs.npos || launchArgs[value] == '-')
                {
                    LOGW("-refreshrate requires a supported frame rate");
                    continue;
                }
                pos = LaunchTokenEnd(launchArgs, value);
                setLaunchFrameRate(launchArgs.substr(value, pos - value));
            }
            else if (token.starts_with("-refreshrate="))
            {
                setLaunchFrameRate(token.substr(std::string_view("-refreshrate=").size()));
            }
            else if (token == "-loadgame")
            {
                if (loadRequested)
                {
                    LOGW("Use -loadgame only once in commandline.txt");
                    loadValid = false;
                }
                loadRequested = true;
                const size_t value = launchArgs.find_first_not_of(kLaunchWhitespace, pos);
                if (value == launchArgs.npos || launchArgs[value] == '-')
                {
                    LOGW("-loadgame requires a save package name");
                    loadValid = false;
                    continue;
                }
                pos = LaunchTokenEnd(launchArgs, value);
                package = launchArgs.substr(value, pos - value);
                if (pos == launchArgs.npos)
                {
                    LOGW("Unterminated -loadgame package name in commandline.txt");
                    loadValid = false;
                }
            }
            else
            {
                if (!guestArgs.empty())
                    guestArgs += ' ';
                guestArgs += token;
            }
        }
        if (developer.has_value())
        {
            me1::log::SetDeveloperTracing(*developer);
            if (*developer)
                LOGI("Developer tracing enabled");
        }
        if (profileGameplay)
        {
            if (developer.value_or(false) && !IsTitleUpdate())
                me1::app::EnableGameplayProfile(profileComponents);
            else
                LOGW("Gameplay profiling requires -developer 1 and the supported disc build");
        }
        if (loadRequested && loadValid)
            ConfigureStartupSave(std::move(package), guestArgs, userRoot);
        return guestArgs;
    }

    std::string ReadGuestLaunchArgs(const fs::path& gameRoot)
    {
        const fs::path path = gameRoot / "commandline.txt";
        if (FILE* file = fopen(path.c_str(), "wx"))
        {
            const bool wroteDefault = fputs("me1\n", file) != EOF;
            if (fclose(file) != 0 || !wroteDefault)
                LOGW("Could not write the default commandline.txt");
            return {};
        }
        if (errno != EEXIST)
        {
            LOGW("Could not create commandline.txt: {}", strerror(errno));
            return {};
        }

        // Bound the file read independently of the smaller guest command-line buffer.
        FILE* file = fopen(path.c_str(), "rb");
        if (!file)
        {
            LOGW("Could not open commandline.txt: {}", strerror(errno));
            return {};
        }
        char buffer[4096];
        const size_t bytesRead = fread(buffer, 1, sizeof(buffer), file);
        const bool readError = ferror(file) != 0;
        fclose(file);
        if (readError || bytesRead == sizeof(buffer))
        {
            LOGW("Could not read commandline.txt or it exceeds 4095 bytes");
            return {};
        }
        std::string text(buffer, bytesRead);
        if (text.find('\0') != std::string::npos)
        {
            LOGW("commandline.txt contains a null byte");
            return {};
        }
        if (text.starts_with("\xef\xbb\xbf"))
            text.erase(0, 3);
        for (char& c : text)
            if (c == '\r' || c == '\n')
                c = ' ';

        const size_t start = text.find_first_not_of(kLaunchWhitespace);
        if (start == std::string::npos)
            return {};
        // Consume the executable token, preserving the game's quoting in the remaining text.
        const size_t end = LaunchTokenEnd(text, start);
        if (end == std::string::npos)
            LOGW("commandline.txt has an unterminated quote in its first token");
        const size_t argsStart = text.find_first_not_of(kLaunchWhitespace, end);
        if (argsStart == std::string::npos)
            return {};
        return text.substr(argsStart, text.find_last_not_of(kLaunchWhitespace) - argsStart + 1);
    }

    // The guest's main thread on a host thread with a 16 MB stack (SDL's thread has the
    // Java default).
    void StartGuestMain()
    {
        ThreadParams params;
        params.stackSize = g_module.stackSize;
        params.startAddress = g_module.entryPoint;
        params.isMain = true;
        params.name = "Guest main";
        auto mainThread = GuestThread::Create(params);
        if (!mainThread)
        {
            LOGE("Failed to create the guest main thread");
            ExitGame(1);
        }
        auto* holder = new std::shared_ptr<GuestThread>(mainThread);
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 16 * 1024 * 1024);
        pthread_t thread;
        const int result = pthread_create(&thread, &attr, [](void* arg) -> void* {
            auto* held = static_cast<std::shared_ptr<GuestThread>*>(arg);
            pthread_setname_np(pthread_self(), "Guest main"); // else it inherits SDL's name
            const uint32_t code = (*held)->RunOnCurrentHostThread();
            LOGI("Main thread returned {:#x}", code);
            delete held;
            ExitGame(code);
        }, holder);
        pthread_attr_destroy(&attr);
        if (result != 0)
        {
            LOGE("Failed to start the guest main thread ({})", result);
            ExitGame(1);
        }
        pthread_detach(thread);
    }
}

GAME_HOOK_ONE(sub_82214F08, LoadAtStartup)
GAME_HOOK_ONE(sub_829417A8, ProfileLoaded)
GAME_HOOK_ONE(sub_82390530, ReadMovieConfig)

int main(int argc, char* argv[])
{
    // Turnip on the Adreno 8xx: its tiled (GMEM) rendering page-faults the GPU (seen with
    // the engine's shadows off on the 830), so render to system memory there unless env.txt
    // says otherwise. Older Adrenos keep the faster tiled path; when the GPU's name can't be
    // read, the safe choice.
    {
        char model[64] = {};
        if (FILE* f = fopen("/sys/class/kgsl/kgsl-3d0/gpu_model", "r"))
        {
            if (!fgets(model, sizeof(model), f))
                model[0] = 0;
            fclose(f);
        }
        if (!model[0] || strncmp(model, "Adreno8", 7) == 0)
            setenv("TU_DEBUG", "sysmem", 0);
    }
    const Options options = ParseOptions(argc, argv);
    // The launcher keeps its installRoot/game layout. The standalone APK opts into the
    // extracted disc layout directly at /sdcard/MassEffect1 and still owns userdata below it.
    const fs::path gameRoot = options.flatGameRoot ? options.installRoot : options.installRoot / "game";
    const fs::path userRoot = options.installRoot / "userdata";
    std::error_code ec;
    fs::create_directories(userRoot, ec);
    me1::log::Init(userRoot / "me1.log");
    LOGI("Mass Effect 1 recomp (Android app) - game {}, user data {}", me1::Utf8(gameRoot), me1::Utf8(userRoot));
    LOGI("Host: {} byte pages", sysconf(_SC_PAGESIZE));
    if (!fs::exists(gameRoot / "default.xex", ec))
    {
        if (options.flatGameRoot)
            LOGE("default.xex not found under {}: copy default.xex, Layer0 and Layer1 directly there", me1::Utf8(gameRoot));
        else
            LOGE("default.xex not found under {}: put the game's files (ME1Recomp's install/game) there", me1::Utf8(gameRoot));
        return 1;
    }

    struct sigaction sa{};
    sa.sa_sigaction = CrashHandler;
    sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    for (int sig : { SIGSEGV, SIGBUS, SIGILL, SIGFPE })
        sigaction(sig, &sa, nullptr);

    // SDL: the window (Vulkan, fullscreen), gamepads, audio. The event loop keeps running
    // in the background so the surface's loss reaches the presenter (RunUILoop).
    SDL_SetHint(SDL_HINT_ANDROID_BLOCK_ON_PAUSE, "0");
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD | SDL_INIT_HAPTIC))
    {
        LOGE("SDL_Init failed: {}", SDL_GetError());
        return 1;
    }
    SDL_Window* sdlWindow = SDL_CreateWindow("Mass Effect 1", 1280, 720, SDL_WINDOW_VULKAN | SDL_WINDOW_FULLSCREEN);
    if (!sdlWindow)
    {
        LOGE("SDL_CreateWindow failed: {}", SDL_GetError());
        return 1;
    }

    // ME1_FILL_SCREEN=1 (an experiment): the game is told a display as wide as the screen
    // (720 tall) and the presenter shows the frame at the screen's aspect ratio instead of
    // 16:9 with bars. The game keeps projecting at 16:9 (its buffers' shape), so the picture
    // is stretched; a true fill needs a wider render target in the engine.
    int screenWidth = 0, screenHeight = 0;
    SDL_GetWindowSizeInPixels(sdlWindow, &screenWidth, &screenHeight);
    bool fillScreen = false;
    if (const char* fill = getenv("ME1_FILL_SCREEN"); fill && strcmp(fill, "0") != 0 && screenWidth > 0 && screenHeight > 0)
    {
        if (screenWidth < screenHeight)
            std::swap(screenWidth, screenHeight); // SDL's first report can be portrait
        const uint32_t displayWidth = uint32_t((720 * screenWidth / screenHeight + 4) / 8 * 8);
        if (displayWidth > 1280)
        {
            me1::gpu::SetDisplayMode(displayWidth, 720);
            fillScreen = true;
        }
    }

    SelectBuild(gameRoot);
    if (!g_memory.Init())
    {
        LOGE("Failed to reserve the 4 GB guest address space");
        return 1;
    }
    PPCFunc** const slots = g_memory.FunctionSlot(g_build.info.codeBase);
    for (uint32_t i = 0; i < g_build.info.codeSize / 4; i++)
    {
        if (!slots[i])
            slots[i] = UnknownIndirectCall;
    }

    g_processBlock = KernelAlloc(0x60);
    VfsInit(gameRoot, userRoot);
    if (IsTitleUpdate())
    {
        VfsMountDevice("\\Device\\Update", UpdateRoot(gameRoot));
        VfsCreateSymlink("update:", "\\Device\\Update");
    }
    const std::string launchArgs = options.flatGameRoot ?
        ReadPortLaunchOptions(ReadGuestLaunchArgs(gameRoot), userRoot) : std::string{};
    if (!LoadXex(gameRoot / "default.xex", IsTitleUpdate() ? UpdateRoot(gameRoot) / "default.xexp" : fs::path(),
            launchArgs))
        return 1;
    StartTimeStampThread();
    me1::apu::InitializeXmaHardware();

    me1::LoadSettings(userRoot);
    if (launchFrameRate.has_value())
    {
        me1::gpu::SetFrameRate(*launchFrameRate);
    }
    if (options.flatGameRoot)
        cvars::dao_gpu_renderer = "native";
    VfsMountRussianText(gameRoot);
    me1::gpu::LoadXeniaLiveSettings();
    if (const char* audio = getenv("ME1_AUDIO"); !audio || strcmp(audio, "null") != 0)
        me1::apu::InitializeAudioOutput();
    me1::input::Initialize();

    // The GPU: Xenia's Vulkan backend painting into SDL's window; on another driver
    // through the private loader when one is given.
    me1::app::SdlWindowedAppContext appContext;
    me1::gpu::android::WindowHost windowHost;
    windowHost.appContext = &appContext;
    windowHost.createWindow = [&appContext, sdlWindow] {
        return std::unique_ptr<xe::ui::Window>(new me1::app::SdlWindow(appContext, sdlWindow));
    };
    if (fillScreen)
    {
        windowHost.aspectWidth = uint32_t(screenWidth);
        windowHost.aspectHeight = uint32_t(screenHeight);
    }
    if (!options.vulkanDriver.empty())
    {
        windowHost.loaderLibrary = me1_open_private_vulkan_loader(options.vulkanDriver.c_str(), options.nativeLibDir.c_str());
        LOGI("Vulkan driver {}: {}", options.vulkanDriver, windowHost.loaderLibrary ? "through the private loader" : "not usable, the phone's own driver runs the game");
    }
    me1::gpu::android::SetWindowHost(windowHost);
    const char* gpuMode = getenv("ME1_GPU");
    if (!gpuMode || strcmp(gpuMode, "null") != 0)
        me1::gpu::InitializeXeniaGraphics(userRoot);
    else
        LOGI("ME1_GPU=null: null command processor");

    // ME1_PROFILE=<seconds>: the in-process sampling profiler, a report every N seconds.
    if (const char* profile = getenv("ME1_PROFILE"))
        me1::profiler::Start(std::max(1, atoi(profile)));
    // ME1_DUMP_AFTER=<seconds>: periodically log what every guest thread is doing.
    if (const char* dump = getenv("ME1_DUMP_AFTER"))
    {
        const int seconds = std::max(1, atoi(dump));
        std::thread([seconds] {
            for (;;)
            {
                std::this_thread::sleep_for(std::chrono::seconds(seconds));
                LOGI("---- thread dump ----");
                DumpThreads();
            }
        }).detach();
    }

    StartGuestMain();

    // This thread is the UI thread for the rest of the run.
    const me1::gpu::XeniaWindow host = me1::gpu::GetXeniaWindow();
    appContext.RunUILoop(sdlWindow, static_cast<me1::app::SdlWindow*>(host.window));
    // Gone at once: the game's threads don't need a clean shutdown, and the activity is
    // finished by the process ending.
    LOGI("UI loop ended, exiting");
    me1::kernel::ExitGame(0);
}
