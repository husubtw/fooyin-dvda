#include "gui/dvdasettingswidget.h"

#include "plugin/dvdasettings.h"

#include <utils/settings/settingsmanager.h>

#include <QCheckBox>
#include <QComboBox>
#include <QGridLayout>
#include <QGroupBox>
#include <QLabel>
#include <QVBoxLayout>

using namespace Qt::StringLiterals;

namespace Fooyin::Dvda {
DvdaSettingsWidget::DvdaSettingsWidget(SettingsManager* settings, QWidget* parent)
    : QWidget{parent}
    , m_settings{settings}
    , m_preferableMode{new QComboBox(this)}
    , m_noDownmixes{new QCheckBox(tr("Do not load stereo downmixes"), this)}
    , m_noShortTracks{new QCheckBox(tr("Do not load short tracks"), this)}
    , m_noUntaggedTracks{new QCheckBox(tr("Do not load untagged tracks"), this)}
    , m_storeTagsWithIso{new QCheckBox(tr("Store tags with ISO"), this)}
    , m_trace{new QCheckBox(tr("Trace"), this)}
{
    m_preferableMode->addItem(tr("None"), 0);
    m_preferableMode->addItem(tr("Stereo"), 1);
    m_preferableMode->addItem(tr("Multichannel"), 2);

    auto* inputGroup  = new QGroupBox(tr("Input"), this);
    auto* inputLayout = new QGridLayout(inputGroup);

    auto* modeLabel = new QLabel(tr("Preferable Mode") + ":"_L1, inputGroup);

    int row{0};
    inputLayout->addWidget(modeLabel, row, 0);
    inputLayout->addWidget(m_preferableMode, row++, 1);
    inputLayout->addWidget(m_noDownmixes, row++, 0, 1, 2);
    inputLayout->addWidget(m_noShortTracks, row++, 0, 1, 2);
    inputLayout->addWidget(m_noUntaggedTracks, row++, 0, 1, 2);
    inputLayout->addWidget(m_storeTagsWithIso, row++, 0, 1, 2);
    inputLayout->setColumnStretch(1, 1);

    auto* otherGroup  = new QGroupBox(tr("Other"), this);
    auto* otherLayout = new QVBoxLayout(otherGroup);
    otherLayout->addWidget(m_trace);

    auto* reloadNote = new QLabel(
        tr("Note: Track filtering changes apply when albums are newly opened or reloaded (existing playlists are not "
           "rescanned automatically)."),
        this);
    reloadNote->setWordWrap(true);

    auto* mainLayout = new QVBoxLayout(this);
    mainLayout->setContentsMargins(0, 0, 0, 0);
    mainLayout->addWidget(inputGroup);
    mainLayout->addWidget(otherGroup);
    mainLayout->addWidget(reloadNote);
    mainLayout->addStretch();

    load();
}

void DvdaSettingsWidget::load()
{
    if(!m_settings) {
        return;
    }

    using namespace Settings::Dvda;

    const int modeIndex = m_preferableMode->findData(m_settings->value<PreferableMode>());
    m_preferableMode->setCurrentIndex(modeIndex >= 0 ? modeIndex : 0);
    m_noDownmixes->setChecked(m_settings->value<NoDownmixes>());
    m_noShortTracks->setChecked(m_settings->value<NoShortTracks>());
    m_noUntaggedTracks->setChecked(m_settings->value<NoUntaggedTracks>());
    m_storeTagsWithIso->setChecked(m_settings->value<StoreTagsWithIso>());
    m_trace->setChecked(m_settings->value<Trace>());
}

void DvdaSettingsWidget::loadDefaults()
{
    m_preferableMode->setCurrentIndex(0);
    m_noDownmixes->setChecked(false);
    m_noShortTracks->setChecked(false);
    m_noUntaggedTracks->setChecked(false);
    m_storeTagsWithIso->setChecked(false);
    m_trace->setChecked(false);
}

void DvdaSettingsWidget::apply()
{
    if(!m_settings) {
        return;
    }

    using namespace Settings::Dvda;

    m_settings->set<PreferableMode>(m_preferableMode->currentData().toInt());
    m_settings->set<NoDownmixes>(m_noDownmixes->isChecked());
    m_settings->set<NoShortTracks>(m_noShortTracks->isChecked());
    m_settings->set<NoUntaggedTracks>(m_noUntaggedTracks->isChecked());
    m_settings->set<StoreTagsWithIso>(m_storeTagsWithIso->isChecked());
    m_settings->set<Trace>(m_trace->isChecked());
}

void DvdaSettingsWidget::reset()
{
    resetSettings(m_settings);
    load();
}
} // namespace Fooyin::Dvda
