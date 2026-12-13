#include "gui/dvdaplugin.h"
#include "gui/dvdapluginconfig.h"
#include "plugin/dvdasettings.h"

#include <gui/plugins/guiplugin.h>
#include <utils/settings/settingsmanager.h>

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QGroupBox>
#include <QLabel>
#include <QLayout>
#include <QMargins>
#include <QPointer>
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
#include <vector>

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

std::vector<DvdaPluginConfigDialog*> findTopLevelConfigDialogs()
{
    std::vector<DvdaPluginConfigDialog*> dialogs;
    for(QWidget* topLevel : QApplication::topLevelWidgets()) {
        if(auto* dlg = qobject_cast<DvdaPluginConfigDialog*>(topLevel)) {
            dialogs.push_back(dlg);
        }
    }
    return dialogs;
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

TEST_F(DvdaGuiTest, ConfigDialogControlsLayoutAndButtons)
{
    const DvdaPluginConfigDialog dialog(m_settings.get());

    EXPECT_EQ(dialog.windowTitle(), u"DVD-Audio Settings"_s);
    EXPECT_FALSE(dialog.isModal());
    EXPECT_EQ(dialog.minimumWidth(), 440);

    ASSERT_NE(dialog.layout(), nullptr);
    EXPECT_NE(dialog.layout()->sizeConstraint(), QLayout::SetFixedSize);
    const QMargins margins = dialog.layout()->contentsMargins();
    EXPECT_GT(margins.left(), 0);
    EXPECT_GT(margins.top(), 0);
    EXPECT_GT(margins.right(), 0);
    EXPECT_GT(margins.bottom(), 0);

    const auto groups = dialog.findChildren<QGroupBox*>();
    ASSERT_EQ(groups.size(), 2);
    EXPECT_EQ(groups[0]->title(), u"Input"_s);
    EXPECT_EQ(groups[1]->title(), u"Other"_s);

    auto* modeCombo = dialog.findChild<QComboBox*>();
    ASSERT_NE(modeCombo, nullptr);
    ASSERT_EQ(modeCombo->count(), 3);
    EXPECT_EQ(modeCombo->itemText(0), u"None"_s);
    EXPECT_EQ(modeCombo->itemData(0).toInt(), 0);
    EXPECT_EQ(modeCombo->itemText(1), u"Stereo"_s);
    EXPECT_EQ(modeCombo->itemData(1).toInt(), 1);
    EXPECT_EQ(modeCombo->itemText(2), u"Multichannel"_s);
    EXPECT_EQ(modeCombo->itemData(2).toInt(), 2);

    const auto checkboxes = dialog.findChildren<QCheckBox*>();
    ASSERT_EQ(checkboxes.size(), 5);
    EXPECT_EQ(checkboxes[0]->text(), u"Do not load stereo downmixes"_s);
    EXPECT_EQ(checkboxes[1]->text(), u"Do not load short tracks"_s);
    EXPECT_EQ(checkboxes[2]->text(), u"Do not load untagged tracks"_s);
    EXPECT_EQ(checkboxes[3]->text(), u"Store tags with ISO"_s);
    EXPECT_EQ(checkboxes[4]->text(), u"Trace"_s);

    const auto labels = dialog.findChildren<QLabel*>();
    bool foundModeLabel{false};
    bool foundReloadNote{false};
    const QString expectedNote
        = u"Note: Track filtering changes apply when albums are newly opened or reloaded (existing playlists are not "
          u"rescanned automatically)."_s;
    for(const QLabel* label : labels) {
        if(label->text() == u"Preferable Mode:"_s) {
            foundModeLabel = true;
        }
        if(label->text() == expectedNote) {
            foundReloadNote = true;
            EXPECT_TRUE(label->wordWrap());
        }
    }
    EXPECT_TRUE(foundModeLabel);
    EXPECT_TRUE(foundReloadNote);

    auto* buttons = dialog.findChild<QDialogButtonBox*>();
    ASSERT_NE(buttons, nullptr);
    EXPECT_NE(buttons->button(QDialogButtonBox::Ok), nullptr);
    EXPECT_NE(buttons->button(QDialogButtonBox::Cancel), nullptr);
    EXPECT_EQ(buttons->button(QDialogButtonBox::Reset), nullptr);
}

TEST_F(DvdaGuiTest, ConfigDialogLoadRejectAndAcceptPersistence)
{
    using namespace Settings::Dvda;

    m_settings->set<PreferableMode>(2);
    m_settings->set<NoDownmixes>(true);
    m_settings->set<NoShortTracks>(true);
    m_settings->set<NoUntaggedTracks>(false);
    m_settings->set<StoreTagsWithIso>(true);
    m_settings->set<Trace>(false);

    DvdaPluginConfigDialog dialog(m_settings.get());
    auto* modeCombo = dialog.findChild<QComboBox*>();
    ASSERT_NE(modeCombo, nullptr);
    const auto checkboxes = dialog.findChildren<QCheckBox*>();
    ASSERT_EQ(checkboxes.size(), 5);

    EXPECT_EQ(modeCombo->currentData().toInt(), 2);
    EXPECT_TRUE(checkboxes[0]->isChecked());
    EXPECT_TRUE(checkboxes[1]->isChecked());
    EXPECT_FALSE(checkboxes[2]->isChecked());
    EXPECT_TRUE(checkboxes[3]->isChecked());
    EXPECT_FALSE(checkboxes[4]->isChecked());

    // Mutate UI controls and reject() -> SettingsManager must remain unchanged.
    modeCombo->setCurrentIndex(modeCombo->findData(1));
    checkboxes[0]->setChecked(false);
    checkboxes[1]->setChecked(false);
    checkboxes[2]->setChecked(true);
    checkboxes[3]->setChecked(false);
    checkboxes[4]->setChecked(true);
    dialog.reject();

    EXPECT_EQ(m_settings->value<PreferableMode>(), 2);
    EXPECT_TRUE(m_settings->value<NoDownmixes>());
    EXPECT_TRUE(m_settings->value<NoShortTracks>());
    EXPECT_FALSE(m_settings->value<NoUntaggedTracks>());
    EXPECT_TRUE(m_settings->value<StoreTagsWithIso>());
    EXPECT_FALSE(m_settings->value<Trace>());

    // Accept persists the edited controls and updates the live Trace subscriber.
    dialog.accept();

    EXPECT_EQ(m_settings->value<PreferableMode>(), 1);
    EXPECT_FALSE(m_settings->value<NoDownmixes>());
    EXPECT_FALSE(m_settings->value<NoShortTracks>());
    EXPECT_TRUE(m_settings->value<NoUntaggedTracks>());
    EXPECT_FALSE(m_settings->value<StoreTagsWithIso>());
    EXPECT_TRUE(m_settings->value<Trace>());
    EXPECT_TRUE(DVDA().isDebugEnabled());

    // Null SettingsManager is handled safely.
    DvdaPluginConfigDialog nullSettingsDialog(nullptr);
    nullSettingsDialog.accept();
}

TEST_F(DvdaGuiTest, PluginInitialiseSingleInstanceDialogAndShutdownCleanup)
{
    const QString pluginIni = QString::fromStdString((m_tempDir / "plugin_init_test.conf").string());
    SettingsManager pluginSettings(pluginIni);

    DvdaPlugin plugin;

    EXPECT_EQ(qobject_cast<GuiPlugin*>(&plugin), nullptr);
    EXPECT_NE(qobject_cast<PluginConfigGuiPlugin*>(&plugin), nullptr);

    auto coreCtx            = makeNullConstructedContext<CorePluginContext>();
    coreCtx.settingsManager = &pluginSettings;
    plugin.initialise(coreCtx);

    EXPECT_EQ(pluginSettings.value<Settings::Dvda::PreferableMode>(), 0);
    EXPECT_FALSE(pluginSettings.value<Settings::Dvda::NoDownmixes>());
    EXPECT_EQ(plugin.inputName(), u"DVD-Audio"_s);
    const InputCreator creator = plugin.inputCreator();
    EXPECT_EQ(creator.priority, 50);
    ASSERT_TRUE(static_cast<bool>(creator.reader));
    ASSERT_TRUE(static_cast<bool>(creator.decoder));
    EXPECT_NE(creator.reader(), nullptr);
    EXPECT_NE(creator.decoder(), nullptr);

    // PluginSettingsProvider enforces a single modeless dialog instance and shutdown() cleanly tears it down
    // without leaving a live dialog or double-freeing under Qt::WA_DeleteOnClose.
    auto provider = plugin.settingsProvider();
    ASSERT_NE(provider, nullptr);
    provider->showSettings(nullptr);

    const auto dialogsAfterFirstShow = findTopLevelConfigDialogs();
    ASSERT_EQ(dialogsAfterFirstShow.size(), 1U);
    const QPointer<DvdaPluginConfigDialog> liveDialog = dialogsAfterFirstShow.front();
    ASSERT_FALSE(liveDialog.isNull());
    EXPECT_FALSE(liveDialog->isModal());
    EXPECT_TRUE(liveDialog->testAttribute(Qt::WA_DeleteOnClose));

    // Calling showSettings() while open reuses the existing dialog instance.
    provider->showSettings(nullptr);
    const auto dialogsAfterSecondShow = findTopLevelConfigDialogs();
    ASSERT_EQ(dialogsAfterSecondShow.size(), 1U);
    EXPECT_EQ(dialogsAfterSecondShow.front(), liveDialog.data());

    plugin.shutdown();
    QCoreApplication::processEvents();
    EXPECT_TRUE(liveDialog.isNull());
}

} // namespace
