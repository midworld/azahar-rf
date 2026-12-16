// Copyright Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#include <algorithm>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QRadioButton>
#include <QScreen>
#include <QScrollArea>
#include <QStringList>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>
#include "citra_qt/bundled_mods.h"
#include "citra_qt/configuration/config.h"
#include "citra_qt/external_mods.h"
#include "core/file_sys/bundled_mods.h"
#include "core/frontend/dual_refresh.h"

namespace QtBundledMods {

void Initialize() {
#ifdef Q_OS_LINUX
    const QDir bin{QCoreApplication::applicationDirPath()};
    const QDir mods{bin.filePath(QStringLiteral("../share/azahar/bundled_mods"))};
    FileSys::BundledMods::SetRoot(mods.canonicalPath().toStdString());
#endif
}

namespace {

// A saved choice is only a request. Begin checks the new pair of swapchains
// before applying any patch, even when the properties dialog was never opened.
bool DoubleRate(const FileSys::BundledMods::Info& mod) {
    return Frontend::DualRefresh::Required && mod.IsDoubleRate();
}

bool Supported(const FileSys::BundledMods::Info& mod) {
    return mod.IsStandardRate() || DoubleRate(mod);
}

bool Verified(u64 request) {
    return FileSys::BundledMods::AllowsDualRefresh() && Frontend::dual_refresh.Confirmed(request);
}

QStringList Validate(const std::vector<FileSys::BundledMods::Info>& mods, const QString& selection,
                     QStringList& skipped) {
    QString fps;
    bool double_rate = false;
    QStringList addons;
    for (const auto& id : selection.split(QLatin1Char('+'), Qt::SkipEmptyParts)) {
        const auto it = std::ranges::find(mods, id.toStdString(), &FileSys::BundledMods::Info::id);
        if (it == mods.end() || !Supported(*it)) {
            skipped.append(id);
        } else if (it->wide) {
            // The core selects companion patches from the effective layout at boot.
            continue;
        } else if (it->addon) {
            if (!addons.contains(id)) {
                addons.append(id);
            }
        } else if (fps.isEmpty() || (double_rate && !DoubleRate(*it))) {
            // A malformed profile can request two rates. Preserve the first
            // ordinary rate that Qt would have used before double-rate support.
            if (!fps.isEmpty()) {
                skipped.append(fps);
            }
            fps = id;
            double_rate = DoubleRate(*it);
        } else if (id != fps) {
            skipped.append(id);
        }
    }
    if (!fps.isEmpty()) {
        addons.prepend(fps);
    }
    return addons;
}

} // namespace

void Reset() {
    Frontend::dual_refresh.Reset();
    FileSys::BundledMods::SetSelection(0, {});
    FileSys::BundledMods::Cancel();
    FileSys::BundledMods::TakeNotice();
}

void PrepareForBoot(u64 title_id, const QString& selection, const QString& external) {
    QStringList skipped;
    const auto ids = Validate(FileSys::BundledMods::List(title_id), selection, skipped);
    FileSys::BundledMods::SetSelection(title_id, ids.join(QLatin1Char('+')).toStdString(),
                                       ExternalMods::ForBoot(title_id, external).toStdString());
    if (!skipped.empty()) {
        FileSys::BundledMods::AddNotice(
            Selector::tr("Skipped unavailable or conflicting built-in mods: %1")
                .arg(skipped.join(QStringLiteral(", ")))
                .toStdString());
    }
}

void ChooseBeforeBoot(u64 title_id, QtConfig& config, QWidget* parent) {
    QDialog dialog(parent);
    dialog.setWindowTitle(QStringLiteral("RF Mods"));
    // Direct launchers on handhelds can report desktop pixel dimensions at 1x DPI.
    // Scale only this dialog. Keep the Qt desktop properties window unchanged.
    const auto size = parent->screen()->availableGeometry().size();
    const int unit = std::clamp(std::min(size.width() / 62, size.height() / 38), 12, 28);
    dialog.setStyleSheet(
        QStringLiteral("QWidget { font-size: %1px; }"
                       "QRadioButton, QCheckBox, QPushButton, QComboBox { min-height: 2em; }"
                       "QRadioButton::indicator, QCheckBox::indicator { width: 1em; height: 1em; }"
                       "QTabBar::tab { padding: 0.5em 0.6em; }")
            .arg(unit));
    auto* layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(4, 4, 4, 4);
    auto* tabs = new QTabWidget(&dialog);
    layout->addWidget(tabs);
    const auto page = [tabs](QWidget* widget, const QString& title) {
        auto* scroll = new QScrollArea(tabs);
        scroll->setWidgetResizable(true);
        scroll->setWidget(widget);
        tabs->addTab(scroll, title);
    };

    auto* built_in = new Selector(title_id, config.GetBundledMods(), tabs);
    auto* external = new ExternalMods(title_id, config.GetExternalMods(), *built_in, tabs);
    page(built_in, Selector::tr("Mods"));
    page(external, Selector::tr("External Mods"));

    auto& wide = Settings::values.wide_top_screen;
    auto* aspect = new QComboBox(tabs);
    aspect->addItems({Selector::tr("Use global layout"), Selector::tr("Original aspect"),
                      Selector::tr("16:9 top screen")});
    aspect->setCurrentIndex(wide.UsingGlobal() ? 0 : (wide.GetValue() ? 2 : 1));
    aspect->setEnabled(Settings::GetWorkingGraphicsAPI() == Settings::GraphicsAPI::Vulkan);
    tabs->setCornerWidget(aspect);
    QObject::connect(aspect, &QComboBox::currentIndexChanged, external, [external, &wide](int i) {
        external->SetWide(i == 0 ? wide.GetValue(true) : i == 2);
    });

    auto* buttons = new QDialogButtonBox(&dialog);
    auto* play = buttons->addButton(Selector::tr("Save and play"), QDialogButtonBox::AcceptRole);
    play->setDefault(true);
    for (auto* option : built_in->findChildren<QRadioButton*>()) {
        if (option->isChecked() && option->isEnabled()) {
            option->setFocus();
            break;
        }
    }
    buttons->addButton(Selector::tr("Discard and play"), QDialogButtonBox::RejectRole);
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        if (!external->ApplyFileChanges()) {
            tabs->setCurrentIndex(1);
            return;
        }
        if (built_in->HasMods() && built_in->CanSave()) {
            config.SetBundledMods(built_in->Selection());
        }
        config.SetExternalMods(external->Selection());
        if (aspect->isEnabled()) {
            const int i = aspect->currentIndex();
            wide.SetGlobal(i == 0);
            if (i != 0) {
                wide.SetValue(i == 2);
            }
        }
        config.Save();
        dialog.accept();
    });
    if (size.width() < 760 || size.height() < 520) {
        dialog.setWindowState(Qt::WindowFullScreen);
    } else {
        dialog.resize(std::min(size.width() - 40, unit * 54),
                      std::min(size.height() - 80, unit * 29));
    }
    dialog.exec();
}

