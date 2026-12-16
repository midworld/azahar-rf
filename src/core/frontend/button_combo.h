// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <atomic>
#include <memory>
#include <utility>
#include "common/common_types.h"
#include "common/settings.h"
#include "core/frontend/input.h"

namespace Input::ButtonCombo {

constexpr u32 Bit(Settings::NativeButton::Values button) {
    return 1u << button;
}

struct Binding {
    std::unique_ptr<ButtonDevice> first;
    std::unique_ptr<ButtonDevice> second;
};

inline std::atomic<u32> selected{};
inline std::atomic_bool keyboard_held{};
inline std::shared_ptr<Binding> controller;

inline void Bind(std::unique_ptr<ButtonDevice> first = {},
                 std::unique_ptr<ButtonDevice> second = {}) {
    std::shared_ptr<Binding> binding;
    if (first) {
        binding = std::make_shared<Binding>(Binding{std::move(first), std::move(second)});
    }
    std::atomic_store(&controller, std::move(binding));
}

// Sample the physical shortcut once per HID/IR update. A release removes only the combo's
// contribution, even when the same button is still held independently.
inline u32 Sample() {
    const u32 mask = selected.load(std::memory_order_relaxed);
    if (!mask || keyboard_held.load(std::memory_order_relaxed)) {
        return mask;
    }
    const auto binding = std::atomic_load(&controller);
    return binding && binding->first->GetStatus() &&
                   (!binding->second || binding->second->GetStatus())
               ? mask
               : 0;
}

} // namespace Input::ButtonCombo
