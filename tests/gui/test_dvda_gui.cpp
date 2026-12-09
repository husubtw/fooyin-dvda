#include "gui/dvdaplugin.h"
#include "gui/dvdapluginconfig.h"
#include "gui/dvdasettingspage.h"
#include "gui/dvdasettingswidget.h"
#include "plugin/dvdasettings.h"

#include <utils/settings/settingsmanager.h>

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QLayout>
#include <QPointer>
#include <QPushButton>
#include <QStandardPaths>
#include <QtGlobal>

#include <gtest/gtest.h>

#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>
#include <type_traits>
#include <unistd.h>
#include <utility>

using namespace Qt::StringLiterals;

namespace {

using namespace Fooyin;
using namespace Fooyin::Dvda;

template <typename T, size_t... Idx>
constexpr bool canConstructWithNullptrsImpl(std::index_sequence<Idx...> /*seq*/)
{
    return std::is_constructible_v<T, decltype((void)Idx, nullptr)...>;
}

template <typename T, size_t... Idx>
T constructWithNullptrsImpl(std::index_sequence<Idx...> /*seq*/)
{
    return T{((void)Idx, nullptr)...};
}

template <typename T, size_t N = 0>
T makeNullConstructedContext()
{
    if constexpr(canConstructWithNullptrsImpl<T>(std::make_index_sequence<N>{})) {
        return constructWithNullptrsImpl<T>(std::make_index_sequence<N>{});
    }
    else {
        static_assert(N < 24, "Unsupported Fooyin plugin context constructor arity");
        return makeNullConstructedContext<T, N + 1>();
    }
}

void ensureQApplication()
{
    if(QCoreApplication::instance() != nullptr) {
        return;
    }
    if(qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
    }
    QStandardPaths::setTestModeEnabled(true);
    static int argc                                 = 1;
    static char arg0[]                              = "dvda_gui_tests";
    static char* argv[]                             = {arg0, nullptr};
    static const std::unique_ptr<QApplication> qapp = std::make_unique<QApplication>(argc, argv);
    (void)qapp;
}

class DvdaGuiTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ensureQApplication();

        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        m_tempDir
            = std::filesystem::temp_directory_path()
            / ("dvda_gui_test_" + std::to_string(::getpid()) + "_" + info->test_suite_name() + "_" + info->name());
        std::error_code ec;
        std::filesystem::remove_all(m_tempDir, ec);
        std::filesystem::create_directories(m_tempDir);

        const QString settingsIni = QString::fromStdString((m_tempDir / "fooyin_gui_test.conf").string());
        m_settings                = std::make_unique<SettingsManager>(settingsIni);
        registerSettings(m_settings.get(), m_settings.get());
    }

    void TearDown() override
    {
        unregisterSettings(m_settings.get(), m_settings.get());
        applyTraceSetting(false);
        m_settings.reset();
        std::error_code ec;
        std::filesystem::remove_all(m_tempDir, ec);
    }

    std::filesystem::path m_tempDir;
    std::unique_ptr<SettingsManager> m_settings;
};

TEST_F(DvdaGuiTest, SettingsWidgetLoadApplyLoadDefaultsAndReset)
{
    using namespace Settings::Dvda;

    m_settings->set<PreferableMode>(2);
    m_settings->set<NoDownmixes>(true);
    m_settings->set<NoShortTracks>(true);
    m_settings->set<NoUntaggedTracks>(false);
    m_settings->set<StoreTagsWithIso>(true);
    m_settings->set<Trace>(true);

    DvdaSettingsWidget widget(m_settings.get());
    auto* modeCombo = widget.findChild<QComboBox*>();
    ASSERT_NE(modeCombo, nullptr);
    const auto checkboxes = widget.findChildren<QCheckBox*>();
    ASSERT_EQ(checkboxes.size(), 5);

    EXPECT_EQ(modeCombo->currentData().toInt(), 2);
    EXPECT_TRUE(checkboxes[0]->isChecked());
    EXPECT_TRUE(checkboxes[1]->isChecked());
    EXPECT_FALSE(checkboxes[2]->isChecked());
    EXPECT_TRUE(checkboxes[3]->isChecked());
    EXPECT_TRUE(checkboxes[4]->isChecked());

    // loadDefaults() updates UI controls only, leaving SettingsManager unchanged until apply().
    widget.loadDefaults();
    EXPECT_EQ(modeCombo->currentData().toInt(), 0);
    for(const QCheckBox* box : checkboxes) {
        EXPECT_FALSE(box->isChecked());
    }
    EXPECT_EQ(m_settings->value<PreferableMode>(), 2);
    EXPECT_TRUE(m_settings->value<NoDownmixes>());

    // Modify UI controls and apply() -> SettingsManager persists changes.
    modeCombo->setCurrentIndex(modeCombo->findData(1));
    checkboxes[2]->setChecked(true); // NoUntaggedTracks
    widget.apply();
    EXPECT_EQ(m_settings->value<PreferableMode>(), 1);
    EXPECT_FALSE(m_settings->value<NoDownmixes>());
    EXPECT_FALSE(m_settings->value<NoShortTracks>());
    EXPECT_TRUE(m_settings->value<NoUntaggedTracks>());
    EXPECT_FALSE(m_settings->value<StoreTagsWithIso>());
    EXPECT_FALSE(m_settings->value<Trace>());

    // reset() resets SettingsManager keys to defaults and reloads UI.
    widget.reset();
    EXPECT_EQ(m_settings->value<PreferableMode>(), 0);
    EXPECT_FALSE(m_settings->value<NoUntaggedTracks>());
    EXPECT_EQ(modeCombo->currentData().toInt(), 0);
    EXPECT_FALSE(checkboxes[2]->isChecked());
}

