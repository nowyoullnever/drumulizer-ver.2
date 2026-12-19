#pragma once

#include "AudioLoader.hpp"
#include "analysis.hpp"
#include "app_service.hpp"
#include "core.hpp"
#include "loop_player.hpp"
#include "rendering.hpp"
#include "rhythm.hpp"
#include "session.hpp"

#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <atomic>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace d2::ui {

// Interactive 2D Material XY pad (AUTO center, Mechanical TL, Digital TR, Degraded BL, Alien BR).
class MaterialPad final : public juce::Component {
public:
    std::function<void(double x, double y, bool isDragStart)> onChange;

    void setXY(double x, double y) {
        x_ = std::clamp(x, -1.0, 1.0);
        y_ = std::clamp(y, -1.0, 1.0);
        repaint();
    }
    double getX() const noexcept { return x_; }
    double getY() const noexcept { return y_; }

    void paint(juce::Graphics& g) override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseDoubleClick(const juce::MouseEvent&) override;

private:
    void updateFromMouse(const juce::MouseEvent& e, bool isStart);
    double x_ = 0.0;
    double y_ = 0.0;
};

// Lightweight waveform display with live playhead line.
class WaveformStrip final : public juce::Component {
public:
    void setPeaks(std::vector<float> peaks) {
        peaks_ = std::move(peaks);
        repaint();
    }
    void setProgress(double p) {
        progress_ = std::clamp(p, 0.0, 1.0);
        repaint();
    }
    void paint(juce::Graphics& g) override;

private:
    std::vector<float> peaks_;
    double progress_ = 0.0;
};

// Draggable file handle for DAW / Explorer external drag-and-drop (EXP-06).
class DragHandleButton final : public juce::TextButton {
public:
    std::function<juce::File()> fileProvider;

    explicit DragHandleButton(const juce::String& label) : juce::TextButton(label) {}

    void mouseDrag(const juce::MouseEvent& e) override {
        if (e.getDistanceFromDragStart() < 6) return;
        if (!fileProvider) return;
        const auto f = fileProvider();
        if (f.existsAsFile()) {
            juce::DragAndDropContainer::performExternalDragDropOfFiles({f.getFullPathName()}, false, this);
        }
    }
};

