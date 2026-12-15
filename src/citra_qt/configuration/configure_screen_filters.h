// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <QGroupBox>
#include "citra_qt/configuration/configuration_shared.h"

class QLabel;
class QSpinBox;

class ConfigureScreenFilters final : public QGroupBox {
    Q_OBJECT

public:
    explicit ConfigureScreenFilters(QWidget* parent);
    void SetConfiguration();
    void ApplyConfiguration();

private:
    void UpdateAvailability();

    QLabel* preset_label;
    QLabel* mode_label;
    QLabel* sharpness_label;
    QComboBox* preset;
    QComboBox* upscaling;
    QSpinBox* sharpness;
    QCheckBox* bottom;
    QCheckBox* supersampling;
    QCheckBox* dynamic_resolution;
    ConfigurationShared::CheckState bottom_state{};
    ConfigurationShared::CheckState supersampling_state{};
    ConfigurationShared::CheckState dynamic_resolution_state{};
};
