// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "BuildInfo.h"
#include "DebugRecorder.h"
#include "InstallInfo.h"
#include "Legacy.h"
#include "MainComponent.h"
#include "RealtimeProcess.h"
#include "Updater.h"
#include "VirtualCamera.h"
#include "VirtualDevices.h"
#include "Watchdog.h"

#include <EzmTheme.h>
#include <juce_gui_basics/juce_gui_basics.h>

class EzmApplication final : public juce::JUCEApplication
{
public:
    const juce::String getApplicationName() override { return JUCE_APPLICATION_NAME_STRING; }
    const juce::String getApplicationVersion() override { return JUCE_APPLICATION_VERSION_STRING; }
    // The elevated helper (--ezm-virtual-count / --ezm-mic-count) and the reload updater
    // (--ezm-apply-update), all started by EZM itself, run next to EZM.
    bool moreThanOneInstanceAllowed() override
    {
        const auto params = getCommandLineParameters();
        return params.contains(kVirtualCountFlag) || params.contains(kMicCountFlag) || params.contains(Updater::kApplyFlag)
               || params.contains(Updater::kInstallFlag) || params.contains(VirtualCamera::kRegisterFlag)
               || params.contains(VirtualCamera::kUnregisterFlag) || params.contains(Legacy::kRemoveFlag)
               || params.contains(watchdog::kDumpFlag);
    }

    void initialise(const juce::String& commandLine) override
    {
        const auto args = juce::StringArray::fromTokens(commandLine, true);
        if (const int flag = args.indexOf(kVirtualCountFlag); flag >= 0) {
            setApplicationReturnValue(VirtualDevices::runConfigureHelper(VirtualDevices::Kind::Devices, args[flag + 1].getIntValue()));
            quit();
            return;
        }
        if (const int flag = args.indexOf(kMicCountFlag); flag >= 0) {
            setApplicationReturnValue(VirtualDevices::runConfigureHelper(VirtualDevices::Kind::Mics, args[flag + 1].getIntValue()));
            quit();
            return;
        }
        // The watchdog's dump writer, for a frozen EZM (Watchdog.h).
        if (args.contains(watchdog::kDumpFlag)) {
            setApplicationReturnValue(watchdog::runDumpHelper(args));
            quit();
            return;
        }
        // The camera's elevated installer (VirtualCamera.h).
        if (args.contains(VirtualCamera::kRegisterFlag) || args.contains(VirtualCamera::kUnregisterFlag)) {
            setApplicationReturnValue(VirtualCamera::runRegisterHelper(args.contains(VirtualCamera::kRegisterFlag)));
            quit();
            return;
        }
        // The installer's cleanup of versions before it (Legacy.h), elevated.
        if (args.contains(Legacy::kRemoveFlag)) {
            setApplicationReturnValue(Legacy::runRemoveLegacy([] { return VirtualCamera::removeOldInstallation(); }));
            quit();
            return;
        }
        // Reload of an installed EZM: the elevated step (Updater.h). Takes no paths.
        if (args.contains(Updater::kInstallFlag)) {
            setApplicationReturnValue(Updater::runInstallUpdate([](const juce::StringArray& installed) {
                // A new EZMCamera.dll: update the registered copy too (only when the camera is installed).
                if (installed.contains("EZMCamera.dll")
                    && VirtualCamera::installation() == VirtualCamera::Installation::Outdated)
                    VirtualCamera::runRegisterHelper(true);
            }));
            quit();
            return;
        }
        if (getCommandLineParameters().contains(Updater::kApplyFlag)) { // no window, no audio
            setApplicationReturnValue(Updater::runUpdater(getCommandLineParameterArray()));
            quit();
            return;
        }
        // A build staged in update\ while EZM was closed: let the updater swap it in and
        // start EZM again, before this process holds the exe or a plugin DLL.
        if (Updater::handOverPendingUpdateAtStart()) {
            quit();
            return;
        }
        Updater::cleanUpAfterReload();
        // Settings of versions before the installer: %APPDATA%\EZM -> %APPDATA%\Deep Media\EZM.
        Legacy::moveSettingsFolder(Legacy::oldUserSettingsFolder(), Legacy::userSettingsFolder());
        RealtimeProcess::enable(); // no ticks when the window is hidden or minimised
        juce::LookAndFeel::setDefaultLookAndFeel(&lookAndFeel_); // every window and dialog
        window_ = std::make_unique<MainWindow>();
        // A frozen window gets a minidump written for diagnosis (Watchdog.h).
        watchdog_ = std::make_unique<Watchdog>(InstallInfo::userDataDirectory().getChildFile("dumps"),
                                               "EZM " + BuildInfo::version() + " (build " + BuildInfo::build() + ")");
    }
    void shutdown() override
    {
        // The threads are stopped now and the message thread stops answering: a freeze from
        // here on (a device that does not let go) is still dumped, after a long while.
        if (watchdog_) watchdog_->shuttingDown();
        window_.reset();
        watchdog_.reset();
        juce::LookAndFeel::setDefaultLookAndFeel(nullptr);
    }
    void systemRequestedQuit() override { quit(); }

private:
    static constexpr const char* kVirtualCountFlag = "--ezm-virtual-count";
    static constexpr const char* kMicCountFlag = "--ezm-mic-count";

    class MainWindow final : public juce::DocumentWindow
    {
    public:
        MainWindow()
            : DocumentWindow("EZM - Easy Mixer " + BuildInfo::version() + "  (build " + BuildInfo::build() + ")",
                             ezm::theme::background, DocumentWindow::allButtons)
        {
            setUsingNativeTitleBar(true);
            setContentOwned(new MainComponent(), true);
            setResizable(true, true);
            setResizeLimits(480, 400, 10000, 4000);
            // Same place and size as last time (also after a reload).
            if (!restoreWindowStateFromString(settings().getValue(kWindowStateKey)))
                centreWithSize(getWidth(), getHeight());
            setVisible(true);

            // For the installer's cleanup of old portable copies (Legacy.h).
            Legacy::rememberExeFolder(settings());
            // Recordings of earlier versions (<system drive>\EZM-Recordings) to the current folder.
            if (const auto moved = Legacy::moveOldRecordings(DebugRecorder::defaultFolder()); moved.isNotEmpty())
                juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::InfoIcon, "Recordings moved", moved);
        }

        ~MainWindow() override
        {
            settings().setValue(kWindowStateKey, getWindowStateAsString());
            settings().saveIfNeeded();
        }

        void closeButtonPressed() override { JUCEApplication::getInstance()->systemRequestedQuit(); }

    private:
        static constexpr const char* kWindowStateKey = "windowState";
        juce::PropertiesFile& settings() { return static_cast<MainComponent*>(getContentComponent())->host().settings(); }
    };

    ezm::theme::LookAndFeel lookAndFeel_; // outlives the windows (declared before them)
    std::unique_ptr<MainWindow> window_;
    std::unique_ptr<Watchdog> watchdog_;
};

START_JUCE_APPLICATION(EzmApplication)
