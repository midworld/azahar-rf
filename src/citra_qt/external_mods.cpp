// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <algorithm>
#include <filesystem>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSet>
#include <QSignalBlocker>
#include <QTreeWidget>
#include <QVBoxLayout>
#include "citra_qt/external_mod_files.h"
#include "citra_qt/external_mods.h"
#include "core/file_sys/bundled_mods.h"
#include "core/loader/boot_code.h"

using namespace ExternalModFiles;

namespace {
namespace fs = std::filesystem;

QString Root(u64 title_id) {
    return QDir::cleanPath(QString::fromStdString(FileSys::BundledMods::ExternalDirectory(title_id)));
}

// Follow the NCCH priority for code patches. The loader checks built-in patches once the
// actual game revision is known and reports any skips through the same notice queue.
QStringList Conflicts(const QString& root, const QStringList& ids, const Imports& imports) {
    QStringList warnings;
    QSet<QString> overrides;
    QSet<QString> layered;
    std::vector<Loader::BootCode::Stretch> patches;
    bool has_code = false;
    bool exclusive = false;
    for (const auto& id : ids) {
        const QDir dir(imports.value(id, QDir(root).filePath(id)));
        const auto parts = Contents(dir);
        for (const auto& name : {QStringLiteral("exheader.bin"), QStringLiteral("romfs.bin")}) {
            if (parts.contains(name)) {
                if (overrides.contains(name)) {
                    warnings << ExternalMods::tr("%1 also supplies %2. The first file wins.").arg(id, name);
                }
                overrides.insert(name);
            }
        }
        bool duplicate = false;
        for (const auto& folder : {QStringLiteral("romfs"), QStringLiteral("romfs_ext")}) {
            const fs::path base(dir.filePath(folder).toStdString());
            std::error_code ec;
            for (fs::recursive_directory_iterator it(base, ec), end; !ec && it != end; it.increment(ec)) {
                if (!it->is_regular_file(ec)) {
                    continue;
                }
                auto path = it->path().lexically_relative(base);
                if (folder == QStringLiteral("romfs_ext") &&
                    (path.extension() == ".ips" || path.extension() == ".bps" || path.extension() == ".stub")) {
                    path.replace_extension();
                }
                const auto key = QString::fromStdString(path.string());
                duplicate |= layered.contains(key);
                layered.insert(key);
            }
        }
        if (duplicate) {
            warnings << ExternalMods::tr("%1 changes files in another RomFS layer.").arg(id);
        }

        const bool binary = dir.exists(QStringLiteral("exefs/code.bin")) ||
                            dir.exists(QStringLiteral("code.bin"));
        if (binary && has_code) {
            warnings << ExternalMods::tr("%1 replaces game code used by another mod.").arg(id);
        }
        exclusive |= binary;
        has_code |= binary;
        for (const auto& file : {QStringLiteral("exefs/code.ips"), QStringLiteral("exefs/code.bps"),
                                 QStringLiteral("code.ips"), QStringLiteral("code.bps")}) {
            QFile patch(dir.filePath(file));
            if (!patch.open(QIODevice::ReadOnly)) {
                continue;
            }
            const bool bps = file.endsWith(QStringLiteral(".bps"));
            if (has_code && (exclusive || bps)) {
                warnings << ExternalMods::tr("%1 combines a code replacement with another patch.").arg(id);
            }
            if (!bps) {
                const auto bytes = patch.readAll();
                const auto spans = Loader::BootCode::IpsStretches({bytes.begin(), bytes.end()});
                if (std::ranges::any_of(spans, [&](const auto& a) {
                        return std::ranges::any_of(patches, [&](const auto& b) {
                            return a.first < b.first + b.second && b.first < a.first + a.second;
                        });
                    })) {
                    warnings << ExternalMods::tr("%1 overlaps an earlier IPS patch and may be skipped.").arg(id);
                }
                patches.insert(patches.end(), spans.begin(), spans.end());
            }
            has_code = true;
            exclusive |= bps;
            break;
        }
    }
    if (!layered.isEmpty() && overrides.contains(QStringLiteral("romfs.bin"))) {
        warnings << ExternalMods::tr("A RomFS image and layered files are both selected.");
    }
    return warnings;
}

QStringList CheckedIds(const QString& root, const QString& selection, QStringList& skipped,
                       const Imports& imports = {}) {
    QStringList valid;
    const bool safe = SafeRoot(root);
    for (const auto& id : selection.split(QLatin1Char('+'), Qt::SkipEmptyParts)) {
        if (!valid.contains(id)) {
            const QDir dir(imports.value(id, QDir(root).filePath(id)));
            if (safe && ValidId(id) && Usable(dir) && !Contents(dir).isEmpty()) {
                valid.append(id);
            } else {
                skipped.append(id);
            }
        }
    }
    return valid;
}
} // namespace

