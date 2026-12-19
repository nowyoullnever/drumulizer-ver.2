#include "MainComponent.hpp"

#include <juce_gui_basics/juce_gui_basics.h>

class DrumulizerApplication final : public juce::JUCEApplication {
public:
    const juce::String getApplicationName() override { return "Drumulizer v2"; }
    const juce::String getApplicationVersion() override { return "2.0.0"; }
    bool moreThanOneInstanceAllowed() override { return true; }

    void initialise(const juce::String&) override {
        mainWindow_ = std::make_unique<MainWindow>(getApplicationName());
    }

    void shutdown() override { mainWindow_.reset(); }

    void systemRequestedQuit() override { quit(); }

private:
    class MainWindow final : public juce::DocumentWindow {
    public:
        explicit MainWindow(const juce::String& name)
            : DocumentWindow(name, juce::Colour(0xff20242c), DocumentWindow::allButtons) {
            setUsingNativeTitleBar(true);
            setContentOwned(new d2::ui::MainComponent(), true);
            setResizable(true, true);
            setResizeLimits(920, 680, 3840, 2160);
            centreWithSize(1160, 800);
            setVisible(true);
        }

        void closeButtonPressed() override {
            juce::JUCEApplication::getInstance()->systemRequestedQuit();
        }

    private:
        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MainWindow)
    };

    std::unique_ptr<MainWindow> mainWindow_;
};

START_JUCE_APPLICATION(DrumulizerApplication)
