// Copyright 2016-2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <QColorDialog>
#include <QStandardItemModel>
#include "citra_qt/configuration/configuration_shared.h"
#include "citra_qt/configuration/configure_graphics.h"
#ifdef ENABLE_QT_RF_SCREEN_FILTERS
#include "citra_qt/configuration/configure_screen_filters.h"
#endif
#include "common/settings.h"
#include "ui_configure_graphics.h"
#ifdef ENABLE_VULKAN
#include "video_core/renderer_vulkan/vk_instance.h"
#endif

ConfigureGraphics::ConfigureGraphics(QString gl_renderer, std::span<const QString> physical_devices,
                                     bool is_powered_on, QWidget* parent)
    : QWidget(parent), ui(std::make_unique<Ui::ConfigureGraphics>()) {
    ui->setupUi(this);

    SetupPerGameUI();

#ifdef ENABLE_QT_RF_SCREEN_FILTERS
    screen_filters = new ConfigureScreenFilters(this);
    ui->verticalLayout->insertWidget(2, screen_filters);
    screen_filters->setEnabled(!is_powered_on && !physical_devices.empty());
#endif

    ui->graphics_api_combo->setEnabled(!is_powered_on);
    ui->physical_device_combo->setEnabled(!is_powered_on);
    ui->toggle_accurate_mul->setEnabled(!is_powered_on);
    ui->use_shared_vram->hide();
#ifdef CITRA_SHARED_VRAM
    ui->use_shared_vram->setEnabled(
        !is_powered_on && !physical_devices.empty() &&
        (!Settings::IsConfiguringGlobal() || Settings::values.use_shared_vram.UsingGlobal()));
#endif
#if defined(__linux__) && defined(ENABLE_VULKAN)
    ui->stand_in_group->setEnabled(!is_powered_on && !physical_devices.empty() &&
                                   (!Settings::IsConfiguringGlobal() ||
                                    Settings::values.stand_in_shaders.UsingGlobal()));
    connect(ui->toggle_async_shaders, &QCheckBox::toggled, ui->stand_in_shaders,
            &QWidget::setEnabled);
    const auto override_value = qgetenv("AZAHAR_VK_QUATERNION_GS");
    if (override_value == "0" || override_value == "1") {
        ui->use_quaternion_gs->setProperty("launcherOverride", override_value == "1");
        ui->use_quaternion_gs->setEnabled(false);
        ui->use_quaternion_gs->setToolTip(tr("The launcher sets this option for this session."));
    } else {
        ui->use_quaternion_gs->setEnabled(!is_powered_on && !physical_devices.empty() &&
                                         (!Settings::IsConfiguringGlobal() ||
                                          Settings::values.use_quaternion_gs.UsingGlobal()));
    }
#else
    ui->use_quaternion_gs->hide();
    ui->stand_in_group->hide();
#endif
    ui->toggle_async_shaders->setEnabled(!is_powered_on);
    ui->toggle_async_present->setEnabled(!is_powered_on);
    ui->toggle_display_refresh_rate_detection->setEnabled(!is_powered_on);
    // Set the index to -1 to ensure the below lambda is called with setCurrentIndex
    ui->graphics_api_combo->setCurrentIndex(-1);

    const auto width = static_cast<int>(QString::fromStdString("000000000").size() * 6);
    ui->delay_render_display_label->setMinimumWidth(width);
    ui->delay_render_combo->setVisible(!Settings::IsConfiguringGlobal());

    auto graphics_api_combo_model =
        qobject_cast<QStandardItemModel*>(ui->graphics_api_combo->model());
#ifndef ENABLE_SOFTWARE_RENDERER
    const auto software_item =
        graphics_api_combo_model->item(static_cast<u32>(Settings::GraphicsAPI::Software));
    software_item->setFlags(software_item->flags() & ~Qt::ItemIsEnabled);
#endif

#ifndef ENABLE_OPENGL
    const auto opengl_item =
        graphics_api_combo_model->item(static_cast<u32>(Settings::GraphicsAPI::OpenGL));
    opengl_item->setFlags(opengl_item->flags() & ~Qt::ItemIsEnabled);
#else
    ui->opengl_renderer_name_label->setText(gl_renderer);
#endif

#ifndef ENABLE_VULKAN
    const auto vulkan_item =
        graphics_api_combo_model->item(static_cast<u32>(Settings::GraphicsAPI::Vulkan));
    vulkan_item->setFlags(vulkan_item->flags() & ~Qt::ItemIsEnabled);
#else
    if (physical_devices.empty()) {
        const auto vulkan_item =
            graphics_api_combo_model->item(static_cast<u32>(Settings::GraphicsAPI::Vulkan));
        vulkan_item->setFlags(vulkan_item->flags() & ~Qt::ItemIsEnabled);

        ui->physical_device_combo->setVisible(false);
        ui->spirv_shader_gen->setVisible(false);
        ui->disable_spirv_optimizer->setVisible(false);
    } else {
        for (const QString& name : physical_devices) {
            ui->physical_device_combo->addItem(name);
        }
    }
#endif

    connect(ui->toggle_hw_shader, &QCheckBox::toggled, this, [this] {
        const bool enabled = ui->toggle_hw_shader->isEnabled();
        const bool checked = ui->toggle_hw_shader->isChecked();
        ui->hw_shader_group->setEnabled(checked && enabled);
        ui->toggle_disk_shader_cache->setEnabled(checked && enabled);
    });

    connect(ui->graphics_api_combo, qOverload<int>(&QComboBox::currentIndexChanged), this,
            &ConfigureGraphics::SetPhysicalDeviceComboVisibility);

    connect(ui->delay_render_slider, &QSlider::valueChanged, this, [&](int value) {
        ui->delay_render_display_label->setText(
            QStringLiteral("%1 ms")
                .arg(((double)value) / 1000.f, 0, 'f', 3)
                .rightJustified(QString::fromStdString("000000000").size()));
    });

    SetConfiguration();
}

