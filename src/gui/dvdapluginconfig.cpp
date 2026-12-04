#include "gui/dvdapluginconfig.h"

#include "gui/dvdasettingswidget.h"

#include <QDialogButtonBox>
#include <QPushButton>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace Fooyin::Dvda {
DvdaPluginConfigDialog::DvdaPluginConfigDialog(SettingsManager* settings, QWidget* parent)
    : QDialog{parent}
    , m_widget{new DvdaSettingsWidget(settings, this)}
{
    setWindowTitle(tr("DVD-Audio Settings"));
    setModal(true);

    auto* buttons
        = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel | QDialogButtonBox::Reset, this);
    QObject::connect(buttons, &QDialogButtonBox::accepted, this, &DvdaPluginConfigDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, this, &DvdaPluginConfigDialog::reject);
    QObject::connect(buttons->button(QDialogButtonBox::Reset), &QAbstractButton::clicked, this,
                     [this] { m_widget->loadDefaults(); });

    auto* layout = new QVBoxLayout(this);
    layout->setSizeConstraint(QLayout::SetFixedSize);
    layout->addWidget(m_widget);
    layout->addWidget(buttons);
}

void DvdaPluginConfigDialog::accept()
{
    m_widget->apply();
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
