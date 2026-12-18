// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <algorithm>
#include <array>
#include <span>
#include "common/common_types.h"

namespace Vulkan {

/// A coverage history suggests extra depth draws. It never authorizes skipping a colour draw.
/// All thresholds are cost heuristics. The draw must independently be safe to prime this time.
struct DepthCoverage {
    // Keep automatic probing on the tested A610 driver family. Bundled
    // drivers from v21 already prime depth through their own policy.
    static constexpr bool SupportsDevice(u32 chip, u32 mesa, u32 bundled_version) {
        constexpr u32 min_mesa = (26u << 22) | (3u << 12) | 2u;
        return (chip >> 8) == 0x060100 && mesa >= min_mesa && bundled_version < 21;
    }

    static constexpr u32 MIN_RUN = 16;
    static constexpr u32 LIMIT = 128;
    static constexpr u32 PICKS = 8;
    static constexpr u32 INTERVAL = 31;
    static constexpr u64 MIN_AREA = 65536;

    struct Target {
        u64 framebuffer;
        u32 width;
        u32 height;
        // A later scene batch can reuse the same target for a different view.
        // This is a predictor only. It cannot relax current depth eligibility.
        bool after_first_batch{};
        bool operator==(const Target&) const = default;

        u64 Area() const {
            return u64{width} * height;
        }
    };
    struct Key {
        u64 vertex_shader;
        u64 fragment_shader;
        u32 vertices;
        u32 position;
        bool operator==(const Key&) const = default;
    };
    struct Pick {
        Key key;
        u64 samples;
    };
    struct History {
        Target target{};
        u64 last_seen{};
        u32 cooldown{};
        u32 count{};
        std::array<Pick, PICKS> best{};

        // Repeated draws can slide as a group when an earlier object leaves the scene.
        // The ordinal from the end is only a cost hint. Never use it to omit colour.
        std::array<u32, PICKS> from_end{};

        static bool SameShape(const Key& a, const Key& b) {
            return a.vertex_shader == b.vertex_shader && a.fragment_shader == b.fragment_shader &&
                   a.vertices == b.vertices;
        }

        bool MaySelect(const Key& key) const {
            for (u32 j = 0; j < count; ++j) {
                if (SameShape(best[j].key, key)) {
                    return true;
                }
            }
            return false;
        }

        // Decide after the entire run is known. Single occurrences keep exact matching.
        std::array<bool, LIMIT> SelectRun(std::span<const Key> keys) const {
            std::array<bool, LIMIT> selected{};
            constexpr u32 tail = 4;
            const u32 end = static_cast<u32>(std::min<std::size_t>(LIMIT, keys.size()));
            for (u32 j = 0; j < count; ++j) {
                const bool adjacent = from_end[j] < tail && best[j].samples >= target.Area() / 24;
                u32 rank = 0;
                u32 last = LIMIT;
                for (u32 k = end; k > 0;) {
                    --k;
                    if (!SameShape(keys[k], best[j].key)) {
                        continue;
                    }
                    if (k >= 2 && (rank == from_end[j] || (adjacent && rank < tail))) {
                        selected[k] = true;
                    }
                    last = k;
                    ++rank;
                }
                if (rank == 1 && last >= 2) {
                    selected[last] = Selected(keys[last]);
                }
            }
            return selected;
        }

        bool Selected(const Key& key) const {
            for (u32 i = 0; i < count; ++i) {
                if (best[i].key == key) {
                    return true;
                }
            }
            return false;
        }

        void Rank(std::span<const Key> keys, std::span<const u64> samples) {
            count = 0;
            for (std::size_t i = 0; i < std::min(keys.size(), samples.size()); ++i) {
                if (keys[i].position < 2 || samples[i] < target.Area() / 48 || samples[i] < keys[i].vertices) {
                    continue;
                }
                u32 pos = 0;
                while (pos < count && best[pos].samples >= samples[i]) {
                    ++pos;
                }
                if (pos < PICKS) {
                    count = std::min(PICKS, count + 1);
                    for (u32 j = count - 1; j > pos; --j) {
                        best[j] = best[j - 1];
                        from_end[j] = from_end[j - 1];
                    }
                    best[pos] = {keys[i], samples[i]};
                    from_end[pos] = 0;
                    for (auto j = i + 1; j < keys.size(); ++j) {
                        if (SameShape(keys[i], keys[j])) {
                            ++from_end[pos];
                        }
                    }
                }
            }
        }
    };

    History* Find(Target target) {
        for (auto& entry : histories) {
            if (entry.last_seen && entry.target == target) {
                return &entry;
            }
        }
        return nullptr;
    }

    /// Only long runs allocate a history. A new target is observed once in game order.
    void Observe(Target target) {
        History* entry = Find(target);
        if (!entry) {
            entry = &*std::ranges::min_element(histories, {}, &History::last_seen);
            *entry = History{.target = target};
        }
        entry->last_seen = ++serial;
    }

    // At most one future draw between two different shaded draws. The depth program
    // must differ from both neighbours (see the Turnip hang in vk_rasterizer.h).
    template <typename CanInsert>
    static u32 Next(u32& cursor, u32 position, CanInsert can_insert) {
        if (position != 0) {
            while (cursor > position + 1) {
                if (can_insert(--cursor)) {
                    return cursor;
                }
            }
        }
        return LIMIT;
    }

private:
    std::array<History, 8> histories{};
    u64 serial{};
};

} // namespace Vulkan
