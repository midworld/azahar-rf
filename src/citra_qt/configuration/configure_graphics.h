// Copyright 2016-2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <memory>
#include <span>
#include <QString>
#include <QWidget>

class ConfigureScreenFilters;

namespace Ui {
class ConfigureGraphics;
}

namespace ConfigurationShared {
enum class CheckState;
}

class ConfigureGraphics : public QWidget {
    Q_OBJECT

public:
    explicit ConfigureGraphics(QString gl_renderer, std::span<const QString> physical_devices,
                               bool is_powered_on, QWidget* parent = nullptr);
    ~ConfigureGraphics() override;

    void ApplyConfiguration();
    void RetranslateUI();
    void SetConfiguration();

    void UpdateBackgroundColorButton(const QColor& color);

signals:
    void VulkanChanged(bool enabled);

private:
    void SetupPerGameUI();
    void SetPhysicalDeviceComboVisibility(int index);

    ConfigurationShared::CheckState use_hw_shader;
    ConfigurationShared::CheckState shaders_accurate_mul;
    ConfigurationShared::CheckState use_quaternion_gs;
    ConfigurationShared::CheckState use_shared_vram{};
    ConfigurationShared::CheckState use_disk_shader_cache;
    ConfigurationShared::CheckState use_vsync;
    ConfigurationShared::CheckState use_skip_duplicate_frames;
    ConfigurationShared::CheckState use_limit_frames_ahead_of_gpu;
    ConfigurationShared::CheckState use_display_refresh_rate_detection;
    ConfigurationShared::CheckState async_shader_compilation;
    ConfigurationShared::CheckState async_presentation;
    ConfigurationShared::CheckState spirv_shader_gen;
    ConfigurationShared::CheckState disable_spirv_optimizer;
    ConfigurationShared::CheckState simulate_3ds_gpu_timings;
    std::unique_ptr<Ui::ConfigureGraphics> ui;
#ifdef ENABLE_QT_RF_SCREEN_FILTERS
    ConfigureScreenFilters* screen_filters;
#endif
    QColor bg_color;
};