ConfigureGraphics::~ConfigureGraphics() = default;

void ConfigureGraphics::SetConfiguration() {
#ifdef ENABLE_QT_RF_SCREEN_FILTERS
    screen_filters->SetConfiguration();
#endif
    ui->delay_render_slider->setValue(Settings::values.delay_game_render_thread_us.GetValue());
    ui->delay_render_display_label->setText(
        QStringLiteral("%1 ms")
            .arg(((double)ui->delay_render_slider->value()) / 1000, 0, 'f', 3)
            .rightJustified(QString::fromStdString("000000000").size()));

#if defined(__linux__) && defined(ENABLE_VULKAN)
    // RF's Vulkan rasterizer treats On and Auto identically, including on full-rate GPUs.
    const auto& stand_in = Settings::values.stand_in_shaders;
    const int mode = stand_in.GetValue() == Settings::StandInShaders::Off ? 0 : 1;
    if (Settings::IsConfiguringGlobal()) {
        ui->stand_in_shaders->setCurrentIndex(mode);
    } else {
        ui->stand_in_shaders->setCurrentIndex(stand_in.UsingGlobal()
                                                 ? ConfigurationShared::USE_GLOBAL_INDEX
                                                 : ConfigurationShared::USE_GLOBAL_OFFSET + mode);
        ConfigurationShared::SetHighlight(ui->stand_in_label, !stand_in.UsingGlobal());
    }
    ui->stand_in_shaders->setEnabled(Settings::values.async_shader_compilation.GetValue());
#endif

    if (!Settings::IsConfiguringGlobal()) {
        ConfigurationShared::SetHighlight(ui->graphics_api_group,
                                          !Settings::values.graphics_api.UsingGlobal());
        ConfigurationShared::SetPerGameSetting(ui->graphics_api_combo,
                                               &Settings::values.graphics_api);
        ConfigurationShared::SetHighlight(ui->physical_device_group,
                                          !Settings::values.physical_device.UsingGlobal());
        ConfigurationShared::SetPerGameSetting(ui->physical_device_combo,
                                               &Settings::values.physical_device);
        ConfigurationShared::SetPerGameSetting(ui->texture_sampling_combobox,
                                               &Settings::values.texture_sampling);
        ConfigurationShared::SetHighlight(ui->widget_texture_sampling,
                                          !Settings::values.texture_sampling.UsingGlobal());
        ConfigurationShared::SetHighlight(
            ui->delay_render_layout, !Settings::values.delay_game_render_thread_us.UsingGlobal());

        if (Settings::values.delay_game_render_thread_us.UsingGlobal()) {
            ui->delay_render_combo->setCurrentIndex(0);
            ui->delay_render_slider->setEnabled(false);
        } else {
            ui->delay_render_combo->setCurrentIndex(1);
            ui->delay_render_slider->setEnabled(true);
        }
    } else {
        ui->graphics_api_combo->setCurrentIndex(
            static_cast<int>(Settings::values.graphics_api.GetValue()));
        ui->physical_device_combo->setCurrentIndex(
            static_cast<int>(Settings::values.physical_device.GetValue()));
        ui->texture_sampling_combobox->setCurrentIndex(
            static_cast<int>(Settings::values.texture_sampling.GetValue()));
    }

    ui->toggle_hw_shader->setChecked(Settings::values.use_hw_shader.GetValue());
    ui->toggle_accurate_mul->setChecked(Settings::values.shaders_accurate_mul.GetValue());
    const auto launcher_gs = ui->use_quaternion_gs->property("launcherOverride");
    ui->use_quaternion_gs->setChecked(launcher_gs.isValid()
                                         ? launcher_gs.toBool()
                                         : Settings::values.use_quaternion_gs.GetValue());
    ui->use_shared_vram->setChecked(Settings::values.use_shared_vram.GetValue());
    ui->toggle_disk_shader_cache->setChecked(Settings::values.use_disk_shader_cache.GetValue());
    ui->toggle_vsync->setChecked(Settings::values.use_vsync.GetValue());
    ui->toggle_limit_frames_ahead_of_gpu->setChecked(
        Settings::values.use_limit_frames_ahead_of_gpu.GetValue());
    ui->toggle_skip_duplicate_frames->setChecked(
        Settings::values.use_skip_duplicate_frames.GetValue());
    ui->spirv_shader_gen->setChecked(Settings::values.spirv_shader_gen.GetValue());
    ui->disable_spirv_optimizer->setChecked(Settings::values.disable_spirv_optimizer.GetValue());
    ui->toggle_async_shaders->setChecked(Settings::values.async_shader_compilation.GetValue());
    ui->toggle_async_present->setChecked(Settings::values.async_presentation.GetValue());

    if (Settings::IsConfiguringGlobal()) {
        ui->toggle_shader_jit->setChecked(Settings::values.use_shader_jit.GetValue());
        ui->toggle_display_refresh_rate_detection->setChecked(
            Settings::values.use_display_refresh_rate_detection.GetValue());
    }
    ui->simulate_3ds_gpu_timings->setChecked(Settings::values.simulate_3ds_gpu_timings.GetValue());
}

