// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <QStringList>

namespace QtShaderPreset {

/// RF resolves each name relative to VideoCore::GetShaderPresetFolder().
bool IsAvailable(const QString& name);
QStringList List();

} // namespace QtShaderPreset