class MainComponent final : public juce::Component,
                            public juce::AudioIODeviceCallback,
                            public juce::FileDragAndDropTarget,
                            public juce::Timer,
                            public juce::KeyListener {
public:
    MainComponent();
    ~MainComponent() override;

    void paint(juce::Graphics& g) override;
    void resized() override;

    // AudioIODeviceCallback — strictly zero-alloc, lock-free, real-time safe (SES-06).
    void audioDeviceIOCallbackWithContext(const float* const* inputChannelData, int numInputChannels,
                                          float* const* outputChannelData, int numOutputChannels,
                                          int numSamples,
                                          const juce::AudioIODeviceCallbackContext& context) override;
    void audioDeviceAboutToStart(juce::AudioIODevice* device) override;
    void audioDeviceStopped() override;

    // FileDragAndDropTarget
    bool isInterestedInFileDrag(const juce::StringArray& files) override;
    void filesDropped(const juce::StringArray& files, int x, int y) override;

    // Timer & KeyListener
    void timerCallback() override;
    bool keyPressed(const juce::KeyPress& key, juce::Component* originatingComponent) override;

private:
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

    struct PendingState {
        std::shared_ptr<io::SourceReader> sourceReader;
        std::shared_ptr<analysis::SourceIndex> sourceIndex;
        std::shared_ptr<io::SourceReader> targetReader;
        std::shared_ptr<analysis::TargetAnalysis> targetAnalysis;
        std::string sourcePath;
        std::string targetPath;
        app::ActiveKit activeKit;
        std::shared_ptr<app::LoopRenderResult> lastLoop;
        std::shared_ptr<rendering::ResynthResult> lastResynth;
        std::vector<float> waveformPeaks;
        std::uint64_t serial = 0;
        std::string statusText;
        bool isError = false;
    };

    void setupUi();
    void initAudioDevice();
    void populateDeviceCombo();
    void loadCatalog();
    void bindShortcuts();

    // Background worker helpers (never blocks UI or audio callback)
    std::uint64_t nextSerial() { return ++serialCounter_; }
    void runAsync(std::function<void(std::shared_ptr<core::CancelToken>, std::uint64_t)> task);
    void loadSourceAsync(const std::filesystem::path& path, core::Frame f0 = 0, core::Frame f1 = -1);
    void loadTargetAsync(const std::filesystem::path& path, core::Frame f0 = 0, core::Frame f1 = -1);
    void renderCurrentAsync(bool swapAtBoundary = true);
    void replaceKitOrRhythmAsync(bool newRhythm, bool newKit, int singleSlot = -1);

    // Undo / Redo (SES-04: lightweight snapshots, never re-analyzes SOURCE)
    UndoEntry captureUndo() const;
    void pushUndo(const UndoEntry& e);
    void applyUndo(const UndoEntry& e);
    void performUndo();
    void performRedo();
    void syncControlsFromState();

    // Export / Session / Preview
    void exportBundleAsync(app::BundleExportOptions opts);
    void saveSessionDialog();
    void openSessionDialog();
    void previewRawAudio(bool isSource);
    void previewKitSlot(int slotIdx);
    juce::File materializeDragFile(int slotIdx); // -1 = full loop, 0..3 = kit slot
    void setStatus(const juce::String& text, bool isError = false);
    void submitBufferToPlayer(const drum::Channels& pcm, int fs, std::uint64_t rev, bool swapAtBoundary);
    static std::vector<float> buildWaveformPeaks(const drum::Channels& pcm, int bins = 240);

    // Audio device + lock-free real-time playback engine
    juce::AudioDeviceManager deviceManager_;
    device::LoopPlaybackEngine player_;
    int currentDeviceRate_ = 48000;

    // Rhythm catalog & session state (message-thread owned except mutex-guarded shared snapshots)
    rhythm::RhythmCatalog catalog_;
    bool catalogLoaded_ = false;
    std::filesystem::path catalogPath_;
    std::filesystem::path tempDragDir_;
    std::filesystem::path lastExportDir_;

    std::mutex stateMutex_;
    std::shared_ptr<io::SourceReader> sourceReader_;
    std::shared_ptr<analysis::SourceIndex> sourceIndex_;
    std::shared_ptr<io::SourceReader> targetReader_;
    std::shared_ptr<analysis::TargetAnalysis> targetAnalysis_;
    std::string sourcePath_;
    std::string targetPath_;
    app::ActiveKit activeKit_;
    int lastResynthHz_ = 48000;
    std::shared_ptr<app::LoopRenderResult> lastLoop_;
    std::shared_ptr<rendering::ResynthResult> lastResynth_;

    // Logical control state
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
    bool exportPcm24_ = false;

    std::vector<UndoEntry> undoStack_;
    std::vector<UndoEntry> redoStack_;
    bool suppressControlCallbacks_ = false;
    bool macroDragGestureOpen_ = false;

    // Worker coordination
    std::atomic<std::uint64_t> serialCounter_{0};
    std::shared_ptr<core::CancelToken> activeCancel_;
    std::mutex cancelMutex_;
    std::atomic<int> activeWorkers_{0};
    std::atomic<bool> shuttingDown_{false};

    // UI Controls — Top bar
    juce::TextButton modeDrumBtn_{"DRUMULIZE"};
    juce::TextButton modeResynthBtn_{"RESYNTH"};
    juce::TextButton openSessionBtn_{"세션 열기"};
    juce::TextButton saveSessionBtn_{"세션 저장"};
    juce::TextButton undoBtn_{"실행취소 (Ctrl+Z)"};
    juce::TextButton redoBtn_{"다시실행"};
    juce::Label statusLabel_;

    // Input drop zone
    juce::Label sourceLabel_;
    juce::TextButton sourceOpenBtn_{"SOURCE 선택"};
    juce::TextButton sourcePreviewBtn_{"원본 듣기"};
    juce::Label targetLabel_;
    juce::TextButton targetOpenBtn_{"TARGET 선택"};
    juce::TextButton targetPreviewBtn_{"타깃 듣기"};

    // Transport bar
    juce::TextButton playBtn_{"PLAY"};
    juce::TextButton pauseBtn_{"PAUSE"};
    juce::TextButton stopBtn_{"STOP"};
    juce::ToggleButton loopToggle_{"LOOP"};
    juce::Label volumeLabel_{{}, "볼륨"};
    juce::Slider volumeSlider_;
    juce::Label timeReadout_{{}, "00:00.000 / 00:00.000"};
    juce::ComboBox deviceCombo_;
    juce::TextButton reconnectBtn_{"장치 재연결"};
    WaveformStrip waveform_;

    // DRUMULIZE panel
    juce::TextButton genBtn_{"Generate"};
    juce::TextButton newRhythmBtn_{"New Rhythm"};
    juce::TextButton newKitBtn_{"New Kit"};
    juce::TextButton newBothBtn_{"New Both"};
    juce::ToggleButton rhythmLockBtn_{"Rhythm Lock"};
    juce::ToggleButton kitLockBtn_{"Kit Lock"};
    juce::Label bpmLabel_{{}, "BPM"};
    juce::Slider bpmSlider_;
    juce::Label barsLabel_{{}, "마디"};
    juce::ComboBox barsCombo_;
    juce::Label seedLabel_{{}, "Seed"};
    juce::TextEditor seedEdit_;
    juce::TextButton customRhythmBtn_{"리듬 추가"};
    juce::Label rhythmInfoLabel_;

    // Active KIT 4 slots
    struct SlotRow {
        juce::Label roleLabel;
        juce::Label idLabel;
        juce::TextButton previewBtn{"듣기"};
        juce::TextButton replaceBtn{"교체"};
        juce::ToggleButton lockBtn{"잠금"};
        DragHandleButton dragBtn{"DAW 드래그"};
    };
    std::array<SlotRow, app::kKitSlotCount> slotRows_;

    // Sound Design macros
    juce::Label identityLbl_{{}, "IDENTITY"};
    juce::Slider identitySld_;
    juce::Label charLbl_{{}, "CHARACTER"};
    juce::Slider charSld_;
    juce::Label punchLbl_{{}, "PUNCH"};
    juce::Slider punchSld_;
    juce::Label decayLbl_{{}, "DECAY"};
    juce::Slider decaySld_;
    juce::Label dirtLbl_{{}, "DIRT"};
    juce::Slider dirtSld_;
    juce::Label sensLbl_{{}, "SENSITIVITY"};
    juce::Slider sensSld_;
    juce::Label fidelityLbl_{{}, "FIDELITY (RESYNTH)"};
    juce::Slider fidelitySld_;
    MaterialPad materialPad_;

    // Export panel
    juce::ComboBox formatCombo_;
    juce::TextButton expLoopBtn_{"LOOP 저장"};
    juce::TextButton expKitBtn_{"KIT 저장"};
    juce::TextButton expStemsBtn_{"STEMS 저장"};
    juce::TextButton expMidiBtn_{"MIDI 저장"};
    juce::TextButton expAllBtn_{"전체 저장 (ALL)"};
    DragHandleButton dragLoopBtn_{"LOOP → DAW 드래그"};

    std::unique_ptr<juce::FileChooser> fileChooser_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MainComponent)
};

} // namespace d2::ui