void ConfigureGraphics::ApplyConfiguration() {
#ifdef ENABLE_QT_RF_SCREEN_FILTERS
    screen_filters->ApplyConfiguration();
#endif
    ConfigurationShared::ApplyPerGameSetting(&Settings::values.graphics_api,
                                             ui->graphics_api_combo);
    ConfigurationShared::ApplyPerGameSetting(&Settings::values.physical_device,
                                             ui->physical_device_combo);
    ConfigurationShared::ApplyPerGameSetting(&Settings::values.async_shader_compilation,
                                             ui->toggle_async_shaders, async_shader_compilation);
#if defined(__linux__) && defined(ENABLE_VULKAN)
    if (!ui->stand_in_group->isHidden() && ui->stand_in_shaders->isEnabled()) {
        ConfigurationShared::ApplyPerGameSetting(&Settings::values.stand_in_shaders,
                                                 ui->stand_in_shaders);
    }
#ifdef CITRA_SHARED_VRAM
    if (!ui->use_shared_vram->isHidden() && ui->use_shared_vram->isEnabled()) {
        ConfigurationShared::ApplyPerGameSetting(&Settings::values.use_shared_vram,
                                                 ui->use_shared_vram, use_shared_vram);
    }
#endif
#endif
    ConfigurationShared::ApplyPerGameSetting(&Settings::values.async_presentation,
                                             ui->toggle_async_present, async_presentation);
    ConfigurationShared::ApplyPerGameSetting(&Settings::values.spirv_shader_gen,
                                             ui->spirv_shader_gen, spirv_shader_gen);
    ConfigurationShared::ApplyPerGameSetting(&Settings::values.disable_spirv_optimizer,
                                             ui->disable_spirv_optimizer, disable_spirv_optimizer);
    ConfigurationShared::ApplyPerGameSetting(&Settings::values.use_hw_shader, ui->toggle_hw_shader,
                                             use_hw_shader);
    ConfigurationShared::ApplyPerGameSetting(&Settings::values.shaders_accurate_mul,
                                             ui->toggle_accurate_mul, shaders_accurate_mul);
    if (ui->use_quaternion_gs->isEnabled()) {
        ConfigurationShared::ApplyPerGameSetting(&Settings::values.use_quaternion_gs,
                                                 ui->use_quaternion_gs, use_quaternion_gs);
    }
    ConfigurationShared::ApplyPerGameSetting(&Settings::values.texture_sampling,
                                             ui->texture_sampling_combobox);
    ConfigurationShared::ApplyPerGameSetting(&Settings::values.use_disk_shader_cache,
                                             ui->toggle_disk_shader_cache, use_disk_shader_cache);
    ConfigurationShared::ApplyPerGameSetting(&Settings::values.use_vsync, ui->toggle_vsync,
                                             use_vsync);
    ConfigurationShared::ApplyPerGameSetting(&Settings::values.use_skip_duplicate_frames,
                                             ui->toggle_skip_duplicate_frames,
                                             use_skip_duplicate_frames);
    ConfigurationShared::ApplyPerGameSetting(&Settings::values.use_limit_frames_ahead_of_gpu,
                                             ui->toggle_limit_frames_ahead_of_gpu,
                                             use_limit_frames_ahead_of_gpu);
    ConfigurationShared::ApplyPerGameSetting(
        &Settings::values.delay_game_render_thread_us, ui->delay_render_combo,
        [this](s32) { return ui->delay_render_slider->value(); });
    ConfigurationShared::ApplyPerGameSetting(&Settings::values.simulate_3ds_gpu_timings,
                                             ui->simulate_3ds_gpu_timings,
                                             simulate_3ds_gpu_timings);

    if (Settings::IsConfiguringGlobal()) {
        Settings::values.use_shader_jit = ui->toggle_shader_jit->isChecked();
        Settings::values.use_display_refresh_rate_detection =
            ui->toggle_display_refresh_rate_detection->isChecked();
    }
}

