// Copyright Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#pragma once

#include <utility>
#include <vector>
#include <QString>
#include <QWidget>
#include "common/common_types.h"

class QAbstractButton;
class QtConfig;

namespace QtBundledMods {

/// Locate the packaged assets even when no mod is selected, for save state restoration.
void Initialize();

/// Edit the same per-title choices when a launcher bypasses the Qt game list.
void ChooseBeforeBoot(u64 title_id, QtConfig& config, QWidget* parent);

/// Discard the last session's choices before reading a new title or after a failed launch.
void Reset();

/// Validate the per-title configuration independently of the properties dialog.
void PrepareForBoot(u64 title_id, const QString& selection, const QString& external = {});

/// Consume notices from both boot and asynchronous save state restoration.
void ShowNotice(QWidget* parent);

class Selector final : public QWidget {
    Q_OBJECT

public:
    Selector(u64 title_id, const QString& selection, QWidget* parent, bool running = false);
    bool CanSave() const;
    bool HasMods() const;
    QString Selection() const;
    void RestoreSelection(const QString& selection);

signals:
    void SelectionChanged();

private:
    bool has_companion{};
    QAbstractButton* original;
    std::vector<std::pair<QString, QAbstractButton*>> choices;
    u64 confirmed_request{};
};

} // namespace QtBundledMods
