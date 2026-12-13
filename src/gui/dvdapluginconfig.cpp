#include "gui/dvdapluginconfig.h"

#include "plugin/dvdasettings.h"

#include <utils/settings/settingsmanager.h>

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QGridLayout>
#include <QGroupBox>
#include <QLabel>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

using namespace Qt::StringLiterals;

namespace Fooyin::Dvda {
DvdaPluginConfigDialog::DvdaPluginConfigDialog(SettingsManager* settings, QWidget* parent)
    : QDialog{parent}
    , m_settings{settings}
    , m_preferableMode{new QComboBox(this)}
    , m_noDownmixes{new QCheckBox(tr("Do not load stereo downmixes"), this)}
    , m_noShortTracks{new QCheckBox(tr("Do not load short tracks"), this)}
    , m_noUntaggedTracks{new QCheckBox(tr("Do not load untagged tracks"), this)}
    , m_storeTagsWithIso{new QCheckBox(tr("Store tags with ISO"), this)}
    , m_trace{new QCheckBox(tr("Trace"), this)}
{
    setWindowTitle(tr("DVD-Audio Settings"));
    setMinimumWidth(440);

    m_preferableMode->addItem(tr("None"), static_cast<int>(::dvda::PreferableMode::None));
    m_preferableMode->addItem(tr("Stereo"), static_cast<int>(::dvda::PreferableMode::Stereo));
    m_preferableMode->addItem(tr("Multichannel"), static_cast<int>(::dvda::PreferableMode::Multichannel));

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

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    QObject::connect(buttons, &QDialogButtonBox::accepted, this, &DvdaPluginConfigDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, this, &DvdaPluginConfigDialog::reject);

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(inputGroup);
    layout->addWidget(otherGroup);
    layout->addWidget(reloadNote);
    layout->addStretch();
    layout->addWidget(buttons);

    load();
}

void DvdaPluginConfigDialog::load()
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

void DvdaPluginConfigDialog::accept()
{
    if(m_settings) {
        using namespace Settings::Dvda;

        m_settings->set<PreferableMode>(m_preferableMode->currentData().toInt());
        m_settings->set<NoDownmixes>(m_noDownmixes->isChecked());
        m_settings->set<NoShortTracks>(m_noShortTracks->isChecked());
        m_settings->set<NoUntaggedTracks>(m_noUntaggedTracks->isChecked());
        m_settings->set<StoreTagsWithIso>(m_storeTagsWithIso->isChecked());
        m_settings->set<Trace>(m_trace->isChecked());
    }

    done(Accepted);
}

DvdaPluginConfig::DvdaPluginConfig(SettingsManager* settings, std::shared_ptr<TrackedDialogs> trackedDialogs)
    : m_settings{settings}
    , m_trackedDialogs{std::move(trackedDialogs)}
{ }

QDialog* DvdaPluginConfig::createSettings(QWidget* parent)
{
    auto* dialog = new DvdaPluginConfigDialog(m_settings, parent);
    if(m_trackedDialogs) {
        std::erase_if(*m_trackedDialogs, [](const QPointer<QDialog>& ptr) { return ptr.isNull(); });
        m_trackedDialogs->emplace_back(dialog);
    }
    return dialog;
}
} // namespace Fooyin::Dvda