void ConfigureGraphics::RetranslateUI() {
    ui->retranslateUi(this);
}

void ConfigureGraphics::SetupPerGameUI() {
    // Block the global settings if a game is currently running that overrides them
    if (Settings::IsConfiguringGlobal()) {
        ui->graphics_api_group->setEnabled(Settings::values.graphics_api.UsingGlobal());
        ui->toggle_hw_shader->setEnabled(Settings::values.use_hw_shader.UsingGlobal());
        ui->toggle_accurate_mul->setEnabled(Settings::values.shaders_accurate_mul.UsingGlobal());
        ui->toggle_disk_shader_cache->setEnabled(
            Settings::values.use_disk_shader_cache.UsingGlobal());
        ui->toggle_vsync->setEnabled(ui->toggle_vsync->isEnabled() &&
                                     Settings::values.use_vsync.UsingGlobal());
        ui->toggle_skip_duplicate_frames->setEnabled(
            ui->toggle_skip_duplicate_frames->isEnabled() &&
            Settings::values.use_skip_duplicate_frames.UsingGlobal());
        ui->toggle_limit_frames_ahead_of_gpu->setEnabled(
            ui->toggle_limit_frames_ahead_of_gpu->isEnabled() &&
            Settings::values.use_limit_frames_ahead_of_gpu.UsingGlobal());
        ui->toggle_async_shaders->setEnabled(
            Settings::values.async_shader_compilation.UsingGlobal());
        ui->widget_texture_sampling->setEnabled(Settings::values.texture_sampling.UsingGlobal());
        ui->toggle_async_present->setEnabled(Settings::values.async_presentation.UsingGlobal());
        ui->graphics_api_combo->setEnabled(Settings::values.graphics_api.UsingGlobal());
        ui->physical_device_combo->setEnabled(Settings::values.physical_device.UsingGlobal());
        ui->delay_render_combo->setEnabled(
            Settings::values.delay_game_render_thread_us.UsingGlobal());
        ui->simulate_3ds_gpu_timings->setEnabled(
            Settings::values.simulate_3ds_gpu_timings.UsingGlobal());
        return;
    }

    connect(ui->delay_render_combo, qOverload<int>(&QComboBox::activated), this, [this](int index) {
        ui->delay_render_slider->setEnabled(index == 1);
        ConfigurationShared::SetHighlight(ui->delay_render_layout, index == 1);
    });

    ui->toggle_shader_jit->setVisible(false);
    ui->toggle_display_refresh_rate_detection->setVisible(false);

#if defined(__linux__) && defined(ENABLE_VULKAN)
    ConfigurationShared::SetColoredComboBox(
        ui->stand_in_shaders, ui->stand_in_label,
        Settings::values.stand_in_shaders.GetValue(true) == Settings::StandInShaders::Off ? 0 : 1);
#ifdef CITRA_SHARED_VRAM
    ConfigurationShared::SetColoredTristate(ui->use_shared_vram, Settings::values.use_shared_vram,
                                            use_shared_vram);
#endif
#endif
    ConfigurationShared::SetColoredComboBox(
        ui->graphics_api_combo, ui->graphics_api_group,
        static_cast<u32>(Settings::values.graphics_api.GetValue(true)));

    ConfigurationShared::SetColoredComboBox(
        ui->physical_device_combo, ui->physical_device_group,
        static_cast<u32>(Settings::values.physical_device.GetValue(true)));

    ConfigurationShared::SetColoredComboBox(
        ui->texture_sampling_combobox, ui->widget_texture_sampling,
        static_cast<int>(Settings::values.texture_sampling.GetValue(true)));

    ConfigurationShared::SetColoredTristate(ui->toggle_hw_shader, Settings::values.use_hw_shader,
                                            use_hw_shader);
    ConfigurationShared::SetColoredTristate(
        ui->toggle_accurate_mul, Settings::values.shaders_accurate_mul, shaders_accurate_mul);
    ConfigurationShared::SetColoredTristate(ui->use_quaternion_gs,
                                            Settings::values.use_quaternion_gs, use_quaternion_gs);
    ConfigurationShared::SetColoredTristate(ui->toggle_disk_shader_cache,
                                            Settings::values.use_disk_shader_cache,
                                            use_disk_shader_cache);
    ConfigurationShared::SetColoredTristate(ui->toggle_vsync, Settings::values.use_vsync,
                                            use_vsync);
    ConfigurationShared::SetColoredTristate(ui->toggle_skip_duplicate_frames,
                                            Settings::values.use_skip_duplicate_frames,
                                            use_skip_duplicate_frames);
    ConfigurationShared::SetColoredTristate(ui->toggle_limit_frames_ahead_of_gpu,
                                            Settings::values.use_limit_frames_ahead_of_gpu,
                                            use_limit_frames_ahead_of_gpu);
    ConfigurationShared::SetColoredTristate(ui->toggle_async_shaders,
                                            Settings::values.async_shader_compilation,
                                            async_shader_compilation);
    ConfigurationShared::SetColoredTristate(
        ui->toggle_async_present, Settings::values.async_presentation, async_presentation);
    ConfigurationShared::SetColoredTristate(ui->spirv_shader_gen, Settings::values.spirv_shader_gen,
                                            spirv_shader_gen);
    ConfigurationShared::SetColoredTristate(ui->disable_spirv_optimizer,
                                            Settings::values.disable_spirv_optimizer,
                                            disable_spirv_optimizer);
    ConfigurationShared::SetColoredTristate(ui->simulate_3ds_gpu_timings,
                                            Settings::values.simulate_3ds_gpu_timings,
                                            simulate_3ds_gpu_timings);
}

