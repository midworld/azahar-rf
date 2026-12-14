// Copyright 2026 Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include "common/linux/performance_core_affinity.h"

#include <cerrno>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <unistd.h>
#include "common/logging/log.h"

namespace Common {
namespace {

thread_local PerformanceCoreAffinity* active_affinity{};

std::optional<cpu_set_t> HighestRatedCpus(const cpu_set_t& allowed,
                                         const std::filesystem::path& sysfs,
                                         const char* attribute) {
    cpu_set_t result{};
    long highest = 0;
    for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu) {
        if (!CPU_ISSET(cpu, &allowed)) {
            continue;
        }
        std::ifstream input(sysfs / ("cpu" + std::to_string(cpu)) / attribute);
        long rating = 0;
        if (!(input >> rating) || rating <= 0) {
            return std::nullopt;
        }
        if (rating > highest) {
            CPU_ZERO(&result);
            highest = rating;
        }
        if (rating == highest) {
            CPU_SET(cpu, &result);
        }
    }
    return result;
}

std::string CpuList(const cpu_set_t& mask) {
    std::string result;
    for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu) {
        if (CPU_ISSET(cpu, &mask)) {
            if (!result.empty()) {
                result += ',';
            }
            result += std::to_string(cpu);
        }
    }
    return result;
}

std::optional<cpu_set_t> GetAffinity() {
    cpu_set_t mask{};
    if (sched_getaffinity(0, sizeof(mask), &mask) != 0) {
        LOG_WARNING(Frontend, "EMU_CPU_AFFINITY readback failed errno={}", errno);
        return std::nullopt;
    }
    return mask;
}

bool SetAffinity(const cpu_set_t& mask) {
    if (sched_setaffinity(0, sizeof(mask), &mask) != 0) {
        LOG_WARNING(Frontend, "EMU_CPU_AFFINITY set failed errno={}", errno);
        return false;
    }
    return true;
}

} // Anonymous namespace

PerformanceCoreAffinity::PerformanceCoreAffinity() {
    const auto allowed = GetAffinity();
    if (!allowed) {
        return;
    }
    inherited = *allowed;

    // Capacity reflects architectural differences even when two clusters have similar clocks.
    // Use the Android frequency signal only when a complete capacity ranking is unavailable.
    const std::filesystem::path sysfs{"/sys/devices/system/cpu"};
    auto selected = HighestRatedCpus(inherited, sysfs, "cpu_capacity");
    source = "capacity";
    if (!selected) {
        selected = HighestRatedCpus(inherited, sysfs, "cpufreq/cpuinfo_max_freq");
        source = "max-frequency";
    }
    if (!selected || CPU_EQUAL(&*selected, &inherited)) {
        LOG_INFO(Frontend, "EMU_CPU_AFFINITY unchanged tid={} allowed={} reason={}", gettid(),
                 CpuList(inherited), selected ? "equal-rating" : "topology-unavailable");
        return;
    }

    performance = *selected;
    Apply("steady-state");
}

PerformanceCoreAffinity::~PerformanceCoreAffinity() {
    if (applied) {
        Restore("shutdown");
    }
}

bool PerformanceCoreAffinity::Apply(const char* reason) {
    if (!SetAffinity(performance)) {
        return false;
    }
    applied = true;
    const auto effective = GetAffinity();
    if (!effective || !CPU_EQUAL(&*effective, &performance)) {
        LOG_WARNING(Frontend, "EMU_CPU_AFFINITY performance mask did not match readback");
        Restore("apply-fallback");
        return false;
    }
    active_affinity = this;
    if (reason) {
        LOG_INFO(Frontend, "EMU_CPU_AFFINITY active tid={} allowed={} effective={} source={} reason={}",
                 gettid(), CpuList(inherited), CpuList(*effective), source, reason);
    }
    return true;
}

bool PerformanceCoreAffinity::Restore(const char* reason) {
    active_affinity = nullptr;
    if (!SetAffinity(inherited)) {
        return false;
    }
    applied = false;
    const auto effective = GetAffinity();
    if (!effective || !CPU_EQUAL(&*effective, &inherited)) {
        LOG_WARNING(Frontend, "EMU_CPU_AFFINITY inherited mask changed; tuning suspended");
        return false;
    }
    if (reason) {
        LOG_INFO(Frontend, "EMU_CPU_AFFINITY restored tid={} effective={} reason={}", gettid(),
                 CpuList(*effective), reason);
    }
    return true;
}

ScopedDefaultCpuAffinity::ScopedDefaultCpuAffinity(const char* reason_)
    : affinity{active_affinity}, reason{reason_} {
    if (affinity && !affinity->Restore(reason)) {
        affinity = nullptr;
    }
}

ScopedDefaultCpuAffinity::~ScopedDefaultCpuAffinity() {
    if (affinity) {
        affinity->Apply(reason);
    }
}

} // namespace Common
