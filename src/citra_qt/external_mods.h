// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <QMap>
#include <QWidget>
#include "common/common_types.h"

class QLabel;
class QPushButton;
class QTreeWidget;

namespace QtBundledMods {
class Selector;
}

class ExternalMods final : public QWidget {
    Q_OBJECT

public:
    ExternalMods(u64 title_id, const QString& selection, QtBundledMods::Selector& selector,
                 QWidget* parent);
    void SetWide(bool enabled);
    void SetVulkan(bool enabled);
    QString Selection() const;
    bool ApplyFileChanges();
    static QString ForBoot(u64 title_id, const QString& selection);

private:
    void ImportFolder();
    void RemoveSelected();
    void Populate(const QString& selection);
    void Move(int offset);
    void UpdateButtons();
    bool UpdateControls(bool enabling = false);
    bool ConfirmConflicts(const QStringList& warnings, bool applying = false);

    const u64 title_id;
    QString bundled;
    bool wide;
    bool vulkan;
    QStringList conflicts;
    QStringList pending_warnings;

    const QString root;
    QTreeWidget* list;
    QPushButton* up;
    QPushButton* down;
    QPushButton* remove;
    QLabel* status;
    QMap<QString, QString> imports;
    QStringList removals;
};