void ConfigureGraphics::SetPhysicalDeviceComboVisibility(int index) {
    Settings::GraphicsAPI effective_api{};

    // When configuring per-game the physical device combo should be
    // shown either when the global api is used and that is Vulkan or
    // Vulkan is set as the per-game api.
    if (!Settings::IsConfiguringGlobal()) {
        const bool using_global = index == 0;
        if (using_global) {
            effective_api = Settings::values.graphics_api.GetValue(true);
        } else {
            effective_api =
                static_cast<Settings::GraphicsAPI>(index - ConfigurationShared::USE_GLOBAL_OFFSET);
        }
    } else {
        effective_api = static_cast<Settings::GraphicsAPI>(index);
    }

    // Resolve the pending choice, including an inherited API absent from this build.
    effective_api = Settings::ResolveGraphicsAPI(effective_api);
    emit VulkanChanged(effective_api == Settings::GraphicsAPI::Vulkan);
    const bool is_software = effective_api == Settings::GraphicsAPI::Software;
    ui->hw_renderer_group->setEnabled(!is_software);
    ui->toggle_disk_shader_cache->setEnabled(!is_software && ui->toggle_hw_shader->isChecked());

    ui->physical_device_group->setVisible(effective_api == Settings::GraphicsAPI::Vulkan);
    ui->spirv_shader_gen->setVisible(effective_api == Settings::GraphicsAPI::Vulkan);
#if defined(__linux__) && defined(ENABLE_VULKAN)
    ui->use_quaternion_gs->setVisible(effective_api == Settings::GraphicsAPI::Vulkan);
#ifdef CITRA_SHARED_VRAM
    ui->use_shared_vram->setVisible(effective_api == Settings::GraphicsAPI::Vulkan);
#endif
    ui->stand_in_group->setVisible(effective_api == Settings::GraphicsAPI::Vulkan);
#endif
#ifdef ENABLE_QT_RF_SCREEN_FILTERS
    screen_filters->setVisible(effective_api == Settings::GraphicsAPI::Vulkan);
#endif
    ui->disable_spirv_optimizer->setVisible(effective_api == Settings::GraphicsAPI::Vulkan);
    ui->opengl_renderer_group->setVisible(effective_api == Settings::GraphicsAPI::OpenGL);
}
