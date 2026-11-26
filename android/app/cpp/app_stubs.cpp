// Android implementations of shared runtime services without a desktop overlay or updater.
#include "stdafx.h"

#include "settings.h"
#include "ui/cheats.h"
#include "ui/notice.h"

namespace me1::ui
{
    bool CheatsAvailable() { return false; }
    bool CheatsOpen() { return false; }
    uint16_t CheatsFilterButtons(uint16_t buttons) { return buttons; }
    void ShowNotice(std::string text) { LOGW("Notice: {}", text); }
}

namespace me1
{
    // Settings' default update channel comes from the launcher's release list on Windows;
    // there is no updater here.
    UpdateChannel DefaultUpdateChannel() { return UpdateChannel{}; }
}
