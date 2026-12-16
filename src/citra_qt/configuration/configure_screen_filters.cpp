// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <algorithm>
#include <QGridLayout>
#include <QLabel>
#include <QNetworkAccessManager>
#include <QPushButton>
#include <QSet>
#include <QSpinBox>
#include "citra_qt/configuration/configure_screen_filters.h"
#include "citra_qt/configuration/shader_pack.h"
#include "citra_qt/configuration/shader_preset.h"
#include "video_core/post_processing.h"

ConfigureScreenFilters::ConfigureScreenFilters(QWidget* parent)
    : QGroupBox(tr("Vulkan screen filters (experimental)"), parent),
      preset{new QComboBox(this)}, upscaling{new QComboBox(this)}, sharpness{new QSpinBox(this)},
      bottom{new QCheckBox(tr("Also upscale the bottom screen"), this)},
      supersampling{new QCheckBox(tr("Supersample larger images"), this)},
      dynamic_resolution{new QCheckBox(tr("Dynamic resolution (disables scene overlap)"), this)} {
    dynamic_resolution->setObjectName(QStringLiteral("dynamic_resolution"));
    dynamic_resolution->setToolTip(
        tr("Reduces internal resolution when the GPU cannot keep up and restores it when load "
           "drops. This can soften the picture and briefly pause rendering. Vulkan only."));
    preset->setObjectName(QStringLiteral("shader_preset"));
    preset->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    preset->setMinimumContentsLength(16);
    preset->setToolTip(tr("Place trusted .slangp presets in %1 and reopen settings. "
                          "Requires librashader and 3D mode off.")
                           .arg(QString::fromStdString(VideoCore::GetShaderPresetFolder())));
    preset->addItem(tr("Off"), QString{});
    for (const QString& name : QtShaderPreset::List()) {
        preset->addItem(name, name);
    }

    upscaling->setObjectName(QStringLiteral("screen_upscaling"));
    sharpness->setObjectName(QStringLiteral("screen_upscaling_sharpness"));
    bottom->setObjectName(QStringLiteral("screen_upscaling_bottom"));
    supersampling->setObjectName(QStringLiteral("screen_supersampling"));
    // In Settings::ScreenUpscaling order, so the existing per-game helpers can use the index.
    upscaling->addItems({tr("Off"), QStringLiteral("SGSR 1"), QStringLiteral("SGSR 1 Edge"),
                         tr("Light"), tr("Cubic")});
    upscaling->setToolTip(tr("Apply an upscaler when the rendered image is smaller than the "
                            "display. Enabling one forces linear sampling on both screens."));
    supersampling->setToolTip(tr("Average multiple linear samples when the rendered image is "
                                 "larger than the display. This also overrides nearest filtering."));
    sharpness->setRange(0, 200);
    sharpness->setSuffix(QStringLiteral("%"));

    auto* layout = new QGridLayout(this);
    mode_label = new QLabel(tr("Upscaling"), this);
    mode_label->setObjectName(QStringLiteral("mode_label"));
    sharpness_label = new QLabel(tr("Sharpness"), this);
    sharpness_label->setObjectName(QStringLiteral("sharpness_label"));
    mode_label->setBuddy(upscaling);
    sharpness_label->setBuddy(sharpness);
    layout->addWidget(mode_label, 0, 0);
    layout->addWidget(upscaling, 0, 1);
    layout->addWidget(sharpness_label, 0, 2);
    layout->addWidget(sharpness, 0, 3);
    layout->addWidget(bottom, 1, 0, 1, 2);
    layout->addWidget(supersampling, 1, 2, 1, 2);

    preset_label = new QLabel(tr("Shader preset"), this);
    preset_label->setObjectName(QStringLiteral("preset_label"));
    preset_label->setBuddy(preset);
    layout->addWidget(preset_label, 2, 0);
    layout->addWidget(preset, 2, 1, 1, 2);
    auto* download = new QPushButton(tr("Get presets…"), this);
    download->setObjectName(QStringLiteral("get_shader_presets"));
    layout->addWidget(download, 2, 3);
    connect(download, &QPushButton::clicked, this, [this] {
        QNetworkAccessManager network;
        if (!QtShaderPack::Download(this, network)) {
            return;
        }
        // Preserve the pending selection, including a per-game override or inheritance.
        QSet<QString> existing;
        for (int i = 0; i < preset->count(); ++i) {
            existing.insert(preset->itemData(i).toString());
        }
        for (const auto& name : QtShaderPreset::List()) {
            if (!existing.contains(name)) {
                preset->addItem(name, name);
            }
        }
        preset->showPopup();
    });
    layout->addWidget(dynamic_resolution, 3, 0, 1, 4);

    auto& values = Settings::values;
    if (Settings::IsConfiguringGlobal()) {
        preset->setEnabled(values.shader_preset.UsingGlobal());
        upscaling->setEnabled(values.screen_upscaling.UsingGlobal());
        supersampling->setEnabled(values.screen_supersampling.UsingGlobal());
        dynamic_resolution->setEnabled(values.dynamic_resolution.UsingGlobal());
    } else {
        const auto global = QString::fromStdString(values.shader_preset.GetValue(true));
        ConfigurationShared::SetColoredComboBox(preset, preset_label,
                                                std::max(0, preset->findData(global)));
        ConfigurationShared::SetColoredComboBox(
            upscaling, mode_label, static_cast<int>(values.screen_upscaling.GetValue(true)));
        ConfigurationShared::SetColoredTristate(bottom, values.screen_upscaling_bottom,
                                                bottom_state);
        ConfigurationShared::SetColoredTristate(supersampling, values.screen_supersampling,
                                                supersampling_state);
        ConfigurationShared::SetColoredTristate(dynamic_resolution, values.dynamic_resolution,
                                                dynamic_resolution_state);
        // The inherited value must be distinct from an explicit zero percent.
        sharpness->setMinimum(-1);
        sharpness->setSpecialValueText(
            tr("Use global (%1%)").arg(values.screen_upscaling_sharpness.GetValue(true)));
        connect(sharpness, &QSpinBox::valueChanged, this,
                [this](int value) { ConfigurationShared::SetHighlight(sharpness_label, value >= 0); });
    }
    connect(upscaling, &QComboBox::currentIndexChanged, this,
            &ConfigureScreenFilters::UpdateAvailability);
}

