#include "stdafx.h"

#include "sdl_window.h"

#include <android/native_window.h>

#include <chrono>
#include <dlfcn.h>
#include <unordered_map>

#include "gpu/video.h"
#include "input/input.h"
#include "kernel/game_exit.h"
#include "xenia/ui/surface_android.h"

namespace me1::app
{
    namespace
    {
        enum UserEventCode : Sint32
        {
            kExecutePendingFunctions = 1,
            kPaint = 2,
        };
    }

    // ------------------------------------------------------------------ app context

    SdlWindowedAppContext::SdlWindowedAppContext()
    {
        userEvent_ = SDL_RegisterEvents(1);
        wake_ = SDL_CreateSemaphore(0);
    }

    void SdlWindowedAppContext::Wake()
    {
        if (wake_)
            SDL_SignalSemaphore(wake_);
    }

    void SdlWindowedAppContext::NotifyUILoopOfPendingFunctions()
    {
        SDL_Event event{};
        event.type = userEvent_;
        event.user.code = kExecutePendingFunctions;
        SDL_PushEvent(&event);
        Wake();
    }

    void SdlWindowedAppContext::PlatformQuitFromUIThread()
    {
        SDL_Event event{};
        event.type = SDL_EVENT_QUIT;
        SDL_PushEvent(&event);
        Wake();
    }

    void SdlWindowedAppContext::RequestPaint()
    {
        // One event per request burst.
        if (paintRequested_.exchange(true, std::memory_order_acq_rel))
            return;
        SDL_Event event{};
        event.type = userEvent_;
        event.user.code = kPaint;
        SDL_PushEvent(&event);
        Wake();
    }

