#pragma once

#include "gui/dvdapluginconfig.h"

#include <core/engine/inputplugin.h>
#include <core/plugins/coreplugin.h>
#include <core/plugins/plugin.h>
#include <gui/plugins/pluginconfigguiplugin.h>

#include <QObject>

#include <memory>

namespace Fooyin {
class SettingsManager;

namespace Dvda {
// Fooyin's plugin model requires QObject + the interface set below (identical to upstream fooyin plugins such as
// OpenMptPlugin); the Fooyin interfaces are abstract and only QObject carries state.
class DvdaPlugin final : public QObject, // NOLINT(misc-multiple-inheritance)
                         public Plugin,
                         public CorePlugin,
                         public InputPlugin,
                         public PluginConfigGuiPlugin
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID FOOYIN_PLUGIN_IID FILE "dvda.json")
    Q_INTERFACES(Fooyin::Plugin Fooyin::CorePlugin Fooyin::InputPlugin Fooyin::PluginConfigGuiPlugin)

public:
    DvdaPlugin();
    ~DvdaPlugin() override = default;

    void initialise(const CorePluginContext& context) override;
    void shutdown() override;

    [[nodiscard]] QString inputName() const override;
    [[nodiscard]] InputCreator inputCreator() const override;
    [[nodiscard]] std::unique_ptr<PluginSettingsProvider> settingsProvider() const override;

private:
    SettingsManager* m_settings{nullptr};
    std::shared_ptr<TrackedDialogs> m_trackedDialogs;
};
} // namespace Dvda
} // namespace Fooyin
