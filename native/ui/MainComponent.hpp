#pragma once

#include "AudioLoader.hpp"
#include "Copy.hpp"
#include "ErrorText.hpp"
#include "Ink.hpp"
#include "PrintLook.hpp"
#include "UiPolicy.hpp"
#include "Widgets.hpp"
#include "analysis.hpp"
#include "app_service.hpp"
#include "core.hpp"
#include "loop_player.hpp"
#include "rendering.hpp"
#include "rhythm.hpp"

#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <atomic>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace d2::ui {

struct LaunchOptions {
    juce::String langOverride;     // "ko" | "en" (never overwrites saved pref)
    juce::String modeOverride;     // "drumulize" | "resynth"
    juce::String initialSource;
    juce::String initialTarget;
    juce::String capturePngPath;
    juce::String simulateErrorCode; // QA only: ignored in normal launches
    bool openDetails = false;
    bool noAudioDevice = false;
    int initWidth = 1160;
    int initHeight = 800;
};

class MainComponent final : public juce::Component,
                            public juce::AudioIODeviceCallback,
                            public juce::FileDragAndDropTarget,
                            public juce::Timer,
                            public juce::KeyListener {
public:
    explicit MainComponent(const LaunchOptions& opts = {});
    ~MainComponent() override;

    void paint(juce::Graphics& g) override;
    void resized() override;

    // Strictly zero-alloc, lock-free real-time callback (SES-06).
    void audioDeviceIOCallbackWithContext(const float* const* inputChannelData, int numInputChannels,
                                          float* const* outputChannelData, int numOutputChannels,
                                          int numSamples,
                                          const juce::AudioIODeviceCallbackContext& context) override;
    void audioDeviceAboutToStart(juce::AudioIODevice* device) override;
    void audioDeviceStopped() override;

    bool isInterestedInFileDrag(const juce::StringArray& files) override;
    void fileDragMove(const juce::StringArray& files, int x, int y) override;
    void fileDragExit(const juce::StringArray& files) override;
    void filesDropped(const juce::StringArray& files, int x, int y) override;

    void timerCallback() override;
    bool keyPressed(const juce::KeyPress& key, juce::Component* originatingComponent) override;

private:
    enum class StatusBadge { Ready, Working, Error };
    enum class OverlayKind { None, AudioOutput, About, ErrorDetails, RangeTrim };

    struct UndoEntry {
        core::Mode mode = core::Mode::Drumulize;
        int bpmMilli = 120000;
        int bars = 2;
        std::uint64_t rhythmSeed = 42;
        std::uint64_t kitSeed = 42;
        std::uint64_t rhythmRev = 1;
        std::uint64_t kitRev = 0;
        std::string rhythmId;
        bool rhythmLocked = false;
        bool kitLocked = false;
        std::array<bool, app::kKitSlotCount> slotLocks{};
        std::array<std::string, app::kKitSlotCount> candidateIds{};
        rendering::MacroSettings macros;
        double fidelity = 0.70;
        double sensitivity = 50.0;
    };

    // Content of scrollable Details drawer (separate component for clean Viewport scrolling).
    struct DetailsContent final : public juce::Component {
        juce::Label rhythmHdr;
        juce::Label patternNameLbl;
        juce::Label seedLbl;
        juce::TextEditor seedEdit;
        juce::TextButton importRhythmBtn;

        juce::Label soundHdr;
        juce::Label charLbl;
        juce::Slider charSld;
        juce::Label punchLbl;
        juce::Slider punchSld;
        juce::Label decayLbl;
        juce::Slider decaySld;
        juce::Label dirtLbl;
        juce::Slider dirtSld;
        juce::Label matLbl;
        MaterialPad2D materialPad;

        juce::Label sensLbl;
        juce::Slider sensSld;
        juce::Label sensHintLbl;
        bool showRhythm = true;

        void paint(juce::Graphics& g) override;
        void resized() override;
    };

    // Print-paper look & feel MUST be declared before all child components!
    PrintLook look_;
    juce::TooltipWindow tooltipWindow_{this, 500};

    // Helpers
    juce::String textFor(v1::Key key) const;
    void loadLocalePreference(const juce::String& overrideStr);
    void saveLocalePreference();
    void setLocale(v1::Locale lang, bool persist);
    void refreshLanguage();
    void setMessage(v1::Key key, StatusBadge badge, const std::string& techDetail = {},
                    core::ErrorCode code = core::ErrorCode::Ok);
    void setStatusRaw(const juce::String& line, StatusBadge badge);

    // State projection (UiPolicy.hpp)
    bool hasReadyResult() const;
    bool isBusy() const noexcept { return activeWorkers_.load(std::memory_order_acquire) > 0; }
    v1::State currentActionState() const;
    void applyVariationUi(v1::State s);
    void updateLayoutAndVisibility();

    // Setup & audio
    void setupControls();
    void loadCatalog();
    void initAudioDevice(bool skipOpen);
    void populateDeviceCombo();

    // Menus & overlays
    void showMainMenu();
    void showExportMenu();
    void showVariationMenu();
    void showKitSlotMenu(int slotIdx);
    void openOverlay(OverlayKind kind);
    void closeOverlay();
    void showRangeTrimOverlay(const std::filesystem::path& path, core::Role role,
                              int hz, core::Frame totalFrames);

    // Async role-separated workers (prevents SOURCE/TARGET loads from cancelling each other!)
    void runWorker(std::shared_ptr<core::CancelToken> cancel,
                   std::function<void(std::shared_ptr<core::CancelToken>)> fn);
    void requestLoadSource(const std::filesystem::path& path, core::Frame f0 = 0, core::Frame f1 = -1,
                           bool checkRange = true);
    void requestLoadTarget(const std::filesystem::path& path, core::Frame f0 = 0, core::Frame f1 = -1,
                           bool checkRange = true);
    void requestRender(bool swapAtBoundary);
    void requestVariation(bool newRhythm, bool newKit, int singleSlot = -1);
    void prepareDragCacheAsync();
    void exportBundleAsync(app::BundleExportOptions opts);
    void exportResynthAsync(io::WavFormat fmt);

    // Undo / Redo (lightweight snapshots, never re-analyzes SOURCE, never records locale changes)
    UndoEntry captureUndo() const;
    void pushUndo(const UndoEntry& e);
    void applyUndo(const UndoEntry& e);
    void performUndo();
    void performRedo();
    void syncControlsFromState();

    // Playback / Preview / Session
    void togglePlayPause();
    void previewRawAudio(bool isSource);
    void previewKitSlot(int slotIdx);
    void submitBufferToPlayer(const drum::Channels& pcm, int fs, std::uint64_t rev, bool swapAtBoundary);
    static std::vector<float> buildWaveformPeaks(const drum::Channels& pcm, int bins = 240);
    juce::File getPreparedDragFile(int slotIdx); // -1 = active result loop/resynth, 0..3 = kit slot
    void saveSessionDialog();
    void openSessionDialog();

    // File validation helper (shared by FileChooser and Drag & Drop)
    bool validateAudioPath(const std::filesystem::path& p, std::string& outErr);

    // Audio & catalog
    juce::AudioDeviceManager deviceManager_;
    device::LoopPlaybackEngine player_;
    int currentDeviceRate_ = 48000;
    bool audioDeviceOk_ = false;
    rhythm::RhythmCatalog catalog_;
    bool catalogLoaded_ = false;
    std::filesystem::path tempDragDir_;
    std::filesystem::path lastExportDir_;

    // Shared immutable snapshots
    std::mutex stateMutex_;
    std::shared_ptr<io::SourceReader> sourceReader_;
    std::shared_ptr<analysis::SourceIndex> sourceIndex_;
    std::shared_ptr<io::SourceReader> targetReader_;
    std::shared_ptr<analysis::TargetAnalysis> targetAnalysis_;
    std::string sourcePath_;
    std::string targetPath_;
    std::string sourceDisplayName_;
    std::string targetDisplayName_;
    core::Frame sourceFirst_ = 0;
    core::Frame sourceEnd_ = -1;
    core::Frame targetFirst_ = 0;
    core::Frame targetEnd_ = -1;
    app::ActiveKit activeKit_;
    std::shared_ptr<app::LoopRenderResult> lastLoop_;
    std::shared_ptr<rendering::ResynthResult> lastResynth_;
    int lastResynthHz_ = 48000;
    std::uint64_t resultVersion_ = 0;
    std::string cachedDragLoopPath_;
    std::array<std::string, app::kKitSlotCount> cachedDragSlotPaths_{};
    std::uint64_t cachedDragVersion_ = 0;

    // UI logical state
    v1::Locale locale_ = v1::Locale::Ko;
    StatusBadge badge_ = StatusBadge::Ready;
    v1::Key statusKey_ = v1::Key::NeedSource;
    core::ErrorCode lastErrorCode_ = core::ErrorCode::Ok;
    std::string lastTechDetail_;
    bool hasCustomStatus_ = false;

    core::Mode mode_ = core::Mode::Drumulize;
    int bpmMilli_ = 120000;
    int bars_ = 2;
    std::uint64_t rhythmSeed_ = 42;
    std::uint64_t kitSeed_ = 42;
    std::uint64_t rhythmRev_ = 1;
    std::uint64_t kitRev_ = 0;
    std::string rhythmId_;
    bool rhythmLocked_ = false;
    bool kitLocked_ = false;
    std::array<bool, app::kKitSlotCount> slotLocks_{};
    rendering::MacroSettings macros_;
    double fidelity_ = 0.70;
    double sensitivity_ = 50.0;
    io::WavFormat exportFormat_ = io::WavFormat::Float32;
    bool detailsOpen_ = false;
    bool suppressCallbacks_ = false;
    juce::Component* detailsOpener_ = nullptr;

    std::vector<UndoEntry> undoStack_;
    std::vector<UndoEntry> redoStack_;

    // Role-separated worker coordination
    std::atomic<std::uint64_t> sourceSerial_{0};
    std::atomic<std::uint64_t> targetSerial_{0};
    std::atomic<std::uint64_t> renderSerial_{0};
    std::mutex cancelMutex_;
    std::shared_ptr<core::CancelToken> sourceCancel_;
    std::shared_ptr<core::CancelToken> targetCancel_;
    std::shared_ptr<core::CancelToken> renderCancel_;
    std::atomic<int> activeWorkers_{0};
    std::atomic<bool> shuttingDown_{false};

    // Cached layout rects (shared between paint, resized, and drop routing!)
    juce::Rectangle<int> headerArea_;
    juce::Rectangle<int> checkerArea_;
    juce::Rectangle<int> modeBarArea_;
    juce::Rectangle<int> statusBadgeArea_;
    juce::Rectangle<int> sourceArea_;
    juce::Rectangle<int> targetArea_;
    juce::Rectangle<int> transportArea_;
    juce::Rectangle<int> primaryRowArea_;
    juce::Rectangle<int> kitRowArea_;
    juce::Rectangle<int> detailsArea_;
    juce::Rectangle<int> overlayCardArea_;

    // Last rendered playhead/time to skip redundant repaints (V16)
    std::size_t lastTimerFrame_ = std::numeric_limits<std::size_t>::max();
    std::size_t lastTimerTotal_ = std::numeric_limits<std::size_t>::max();
    bool lastTimerPlaying_ = false;

    // Header / Mode bar controls
    juce::Label statusLineLbl_;
    juce::TextButton statusDetailBtn_; // shown only when Error or DeviceLost
    juce::TextButton langKoBtn_;
    juce::TextButton langEnBtn_;
    juce::TextButton menuBtn_;
    juce::TextButton modeDrumBtn_;
    juce::TextButton modeResynthBtn_;
    juce::TextButton exportBtn_;

    // Inputs
    DropSurface sourceDrop_;
    DropSurface targetDrop_;
    InputRow sourceRow_;
    InputRow targetRow_;

    // Result & transport
    WaveformView waveformView_;
    juce::TextButton playBtn_;
    juce::TextButton stopBtn_;
    juce::ToggleButton loopToggle_;
    juce::Label volumeLbl_;
    juce::Slider volumeSlider_;
    juce::Label timeReadout_;

    // Primary control row
    juce::TextButton varyBtn_;     // dynamically New loop / New rhythm / New kit / Unlock to vary
    GlyphMenuButton varyMenuBtn_{GlyphMenuButton::Kind::DownArrow}; // crisp geometric arrow
    juce::Label bpmLbl_;
    juce::Slider bpmSlider_;
    juce::Label barsLbl_;
    juce::ComboBox barsCombo_;
    juce::Label identityLbl_;
    juce::Slider identityKnob_;
    juce::Label fidelityLbl_;
    juce::Slider fidelityKnob_;
    juce::TextButton detailsToggleBtn_;

    // 4 Kit role pads (DRUMULIZE only)
    std::array<std::unique_ptr<KitPad>, app::kKitSlotCount> kitPads_;

    // Collapsible Details drawer (Viewport + DetailsContent)
    juce::Label detailsHeaderLbl_;
    juce::TextButton detailsCloseBtn_;
    juce::Viewport detailsViewport_;
    DetailsContent detailsContent_;

    // Inline modal overlay (Audio Output / About / Error Details / Range Trim)
    OverlayKind overlayKind_ = OverlayKind::None;
    juce::Label overlayTitleLbl_;
    juce::TextButton overlayCloseBtn_;
    juce::TextButton overlayActionBtn_;
    juce::ComboBox deviceCombo_;
    juce::TextEditor overlayText_; // read-only About / copyable error details
    juce::Label rangeStartLbl_, rangeEndLbl_, rangeHintLbl_;
    juce::TextEditor rangeStartEdit_, rangeEndEdit_;
    std::filesystem::path pendingRangePath_;
    core::Role pendingRangeRole_ = core::Role::Source;
    int pendingRangeHz_ = 48000;
    core::Frame pendingRangeTotal_ = 0;

    std::unique_ptr<juce::FileChooser> fileChooser_;
    LaunchOptions launchOpts_;
    bool captureScheduled_ = false;
    int captureCountdown_ = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MainComponent)
};

} // namespace d2::ui