QString ExternalMods::ForBoot(u64 title_id, const QString& selection) {
#if defined(Q_OS_LINUX)
    if (title_id != 0 && !selection.isEmpty()) {
        QStringList skipped;
        const auto ids = CheckedIds(Root(title_id), selection, skipped);
        if (!skipped.isEmpty()) {
            FileSys::BundledMods::AddNotice(tr("Skipped missing or unsafe external mods: %1")
                                               .arg(skipped.join(QStringLiteral(", "))).toStdString());
        }
        return ids.join(QLatin1Char('+'));
    }
#endif
    return {};
}

ExternalMods::ExternalMods(u64 title_id, const QString& selection, QWidget* parent)
    : QWidget(parent), root(Root(title_id)), list(new QTreeWidget(this)),
      up(new QPushButton(tr("Move up"), this)), down(new QPushButton(tr("Move down"), this)),
      status(new QLabel(this)) {
    auto* layout = new QVBoxLayout(this);
    auto* info = new QLabel(tr("Checked mods load from top to bottom. Overlapping IPS patches "
                               "favor earlier entries. Later RomFS layers can replace earlier files."), this);
    info->setWordWrap(true);
    layout->addWidget(info);
    // Loose files live outside external/ and are loaded independently of these checkboxes.
    const QDir game(QFileInfo(root).absolutePath());
    if (SafeRoot(root) && !Contents(game, true).isEmpty()) {
        auto* hint = new QLabel(
            tr("Unmanaged files in load/mods/%1/ remain enabled even when all mods below "
               "are unchecked.").arg(game.dirName()), this);
        hint->setTextFormat(Qt::PlainText);
        hint->setWordWrap(true);
        hint->setObjectName(QStringLiteral("legacyModsHint"));
        hint->setToolTip(game.path().toHtmlEscaped());
        layout->addWidget(hint);
    }
    list->setObjectName(QStringLiteral("externalMods"));
    list->setRootIsDecorated(false);
    list->setHeaderLabels({tr("Mod"), tr("Contents")});
    list->header()->setStretchLastSection(false);
    list->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    list->header()->setSectionResizeMode(1, QHeaderView::Interactive);
    list->setColumnWidth(1, 215);
    layout->addWidget(list, 1);
    auto* actions = new QHBoxLayout;
    actions->addWidget(up);
    actions->addWidget(down);
    actions->addStretch();
    auto* add = new QPushButton(tr("Import folder…"), this);
    remove = new QPushButton(tr("Remove…"), this);
    actions->addWidget(add);
    actions->addWidget(remove);
    connect(add, &QPushButton::clicked, this, &ExternalMods::ImportFolder);
    connect(remove, &QPushButton::clicked, this, &ExternalMods::RemoveSelected);
    layout->addLayout(actions);
    status->setTextFormat(Qt::PlainText);
    status->setWordWrap(true);
    status->setObjectName(QStringLiteral("externalModStatus"));
    layout->addWidget(status);
    connect(list, &QTreeWidget::itemChanged, this, &ExternalMods::UpdateControls);
    connect(list, &QTreeWidget::itemSelectionChanged, this, &ExternalMods::UpdateButtons);
    connect(up, &QPushButton::clicked, this, [this] { Move(-1); });
    connect(down, &QPushButton::clicked, this, [this] { Move(1); });
    Populate(selection);
}

void ExternalMods::Populate(const QString& selection) {
    const QSignalBlocker block(list);
    list->clear();
    const QDir dir(root);
    if (SafeRoot(root)) {
        auto ids = dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDir::Name);
        const auto active = selection.split(QLatin1Char('+'), Qt::SkipEmptyParts);
        for (auto it = active.crbegin(); it != active.crend(); ++it) {
            if (ids.removeAll(*it)) {
                ids.prepend(*it);
            }
        }
        for (const auto& id : ids) {
            const QDir mod(dir.filePath(id));
            const auto contents = Contents(mod);
            if (!ValidId(id) || contents.isEmpty()) {
                continue;
            }
            auto* item = new QTreeWidgetItem(list, {DisplayName(mod), contents.join(QStringLiteral(", "))});
            item->setData(0, Qt::UserRole, id);
            item->setToolTip(0, mod.path().toHtmlEscaped());
            item->setCheckState(0, active.contains(id) ? Qt::Checked : Qt::Unchecked);
        }
    }
    if (list->topLevelItemCount()) {
        list->setCurrentItem(list->topLevelItem(0));
    }
    UpdateControls();
}

