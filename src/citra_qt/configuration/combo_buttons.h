// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include "core/frontend/button_combo.h"

namespace QtCombo {

// Keep the IDs from Android's comboOptionValues independent of Qt's native button order.
struct Choice {
    const char* label;
    int id;
    Settings::NativeButton::Values button;
};

inline constexpr Choice choices[] = {
    {"A", 700, Settings::NativeButton::A},         {"B", 701, Settings::NativeButton::B},
    {"X", 702, Settings::NativeButton::X},         {"Y", 703, Settings::NativeButton::Y},
    {"L", 773, Settings::NativeButton::L},         {"R", 774, Settings::NativeButton::R},
    {"ZL", 707, Settings::NativeButton::ZL},       {"ZR", 708, Settings::NativeButton::ZR},
    {"Start", 704, Settings::NativeButton::Start}, {"Select", 705, Settings::NativeButton::Select},
};

} // namespace QtCombo
