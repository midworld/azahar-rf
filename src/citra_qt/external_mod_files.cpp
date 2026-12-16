// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <filesystem>
#include <QFile>
#include <QRegularExpression>
#include <QTemporaryDir>
#include "citra_qt/external_mod_files.h"
#include "core/file_sys/bundled_mods.h"
#include "core/file_sys/ncch_container.h"

namespace ExternalModFiles {
namespace fs = std::filesystem;

bool ValidId(const QString& id) {
    return !id.isEmpty() && !id.startsWith(QLatin1Char('.')) &&
           !id.contains(QStringLiteral("..")) && !id.contains(QLatin1Char('+')) &&
           !id.contains(QLatin1Char('/')) && !id.contains(QLatin1Char('\\')) &&
           !id.contains(QChar::Null);
}

bool SafeRoot(const QString& root) {
    auto path = fs::path(root.toStdString());
    // Check the load directory itself as well as mods, title and managed subdirectories.
    for (int i = 0; i < 4; ++i, path = path.parent_path()) {
        std::error_code ec;
        const auto status = fs::symlink_status(path, ec);
        if (status.type() != fs::file_type::not_found && (ec || !fs::is_directory(status))) {
            return false;
        }
    }
    return true;
}

static bool RegularTree(const fs::path& path) {
    std::error_code ec;
    if (!fs::is_directory(fs::symlink_status(path, ec))) {
        return false;
    }
    for (fs::recursive_directory_iterator it(path, ec), end; !ec && it != end; it.increment(ec)) {
        const auto type = it->symlink_status(ec);
        if (ec || (!fs::is_regular_file(type) && !fs::is_directory(type))) {
            return false;
        }
    }
    return !ec;
}

const QStringList files{QStringLiteral("code.ips"), QStringLiteral("code.bps"),
                        QStringLiteral("code.bin"), QStringLiteral("exheader.bin"),
                        QStringLiteral("romfs.bin"), QStringLiteral("banner.bnr"),
                        QStringLiteral("icon.bin"), QStringLiteral("logo.bcma.lz")};
const QStringList folders{QStringLiteral("exefs"), QStringLiteral("romfs"), QStringLiteral("romfs_ext")};

QStringList Contents(const QDir& dir, bool include_empty) {
    QStringList found;
    for (const auto& file : files) {
        const QFileInfo info(dir, file);
        if (!info.isSymLink() && info.isFile()) {
            found.append(file);
        }
    }
    for (const auto& folder : folders) {
        const QFileInfo info(dir, folder);
        if (!info.isSymLink() && info.isDir() &&
            (include_empty || !QDir(info.filePath()).isEmpty())) {
            found.append(folder + QLatin1Char('/'));
        }
    }
    return found;
}

QString DisplayName(const QDir& dir, bool importing) {
    QFile name(dir.filePath(QStringLiteral("mod_name.txt")));
    const QFileInfo info(name);
    if (!info.isSymLink() && info.isFile() && name.open(QIODevice::ReadOnly)) {
        const auto text = QString::fromUtf8(name.readLine(1024)).simplified();
        if (!text.isEmpty()) {
            return text;
        }
    }
    const auto leaf = dir.dirName();
    // Preserve a useful label when a release is packaged as Name/luma/titles/<id>
    // or Name/citra. The managed directory ID remains independent of this label.
    if (importing) {
        const QStringList generic{QStringLiteral("citra"), QStringLiteral("3ds"),
                                  QStringLiteral("azahar"), QStringLiteral("exefs"),
                                  QStringLiteral("romfs"), QStringLiteral("mod"),
                                  QStringLiteral("mods")};
        const bool title =
            QRegularExpression(QStringLiteral("^[a-fA-F0-9]{16}$")).match(leaf).hasMatch();
        QDir parent(dir);
        if ((title || generic.contains(leaf.toLower())) && parent.cdUp()) {
            if (title && parent.path().endsWith(QStringLiteral("/luma/titles"),
                                                 Qt::CaseInsensitive)) {
                parent.cdUp();
                parent.cdUp();
            }
            const auto name = parent.dirName();
            const QStringList shared{QStringLiteral("download"), QStringLiteral("downloads"),
                                     QStringLiteral("documents")};
            if (!name.isEmpty() && !shared.contains(name.toLower())) {
                return title ? name : QStringLiteral("%1 (%2)").arg(name, leaf);
            }
        }
    }
    return leaf;
}

bool Usable(const QDir& dir) {
    if (!RegularTree(dir.path().toStdString())) {
        return false;
    }
    const QFileInfo header(dir, QStringLiteral("exheader.bin"));
    if (header.exists() && (!header.isFile() || header.size() < qint64(sizeof(ExHeader_Header)))) {
        return false;
    }
    for (const auto& prefix : {QString{}, QStringLiteral("exefs/")}) {
        for (const auto& patch : {QStringLiteral("code.ips"), QStringLiteral("code.bps")}) {
            QFile file(dir.filePath(prefix + patch));
            if (!file.exists()) {
                continue;
            }
            if (!file.open(QIODevice::ReadOnly)) {
                return false;
            }
            if (patch.endsWith(QStringLiteral(".ips"))) {
                if (!FileSys::BundledMods::ValidIps(file.readAll().toStdString())) {
                    return false;
                }
            } else if (file.size() < 19 || file.read(4) != "BPS1") {
                return false;
            }
        }
    }
    return true;
}

QString ImportSource(const QString& root, const QString& picked) {
    if (picked.isEmpty() || !SafeRoot(root) || QFileInfo(picked).isSymLink()) {
        return {};
    }
    const QDir dir(picked);
    const auto title = QFileInfo(QFileInfo(root).absolutePath()).fileName();
    QStringList candidates{dir.absolutePath()};
    for (const auto& parent : {dir, QDir(dir.filePath(QStringLiteral("luma/titles")))}) {
        const auto matches = parent.entryList({title}, QDir::Dirs | QDir::NoSymLinks);
        for (const auto& child : matches) {
            candidates << parent.filePath(child);
        }
    }
    const auto children = dir.entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot);
    if (children.size() == 1 && children.first().isDir()) {
        candidates << children.first().absoluteFilePath();
    }
    const QRegularExpression title_id(QStringLiteral("^[0-9A-Fa-f]{16}$"));
    for (const auto& path : candidates) {
        const QDir source(path);
        if (title_id.match(source.dirName()).hasMatch() &&
            source.dirName().compare(title, Qt::CaseInsensitive) != 0) {
            continue;
        }
        const auto canonical = source.canonicalPath();
        if (canonical.isEmpty() || canonical != source.absolutePath() ||
            root == canonical || root.startsWith(canonical + QLatin1Char('/')) ||
            canonical.startsWith(root + QLatin1Char('/'))) {
            continue;
        }
        if (!Contents(source).isEmpty() && Usable(source)) {
            return canonical;
        }
    }
    return {};
}

