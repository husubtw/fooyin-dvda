#pragma once

#include <gui/plugins/pluginsettingsprovider.h>

#include <QDialog>
#include <QPointer>

#include <memory>
#include <vector>

class QWidget;

namespace Fooyin {
class SettingsManager;

namespace Dvda {
class DvdaSettingsWidget;

using TrackedDialogs = std::vector<QPointer<QDialog>>;

class DvdaPluginConfigDialog : public QDialog
{
    Q_OBJECT

public:
    explicit DvdaPluginConfigDialog(SettingsManager* settings, QWidget* parent = nullptr);

    void accept() override;

private:
    DvdaSettingsWidget* m_widget;
};

class DvdaPluginConfig : public PluginSettingsProvider
{
public:
    DvdaPluginConfig(SettingsManager* settings, std::shared_ptr<TrackedDialogs> trackedDialogs);

protected:
    [[nodiscard]] QDialog* createSettings(QWidget* parent) override;

private:
    SettingsManager* m_settings;
    std::shared_ptr<TrackedDialogs> m_trackedDialogs;
};
} // namespace Dvda
} // namespace Fooyin
