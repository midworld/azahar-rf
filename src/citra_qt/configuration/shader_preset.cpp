// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <QDirIterator>
#include "citra_qt/configuration/shader_preset.h"
#include "video_core/post_processing.h"

namespace QtShaderPreset {
namespace {

QString PresetRoot() {
    const QString path = QString::fromStdString(VideoCore::GetShaderPresetFolder());
    const QFileInfo folder(QDir::cleanPath(path));
    return folder.isDir() && !folder.isSymLink() ? folder.canonicalFilePath() : QString{};
}

bool IsPreset(const QString& root, const QString& name) {
    if (root.isEmpty() || !name.endsWith(QStringLiteral(".slangp"), Qt::CaseInsensitive) ||
        !QDir::isRelativePath(name) || name.startsWith(QStringLiteral("../")) ||
        name.contains(QLatin1Char('\\')) || name.contains(QChar::Null) ||
        QDir::cleanPath(name) != name) {
        return false;
    }
    // Reject aliases through either a file or directory symlink, including hand-edited INIs.
    const QString path = root + QLatin1Char('/') + name;
    const QFileInfo file(path);
    return file.isFile() && file.isReadable() && file.canonicalFilePath() == path;
}

} // Anonymous namespace

bool IsAvailable(const QString& name) {
    return IsPreset(PresetRoot(), name);
}

QStringList List() {
    const QString root = PresetRoot();
    if (root.isEmpty()) {
        return {};
    }
    QStringList names;
    const auto filters = QDir::Files | QDir::Readable | QDir::NoSymLinks | QDir::Hidden;
    QDirIterator files(root, filters, QDirIterator::Subdirectories);
    while (files.hasNext()) {
        const QString name = files.next().mid(root.size() + 1);
        if (IsPreset(root, name)) {
            names.append(name);
        }
    }
    names.sort();
    return names;
}

} // namespace QtShaderPreset