QString UniqueId(const QDir& dir, const QString& name, const Imports& reserved) {
    QString base = name.trimmed().left(64);
    base.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9._ -]|\\.{2,}")), QStringLiteral("_"));
    if (!ValidId(base)) {
        base = QStringLiteral("mod");
    }
    QString id = base;
    for (int n = 2; dir.exists(id) || QFileInfo(dir, id).isSymLink() || reserved.contains(id); ++n) {
        id = base + QLatin1Char('_') + QString::number(n);
    }
    return id;
}

static bool CopyMod(const QDir& from, const QDir& to) {
    if (!QDir().mkdir(to.path())) {
        return false;
    }
    const auto parts = Contents(from);
    for (const auto& name : parts) {
        std::error_code ec;
        fs::copy(from.filePath(name).toStdString(), to.filePath(name).toStdString(),
                 fs::copy_options::recursive | fs::copy_options::skip_symlinks, ec);
        if (ec) {
            return false;
        }
    }
    QFile label(to.filePath(QStringLiteral("mod_name.txt")));
    const auto bytes = DisplayName(from, true).toUtf8();
    return !parts.empty() && label.open(QIODevice::NewOnly | QIODevice::WriteOnly) &&
           label.write(bytes) == bytes.size() && label.flush() && Usable(to);
}

bool Apply(const QString& root, const Imports& imports, const QStringList& removals) {
    if (imports.isEmpty() && removals.isEmpty()) {
        return true;
    }
    const QDir managed(root);
    const QDir archive(QFileInfo(root).absolutePath() + QStringLiteral("/removed"));
    if (!SafeRoot(root) || !managed.mkpath(QStringLiteral(".")) ||
        (!removals.isEmpty() && (!SafeRoot(archive.path()) || !archive.mkpath(QStringLiteral("."))))) {
        return false;
    }

    // Stage all copies on the same filesystem before publishing anything. Removed folders
    // are moved outside the loader's search path and never deleted by this dialog.
    QTemporaryDir stage(managed.filePath(QStringLiteral(".import-XXXXXX")));
    if (!stage.isValid()) {
        return false;
    }
    QList<QPair<QString, QString>> moves;
    for (auto it = imports.cbegin(); it != imports.cend(); ++it) {
        const auto& id = it.key();
        if (it.value().isEmpty() || !ValidId(id) || managed.exists(id) || QFileInfo(managed, id).isSymLink() ||
            ImportSource(root, it.value()) != it.value() ||
            !CopyMod(QDir(it.value()), QDir(stage.filePath(id)))) {
            return false;
        }
        moves.append({stage.filePath(id), managed.filePath(id)});
    }
    Imports archived;
    for (const auto& id : removals) {
        if (!ValidId(id) || !RegularTree(managed.filePath(id).toStdString())) {
            return false;
        }
        const auto name = UniqueId(archive, id, archived);
        archived.insert(name, id);
        moves.append({managed.filePath(id), archive.filePath(name)});
    }
    for (qsizetype i = 0; i < moves.size(); ++i) {
        const auto& [from, to] = moves.at(i);
        if (!QDir().rename(from, to)) {
            while (i > 0) {
                const auto& [original, moved] = moves.at(--i);
                QDir().rename(moved, original);
            }
            return false;
        }
    }
    return true;
}

} // namespace ExternalModFiles