void ConfigureScreenFilters::UpdateAvailability() {
    const auto& values = Settings::values;
    const bool global = Settings::IsConfiguringGlobal();
    const int index = upscaling->currentIndex();
    const bool inherited = !global && index == ConfigurationShared::USE_GLOBAL_INDEX;
    const bool active = inherited
                            ? values.screen_upscaling.GetValue(true) != Settings::ScreenUpscaling::Filter
                            : index > (global ? 0 : ConfigurationShared::USE_GLOBAL_OFFSET);
    sharpness->setEnabled(active && (!global || values.screen_upscaling_sharpness.UsingGlobal()));
    bottom->setEnabled(active && (!global || values.screen_upscaling_bottom.UsingGlobal()));
}

void ConfigureScreenFilters::SetConfiguration() {
    const auto& values = Settings::values;
    const bool inherited = !Settings::IsConfiguringGlobal() && values.shader_preset.UsingGlobal();
    const auto name = QString::fromStdString(values.shader_preset.GetValue());
    const int off = Settings::IsConfiguringGlobal() ? 0 : ConfigurationShared::USE_GLOBAL_OFFSET;
    preset->setCurrentIndex(inherited ? ConfigurationShared::USE_GLOBAL_INDEX
                                      : std::max(off, preset->findData(name)));
    if (!Settings::IsConfiguringGlobal()) {
        ConfigurationShared::SetHighlight(preset_label, !inherited);
    }
    const auto& strength = values.screen_upscaling_sharpness;
    if (Settings::IsConfiguringGlobal()) {
        upscaling->setCurrentIndex(static_cast<int>(values.screen_upscaling.GetValue()));
        sharpness->setValue(static_cast<int>(strength.GetValue()));
    } else {
        ConfigurationShared::SetPerGameSetting(upscaling, &values.screen_upscaling);
        ConfigurationShared::SetHighlight(mode_label, !values.screen_upscaling.UsingGlobal());
        sharpness->setValue(strength.UsingGlobal() ? -1 : static_cast<int>(strength.GetValue()));
        ConfigurationShared::SetHighlight(sharpness_label, !strength.UsingGlobal());
    }
    bottom->setChecked(values.screen_upscaling_bottom.GetValue());
    supersampling->setChecked(values.screen_supersampling.GetValue());
    dynamic_resolution->setChecked(values.dynamic_resolution.GetValue());
    UpdateAvailability();
}

void ConfigureScreenFilters::ApplyConfiguration() {
    if (isHidden() || !isEnabled()) {
        return;
    }
    auto& values = Settings::values;
    ConfigurationShared::ApplyPerGameSetting(&values.shader_preset, preset, [this](s32) {
        const auto name = preset->currentData().toString();
        return QtShaderPreset::IsAvailable(name) ? name.toStdString() : std::string{};
    });
    ConfigurationShared::ApplyPerGameSetting(&values.dynamic_resolution, dynamic_resolution,
                                             dynamic_resolution_state);
    ConfigurationShared::ApplyPerGameSetting(&values.screen_upscaling, upscaling);
    ConfigurationShared::ApplyPerGameSetting(&values.screen_supersampling, supersampling,
                                             supersampling_state);
    ConfigurationShared::ApplyPerGameSetting(&values.screen_upscaling_bottom, bottom, bottom_state);
    auto& strength = values.screen_upscaling_sharpness;
    if (!Settings::IsConfiguringGlobal()) {
        strength.SetGlobal(sharpness->value() < 0);
    }
    if (sharpness->value() >= 0 && (!Settings::IsConfiguringGlobal() || strength.UsingGlobal())) {
        strength.SetValue(static_cast<u32>(sharpness->value()));
    }
}