void ShowNotice(QWidget* parent) {
    const auto notice = FileSys::BundledMods::TakeNotice();
    if (!notice.empty()) {
        auto* box = new QMessageBox(QMessageBox::Warning, Selector::tr("Mods"),
                                    QString::fromStdString(notice), QMessageBox::Ok, parent);
        box->setTextFormat(Qt::PlainText);
        box->setAttribute(Qt::WA_DeleteOnClose);
        box->show();
    }
}

Selector::Selector(u64 title_id, const QString& selection, QWidget* parent, bool running)
    : QWidget(parent) {
    const auto mods = FileSys::BundledMods::List(title_id);
    QStringList skipped;
    const auto selected = Validate(mods, selection, skipped);
    auto* layout = new QVBoxLayout(this);
    auto* help = new QLabel(tr("Choose one frame rate and any add-ons. The game version and "
                               "patch compatibility are checked at startup."), this);
    help->setWordWrap(true);
    layout->addWidget(help);
    original = new QRadioButton(tr("Original frame rate"), this);
    original->setChecked(true);
    layout->addWidget(original);
    connect(original, &QAbstractButton::clicked, this, &Selector::SelectionChanged);

    for (const auto& mod : mods) {
        if (mod.wide) {
            auto* note = new QLabel(tr("%1 — automatic with the 16:9 top screen (Vulkan).")
                                        .arg(QString::fromStdString(mod.name)), this);
            note->setTextFormat(Qt::PlainText);
            note->setWordWrap(true);
            layout->addWidget(note);
            has_companion = true;
            continue;
        }
        const auto id = QString::fromStdString(mod.id);
        QAbstractButton* button;
        if (mod.addon) {
            button = new QCheckBox(this);
        } else {
            button = new QRadioButton(this);
        }
        button->setText(QString::fromStdString(mod.name));
        // Preserve a saved, unavailable choice when editing unrelated settings.
        button->setEnabled(Supported(mod) && (!DoubleRate(mod) || running) &&
                           !(running && mod.addon));
        button->setChecked(selected.contains(id));
        choices.emplace_back(id, button);
        connect(button, &QAbstractButton::clicked, this, &Selector::SelectionChanged);
        layout->addWidget(button);

        QStringList details;
        if (DoubleRate(mod)) {
            details << tr("To select 120 FPS, open the current game's settings while both Vulkan "
                          "windows are presenting at 120 Hz or faster. Enable VSync and turn frame "
                          "skipping off. The next launch checks both displays again.");
        } else if (!Supported(mod)) {
            details << tr("Unsupported frame rate.");
        }
        for (const auto* field : {&mod.version, &mod.description, &mod.credit}) {
            if (!field->empty()) {
                details << QString::fromStdString(*field);
            }
        }
        if (!details.isEmpty()) {
            auto* label = new QLabel(details.join(QLatin1Char('\n')), this);
            label->setTextFormat(Qt::PlainText);
            label->setWordWrap(true);
            label->setIndent(24);
            layout->addWidget(label);
        }
    }
    if (!HasMods()) {
        help->setText(tr("No built-in mods for this title. You can import external mods."));
        original->hide();
    }
    layout->addStretch();
    if (running) {
        confirmed_request = 1; // A new swapchain alone cannot unlock a live edit.
        setEnabled(false);
        if (std::ranges::any_of(mods, DoubleRate)) {
            // Only edit the next boot's frame rate. Do not touch the running patch,
            // its multiplier, or the renderer from the GUI thread.
            help->setText(tr("Frame rate changes apply the next time you start the game."));
            auto* timer = new QTimer(this);
            connect(timer, &QTimer::timeout, this,
                    [this, request = Frontend::dual_refresh.Request()]() mutable {
                        confirmed_request = request;
                        setEnabled(Verified(request));
                        request = Frontend::dual_refresh.Request();
                    });
            timer->start(250);
        }
    }
}

bool Selector::CanSave() const {
    return isEnabled() && (!confirmed_request || Verified(confirmed_request));
}

void Selector::RestoreSelection(const QString& selection) {
    const auto ids = selection.split(QLatin1Char('+'), Qt::SkipEmptyParts);
    original->setChecked(true);
    for (const auto& [id, button] : choices) {
        button->setChecked(ids.contains(id));
    }
}

bool Selector::HasMods() const {
    return has_companion || !choices.empty();
}

QString Selector::Selection() const {
    QStringList ids;
    for (const auto& [id, button] : choices) {
        if (button->isChecked()) {
            ids.append(id);
        }
    }
    return ids.join(QLatin1Char('+'));
}

} // namespace QtBundledMods