QString ExternalMods::Selection() const {
    QStringList ids;
    for (int i = 0; i < list->topLevelItemCount(); ++i) {
        const auto* item = list->topLevelItem(i);
        if (item->checkState(0) == Qt::Checked) {
            ids << item->data(0, Qt::UserRole).toString();
        }
    }
    return ids.join(QLatin1Char('+'));
}

void ExternalMods::Move(int offset) {
    const int row = list->indexOfTopLevelItem(list->currentItem());
    if (row < 0 || row + offset < 0 || row + offset >= list->topLevelItemCount()) {
        return;
    }
    auto* item = list->takeTopLevelItem(row);
    list->insertTopLevelItem(row + offset, item);
    list->setCurrentItem(item);
    UpdateControls();
}

void ExternalMods::UpdateButtons() {
    const int row = list->indexOfTopLevelItem(list->currentItem());
    remove->setEnabled(row >= 0);
    up->setEnabled(row > 0);
    down->setEnabled(row >= 0 && row + 1 < list->topLevelItemCount());
}

void ExternalMods::UpdateControls() {
    UpdateButtons();
    QStringList skipped;
    const auto ids = CheckedIds(root, Selection(), skipped, imports);
    auto notes = Conflicts(root, ids, imports);
    if (!imports.isEmpty() || !removals.isEmpty()) {
        notes << tr("Pending changes: %1 to import, %2 to remove. Click OK to apply.")
                     .arg(imports.size()).arg(removals.size());
    }
    if (!skipped.isEmpty()) {
        notes << tr("Unavailable folders will be skipped: %1").arg(skipped.join(QStringLiteral(", ")));
    }
    if (!SafeRoot(root)) {
        notes << tr("The external mods folder is unavailable or linked.");
    } else if (!list->topLevelItemCount()) {
        notes << tr("No managed mods yet. Use Import folder to add a folder containing "
                    "code.ips, code.bps, exheader.bin, exefs/ or romfs/.");
    }
    const auto details = notes.join(QLatin1Char('\n'));
    status->setToolTip(details.toHtmlEscaped());
    status->setText(details);
    status->setVisible(!notes.isEmpty());
}

void ExternalMods::ImportFolder() {
    const auto picked = QFileDialog::getExistingDirectory(
        this, tr("Choose a mod folder"), {}, QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
    if (picked.isEmpty()) {
        return;
    }
    const auto path = ImportSource(root, picked);
    if (path.isEmpty()) {
        QMessageBox::warning(this, tr("Cannot import folder"),
                             tr("Choose a folder with game patches or RomFS files for this title. "
                                "Links, invalid patches and managed folders are not accepted."));
        return;
    }
    const QDir source(path);
    const auto id = UniqueId(QDir(root), QDir(picked).dirName(), imports);
    imports.insert(id, path);
    const QSignalBlocker block(list);
    auto* item = new QTreeWidgetItem(list, {DisplayName(source), tr("Pending import")});
    item->setToolTip(0, path.toHtmlEscaped());
    item->setData(0, Qt::UserRole, id);
    item->setCheckState(0, Qt::Unchecked);
    list->setCurrentItem(item);
    UpdateControls();
}

void ExternalMods::RemoveSelected() {
    auto* item = list->currentItem();
    if (!item) {
        return;
    }
    const auto id = item->data(0, Qt::UserRole).toString();
    if (!imports.remove(id)) {
        QMessageBox question(QMessageBox::Question, tr("Remove external mod"),
                             tr("Move %1 to the game's removed folder when you click OK?").arg(id),
                             QMessageBox::Yes | QMessageBox::Cancel, this);
        question.setTextFormat(Qt::PlainText);
        question.setDefaultButton(QMessageBox::Cancel);
        if (question.exec() != QMessageBox::Yes) {
            return;
        }
        removals << id;
    }
    delete item;
    UpdateControls();
}

bool ExternalMods::ApplyFileChanges() {
    if (!Apply(root, imports, removals)) {
        QMessageBox::warning(this, tr("Cannot update external mods"),
                             tr("Check that the folders are still available, writable and free of "
                                "links. The source files were left in place."));
        return false;
    }
    imports.clear();
    removals.clear();
    return true;
}
