// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 Deep Media
#include "BuildInfo.h"
#include "MainComponent.h"
#include "RealtimeProcess.h"
#include "Updater.h"
#include "VirtualCamera.h"
#include "VirtualDevices.h"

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
               || params.contains(VirtualCamera::kRegisterFlag) || params.contains(VirtualCamera::kUnregisterFlag);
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
        // The camera's elevated installer (VirtualCamera.h).
        if (args.contains(VirtualCamera::kRegisterFlag) || args.contains(VirtualCamera::kUnregisterFlag)) {
            setApplicationReturnValue(VirtualCamera::runRegisterHelper(args.contains(VirtualCamera::kRegisterFlag)));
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
        RealtimeProcess::enable(); // no ticks when the window is hidden or minimised
        window_ = std::make_unique<MainWindow>();
    }
    void shutdown() override { window_.reset(); }
    void systemRequestedQuit() override { quit(); }

private:
    static constexpr const char* kVirtualCountFlag = "--ezm-virtual-count";
    static constexpr const char* kMicCountFlag = "--ezm-mic-count";

    class MainWindow final : public juce::DocumentWindow
    {
    public:
        MainWindow()
            : DocumentWindow("EZM - Easy Mixer " + BuildInfo::version() + "  (build " + BuildInfo::build() + ")",
                             juce::Colour(0xff1c1f26), DocumentWindow::allButtons)
        {
            setUsingNativeTitleBar(true);
            setContentOwned(new MainComponent(), true);
            setResizable(true, true);
            setResizeLimits(480, 400, 10000, 4000);
            // Same place and size as last time (also after a reload).
            if (!restoreWindowStateFromString(settings().getValue(kWindowStateKey)))
                centreWithSize(getWidth(), getHeight());
            setVisible(true);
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

    std::unique_ptr<MainWindow> window_;
};

START_JUCE_APPLICATION(EzmApplication)
