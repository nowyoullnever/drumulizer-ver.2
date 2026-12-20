#include "MainComponent.hpp"
#if D2_SOUND_P0_GUI_PROBE
#include "../tests/sound_p0_gui.hpp"
#endif

#include <juce_gui_basics/juce_gui_basics.h>

class DrumulizerApplication final : public juce::JUCEApplication {
public:
    const juce::String getApplicationName() override { return "Drumulizer"; }
    const juce::String getApplicationVersion() override { return JUCE_APPLICATION_VERSION_STRING; }
    bool moreThanOneInstanceAllowed() override { return true; }

    void initialise(const juce::String& commandLine) override {
        d2::ui::LaunchOptions opts;
        const auto tokens = juce::StringArray::fromTokens(commandLine, true);
        for (int i = 0; i < tokens.size(); ++i) {
            const auto t = tokens[i];
            auto next = [&]() -> juce::String {
                return (i + 1 < tokens.size()) ? tokens[++i].unquoted() : juce::String{};
            };
            if (t == "--lang") opts.langOverride = next();
            else if (t == "--mode") opts.modeOverride = next();
            else if (t == "--source") opts.initialSource = next();
            else if (t == "--target") opts.initialTarget = next();
            else if (t == "--details") opts.openDetails = true;
            else if (t == "--shortcuts") opts.openShortcuts = true;
            else if (t == "--audio-modal") opts.openAudioModal = true;
            else if (t == "--size") {
                const auto sz = next();
                const auto x = sz.indexOfChar('x');
                if (x > 0) {
                    opts.initWidth = sz.substring(0, x).getIntValue();
                    opts.initHeight = sz.substring(x + 1).getIntValue();
                }
            } else if (t == "--capture") opts.capturePngPath = next();
            else if (t == "--no-audio-device") opts.noAudioDevice = true;
            else if (t == "--simulate-error") opts.simulateErrorCode = next();
        }

        mainWindow_ = std::make_unique<MainWindow>(getApplicationName(), opts);
#if D2_SOUND_P0_GUI_PROBE
        const auto output = juce::SystemStats::getEnvironmentVariable("D2_SOUND_P0_GUI_LOG", {});
        if (output.isNotEmpty())
            probe_ = std::make_unique<d2::ui::SoundP0GuiProbe>(
                *static_cast<d2::ui::MainComponent *>(mainWindow_->getContentComponent()), output);
#endif
    }

    void shutdown() override {
#if D2_SOUND_P0_GUI_PROBE
        probe_.reset();
#endif
        mainWindow_.reset();
    }
    void systemRequestedQuit() override { quit(); }

private:
    class MainWindow final : public juce::DocumentWindow {
    public:
        MainWindow(const juce::String& name, const d2::ui::LaunchOptions& opts)
            : DocumentWindow(name, juce::Colour(d2::ui::v1::inkset::paper), DocumentWindow::allButtons) {
            setUsingNativeTitleBar(true);
            content_ = new d2::ui::MainComponent(opts);
            setContentOwned(content_, true);
            setResizable(true, true);
            setResizeLimits(920, 680, 3840, 2160);

            int w = opts.initWidth > 0 ? opts.initWidth : 1160;
            int h = opts.initHeight > 0 ? opts.initHeight : 800;
            if (const auto* disp = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()) {
                const auto work = disp->userArea;
                w = juce::jmin(w, work.getWidth());
                h = juce::jmin(h, work.getHeight());
            }
            centreWithSize(w, h);
            setVisible(true);
        }

        void closeButtonPressed() override {
            if (!content_ || content_->requestClose()) {
                juce::JUCEApplication::getInstance()->systemRequestedQuit();
            }
        }

    private:
        d2::ui::MainComponent* content_ = nullptr;
        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MainWindow)
    };

    std::unique_ptr<MainWindow> mainWindow_;
#if D2_SOUND_P0_GUI_PROBE
    std::unique_ptr<d2::ui::SoundP0GuiProbe> probe_;
#endif
};

START_JUCE_APPLICATION(DrumulizerApplication)