    // The display's refresh fitted to the game's frame rate: at the game's own 30 fps cap,
    // 60 Hz rather than a phone's 120 (less power and heat; each frame shown twice), not 30,
    // so a frame that misses its 33 ms waits a 17 ms refresh. For an explicit high-rate cap,
    // vote for that rate so Android does not put an LTPO panel into a low-power mode while the
    // guest is rendering. Android 11's ANativeWindow_setFrameRate is looked up at run time
    // (the app runs from Android 10); the request is checked once a second, as the rate can
    // change in the game's Graphics tab.
    static void UpdateDisplayRate(SDL_Window* window)
    {
        using SetFrameRateFn = int32_t (*)(ANativeWindow*, float, int8_t);
        // The NDK declaration is in <android/native_window.h>, but the exported symbol is in
        // libnativewindow.so on current Android builds (older releases exposed it through
        // libandroid.so). Keep the handle open for the function pointer's lifetime.
        static const auto setFrameRate = []() -> SetFrameRateFn {
            for (const char* library : { "libnativewindow.so", "libandroid.so" })
            {
                void* const handle = dlopen(library, RTLD_NOW | RTLD_LOCAL);
                if (!handle)
                    continue;
                auto* const fn = reinterpret_cast<SetFrameRateFn>(dlsym(handle, "ANativeWindow_setFrameRate"));
                if (fn)
                {
                    LOGT("Display refresh: using ANativeWindow_setFrameRate from {}", library);
                    return fn;
                }
            }
            LOGT("Display refresh: no ANativeWindow_setFrameRate (Android 10, or unavailable in system libraries)");
            return nullptr;
        }();
        static std::chrono::steady_clock::time_point s_next;
        static ANativeWindow* s_window = nullptr;
        static int s_rate = -1;
        static bool s_noWindowLogged = false;
        if (!setFrameRate)
            return;
        const auto now = std::chrono::steady_clock::now();
        if (now < s_next)
            return;
        s_next = now + std::chrono::seconds(1);
        auto* nativeWindow = static_cast<ANativeWindow*>(
            SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, nullptr));
        const int rate = me1::gpu::FrameRate(); // 0: unlimited
        if (!nativeWindow)
        {
            // Normal for the first moments (no surface yet), so only once.
            if (!s_noWindowLogged)
                LOGT("Display refresh: no window yet");
            s_noWindowLogged = true;
            return;
        }
        if (nativeWindow == s_window && rate == s_rate)
            return;
        // 30 fps: 60 Hz. Some high-refresh Android panels advertise rates above 120 Hz but
        // consistently select 120 Hz as the stable high-rate mode for this surface; cap larger
        // requests to that mode so -refreshrate 185 cannot create a 185/120 beat pattern.
        const int effectiveRate = rate > 120 ? 120 : rate;
        const float hz = effectiveRate == 30 ? 60.0f : effectiveRate > 0 ? float(effectiveRate) : 0.0f;
        me1::gpu::SetDisplayRefreshRate(effectiveRate > 60 ? effectiveRate : 0);
        // Keep the request adaptive so Android can select the active physical mode. The
        // native limiter follows the same effective request above.
        constexpr int8_t kAdaptiveSource = ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_DEFAULT;
        const int32_t result = setFrameRate(nativeWindow, hz, kAdaptiveSource);
        LOGT("Display refresh: {} for {} fps (result {})", hz > 0 ? fmt::format("{} Hz requested", hz) : std::string("the phone's"),
            rate, result);
        s_window = nativeWindow;
        s_rate = rate;
    }

    void SdlWindowedAppContext::RunUILoop(SDL_Window* window, SdlWindow* xeWindow)
    {
        bool surfaceLost = false;
        // ME1_PROFILE: how often the loop wakes and with what (the SDL thread was seen
        // burning a core); counts logged every 20 s.
        const bool countEvents = getenv("ME1_PROFILE") != nullptr;
        std::unordered_map<uint32_t, uint32_t> eventCounts;
        uint32_t paintCount = 0, pendingCount = 0;
        auto lastReport = std::chrono::steady_clock::now();
        uint32_t wakeups = 0;
        for (;;)
        {
            SDL_Event event;
            UpdateDisplayRate(window);
            if (countEvents)
            {
                const auto now = std::chrono::steady_clock::now();
                if (now - lastReport >= std::chrono::seconds(20))
                {
                    std::string line;
                    for (const auto& [type, count] : eventCounts)
                        line += fmt::format(" {:#x}:{}", type, count);
                    LOGI("UI loop: {} wakeups, {} paints, {} pending-function wakes, events by type:{}", wakeups, paintCount,
                        pendingCount, line);
                    eventCounts.clear();
                    paintCount = pendingCount = 0;
                    wakeups = 0;
                    lastReport = now;
                }
            }
            // Everything queued (SDL pumps its Android lifecycle and input here), then a
            // nap: our own requests wake it at once, anything else waits for the next poll.
            if (!SDL_PollEvent(&event))
            {
                SDL_WaitSemaphoreTimeout(wake_, 16);
                wakeups++;
                continue;
            }
            if (countEvents)
                eventCounts[event.type]++;
            if (event.type == userEvent_)
            {
                if (event.user.code == kExecutePendingFunctions)
                {
                    if (countEvents)
                        pendingCount++;
                    ExecutePendingFunctionsFromUIThread();
                }
                else if (event.user.code == kPaint)
                {
                    if (countEvents)
                        paintCount++;
                    paintRequested_.store(false, std::memory_order_release);
                    if (xeWindow && !surfaceLost)
                        xeWindow->Paint(false);
                }
                if (HasQuitFromUIThread())
                    return;
                continue;
            }
            switch (event.type)
            {
            case SDL_EVENT_QUIT:
            case SDL_EVENT_TERMINATING:
                LOGI("Window closed, exiting");
                QuitFromUIThread();
                return;
            case SDL_EVENT_WILL_ENTER_BACKGROUND:
                // The activity's surface is about to go: disconnect the presenter first.
                LOGI("Entering the background: surface disconnected");
                surfaceLost = true;
                if (xeWindow)
                    xeWindow->OnSdlSurfaceLost();
                break;
            case SDL_EVENT_DID_ENTER_FOREGROUND:
                LOGI("Back in the foreground: surface reconnected");
                surfaceLost = false;
                if (xeWindow)
                {
                    xeWindow->OnSdlSizeChanged();
                    xeWindow->OnSdlSurfaceAvailable();
                }
                break;
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
            case SDL_EVENT_WINDOW_RESIZED:
                if (xeWindow && !surfaceLost)
                    xeWindow->OnSdlSizeChanged();
                break;
            case SDL_EVENT_WINDOW_EXPOSED:
                if (xeWindow && !surfaceLost)
                    xeWindow->Paint(true);
                break;
            case SDL_EVENT_WINDOW_FOCUS_GAINED:
            case SDL_EVENT_WINDOW_FOCUS_LOST:
                if (xeWindow)
                    xeWindow->OnSdlFocus(event.type == SDL_EVENT_WINDOW_FOCUS_GAINED);
                break;
            case SDL_EVENT_GAMEPAD_ADDED:
            case SDL_EVENT_GAMEPAD_REMOVED:
                me1::input::OnSdlEvent(event);
                break;
            default:
                break;
            }
            if (HasQuitFromUIThread())
                return;
        }
    }

    // ------------------------------------------------------------------ window

    SdlWindow::SdlWindow(SdlWindowedAppContext& appContext, SDL_Window* window)
        : Window(appContext, "Dragon Age: Origins", 1280, 720), window_(window)
    {
    }

    SdlWindow::~SdlWindow()
    {
        EnterDestructor();
    }

    uint32_t SdlWindow::GetLatestDpiImpl() const
    {
        const float scale = SDL_GetWindowDisplayScale(window_);
        return scale > 0 ? uint32_t(std::lround(scale * 160.0f)) : 160;
    }

    void SdlWindow::OnSdlSizeChanged()
    {
        int width = 0, height = 0;
        SDL_GetWindowSizeInPixels(window_, &width, &height);
        if (width <= 0 || height <= 0)
            return;
        OnDesiredLogicalSizeUpdate(SizeToLogical(uint32_t(width)), SizeToLogical(uint32_t(height)));
        WindowDestructionReceiver destructionReceiver(this);
        OnActualSizeUpdate(uint32_t(width), uint32_t(height), WindowResizeAction::kManual, destructionReceiver);
    }

    void SdlWindow::OnSdlFocus(bool focused)
    {
        WindowDestructionReceiver destructionReceiver(this);
        OnFocusUpdate(focused, destructionReceiver);
    }

    bool SdlWindow::OpenImpl()
    {
        OnSdlSizeChanged();
        return true;
    }

    void SdlWindow::RequestCloseImpl()
    {
        WindowDestructionReceiver destructionReceiver(this);
        OnBeforeClose(destructionReceiver);
        if (destructionReceiver.IsWindowDestroyed())
            return;
        OnAfterClose();
    }

    std::unique_ptr<xe::ui::Surface> SdlWindow::CreateSurfaceImpl(xe::ui::Surface::TypeFlags allowedTypes)
    {
        if (!(allowedTypes & xe::ui::Surface::kTypeFlag_AndroidNativeWindow))
            return nullptr;
        auto* nativeWindow = static_cast<ANativeWindow*>(
            SDL_GetPointerProperty(SDL_GetWindowProperties(window_), SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, nullptr));
        if (!nativeWindow)
        {
            LOGW("Window: no native window yet");
            return nullptr;
        }
        return std::make_unique<xe::ui::AndroidNativeWindowSurface>(nativeWindow);
    }

    void SdlWindow::RequestPaintImpl()
    {
        static_cast<SdlWindowedAppContext&>(app_context()).RequestPaint();
    }
}
