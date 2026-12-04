#pragma once

#include <QWidget>

class QCheckBox;
class QComboBox;

namespace Fooyin {
class SettingsManager;

namespace Dvda {
class DvdaSettingsWidget : public QWidget
{
    Q_OBJECT

public:
    explicit DvdaSettingsWidget(SettingsManager* settings, QWidget* parent = nullptr);

    void load();
    void loadDefaults();
    void apply();
    void reset();

private:
    SettingsManager* m_settings;

    QComboBox* m_preferableMode;
    QCheckBox* m_noDownmixes;
    QCheckBox* m_noShortTracks;
    QCheckBox* m_noUntaggedTracks;
    QCheckBox* m_storeTagsWithIso;
    QCheckBox* m_trace;
};
} // namespace Dvda
} // namespace Fooyin
