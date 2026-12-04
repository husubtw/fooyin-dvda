#pragma once

#include <utils/settings/settingspage.h>

namespace Fooyin {
class SettingsManager;

namespace Dvda {
class DvdaSettingsWidget;

class DvdaSettingsPageWidget : public SettingsPageWidget
{
    Q_OBJECT

public:
    explicit DvdaSettingsPageWidget(SettingsManager* settings);

    void load() override;
    void apply() override;
    void reset() override;

private:
    DvdaSettingsWidget* m_widget;
};

class DvdaSettingsPage : public SettingsPage
{
    Q_OBJECT

public:
    explicit DvdaSettingsPage(SettingsManager* settings, QObject* parent = nullptr);
};
} // namespace Dvda
} // namespace Fooyin
