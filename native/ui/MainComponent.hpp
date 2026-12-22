#pragma once

#include "AudioLoader.hpp"
#include "Copy.hpp"
#include "ErrorText.hpp"
#include "Ink.hpp"
#include "PrintLook.hpp"
#include "StabilityPolicy.hpp"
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
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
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
    bool openShortcuts = false;
    bool openAudioModal = false;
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

    // Called by MainWindow::closeButtonPressed() to protect unsaved changes.
    // Returns true if safe to quit immediately, false if confirmation modal is open.
    bool requestClose();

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
    friend class SoundP0GuiProbe;
    enum class StatusBadge { Ready, Working, Error };
    enum class OverlayKind {
        None,
        AudioOutput,
        About,
        ErrorDetails,
        RangeTrim,
        Shortcuts,
        FolderPicker,
        UnsavedConfirm
    };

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
        std::array<bool, app::kKitSlotCount> bodyLocks{};
        std::array<bool, app::kKitSlotCount> attackLocks{};
        std::array<std::string, app::kKitSlotCount> candidateIds{};
        app::ActiveKit kitSnapshot; // preserves actual PreparedShot PCM parity!
        std::string sourceFingerprint;
        core::Frame sourceFirst = 0;
        core::Frame sourceEnd = -1;
        std::string targetFingerprint;
        core::Frame targetFirst = 0;
        core::Frame targetEnd = -1;
        rendering::MacroSettings macros;
        double fidelity = 0.70;
        double sensitivity = 50.0;
        double variety = 0.5;
        rendering::VariationVersion variationVersion = rendering::VariationVersion::TakesV2;
        rendering::ImprintSettings imprint{rendering::ImprintVersion::ImprintV2, 0.35};
        rhythm::SequenceVersion sequenceVersion = rhythm::SequenceVersion::PhraseV1;
        std::optional<rhythm::ResolvedSequence> resolvedSequence;
        std::vector<app::HitChoice> hitChoices;
        std::uint64_t resultId = 0;
    };

    struct CachedPayload {
        std::shared_ptr<app::LoopRenderResult> loop;
        std::shared_ptr<rendering::ResynthResult> resynth;
        int resynthHz = 48000;
        std::vector<float> peaks;
    };

    struct ReadyDelivery {
        stable::Delivery delivery;
        std::shared_ptr<const stable::DeviceStereoBuffer> buf;
        bool swapAtBoundary = false;
    };

    // Simple single-thread managed queue (no detached threads!).
    class ManagedWorker {
    public:
        explicit ManagedWorker(bool replaceableLatest) : replaceable_(replaceableLatest) {
            thread_ = std::thread([this] { loop(); });
        }
        ~ManagedWorker() { stop(); }
        ManagedWorker(const ManagedWorker&) = delete;
        ManagedWorker& operator=(const ManagedWorker&) = delete;

        void post(std::function<void()> fn) {
            {
                std::lock_guard<std::mutex> lock(mu_);
                if (stopping_) return;
                if (replaceable_) {
                    jobs_.clear();
                }
                jobs_.push_back(std::move(fn));
            }
            cv_.notify_one();
        }

        void stop() {
            {
                std::lock_guard<std::mutex> lock(mu_);
                if (stopping_) return;
                stopping_ = true;
                jobs_.clear();
            }
            cv_.notify_all();
            if (thread_.joinable()) thread_.join();
        }

    private:
        void loop() {
            for (;;) {
                std::function<void()> fn;
                {
                    std::lock_guard<std::mutex> lock(mu_);
                    if (stopping_) return;
                    if (!jobs_.empty()) {
                        fn = std::move(jobs_.front());
                        jobs_.pop_front();
                    }
                }
                if (!fn) {
                    std::unique_lock<std::mutex> lock(mu_);
                    cv_.wait(lock, [this] { return stopping_ || !jobs_.empty(); });
                    continue;
                }
                try { fn(); } catch (...) {}
            }
        }

        bool replaceable_;
        std::mutex mu_;
        std::condition_variable cv_;
        std::deque<std::function<void()>> jobs_;
        bool stopping_ = false;
        std::thread thread_;
    };

    // Content of scrollable Details drawer.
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
        juce::Label imprintLbl;
        juce::Slider imprintSld;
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
    juce::String paramLabel(stable::EditParam p) const;
    juce::String commandLabel(stable::CommandId id) const;
    juce::String commandScope(stable::CommandId id) const;
    juce::String formatKeyPress(const juce::KeyPress& k) const;
    void loadPreferences(const juce::String& langOverride);
    void savePreferences();
    void setLocale(v1::Locale lang, bool persist);
    void refreshLanguage();
    void setMessage(v1::Key key, StatusBadge badge, const std::string& techDetail = {},
                    core::ErrorCode code = core::ErrorCode::Ok);
    void setStatusRaw(const juce::String& line, StatusBadge badge, bool preserveError = false);
    void updateBusyStatusText();

    // State projection (UiPolicy.hpp)
    bool hasReadyResult() const;
    bool isBusy() const noexcept { return activeBusyCount_.load(std::memory_order_acquire) > 0; }
    bool isInputBusy() const noexcept {
        return sourceInFlight_.load(std::memory_order_acquire) > 0 ||
               targetInFlight_.load(std::memory_order_acquire) > 0;
    }
    stable::Token currentToken() const;
    v1::State currentActionState() const;
    void applyVariationUi(v1::State s);
    void updateLayoutAndVisibility();

    // Setup & audio
    void setupControls();
    void setupOverlayControls();
    void loadCatalog();
    void initAudioDevice(bool skipOpen);
    void populateDeviceCombo();
    void rescheduleDeviceResample();

    // Unified command registry (SHORTCUTS.csv)
    bool canExecuteCommand(stable::CommandId id) const;
    void executeCommand(stable::CommandId id);
    bool handleEscapeHierarchy();

    // Menus & overlays
    void showMainMenu();
    void showExportMenu();
    void showVariationMenu();
    void showKitSlotMenu(int slotIdx);
    void showInputRowMenu(bool isSource);
    void openOverlay(OverlayKind kind);
    void closeOverlay();
    void showRangeTrimOverlay(const std::filesystem::path& path, core::Role role,
                              int hz, core::Frame totalFrames,
                              core::Frame initialFirst = 0, core::Frame initialEnd = -1,
                              bool fromExisting = false);
    void showFolderPicker(const std::vector<std::filesystem::path>& files, core::Role role,
                          const std::filesystem::path& rootDir = {});
    void rebuildFolderPickerList();
    void rebuildShortcutsList();
    void promptUnsavedAction(std::function<void()> proceed);

    // Managed async operations (NO detached threads, NO raw this!)
    void requestLoadSource(const std::filesystem::path& path, core::Frame f0 = 0, core::Frame f1 = -1,
                           bool checkRange = true, bool recordRecent = true);
    void requestLoadTarget(const std::filesystem::path& path, core::Frame f0 = 0, core::Frame f1 = -1,
                           bool checkRange = true, bool recordRecent = true);
    void requestReselectSensitivity();
    void requestRender(bool isPreview, bool structuralSwap, stable::EditParam editParam = stable::EditParam::None);
    void requestVariation(bool newRhythm, bool newKit, int singleSlot = -1);
    void requestReplaceSurface(int slotIdx);
    void auditionSlotLayer(int slotIdx, std::optional<rendering::Layer> onlyLayer);
    void auditionSlotTake(int slotIdx, const std::string& takeId);
    void cancelLatestActiveWork();
    void prepareDragCacheAsync();
    void exportBundleAsync(app::BundleExportOptions opts);
    void exportResynthAsync(io::WavFormat fmt);

    // Unified live-preview gesture scheduler (50..100ms throttle, skip duplicate commit)
    void onMacroGestureStart(stable::EditParam p);
    void onMacroGestureValue(stable::EditParam p, bool valueChanged);
    void onMacroGestureEnd(stable::EditParam p);
    void markDirty();

    // Undo / Redo / A-B / Recent Results
    UndoEntry captureUndo() const;
    void pushUndo(const UndoEntry& e);
    void recordCurrentResultInHistory();
    void applySnapshot(const UndoEntry& e, std::shared_ptr<const CachedPayload> cached, bool isUndoRedo);
    void performUndo();
    void performRedo();
    void storeAB(int slot);   // 0 = A, 1 = B
    void recallAB(int slot);
    void recallRecentResult(std::uint64_t id);
    void syncControlsFromState();

    // Playback / Preview / Session
    void togglePlayPause();
    void playFromStart();
    void stopTransport();
    void clearTransportForMissingModeInput();
    void previewRawAudio(bool isSource);
    void previewKitSlot(int slotIdx);
    void previewRangeSlice();
    void queueBufferSubmission(const drum::Channels& pcm, int renderHz,
                               stable::Token requestTok, bool swapAtBoundary);
    void flushRetrySubmission();
    static std::vector<float> buildWaveformPeaks(const drum::Channels& pcm, int bins = 240);
    juce::File getPreparedDragFile(int slotIdx);
    void saveSessionDialog(bool saveAs, std::function<void()> afterSave = {});
    void openSessionDialog();
    void performSessionLoad(const std::filesystem::path& path);

    // File validation & drag routing
    bool validateAudioPath(const std::filesystem::path& p, std::string& outErr);
    stable::Drop computeDropTargetAt(int x, int y) const;
    void updateDropHoverVisuals(stable::Drop target, bool overWave);

    // Audio & catalog
    juce::AudioDeviceManager deviceManager_;
    device::LoopPlaybackEngine player_; // message thread = sole producer!
    std::atomic<int> currentDeviceRate_{48000};
    std::atomic<std::uint64_t> deviceEpoch_{1};
    std::uint64_t nextTicket_{0};
    stable::Handoff handoff_;
    std::optional<ReadyDelivery> retryDelivery_;
    bool audioDeviceOk_ = false;
    bool audioDeviceDisabledByFlag_ = false;
    stable::SwapMode swapMode_ = stable::SwapMode::Immediate; // P0 default: Immediate!

    rhythm::RhythmCatalog catalog_;
    bool catalogLoaded_ = false;
    std::filesystem::path tempDragDir_;
    std::filesystem::path lastExportDir_;
    std::filesystem::path lastSessionPath_;

    // Shared immutable snapshots
    std::mutex stateMutex_;
    std::shared_ptr<io::SourceReader> sourceReader_;
    std::shared_ptr<app::PreparationService> preparation_ = std::make_shared<app::PreparationService>();
    std::shared_ptr<const analysis::SourceIndex> sourceIndex_;
    std::shared_ptr<io::SourceReader> targetReader_;
    std::shared_ptr<const analysis::TargetAnalysis> targetAnalysis_;
    std::string sourcePath_;
    std::string targetPath_;
    std::string sourceDisplayName_;
    std::string targetDisplayName_;
    core::Frame sourceTotalFrames_ = 0;
    core::Frame sourceFirst_ = 0;
    core::Frame sourceEnd_ = -1;
    core::Frame targetTotalFrames_ = 0;
    core::Frame targetFirst_ = 0;
    core::Frame targetEnd_ = -1;
    app::ActiveKit activeKit_;
    std::shared_ptr<app::LoopRenderResult> lastLoop_;
    std::shared_ptr<rendering::ResynthResult> lastResynth_;
    int lastResynthHz_ = 48000;
    std::vector<float> lastPeaks_;

    // Version tracking
    std::uint64_t sessionEpoch_{1};
    std::uint64_t sourceRev_{0};
    std::uint64_t targetRev_{0};
    std::uint64_t kitVersion_{0};
    std::uint64_t rhythmVersion_{0};
    std::uint64_t controlsVersion_{0};
    std::uint64_t renderSerialCounter_{0};
    std::uint64_t resultIdCounter_{0};
    std::uint64_t activeResultId_{0};
    stable::Token committedToken_{};

    // Drag cache keyed strictly by DragKey (result token, format, slot, generation)
    stable::DragKey cachedLoopKey_{};
    std::array<stable::DragKey, app::kKitSlotCount> cachedSlotKeys_{};
    std::string cachedDragLoopPath_;
    std::array<std::string, app::kKitSlotCount> cachedDragSlotPaths_{};
    std::atomic<std::uint64_t> dragGenCounter_{0};
    bool dragCachePreparing_ = false;
    std::string dragCacheError_;

    // UI logical state
    v1::Locale locale_ = v1::Locale::Ko;
    StatusBadge badge_ = StatusBadge::Ready;
    v1::Key statusKey_ = v1::Key::NeedSource;
    core::ErrorCode lastErrorCode_ = core::ErrorCode::Ok;
    std::string lastTechDetail_;
    bool hasCustomStatus_ = false;
    bool hasActiveError_ = false;
    bool dirty_ = false;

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
    std::array<bool, app::kKitSlotCount> bodyLocks_{};
    std::array<bool, app::kKitSlotCount> attackLocks_{};
    rendering::MacroSettings macros_;
    double fidelity_ = 0.70;
    double sensitivity_ = 50.0;
    double variety_ = 0.5;
    analysis::SelectionVersion sourceSelectionVersion_ = analysis::SelectionVersion::MultiV2;
    rendering::AssemblyVersion assemblyVersion_ = rendering::AssemblyVersion::LayersV1;
    rendering::ShapeVersion shapeVersion_ = rendering::ShapeVersion::ShapeV2;
    rendering::VariationVersion variationVersion_ = rendering::VariationVersion::TakesV2;
    rendering::ImprintSettings imprint_{rendering::ImprintVersion::ImprintV2, 0.35};
    rhythm::SequenceVersion sequenceVersion_ = rhythm::SequenceVersion::PhraseV1;
    std::optional<rhythm::ResolvedSequence> lastResolvedSequence_;
    std::vector<app::HitChoice> lastHitChoices_;
    io::WavFormat exportFormat_ = io::WavFormat::Float32;
    bool detailsOpen_ = false;
    bool suppressCallbacks_ = false;
    juce::Component* detailsOpener_ = nullptr;
    juce::Component* overlayOpener_ = nullptr;

    // Live preview gesture tracking
    bool gestureActive_ = false;
    stable::EditParam gestureParam_ = stable::EditParam::None;
    UndoEntry gestureUndoSnap_;
    bool gestureChanged_ = false;
    bool previewPending_ = false;
    bool previewRenderedSameAsEnd_ = false;
    std::chrono::steady_clock::time_point lastPreviewTime_{};
    std::chrono::steady_clock::time_point workStartTime_{};
    stable::PendingChanges pendingChanges_;
    std::string lastPreviewSignature_;

    // Undo / Redo / A-B / History
    std::vector<UndoEntry> undoStack_;
    std::vector<UndoEntry> redoStack_;
    std::array<std::optional<UndoEntry>, 2> abSlots_;
    stable::RecentResultsCache<UndoEntry, CachedPayload> recentResults_;
    stable::RecentFilesList recentFiles_;
    stable::ShortcutTable shortcuts_;

    // Managed worker threads (replaces detached threads!)
    std::atomic<std::uint64_t> sourceSerial_{0};
    std::atomic<std::uint64_t> targetSerial_{0};
    std::atomic<std::uint64_t> renderSerial_{0};
    std::atomic<int> sourceInFlight_{0};
    std::atomic<int> targetInFlight_{0};
    std::atomic<int> renderInFlight_{0};
    std::atomic<int> activeBusyCount_{0};

    // RAII token shared inside worker lambdas: guarantees decrement even if replaceable queue drops a job!
    struct BusyToken {
        std::atomic<int>& roleCnt;
        std::atomic<int>& totalCnt;
        BusyToken(std::atomic<int>& r, std::atomic<int>& t) : roleCnt(r), totalCnt(t) {
            roleCnt.fetch_add(1, std::memory_order_acq_rel);
            totalCnt.fetch_add(1, std::memory_order_acq_rel);
        }
        ~BusyToken() {
            roleCnt.fetch_sub(1, std::memory_order_acq_rel);
            totalCnt.fetch_sub(1, std::memory_order_acq_rel);
        }
    };
    std::atomic<bool> shuttingDown_{false};
    std::mutex cancelMutex_;
    std::shared_ptr<core::CancelToken> sourceCancel_;
    std::shared_ptr<core::CancelToken> targetCancel_;
    std::shared_ptr<core::CancelToken> renderCancel_;
    std::shared_ptr<core::CancelToken> dragCancel_;
    std::shared_ptr<core::CancelToken> exportCancel_;
    std::shared_ptr<core::CancelToken> rangeCancel_;
    std::unique_ptr<ManagedWorker> inputWorker_;
    std::unique_ptr<ManagedWorker> renderWorker_;
    std::unique_ptr<ManagedWorker> auxWorker_;

    // Cached layout rects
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

    // Last rendered playhead/time to skip redundant repaints
    std::size_t lastTimerFrame_ = std::numeric_limits<std::size_t>::max();
    std::size_t lastTimerTotal_ = std::numeric_limits<std::size_t>::max();
    bool lastTimerPlaying_ = false;
    bool lastTimerBoundaryWait_ = false;

    // Header / Mode bar controls
    juce::Label statusLineLbl_;
    juce::TextButton statusDetailBtn_;
    juce::TextButton cancelWorkBtn_;
    juce::TextButton applyNowBtn_;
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
    juce::TextButton varyBtn_;
    GlyphMenuButton varyMenuBtn_{GlyphMenuButton::Kind::DownArrow};
    juce::Label bpmLbl_;
    juce::Slider bpmSlider_;
    juce::Label barsLbl_;
    juce::ComboBox barsCombo_;
    juce::Label identityLbl_;
    juce::Slider identityKnob_;
    juce::Label varietyLbl_;
    juce::Slider varietyKnob_;
    juce::Label fidelityLbl_;
    juce::Slider fidelityKnob_;
    juce::TextButton detailsToggleBtn_;

    // 4 Kit role pads (DRUMULIZE only)
    std::array<std::unique_ptr<KitPad>, app::kKitSlotCount> kitPads_;

    // Collapsible Details drawer
    juce::Label detailsHeaderLbl_;
    juce::TextButton detailsCloseBtn_;
    juce::Viewport detailsViewport_;
    DetailsContent detailsContent_;

    // Top-layer OverlayHost & modal controls (ALWAYS independent of body empty state!)
    OverlayHost overlayHost_;
    OverlayKind overlayKind_ = OverlayKind::None;
    juce::Label overlayTitleLbl_;
    juce::TextButton overlayCloseBtn_;
    juce::TextButton overlayActionBtn_;
    juce::TextButton overlayAltBtn_;
    juce::ComboBox deviceCombo_;
    juce::Label swapModeLbl_;
    juce::ComboBox swapModeCombo_;
    juce::TextEditor overlayText_;

    // Range Editor modal controls
    RangeWaveformCanvas rangeCanvas_;
    juce::Label rangeStartLbl_, rangeEndLbl_, rangeLenLbl_, rangeHintLbl_;
    juce::TextEditor rangeStartEdit_, rangeEndEdit_;
    juce::TextButton rangePreviewBtn_;
    std::filesystem::path pendingRangePath_;
    core::Role pendingRangeRole_ = core::Role::Source;
    int pendingRangeHz_ = 48000;
    core::Frame pendingRangeTotal_ = 0;
    core::Frame pendingRangeFirst_ = 0;
    core::Frame pendingRangeEnd_ = 0;
    bool pendingRangeFromExisting_ = false;

    // Shortcuts F1 modal controls
    juce::Viewport shortcutsViewport_;
    juce::Component shortcutsListComp_;
    std::vector<std::unique_ptr<juce::Label>> shortcutRowLabels_;
    std::vector<std::unique_ptr<juce::TextButton>> shortcutRebindBtns_;
    std::optional<stable::CommandId> rebindingCmd_;

    // Folder / Multi-file Picker modal controls
    juce::TextEditor folderSearchEdit_;
    juce::ToggleButton folderSubdirToggle_;
    juce::TextButton folderPrevBtn_, folderNextBtn_, folderPreviewBtn_;
    juce::Label folderHintLbl_;
    juce::ComboBox folderListCombo_;
    std::filesystem::path folderRootDir_;
    core::Role folderRole_ = core::Role::Source;
    std::vector<std::filesystem::path> folderAllFiles_;
    std::vector<std::filesystem::path> folderFilteredFiles_;

    // Unsaved confirm callback
    std::function<void()> pendingUnsavedProceed_;

    std::unique_ptr<juce::FileChooser> fileChooser_;
    LaunchOptions launchOpts_;
    bool captureScheduled_ = false;
    int captureCountdown_ = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MainComponent)
};

} // namespace d2::ui
