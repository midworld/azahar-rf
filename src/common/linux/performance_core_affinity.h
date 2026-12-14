// Copyright 2026 Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#if defined(__linux__) && !defined(__ANDROID__)
#include <sched.h>
#endif

namespace Common {

#if defined(__linux__) && !defined(__ANDROID__)

// Lives on the thread it tunes and retains that thread's inherited CPU mask.
class PerformanceCoreAffinity {
public:
    PerformanceCoreAffinity();
    ~PerformanceCoreAffinity();

    PerformanceCoreAffinity(const PerformanceCoreAffinity&) = delete;
    PerformanceCoreAffinity& operator=(const PerformanceCoreAffinity&) = delete;

private:
    friend class ScopedDefaultCpuAffinity;

    bool Apply(const char* reason);
    bool Restore(const char* reason);

    cpu_set_t inherited{};
    cpu_set_t performance{};
    const char* source{};
    bool applied{};
};
#endif

// Linux threads and child processes inherit their creator's affinity. Run startup and
// creation code with the inherited mask, including during game reset and state restoration.
class ScopedDefaultCpuAffinity {
public:
#if defined(__linux__) && !defined(__ANDROID__)
    explicit ScopedDefaultCpuAffinity(const char* reason = nullptr);
    ~ScopedDefaultCpuAffinity();
#else
    explicit ScopedDefaultCpuAffinity(const char* = nullptr) {}
#endif

    ScopedDefaultCpuAffinity(const ScopedDefaultCpuAffinity&) = delete;
    ScopedDefaultCpuAffinity& operator=(const ScopedDefaultCpuAffinity&) = delete;

private:
#if defined(__linux__) && !defined(__ANDROID__)
    PerformanceCoreAffinity* affinity{};
    const char* reason;
#endif
};

} // namespace Common
