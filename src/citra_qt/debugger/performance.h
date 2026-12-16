// Copyright 2026 Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <QDockWidget>
#include "core/perf_stats.h"

class QLabel;

class PerformanceDock final : public QDockWidget {
public:
    explicit PerformanceDock(QWidget* parent);
    void Update(const Core::PerfStats::Results& stats);
    void Clear();

private:
    QLabel* frame;
    QLabel* speed;
    QLabel* fps;
};
