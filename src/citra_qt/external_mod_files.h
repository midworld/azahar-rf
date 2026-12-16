// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <QDir>
#include <QMap>

namespace ExternalModFiles {

using Imports = QMap<QString, QString>;

bool ValidId(const QString& id);
bool SafeRoot(const QString& root);
bool Usable(const QDir& dir);
QStringList Contents(const QDir& dir, bool include_empty = false);
QString DisplayName(const QDir& dir, bool importing = false);
QString ImportSource(const QString& root, const QString& picked);
QString UniqueId(const QDir& dir, const QString& name, const Imports& reserved);
bool Apply(const QString& root, const Imports& imports, const QStringList& removals);

} // namespace ExternalModFiles
