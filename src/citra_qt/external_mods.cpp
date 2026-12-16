// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <algorithm>
#include <filesystem>
#include <optional>
#include <QAbstractButton>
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
#include "citra_qt/bundled_mods.h"
#include "citra_qt/external_mod_files.h"
#include "citra_qt/external_mods.h"
#include "common/settings.h"
#include "core/file_sys/bundled_mods.h"
#include "core/file_sys/ncch_container.h"
#include "core/loader/boot_code.h"

using namespace ExternalModFiles;

namespace {
namespace fs = std::filesystem;

QString Root(u64 title_id) {
    return QDir::cleanPath(QString::fromStdString(FileSys::BundledMods::ExternalDirectory(title_id)));
}

using Stretches = std::vector<Loader::BootCode::Stretch>;

bool Overlap(const Stretches& left, const Stretches& right) {
    return std::ranges::any_of(left, [&](const auto& a) {
        return std::ranges::any_of(right, [&](const auto& b) {
            return a.first < b.first + b.second && b.first < a.first + a.second;
        });
    });
}

QSet<QString> LayeredFiles(const QDir& dir) {
    QSet<QString> paths;
    for (const auto& folder : {QStringLiteral("romfs"), QStringLiteral("romfs_ext")}) {
        const fs::path base(dir.filePath(folder).toStdString());
        std::error_code ec;
        if (!fs::is_directory(fs::symlink_status(base, ec))) {
            continue;
        }
        for (fs::recursive_directory_iterator it(base, ec), end; !ec && it != end; it.increment(ec)) {
            if (!fs::is_regular_file(it->symlink_status(ec))) {
                continue;
            }
            auto path = it->path().lexically_relative(base);
            if (folder == QStringLiteral("romfs_ext") &&
                (path.extension() == ".ips" || path.extension() == ".bps" ||
                 path.extension() == ".stub")) {
                path.replace_extension();
            }
            paths.insert(QString::fromStdString(path.string()));
        }
    }
    return paths;
}

QString Summary(const QDir& dir, QStringList parts) {
    if (parts.contains(QStringLiteral("exefs/"))) {
        for (const auto& name : {QStringLiteral("exefs/code.bin"), QStringLiteral("exefs/code.ips"),
                                 QStringLiteral("exefs/code.bps")}) {
            const QFileInfo file(dir, name);
            if (!file.isSymLink() && file.isFile()) {
                parts.replaceInStrings(QStringLiteral("exefs/"), name);
                break;
            }
        }
    }
    if (parts.contains(QStringLiteral("romfs/")) || parts.contains(QStringLiteral("romfs_ext/"))) {
        parts.removeAll(QStringLiteral("romfs/"));
        parts.removeAll(QStringLiteral("romfs_ext/"));
        parts << ExternalMods::tr("RomFS files: %1").arg(LayeredFiles(dir).size());
    }
    return parts.join(QStringLiteral(", "));
}

// Mirror the loader's priority. Only boot can check the actual decompressed code.
QStringList Conflicts(const QString& root, const QStringList& ids, const Imports& imports,
                      u64 title_id, const QStringList& built_ins) {
    QStringList warnings;
    QSet<QString> overrides;
    QSet<QString> layered;
    QList<QPair<QString, Stretches>> patches;
    std::optional<ExHeader_Header> header;
    QString header_source;
    QStringList replacements;
    bool has_code = false;
    bool exclusive = false;
    for (const auto& id : ids) {
        const QDir dir(imports.value(id, QDir(root).filePath(id)));
        const auto parts = Contents(dir);
        if (!header && parts.contains(QStringLiteral("exheader.bin"))) {
            QFile file(dir.filePath(QStringLiteral("exheader.bin")));
            ExHeader_Header data{};
            if (file.open(QIODevice::ReadOnly) &&
                file.read(reinterpret_cast<char*>(&data), sizeof(data)) == sizeof(data)) {
                header = data;
                header_source = id;
            }
        }
        for (const auto& name : {QStringLiteral("exheader.bin"), QStringLiteral("romfs.bin")}) {
            if (parts.contains(name)) {
                if (overrides.contains(name)) {
                    warnings << ExternalMods::tr("%1 also supplies %2. The first file wins.").arg(id, name);
                }
                overrides.insert(name);
            }
        }
        const auto paths = LayeredFiles(dir);
        const auto shared = paths & layered;
        if (!shared.isEmpty()) {
            warnings << ExternalMods::tr("%1 overlaps %2 RomFS file(s), including %3.")
                            .arg(id, QString::number(shared.size()), *shared.cbegin());
        }
        layered.unite(paths);

        const bool binary = dir.exists(QStringLiteral("exefs/code.bin")) ||
                            dir.exists(QStringLiteral("code.bin"));
        if (binary && has_code) {
            warnings << ExternalMods::tr("%1 replaces game code used by another mod.").arg(id);
        }
        if (binary) {
            replacements.append(id);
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
                for (const auto& [other, earlier] : patches) {
                    if (Overlap(spans, earlier)) {
                        warnings << ExternalMods::tr("%1 overlaps the IPS patch from %2 and may be skipped.")
                                        .arg(id, other);
                    }
                }
                patches.emplaceBack(id, spans);
            } else if (!binary) {
                replacements.append(id);
            }
            has_code = true;
            exclusive |= bps;
            break;
        }
    }
    if (!layered.isEmpty() && overrides.contains(QStringLiteral("romfs.bin"))) {
        warnings << ExternalMods::tr("A RomFS image and layered files are both selected.");
    }
    for (const auto& id : built_ins) {
        const auto patch = FileSys::BundledMods::PreviewPatch(title_id, id.toStdString(),
                                                              header ? &*header : nullptr);
        if (!patch) {
            continue;
        }
        const auto name = QString::fromStdString(patch->name);
        if (header && !patch->header_matched) {
            warnings << ExternalMods::tr("%1 does not recognize %2's exheader.bin. "
                                         "The game code will be checked at startup.")
                            .arg(name, header_source);
        }
        if (patch->ips.empty()) {
            continue;
        }
        // An override may identify a tailored patch for the same folder (e.g. a BPS mod).
        auto incompatible = replacements;
        if (patch->header_matched) {
            incompatible.removeAll(header_source);
        }
        if (!incompatible.isEmpty()) {
            warnings << ExternalMods::tr("%1 may conflict with code.bin or code.bps from %2.")
                            .arg(name, incompatible.join(QStringLiteral(", ")));
        }
        const auto spans = Loader::BootCode::IpsStretches(patch->ips);
        for (const auto& [other, earlier] : patches) {
            if (Overlap(spans, earlier)) {
                warnings << ExternalMods::tr("%1 and %2 may apply overlapping IPS patches.")
                                .arg(name, other);
            }
        }
        patches.emplaceBack(name, spans);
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

ExternalMods::ExternalMods(u64 title_id_, const QString& selection,
                           QtBundledMods::Selector& selector, QWidget* parent)
    : QWidget(parent), title_id(title_id_), bundled(selector.Selection()),
      wide(Settings::values.wide_top_screen.GetValue()),
      vulkan(Settings::GetWorkingGraphicsAPI() == Settings::GraphicsAPI::Vulkan),
      root(Root(title_id)), list(new QTreeWidget(this)),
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
    connect(list, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem* item) {
        if (!UpdateControls(item->checkState(0) == Qt::Checked)) {
            const QSignalBlocker block(list);
            item->setCheckState(0, Qt::Unchecked);
            UpdateControls();
        }
    });
    connect(&selector, &QtBundledMods::Selector::SelectionChanged, this, [this, &selector] {
        const auto previous = bundled;
        bundled = selector.Selection();
        if (!UpdateControls(true)) {
            bundled = previous;
            selector.RestoreSelection(previous);
        }
    });
    connect(list, &QTreeWidget::itemSelectionChanged, this, &ExternalMods::UpdateButtons);
    connect(up, &QPushButton::clicked, this, [this] { Move(-1); });
    connect(down, &QPushButton::clicked, this, [this] { Move(1); });
    Populate(selection);
    pending_warnings.clear(); // Opening saved settings does not enable a new mod.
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
            const auto summary = Summary(mod, contents);
            auto* item = new QTreeWidgetItem(list, {DisplayName(mod), summary});
            item->setToolTip(1, summary.toHtmlEscaped());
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

void ExternalMods::SetWide(bool enabled) {
    wide = enabled;
    UpdateControls();
}

void ExternalMods::SetVulkan(bool enabled) {
    vulkan = enabled;
    UpdateControls();
}

bool ExternalMods::ConfirmConflicts(const QStringList& warnings, bool applying) {
    QMessageBox box(QMessageBox::Warning, tr("Mod conflict detected"),
                    warnings.join(QLatin1Char('\n')), QMessageBox::NoButton, this);
    box.setTextFormat(Qt::PlainText);
    auto* enable = box.addButton(applying ? tr("Save anyway") : tr("Enable anyway"),
                                 QMessageBox::AcceptRole);
    auto* cancel = box.addButton(applying ? tr("Review mods") : tr("Keep disabled"),
                                 QMessageBox::RejectRole);
    box.setDefaultButton(cancel);
    box.exec();
    return box.clickedButton() == enable;
}

bool ExternalMods::UpdateControls(bool enabling) {
    UpdateButtons();
    QStringList skipped;
    const auto ids = CheckedIds(root, Selection(), skipped, imports);
    auto built_ins = bundled.split(QLatin1Char('+'), Qt::SkipEmptyParts);
    if (wide && vulkan) {
        for (const auto& mod : FileSys::BundledMods::List(title_id)) {
            if (mod.wide) {
                built_ins.append(QString::fromStdString(mod.id));
            }
        }
    }
    auto notes = Conflicts(root, ids, imports, title_id, built_ins);
    auto added = notes;
    for (const auto& previous : conflicts) {
        added.removeAll(previous);
    }
    if (enabling && !added.isEmpty() && !ConfirmConflicts(added)) {
        return false;
    }
    // Changing the renderer, layout or priority can activate a different patch.
    // Keep these changes reversible in the original tab until the user clicks OK.
    pending_warnings.removeIf([&](const auto& warning) { return !notes.contains(warning); });
    if (!enabling) {
        pending_warnings.append(added);
    }
    conflicts = notes;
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
    status->setText(notes.size() > 4 ? tr("%1\n%2 more messages. Hover for details.")
                                           .arg(notes.mid(0, 3).join(QLatin1Char('\n')))
                                           .arg(notes.size() - 3)
                                     : details);
    status->setVisible(!notes.isEmpty());
    return true;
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
    const auto summary = Summary(source, Contents(source));
    auto* item = new QTreeWidgetItem(list, {DisplayName(source, true),
                                            tr("Pending import · %1").arg(summary)});
    item->setToolTip(1, summary.toHtmlEscaped());
    item->setToolTip(0, path.toHtmlEscaped());
    item->setData(0, Qt::UserRole, id);
    item->setCheckState(0, Qt::Checked);
    list->setCurrentItem(item);
    if (!UpdateControls(true)) {
        item->setCheckState(0, Qt::Unchecked);
        UpdateControls();
    }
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
    if (!pending_warnings.isEmpty() && !ConfirmConflicts(pending_warnings, true)) {
        return false;
    }
    if (!Apply(root, imports, removals)) {
        QMessageBox::warning(this, tr("Cannot update external mods"),
                             tr("Check that the folders are still available, writable and free of "
                                "links. The source files were left in place."));
        return false;
    }
    pending_warnings.clear();
    imports.clear();
    removals.clear();
    return true;
}
