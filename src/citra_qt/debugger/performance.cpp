// Copyright 2026 Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <optional>
#include <QAction>
#include <QDir>
#include <QFile>
#include <QFutureWatcher>
#include <QLabel>
#include <QMenu>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>
#include "citra_qt/debugger/performance.h"
#include "citra_qt/uisettings.h"

namespace {
QByteArray Read(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.read(65536) : QByteArray{};
}

std::optional<qulonglong> ReadKiB(const QString& path, const QByteArray& key) {
    for (const auto& line : Read(path).split('\n')) {
        if (line.startsWith(key)) {
            const auto fields = line.simplified().split(' ');
            if (fields.size() == 3 && fields[2] == "kB") {
                bool ok;
                const auto value = fields[1].toULongLong(&ok);
                if (ok) {
                    return value;
                }
            }
        }
    }
    return std::nullopt;
}

std::optional<double> BatteryTemperature(const QString& root) {
    // Linux power supplies report tenths of a degree. ROCKNIX also exposes a
    // battery thermal zone, in millidegrees. Never substitute a CPU sensor.
    for (const bool thermal : {false, true}) {
        const QDir dir(root + (thermal ? QStringLiteral("/thermal") : QStringLiteral("/power_supply")));
        for (const auto& name : dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
            if (thermal && !name.startsWith(QStringLiteral("thermal_zone"))) {
                continue;
            }
            const auto base = dir.filePath(name);
            if (Read(base + QStringLiteral("/type")).trimmed().toLower() != "battery") {
                continue;
            }
            bool ok;
            const auto raw = Read(base + QStringLiteral("/temp")).trimmed().toInt(&ok);
            if (ok) {
                return raw / (thermal ? 1000.0 : 10.0);
            }
        }
    }
    return std::nullopt;
}

struct HostSample {
    std::optional<qulonglong> resident;
    std::optional<qulonglong> available;
    std::optional<double> temperature;
};
} // namespace

PerformanceDock::PerformanceDock(QWidget* parent)
    : QDockWidget(tr("Performance Monitor"), parent) {
    setObjectName(QStringLiteral("PerformanceMonitor"));
    auto* panel = new QWidget(this);
    auto* layout = new QVBoxLayout(panel);
    auto* fields = new QToolButton(panel);
    fields->setText(tr("Show metrics"));
    fields->setPopupMode(QToolButton::InstantPopup);
    auto* menu = new QMenu(fields);
    fields->setMenu(menu);
    layout->addWidget(fields, 0, Qt::AlignLeft);
    auto row = [&](const QString& id, const QString& title) {
        auto* label = new QLabel(panel);
        label->setObjectName(id);
        label->setTextInteractionFlags(Qt::TextSelectableByMouse);
        label->setWordWrap(true);
        layout->addWidget(label);
        auto* action = menu->addAction(title);
        action->setCheckable(true);
        action->setChecked(UISettings::values.performance_metrics.contains(id));
        label->setVisible(action->isChecked());
        connect(action, &QAction::toggled, label, [id, label](bool checked) {
            auto& metrics = UISettings::values.performance_metrics;
            metrics.removeAll(id);
            if (checked) {
                metrics.append(id);
            }
            label->setVisible(checked);
        });
        return label;
    };
    fps = row(QStringLiteral("fps"), tr("Game FPS"));
    speed = row(QStringLiteral("speed"), tr("Emulation speed"));
    frame = row(QStringLiteral("frame"), tr("Frame time breakdown"));
    auto* ram = row(QStringLiteral("resident"), tr("Process RAM"));
    auto* available = row(QStringLiteral("available"), tr("Available RAM"));
    auto* battery = row(QStringLiteral("battery"), tr("Battery temperature"));
    layout->addStretch();
    setWidget(panel);
    Clear();

    // Sysfs reads may wait on a device. Keep them off the input thread and
    // allow at most one in-flight read, even after hiding and reopening.
    auto* poll = new QTimer(this);
    auto* watcher = new QFutureWatcher<HostSample>(this);
    auto sample = [=] {
        const bool rss = !ram->isHidden();
        const bool mem = !available->isHidden();
        const bool temp = !battery->isHidden();
        if (watcher->isRunning() || !(rss || mem || temp)) {
            return;
        }
        watcher->setFuture(QtConcurrent::run([=] {
            HostSample result;
            if (rss) {
                result.resident = ReadKiB(QStringLiteral("/proc/self/status"), "VmRSS:");
            }
            if (mem) {
                result.available = ReadKiB(QStringLiteral("/proc/meminfo"), "MemAvailable:");
            }
            if (temp) {
                result.temperature = BatteryTemperature(QStringLiteral("/sys/class"));
            }
            return result;
        }));
    };
    connect(watcher, &QFutureWatcher<HostSample>::finished, panel, [=] {
        const auto result = watcher->result();
        const auto missing = tr("Unavailable");
        auto size = [&](auto value) {
            return value ? tr("%1 MiB").arg(*value / 1024.0, 0, 'f', 1) : missing;
        };
        ram->setText(tr("Process RAM   %1").arg(size(result.resident)));
        available->setText(tr("Available RAM   %1").arg(size(result.available)));
        const auto temp = result.temperature;
        battery->setText(tr("Battery   %1").arg(
            temp ? tr("%1 °C / %2 °F").arg(*temp, 0, 'f', 1).arg(*temp * 1.8 + 32, 0, 'f', 1)
                 : missing));
    });
    connect(poll, &QTimer::timeout, panel, sample);
    connect(this, &QDockWidget::visibilityChanged, panel, [poll, sample](bool visible) {
        if (visible) {
            sample();
            poll->start(1000);
        } else {
            poll->stop();
        }
    });
}

void PerformanceDock::Clear() {
    fps->setText(tr("Game FPS   —"));
    speed->setText(tr("Speed   —"));
    frame->setText(tr("Frame time   —"));
}

void PerformanceDock::Update(const Core::PerfStats::Results& stats) {
    if (!isVisible()) {
        return;
    }
    fps->setText(tr("Game FPS   %1").arg(stats.game_fps, 0, 'f', 1));
    speed->setText(tr("Speed   %1%").arg(stats.emulation_speed * 100, 0, 'f', 1));
    frame->setText(tr("Frame   %1 ms\nGPU commands   %2 ms     Swap   %3 ms\n"
                      "IPC   %4 ms     SVC   %5 ms     Other   %6 ms")
                       .arg(stats.time_vblank_interval * 1000, 0, 'f', 2)
                       .arg(stats.time_gpu * 1000, 0, 'f', 2)
                       .arg(stats.time_swap * 1000, 0, 'f', 2)
                       .arg(stats.time_hle_ipc * 1000, 0, 'f', 2)
                       .arg(stats.time_hle_svc * 1000, 0, 'f', 2)
                       .arg(stats.time_remaining * 1000, 0, 'f', 2));
}
