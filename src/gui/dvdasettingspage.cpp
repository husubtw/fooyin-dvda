#include "gui/dvdasettingspage.h"

#include "gui/dvdasettingswidget.h"

#include <utils/settings/settingsmanager.h>

#include <QVBoxLayout>

namespace Fooyin::Dvda {
DvdaSettingsPageWidget::DvdaSettingsPageWidget(SettingsManager* settings)
    : m_widget{new DvdaSettingsWidget(settings, this)}
{
    auto* layout = new QVBoxLayout(this);
    layout->addWidget(m_widget);
}

void DvdaSettingsPageWidget::load()
{
    m_widget->load();
}

void DvdaSettingsPageWidget::apply()
{
    m_widget->apply();
}

void DvdaSettingsPageWidget::reset()
{
    m_widget->reset();
}

DvdaSettingsPage::DvdaSettingsPage(SettingsManager* settings, QObject* parent)
    : SettingsPage{settings ? settings->settingsDialog() : nullptr, parent}
{
    setId("Fooyin.Page.Plugins.Dvda");
    setName(tr("DVD-Audio"));
    setCategory({tr("Plugins")});
    setWidgetCreator([settings] { return new DvdaSettingsPageWidget(settings); });
}
} // namespace Fooyin::Dvda