TEST_F(DvdaGuiTest, SettingsPageMetadataAndLifecycle)
{
    using namespace Settings::Dvda;

    DvdaSettingsPage page(m_settings.get());
    EXPECT_EQ(page.id(), Id{"Fooyin.Page.Plugins.Dvda"});
    EXPECT_EQ(page.name(), u"DVD-Audio"_s);
    EXPECT_EQ(page.category(), QStringList{u"Plugins"_s});

    QWidget* pageWidget = page.widget();
    ASSERT_NE(pageWidget, nullptr);
    auto* modeCombo = pageWidget->findChild<QComboBox*>();
    ASSERT_NE(modeCombo, nullptr);

    modeCombo->setCurrentIndex(modeCombo->findData(2));
    page.apply();
    EXPECT_EQ(m_settings->value<PreferableMode>(), 2);

    page.reset();
    EXPECT_EQ(m_settings->value<PreferableMode>(), 0);
    EXPECT_EQ(modeCombo->currentData().toInt(), 0);

    page.finish();
}

TEST_F(DvdaGuiTest, ConfigDialogResizableResetCancelAndAccept)
{
    using namespace Settings::Dvda;

    m_settings->set<PreferableMode>(2);
    m_settings->set<StoreTagsWithIso>(true);

    DvdaPluginConfigDialog dialog(m_settings.get());
    ASSERT_NE(dialog.layout(), nullptr);
    EXPECT_NE(dialog.layout()->sizeConstraint(), QLayout::SetFixedSize);

    auto* buttons = dialog.findChild<QDialogButtonBox*>();
    ASSERT_NE(buttons, nullptr);
    auto* resetBtn = buttons->button(QDialogButtonBox::Reset);
    ASSERT_NE(resetBtn, nullptr);

    // Clicking Reset resets UI controls without mutating SettingsManager when dialog is rejected.
    resetBtn->click();
    dialog.reject();
    EXPECT_EQ(m_settings->value<PreferableMode>(), 2);
    EXPECT_TRUE(m_settings->value<StoreTagsWithIso>());

    // Clicking Reset followed by accept() persists defaults.
    resetBtn->click();
    dialog.accept();
    EXPECT_EQ(m_settings->value<PreferableMode>(), 0);
    EXPECT_FALSE(m_settings->value<StoreTagsWithIso>());
}

TEST_F(DvdaGuiTest, PluginInitialiseInputCreatorAndShutdownTrackedDialogs)
{
    const QString pluginIni = QString::fromStdString((m_tempDir / "plugin_init_test.conf").string());
    SettingsManager pluginSettings(pluginIni);

    DvdaPlugin plugin;

    auto coreCtx            = makeNullConstructedContext<CorePluginContext>();
    coreCtx.settingsManager = &pluginSettings;
    plugin.initialise(coreCtx);

    const auto guiCtx = makeNullConstructedContext<GuiPluginContext>();
    plugin.initialise(guiCtx);

    EXPECT_EQ(pluginSettings.value<Settings::Dvda::PreferableMode>(), 0);
    EXPECT_FALSE(pluginSettings.value<Settings::Dvda::NoDownmixes>());
    EXPECT_EQ(plugin.inputName(), u"DVD-Audio"_s);
    const InputCreator creator = plugin.inputCreator();
    EXPECT_EQ(creator.priority, 50);
    ASSERT_TRUE(static_cast<bool>(creator.reader));
    ASSERT_TRUE(static_cast<bool>(creator.decoder));
    EXPECT_NE(creator.reader(), nullptr);
    EXPECT_NE(creator.decoder(), nullptr);

    // Open a tracked settings dialog via PluginSettingsProvider and verify shutdown() cleanly tears it down
    // without leaving a live dialog or double-freeing under Qt::WA_DeleteOnClose.
    auto provider = plugin.settingsProvider();
    ASSERT_NE(provider, nullptr);
    provider->showSettings(nullptr);

    QPointer<DvdaPluginConfigDialog> liveDialog;
    for(QWidget* topLevel : QApplication::topLevelWidgets()) {
        if(auto* dlg = qobject_cast<DvdaPluginConfigDialog*>(topLevel)) {
            liveDialog = dlg;
            break;
        }
    }
    ASSERT_FALSE(liveDialog.isNull());
    EXPECT_TRUE(liveDialog->testAttribute(Qt::WA_DeleteOnClose));

    plugin.shutdown();
    QCoreApplication::processEvents();
    EXPECT_TRUE(liveDialog.isNull());
}

} // namespace
