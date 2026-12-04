#include "gui/dvdaplugin.h"

#include "gui/dvdasettingspage.h"
#include "plugin/dvdadecoder.h"
#include "plugin/dvdareader.h"
#include "plugin/dvdasettings.h"

#include <QDialog>

using namespace Qt::StringLiterals;

namespace Fooyin::Dvda {
namespace {
constexpr int kDvdaInputPriority = 50;
} // namespace

DvdaPlugin::DvdaPlugin()
    : m_trackedDialogs{std::make_shared<TrackedDialogs>()}
{ }

void DvdaPlugin::initialise(const CorePluginContext& context)
{
    m_settings = context.settingsManager;
    registerSettings(m_settings, this);
}

void DvdaPlugin::initialise(const GuiPluginContext& /*context*/)
{
    if(m_settings && !m_settingsPage) {
        m_settingsPage = new DvdaSettingsPage(m_settings, this);
    }
}

void DvdaPlugin::shutdown()
{
    unregisterSettings(m_settings, this);

    if(m_trackedDialogs) {
        for(const QPointer<QDialog>& dlg : *m_trackedDialogs) {
            if(dlg) {
                dlg->setAttribute(Qt::WA_DeleteOnClose, false);
                dlg->close();
                delete dlg.data();
            }
        }
        m_trackedDialogs->clear();
    }

    if(m_settingsPage) {
        m_settingsPage->finish();
    }
}

QString DvdaPlugin::inputName() const
{
    return u"DVD-Audio"_s;
}

InputCreator DvdaPlugin::inputCreator() const
{
    SettingsManager* settings = m_settings;

    InputCreator creator;
    creator.priority = kDvdaInputPriority;
    creator.decoder  = [settings] {
        return std::make_unique<DvdaDecoder>(settings);
    };
    creator.reader = [settings] {
        return std::make_unique<DvdaReader>(settings);
    };
    return creator;
}

std::unique_ptr<PluginSettingsProvider> DvdaPlugin::settingsProvider() const
{
    return std::make_unique<DvdaPluginConfig>(m_settings, m_trackedDialogs);
}
} // namespace Fooyin::Dvda
