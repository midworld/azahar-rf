// Licensed under GPLv2 or any later version
#pragma once

#include <cstdlib>
#include <optional>
#include <string_view>
#include "common/settings.h"
#include "core/frontend/emu_window.h"

namespace Frontend {

// The existing launcher switches also opt native Wayland windows into direct
// presentation. Keep an absent request distinct from an explicit opt-out.
struct DesktopPresentation {
    std::optional<bool> direct;
    bool both{};

    bool Requested(bool secondary) const {
        return direct.value_or(false) && (!secondary || both);
    }

    static DesktopPresentation FromEnvironment() {
#if defined(__linux__) && defined(ENABLE_QT) && !defined(__ANDROID__) && !defined(HAVE_LIBRETRO)
        const auto flag = [](const char* name) -> std::optional<bool> {
            const char* value = std::getenv(name);
            const std::string_view setting = value ? value : "";
            if (setting == "0" || setting == "1") {
                return setting == "1";
            }
            return std::nullopt;
        };
        return {flag("AZAHAR_VK_X11_DIRECT"), flag("AZAHAR_VK_X11_DIRECT_BOTH").value_or(false)};
#else
        return {};
#endif
    }
};

inline const DesktopPresentation& DesktopOutput() {
    static const auto output = DesktopPresentation::FromEnvironment();
    return output;
}

inline bool WantsWaylandDirect([[maybe_unused]] const EmuWindow& window) {
#ifdef RF_WAYLAND_OUTPUT
    return window.GetWindowInfo().type == WindowSystemType::Wayland &&
           Settings::values.async_presentation.GetValue() &&
           DesktopOutput().Requested(window.isSecondary());
#else
    return false;
#endif
}

} // namespace Frontend
