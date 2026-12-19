#include "MainComponent.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <random>
#include <sstream>

namespace d2::ui {
namespace {

juce::String fromUtf8(const std::string& s) {
    return juce::String::fromUTF8(s.data(), static_cast<int>(s.size()));
}

std::string toUtf8(const juce::String& s) {
    return s.toStdString();
}

std::filesystem::path toFsPath(const juce::File& f) {
    const auto u8 = f.getFullPathName().toStdString();
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(u8.data()), u8.size()));
}

std::filesystem::path exeDir() {
    return toFsPath(juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory());
}

juce::String formatTimeMs(double sec) {
    sec = std::max(0.0, sec);
    const int totalMs = static_cast<int>(std::llround(sec * 1000.0));
    const int mins = totalMs / 60000;
    const int secs = (totalMs % 60000) / 1000;
    const int ms = totalMs % 1000;
    return juce::String::formatted("%02d:%02d.%03d", mins, secs, ms);
}

juce::Colour bgDark() { return juce::Colour(0xff1e222a); }
juce::Colour panelBg() { return juce::Colour(0xff282d37); }
juce::Colour accentBlue() { return juce::Colour(0xff3c78d8); }
juce::Colour accentAmber() { return juce::Colour(0xffe09f3e); }

} // namespace

// ---------------- MaterialPad ----------------
void MaterialPad::paint(juce::Graphics& g) {
    const auto b = getLocalBounds().toFloat();
    g.setColour(juce::Colour(0xff171a20));
    g.fillRoundedRectangle(b, 4.0f);
    g.setColour(juce::Colour(0xff4a5262));
    g.drawRoundedRectangle(b.reduced(0.5f), 4.0f, 1.0f);

    // Crosshairs
    g.setColour(juce::Colour(0xff343a46));
    g.drawLine(b.getCentreX(), b.getY(), b.getCentreX(), b.getBottom(), 1.0f);
    g.drawLine(b.getX(), b.getCentreY(), b.getRight(), b.getCentreY(), 1.0f);

    // Corner labels
    g.setColour(juce::Colour(0xff9aa5b5));
    g.setFont(11.0f);
    g.drawText("MECH", 6, 4, 60, 14, juce::Justification::left);
    g.drawText("DIGITAL", static_cast<int>(b.getWidth()) - 66, 4, 60, 14, juce::Justification::right);
    g.drawText("DEGRADED", 6, static_cast<int>(b.getHeight()) - 18, 70, 14, juce::Justification::left);
    g.drawText("ALIEN", static_cast<int>(b.getWidth()) - 66, static_cast<int>(b.getHeight()) - 18, 60, 14,
               juce::Justification::right);
    g.drawText("AUTO", static_cast<int>(b.getCentreX()) - 25, static_cast<int>(b.getCentreY()) + 4, 50, 12,
               juce::Justification::centred);

    // Dot
    const float px = b.getX() + static_cast<float>((x_ + 1.0) * 0.5) * b.getWidth();
    const float py = b.getY() + static_cast<float>((y_ + 1.0) * 0.5) * b.getHeight();
    g.setColour(accentAmber());
    g.fillEllipse(px - 6.0f, py - 6.0f, 12.0f, 12.0f);
    g.setColour(juce::Colours::white);
    g.drawEllipse(px - 6.0f, py - 6.0f, 12.0f, 12.0f, 1.5f);
}

void MaterialPad::updateFromMouse(const juce::MouseEvent& e, bool isStart) {
    const auto b = getLocalBounds().toFloat();
    x_ = std::clamp((static_cast<double>(e.position.x - b.getX()) / std::max(1.0f, b.getWidth())) * 2.0 - 1.0,
                    -1.0, 1.0);
    y_ = std::clamp((static_cast<double>(e.position.y - b.getY()) / std::max(1.0f, b.getHeight())) * 2.0 - 1.0,
                    -1.0, 1.0);
    repaint();
    if (onChange) onChange(x_, y_, isStart);
}

void MaterialPad::mouseDown(const juce::MouseEvent& e) { updateFromMouse(e, true); }
void MaterialPad::mouseDrag(const juce::MouseEvent& e) { updateFromMouse(e, false); }
void MaterialPad::mouseDoubleClick(const juce::MouseEvent&) {
    x_ = 0.0;
    y_ = 0.0;
    repaint();
    if (onChange) onChange(0.0, 0.0, true);
}

// ---------------- WaveformStrip ----------------
void WaveformStrip::paint(juce::Graphics& g) {
    const auto b = getLocalBounds().toFloat();
    g.setColour(juce::Colour(0xff14171c));
    g.fillRoundedRectangle(b, 3.0f);
    g.setColour(juce::Colour(0xff3c4352));
    g.drawRoundedRectangle(b.reduced(0.5f), 3.0f, 1.0f);

    if (!peaks_.empty()) {
        const float mid = b.getCentreY();
        const float halfH = b.getHeight() * 0.44f;
        const float step = b.getWidth() / static_cast<float>(peaks_.size());
        g.setColour(juce::Colour(0xff5b9bd5));
        for (std::size_t i = 0; i < peaks_.size(); ++i) {
            const float h = std::max(1.0f, peaks_[i] * halfH);
            const float x = b.getX() + static_cast<float>(i) * step;
            g.drawVerticalLine(static_cast<int>(x), mid - h, mid + h);
        }
    } else {
        g.setColour(juce::Colour(0xff778090));
        g.setFont(12.0f);
        g.drawText("오디오 파일을 드래그하거나 선택하면 자동 분석 및 루프가 준비됩니다.", getLocalBounds(),
                   juce::Justification::centred);
    }

    const float px = b.getX() + static_cast<float>(progress_) * b.getWidth();
    g.setColour(accentAmber());
    g.drawLine(px, b.getY(), px, b.getBottom(), 2.0f);
}

// ---------------- MainComponent ----------------
MainComponent::MainComponent() {
    // Use Windows Korean-capable default font so Korean UI stays crisp.
    juce::LookAndFeel::getDefaultLookAndFeel().setDefaultSansSerifTypefaceName("Malgun Gothic");

    tempDragDir_ = toFsPath(juce::File::getSpecialLocation(juce::File::tempDirectory)
                                .getChildFile("drumulizer_v2_drag"));
    std::error_code ec;
    std::filesystem::create_directories(tempDragDir_, ec);
    lastExportDir_ = toFsPath(juce::File::getSpecialLocation(juce::File::userDesktopDirectory));

    loadCatalog();
    setupUi();
    initAudioDevice();
    bindShortcuts();
    startTimerHz(25);
    setSize(1160, 800);
}

MainComponent::~MainComponent() {
    shuttingDown_.store(true, std::memory_order_release);
    stopTimer();
    removeKeyListener(this);

    {
        std::lock_guard<std::mutex> lock(cancelMutex_);
        if (activeCancel_) activeCancel_->cancel();
    }
    deviceManager_.removeAudioCallback(this);
    deviceManager_.closeAudioDevice();

    // Wait briefly for any running background worker before destroying state.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (activeWorkers_.load(std::memory_order_acquire) > 0 &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

void MainComponent::loadCatalog() {
    catalogPath_ = rhythm::RhythmCatalog::findDefaultBankPath(exeDir());
    if (catalogPath_.empty()) {
        catalogLoaded_ = false;
        setStatus("경고: rhythm_bank.json 누락 (CATALOG_MISSING). KIT/RESYNTH만 사용 가능.", true);
        return;
    }
    try {
        catalog_ = rhythm::RhythmCatalog::loadFromFile(catalogPath_);
        catalogLoaded_ = true;
        // Initialize deterministic default rhythm pattern (independent of SOURCE).
        const auto& pat = catalog_.selectDeterministic(rhythmSeed_, rhythmRev_, bars_);
        rhythmId_ = pat.id;
        rhythmInfoLabel_.setText("리듬: " + fromUtf8(pat.name) + " (" + fromUtf8(pat.id) + ") | " +
                                     fromUtf8(catalog_.version()),
                                 juce::dontSendNotification);
        setStatus("준비 완료 — SOURCE 음원을 드래그하거나 선택하세요. (오프라인)");
    } catch (const std::exception& e) {
        catalogLoaded_ = false;
        setStatus(juce::String("리듬 뱅크 오류 (CATALOG_INVALID): ") + e.what(), true);
    }
}

void MainComponent::setupUi() {
    auto addBtn = [&](juce::Button& b) {
        addAndMakeVisible(b);
        return &b;
    };
    auto addLbl = [&](juce::Label& l, const juce::String& text = {}, float size = 13.0f) {
        if (text.isNotEmpty()) l.setText(text, juce::dontSendNotification);
        l.setFont(size);
        l.setColour(juce::Label::textColourId, juce::Colour(0xffe6eaf2));
        addAndMakeVisible(l);
    };

    // Mode toggle
    addBtn(modeDrumBtn_);
    addBtn(modeResynthBtn_);
    modeDrumBtn_.setColour(juce::TextButton::buttonColourId, accentBlue());
    modeDrumBtn_.onClick = [this] {
        if (mode_ == core::Mode::Drumulize) return;
        pushUndo(captureUndo());
        mode_ = core::Mode::Drumulize;
        modeDrumBtn_.setColour(juce::TextButton::buttonColourId, accentBlue());
        modeResynthBtn_.setColour(juce::TextButton::buttonColourId, panelBg());
        fidelitySld_.setEnabled(false);
        renderCurrentAsync(true);
    };
    modeResynthBtn_.onClick = [this] {
        if (mode_ == core::Mode::Resynth) return;
        pushUndo(captureUndo());
        mode_ = core::Mode::Resynth;
        modeResynthBtn_.setColour(juce::TextButton::buttonColourId, accentBlue());
        modeDrumBtn_.setColour(juce::TextButton::buttonColourId, panelBg());
        fidelitySld_.setEnabled(true);
        renderCurrentAsync(true);
    };

    addBtn(openSessionBtn_);
    openSessionBtn_.onClick = [this] { openSessionDialog(); };
    addBtn(saveSessionBtn_);
    saveSessionBtn_.onClick = [this] { saveSessionDialog(); };
    addBtn(undoBtn_);
    undoBtn_.onClick = [this] { performUndo(); };
    addBtn(redoBtn_);
    redoBtn_.onClick = [this] { performRedo(); };
    addLbl(statusLabel_, "초기화 중...", 12.5f);
    statusLabel_.setJustificationType(juce::Justification::centredLeft);

    // Inputs
    addLbl(sourceLabel_, "SOURCE: 미선택 (여기에 WAV / MP3 / FLAC 드래그, 최대 600초)", 13.0f);
    addBtn(sourceOpenBtn_);
    sourceOpenBtn_.onClick = [this] {
        fileChooser_ = std::make_unique<juce::FileChooser>(
            "SOURCE 오디오 선택 (WAV/MP3/FLAC)", juce::File{}, "*.wav;*.wave;*.mp3;*.flac");
        fileChooser_->launchAsync(juce::FileBrowserComponent::openMode |
                                      juce::FileBrowserComponent::canSelectFiles,
                                  [this](const juce::FileChooser& fc) {
                                      const auto f = fc.getResult();
                                      if (f.existsAsFile()) loadSourceAsync(toFsPath(f));
                                  });
    };
    addBtn(sourcePreviewBtn_);
    sourcePreviewBtn_.onClick = [this] { previewRawAudio(true); };

    addLbl(targetLabel_, "TARGET (RESYNTH 전용): 미선택 (외부 드럼 루프, 최대 30초)", 13.0f);
    addBtn(targetOpenBtn_);
    targetOpenBtn_.onClick = [this] {
        fileChooser_ = std::make_unique<juce::FileChooser>(
            "TARGET 드럼 루프 선택 (WAV/MP3/FLAC)", juce::File{}, "*.wav;*.wave;*.mp3;*.flac");
        fileChooser_->launchAsync(juce::FileBrowserComponent::openMode |
                                      juce::FileBrowserComponent::canSelectFiles,
                                  [this](const juce::FileChooser& fc) {
                                      const auto f = fc.getResult();
                                      if (f.existsAsFile()) loadTargetAsync(toFsPath(f));
                                  });
    };
    addBtn(targetPreviewBtn_);
    targetPreviewBtn_.onClick = [this] { previewRawAudio(false); };

    // Transport
    addBtn(playBtn_);
    playBtn_.onClick = [this] { player_.setPlaying(true); };
    addBtn(pauseBtn_);
    pauseBtn_.onClick = [this] { player_.setPlaying(false); };
    addBtn(stopBtn_);
    stopBtn_.onClick = [this] { player_.requestStop(); };
    addAndMakeVisible(loopToggle_);
    loopToggle_.setToggleState(true, juce::dontSendNotification);
    loopToggle_.onClick = [this] { player_.setLooping(loopToggle_.getToggleState()); };

    addLbl(volumeLabel_, "볼륨", 12.0f);
    volumeSlider_.setRange(0.0, 1.25, 0.01);
    volumeSlider_.setValue(0.85, juce::dontSendNotification);
    volumeSlider_.setSliderStyle(juce::Slider::LinearHorizontal);
    volumeSlider_.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    volumeSlider_.onValueChange = [this] {
        player_.setMasterGain(static_cast<float>(volumeSlider_.getValue()));
    };
    addAndMakeVisible(volumeSlider_);

    addLbl(timeReadout_, "00:00.000 / 00:00.000", 12.5f);
    timeReadout_.setJustificationType(juce::Justification::centred);

    addAndMakeVisible(deviceCombo_);
    deviceCombo_.onChange = [this] {
        const auto name = deviceCombo_.getText();
        if (name.isEmpty()) return;
        juce::AudioDeviceManager::AudioDeviceSetup setup;
        deviceManager_.getAudioDeviceSetup(setup);
        setup.outputDeviceName = name;
        const auto err = deviceManager_.setAudioDeviceSetup(setup, true);
        if (err.isNotEmpty()) setStatus("오디오 장치 전환 실패: " + err, true);
        else setStatus("출력 장치 연결: " + name);
    };
    addBtn(reconnectBtn_);
    reconnectBtn_.onClick = [this] {
        deviceManager_.closeAudioDevice();
        initAudioDevice();
        populateDeviceCombo();
    };
    addAndMakeVisible(waveform_);

    // DRUMULIZE panel
    addBtn(genBtn_);
    genBtn_.onClick = [this] { renderCurrentAsync(false); };
    addBtn(newRhythmBtn_);
    newRhythmBtn_.onClick = [this] { replaceKitOrRhythmAsync(true, false); };
    addBtn(newKitBtn_);
    newKitBtn_.onClick = [this] { replaceKitOrRhythmAsync(false, true); };
    addBtn(newBothBtn_);
    newBothBtn_.onClick = [this] { replaceKitOrRhythmAsync(true, true); };

    addAndMakeVisible(rhythmLockBtn_);
    rhythmLockBtn_.onClick = [this] {
        if (suppressControlCallbacks_) return;
        pushUndo(captureUndo());
        rhythmLocked_ = rhythmLockBtn_.getToggleState();
    };
    addAndMakeVisible(kitLockBtn_);
    kitLockBtn_.onClick = [this] {
        if (suppressControlCallbacks_) return;
        pushUndo(captureUndo());
        kitLocked_ = kitLockBtn_.getToggleState();
    };

    addLbl(bpmLabel_, "BPM", 12.0f);
    bpmSlider_.setRange(60.0, 240.0, 0.1);
    bpmSlider_.setValue(120.0, juce::dontSendNotification);
    bpmSlider_.setSliderStyle(juce::Slider::LinearHorizontal);
    bpmSlider_.setTextBoxStyle(juce::Slider::TextBoxRight, false, 58, 22);
    bpmSlider_.onDragStart = [this] { pushUndo(captureUndo()); };
    bpmSlider_.onValueChange = [this] {
        if (suppressControlCallbacks_) return;
        bpmMilli_ = static_cast<int>(std::llround(bpmSlider_.getValue() * 1000.0));
    };
    bpmSlider_.onDragEnd = [this] {
        if (mode_ == core::Mode::Drumulize) renderCurrentAsync(true);
    };
    addAndMakeVisible(bpmSlider_);

    addLbl(barsLabel_, "마디", 12.0f);
    barsCombo_.addItem("1 마디", 1);
    barsCombo_.addItem("2 마디", 2);
    barsCombo_.addItem("4 마디", 4);
    barsCombo_.addItem("8 마디", 8);
    barsCombo_.setSelectedId(2, juce::dontSendNotification);
    barsCombo_.onChange = [this] {
        if (suppressControlCallbacks_) return;
        pushUndo(captureUndo());
        bars_ = barsCombo_.getSelectedId();
        if (mode_ == core::Mode::Drumulize) renderCurrentAsync(true);
    };
    addAndMakeVisible(barsCombo_);

    addLbl(seedLabel_, "Seed", 12.0f);
    seedEdit_.setText("42", false);
    seedEdit_.setInputRestrictions(20, "0123456789");
    seedEdit_.onReturnKey = [this] {
        const auto txt = seedEdit_.getText().toStdString();
        if (!txt.empty()) {
            pushUndo(captureUndo());
            try {
                rhythmSeed_ = std::stoull(txt);
                kitSeed_ = rhythmSeed_;
                if (catalogLoaded_) {
                    const auto& pat = catalog_.selectDeterministic(rhythmSeed_, rhythmRev_, bars_);
                    rhythmId_ = pat.id;
                }
                renderCurrentAsync(true);
            } catch (...) {}
        }
    };
    addAndMakeVisible(seedEdit_);

    addBtn(customRhythmBtn_);
    customRhythmBtn_.onClick = [this] {
        fileChooser_ = std::make_unique<juce::FileChooser>("커스텀 리듬 JSON 선택", juce::File{}, "*.json");
        fileChooser_->launchAsync(juce::FileBrowserComponent::openMode |
                                      juce::FileBrowserComponent::canSelectFiles,
                                  [this](const juce::FileChooser& fc) {
                                      const auto f = fc.getResult();
                                      if (!f.existsAsFile()) return;
                                      try {
                                          catalog_.addUserPatternFromFile(toFsPath(f));
                                          catalogLoaded_ = true;
                                          setStatus("커스텀 리듬 패턴이 라이브러리에 추가되었습니다.");
                                      } catch (const std::exception& e) {
                                          setStatus(juce::String("리듬 추가 실패: ") + e.what(), true);
                                      }
                                  });
    };
    addLbl(rhythmInfoLabel_, "리듬: 대기 중", 11.5f);

    // Active KIT 4 rows
    static constexpr std::array<const char*, app::kKitSlotCount> kNames = {"KICK", "SNARE", "HAT", "TEXTURE"};
    for (int i = 0; i < app::kKitSlotCount; ++i) {
        auto& r = slotRows_[static_cast<std::size_t>(i)];
        addLbl(r.roleLabel, kNames[static_cast<std::size_t>(i)], 12.0f);
        r.roleLabel.setColour(juce::Label::textColourId, accentAmber());
        addLbl(r.idLabel, "(비어 있음)", 11.5f);
        addBtn(r.previewBtn);
        r.previewBtn.onClick = [this, i] { previewKitSlot(i); };
        addBtn(r.replaceBtn);
        r.replaceBtn.onClick = [this, i] { replaceKitOrRhythmAsync(false, false, i); };
        addAndMakeVisible(r.lockBtn);
        r.lockBtn.onClick = [this, i] {
            if (suppressControlCallbacks_) return;
            pushUndo(captureUndo());
            slotLocks_[static_cast<std::size_t>(i)] =
                slotRows_[static_cast<std::size_t>(i)].lockBtn.getToggleState();
        };
        addAndMakeVisible(r.dragBtn);
        r.dragBtn.fileProvider = [this, i] { return materializeDragFile(i); };
    }

    // Sound Design macro sliders (single drag = 1 Undo entry)
    auto setupMacroSlider = [&](juce::Label& lbl, juce::Slider& sld, const juce::String& name,
                                double initVal, std::function<void(double)> setter) {
        addLbl(lbl, name, 11.5f);
        sld.setRange(0.0, 100.0, 1.0);
        sld.setValue(initVal, juce::dontSendNotification);
        sld.setSliderStyle(juce::Slider::LinearHorizontal);
        sld.setTextBoxStyle(juce::Slider::TextBoxRight, false, 44, 20);
        sld.onDragStart = [this] { pushUndo(captureUndo()); };
        sld.onValueChange = [this, setter, &sld] {
            if (suppressControlCallbacks_) return;
            setter(sld.getValue() / 100.0);
        };
        sld.onDragEnd = [this] { renderCurrentAsync(true); };
        addAndMakeVisible(sld);
    };

    setupMacroSlider(identityLbl_, identitySld_, "IDENTITY", 55.0,
                     [this](double v) { macros_.identity = v; });
    setupMacroSlider(charLbl_, charSld_, "CHARACTER", 50.0,
                     [this](double v) { macros_.character = v; });
    setupMacroSlider(punchLbl_, punchSld_, "PUNCH", 60.0,
                     [this](double v) { macros_.punch = v; });
    setupMacroSlider(decayLbl_, decaySld_, "DECAY", 40.0,
                     [this](double v) { macros_.decay = v; });
    setupMacroSlider(dirtLbl_, dirtSld_, "DIRT", 0.0,
                     [this](double v) { macros_.dirt = v; });
    setupMacroSlider(sensLbl_, sensSld_, "SENSITIVITY", 50.0,
                     [this](double v) { sensitivity_ = v * 100.0; });
    setupMacroSlider(fidelityLbl_, fidelitySld_, "FIDELITY (RESYNTH)", 70.0,
                     [this](double v) { fidelity_ = v; });
    fidelitySld_.setEnabled(false);

    // Sensitivity re-scan on drag end
    sensSld_.onDragEnd = [this] {
        std::string sp;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            sp = sourcePath_;
        }
        if (!sp.empty()) loadSourceAsync(std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(sp.data()), sp.size())));
    };

    addAndMakeVisible(materialPad_);
    materialPad_.onChange = [this](double x, double y, bool isStart) {
        if (isStart && !macroDragGestureOpen_) {
            pushUndo(captureUndo());
            macroDragGestureOpen_ = true;
        }
        macros_.materialX = x;
        macros_.materialY = y;
        if (!isStart) renderCurrentAsync(true);
    };
    materialPad_.addMouseListener(this, false);

    // Export panel
    formatCombo_.addItem("WAV Float32", 1);
    formatCombo_.addItem("WAV PCM24", 2);
    formatCombo_.setSelectedId(1, juce::dontSendNotification);
    formatCombo_.onChange = [this] { exportPcm24_ = (formatCombo_.getSelectedId() == 2); };
    addAndMakeVisible(formatCombo_);

    auto makeExp = [&](juce::TextButton& b, bool lp, bool kt, bool st, bool md) {
        addBtn(b);
        b.onClick = [this, lp, kt, st, md] {
            app::BundleExportOptions o;
            o.exportLoop = lp;
            o.exportKit = kt;
            o.exportStems = st;
            o.exportMidi = md;
            o.exportManifest = true;
            o.format = exportPcm24_ ? io::WavFormat::Pcm24 : io::WavFormat::Float32;
            exportBundleAsync(o);
        };
    };
    makeExp(expLoopBtn_, true, false, false, false);
    makeExp(expKitBtn_, false, true, false, false);
    makeExp(expStemsBtn_, false, false, true, false);
    makeExp(expMidiBtn_, false, false, false, true);
    makeExp(expAllBtn_, true, true, true, true);

    addAndMakeVisible(dragLoopBtn_);
    dragLoopBtn_.fileProvider = [this] { return materializeDragFile(-1); };
}

void MainComponent::initAudioDevice() {
    const auto err = deviceManager_.initialise(0, 2, nullptr, true);
    if (err.isNotEmpty()) {
        setStatus("오디오 장치 초기화 실패 (DEVICE_LOST): " + err + " (오프라인 저장은 가능)", true);
    }
    deviceManager_.addAudioCallback(this);
    populateDeviceCombo();
}

void MainComponent::populateDeviceCombo() {
    deviceCombo_.clear(juce::dontSendNotification);
    int id = 1;
    juce::String activeName;
    if (auto* dev = deviceManager_.getCurrentAudioDevice()) {
        activeName = dev->getName();
        currentDeviceRate_ = static_cast<int>(dev->getCurrentSampleRate());
    }
    int activeId = 0;
    if (auto* type = deviceManager_.getCurrentDeviceTypeObject()) {
        for (const auto& name : type->getDeviceNames(false)) {
            deviceCombo_.addItem(name, id);
            if (name == activeName) activeId = id;
            ++id;
        }
    }
    if (activeId > 0) deviceCombo_.setSelectedId(activeId, juce::dontSendNotification);
}

void MainComponent::bindShortcuts() {
    addKeyListener(this);
    setWantsKeyboardFocus(true);
}

bool MainComponent::keyPressed(const juce::KeyPress& key, juce::Component*) {
    if (key == juce::KeyPress::spaceKey) {
        player_.setPlaying(!player_.isPlaying());
        return true;
    }
    if (key.getModifiers().isCommandDown() && key.getKeyCode() == 'Z') {
        if (key.getModifiers().isShiftDown()) performRedo();
        else performUndo();
        return true;
    }
    return false;
}

void MainComponent::audioDeviceAboutToStart(juce::AudioIODevice* device) {
    if (device) currentDeviceRate_ = static_cast<int>(device->getCurrentSampleRate());
}

void MainComponent::audioDeviceStopped() {}

// Real-time audio callback: strictly ZERO alloc, lock, IO, log, UI, throw! (SES-06)
void MainComponent::audioDeviceIOCallbackWithContext(const float* const*, int,
                                                     float* const* outputChannelData,
                                                     int numOutputChannels, int numSamples,
                                                     const juce::AudioIODeviceCallbackContext&) {
    if (numOutputChannels <= 0 || numSamples <= 0 || !outputChannelData[0]) return;
    float* outL = outputChannelData[0];
    float* outR = (numOutputChannels >= 2 && outputChannelData[1]) ? outputChannelData[1] : outL;
    player_.processBlock(outL, outR, static_cast<std::size_t>(numSamples));
    for (int ch = 2; ch < numOutputChannels; ++ch) {
        if (outputChannelData[ch]) {
            std::fill_n(outputChannelData[ch], numSamples, 0.0f);
        }
    }
}

bool MainComponent::isInterestedInFileDrag(const juce::StringArray& files) {
    for (const auto& f : files) {
        const auto ext = juce::File(f).getFileExtension().toLowerCase();
        if (ext == ".wav" || ext == ".wave" || ext == ".mp3" || ext == ".flac" || ext == ".json") {
            return true;
        }
    }
    return false;
}

void MainComponent::filesDropped(const juce::StringArray& files, int, int y) {
    if (files.isEmpty()) return;
    const juce::File f(files[0]);
    const auto ext = f.getFileExtension().toLowerCase();
    if (ext == ".json") {
        try {
            catalog_.addUserPatternFromFile(toFsPath(f));
            setStatus("커스텀 리듬 JSON을 추가했습니다.");
        } catch (const std::exception& e) {
            setStatus(juce::String("JSON 로드 실패: ") + e.what(), true);
        }
        return;
    }
    // Upper drop zone = SOURCE; lower target zone when in RESYNTH = TARGET
    const bool dropTarget = (mode_ == core::Mode::Resynth && y >= 115 && y <= 165);
    if (dropTarget) loadTargetAsync(toFsPath(f));
    else loadSourceAsync(toFsPath(f));
}

void MainComponent::timerCallback() {
    player_.reclaim();
    const std::size_t cur = player_.playheadFrame();
    const std::size_t tot = player_.totalFrames();
    const double sr = static_cast<double>(std::max(1, currentDeviceRate_));
    const double curSec = static_cast<double>(cur) / sr;
    const double totSec = static_cast<double>(tot) / sr;
    timeReadout_.setText(formatTimeMs(curSec) + " / " + formatTimeMs(totSec), juce::dontSendNotification);
    waveform_.setProgress(tot > 0 ? static_cast<double>(cur) / static_cast<double>(tot) : 0.0);

    // Reset material drag gesture flag when mouse released
    if (macroDragGestureOpen_ && !juce::ModifierKeys::getCurrentModifiers().isLeftButtonDown()) {
        macroDragGestureOpen_ = false;
    }
}

void MainComponent::setStatus(const juce::String& text, bool isError) {
    statusLabel_.setText(text, juce::dontSendNotification);
    statusLabel_.setColour(juce::Label::textColourId,
                           isError ? juce::Colour(0xffff8a80) : juce::Colour(0xffc9e4ca));
}

void MainComponent::runAsync(
    std::function<void(std::shared_ptr<core::CancelToken>, std::uint64_t)> task) {
    if (shuttingDown_.load(std::memory_order_acquire)) return;
    auto cancel = std::make_shared<core::CancelToken>();
    const std::uint64_t serial = nextSerial();
    {
        std::lock_guard<std::mutex> lock(cancelMutex_);
        if (activeCancel_) activeCancel_->cancel();
        activeCancel_ = cancel;
    }
    activeWorkers_.fetch_add(1, std::memory_order_acq_rel);
    std::thread([this, cancel, serial, fn = std::move(task)] {
        try {
            fn(cancel, serial);
        } catch (const core::EngineError& e) {
            if (e.code() != core::ErrorCode::Cancelled && !shuttingDown_.load()) {
                const juce::String msg =
                    fromUtf8(std::string(core::errorCodeString(e.code())) + ": " + e.what());
                juce::MessageManager::callAsync([this, msg] { setStatus(msg, true); });
            }
        } catch (const std::exception& e) {
            if (!shuttingDown_.load()) {
                const juce::String msg = juce::String("오류: ") + e.what();
                juce::MessageManager::callAsync([this, msg] { setStatus(msg, true); });
            }
        }
        activeWorkers_.fetch_sub(1, std::memory_order_acq_rel);
    }).detach();
}

std::vector<float> MainComponent::buildWaveformPeaks(const drum::Channels& pcm, int bins) {
    std::vector<float> peaks(static_cast<std::size_t>(bins), 0.0f);
    if (pcm.empty() || pcm[0].empty()) return peaks;
    const std::size_t n = pcm[0].size();
    for (int b = 0; b < bins; ++b) {
        const std::size_t s0 = static_cast<std::size_t>(b) * n / static_cast<std::size_t>(bins);
        const std::size_t s1 = std::min(n, static_cast<std::size_t>(b + 1) * n / static_cast<std::size_t>(bins));
        double p = 0.0;
        for (const auto& ch : pcm) {
            for (std::size_t i = s0; i < s1; ++i) p = std::max(p, std::abs(ch[i]));
        }
        peaks[static_cast<std::size_t>(b)] = static_cast<float>(std::min(1.0, p));
    }
    return peaks;
}

void MainComponent::submitBufferToPlayer(const drum::Channels& pcm, int fs, std::uint64_t rev,
                                         bool swapAtBoundary) {
    if (pcm.empty() || pcm[0].empty()) return;
    const std::size_t n = std::min(pcm[0].size(), device::LoopPlaybackEngine::kMaxLoopFrames);
    std::vector<float> l(n), r(n);
    for (std::size_t i = 0; i < n; ++i) {
        l[i] = static_cast<float>(pcm[0][i]);
        r[i] = static_cast<float>((pcm.size() > 1) ? pcm[1][i] : pcm[0][i]);
    }
    player_.submitLoop(l.data(), r.data(), n, fs, rev, swapAtBoundary);
}

void MainComponent::loadSourceAsync(const std::filesystem::path& path, core::Frame f0, core::Frame f1) {
    setStatus("SOURCE 분석 중... (취소/교체 가능)");
    const auto sens = sensitivity_;
    const auto macros = macros_;
    const auto seed = kitSeed_;
    const auto rev = kitRev_;
    const auto bars = bars_;
    const auto bpmMilli = bpmMilli_;
    const auto rSeed = rhythmSeed_;
    const auto rRev = rhythmRev_;
    const auto rId = rhythmId_;
    const auto catCopy = catalog_;
    const bool catOk = catalogLoaded_;
    const auto mode = mode_;

    runAsync([this, path, f0, f1, sens, macros, seed, rev, bars, bpmMilli, rSeed, rRev, rId,
              catCopy, catOk, mode](std::shared_ptr<core::CancelToken> cancel, std::uint64_t serial) {
        // Check metadata first so >600s files prompt clean trim range.
        int mHz = 0, mCh = 0;
        core::Frame mTot = 0;
        std::string mFmt, mErr;
        if (!inspectAudioMetadata(path, mHz, mCh, mTot, mFmt, mErr)) {
            throw core::EngineError(core::ErrorCode::UnsupportedFormat, mErr);
        }
        core::Frame useEnd = f1;
        if (useEnd < 0 && mTot > static_cast<core::Frame>(mHz) * 600) {
            useEnd = static_cast<core::Frame>(mHz) * 600; // Trim safely to first 600s
        }
        auto loaded = loadAudioFile(path, core::Role::Source, f0, useEnd, cancel.get());
        cancel->throwIfCancelled();

        auto idx = std::make_shared<analysis::SourceIndex>(
            analysis::scanSource(*loaded.reader, {12, sens}, cancel.get()));
        cancel->throwIfCancelled();

        if (idx->silent) {
            throw core::EngineError(core::ErrorCode::Silent, "SOURCE가 무음입니다. 루프를 생성하지 않았습니다.");
        }
        if (idx->candidates.empty()) {
            throw core::EngineError(core::ErrorCode::NoCandidate, "유효한 음향 후보를 찾지 못했습니다.");
        }

        auto kit = app::buildActiveKit(*loaded.reader, *idx, macros, seed, rev, nullptr, false, {}, {},
                                       cancel.get());
        cancel->throwIfCancelled();

        std::shared_ptr<app::LoopRenderResult> loopRes;
        std::vector<float> peaks;
        if (mode == core::Mode::Drumulize && catOk) {
            const auto* pat = catCopy.findById(rId);
            if (!pat) pat = &catCopy.selectDeterministic(rSeed, rRev, bars);
            loopRes = std::make_shared<app::LoopRenderResult>(app::renderDrumulizeLoop(
                kit, *pat, catCopy.version(), bpmMilli, bars, rSeed, rRev, rev, macros, cancel.get()));
            if (loopRes->ok) peaks = buildWaveformPeaks(loopRes->loopPcm);
        }

        cancel->throwIfCancelled();
        if (serial != serialCounter_.load(std::memory_order_acquire)) return;

        const auto pathStr = path.u8string();
        const std::string utf8Path(reinterpret_cast<const char*>(pathStr.data()), pathStr.size());
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            sourceReader_ = loaded.reader;
            sourceIndex_ = idx;
            sourcePath_ = utf8Path;
            activeKit_ = kit;
            if (loopRes) lastLoop_ = loopRes;
        }

        if (loopRes && loopRes->ok) {
            submitBufferToPlayer(loopRes->loopPcm, loopRes->sampleRate, serial, false);
        }

        const bool trimmed = (useEnd >= 0 && useEnd < mTot);
        const juce::String info =
            "SOURCE: " + fromUtf8(loaded.displayName) + " [" + fromUtf8(loaded.formatLabel) + " " +
            juce::String(loaded.sourceHz) + "Hz " + juce::String(loaded.channels) + "ch, 후보 " +
            juce::String(idx->candidates.size()) + "개" + (trimmed ? ", 600초 구간 선택됨" : "") + "]";

        juce::MessageManager::callAsync([this, info, peaks, kit, loopRes, catOk] {
            sourceLabel_.setText(info, juce::dontSendNotification);
            if (!peaks.empty()) waveform_.setPeaks(peaks);
            for (int i = 0; i < app::kKitSlotCount; ++i) {
                const auto& sl = kit.slots[static_cast<std::size_t>(i)];
                slotRows_[static_cast<std::size_t>(i)].idLabel.setText(
                    sl.filled ? fromUtf8(sl.candidateId) : "(비어 있음)", juce::dontSendNotification);
            }
            if (loopRes && loopRes->ok) {
                rhythmInfoLabel_.setText("리듬: " + fromUtf8(loopRes->pattern.name) + " (" +
                                             fromUtf8(loopRes->pattern.id) + ") | " +
                                             fromUtf8(loopRes->catalogVersion),
                                         juce::dontSendNotification);
                setStatus("LoopReady — PLAY로 재생하거나 Export LOOP으로 저장하세요.");
            } else if (!catOk) {
                setStatus("KitReady (리듬 뱅크 없음: 개별 원샷/RESYNTH 사용 가능)", true);
            } else {
                setStatus("SOURCE 분석 완료. RESYNTH 모드에서 TARGET을 선택하세요.");
            }
        });
    });
}

void MainComponent::loadTargetAsync(const std::filesystem::path& path, core::Frame f0, core::Frame f1) {
    setStatus("TARGET 분석 중...");
    const auto macros = macros_;
    const auto fid = fidelity_;
    runAsync([this, path, f0, f1, macros, fid](std::shared_ptr<core::CancelToken> cancel,
                                                std::uint64_t serial) {
        int mHz = 0, mCh = 0;
        core::Frame mTot = 0;
        std::string mFmt, mErr;
        if (!inspectAudioMetadata(path, mHz, mCh, mTot, mFmt, mErr)) {
            throw core::EngineError(core::ErrorCode::UnsupportedFormat, mErr);
        }
        core::Frame useEnd = f1;
        if (useEnd < 0 && mTot > static_cast<core::Frame>(mHz) * 30) {
            useEnd = static_cast<core::Frame>(mHz) * 30;
        }
        auto loaded = loadAudioFile(path, core::Role::Target, f0, useEnd, cancel.get());
        auto ta = std::make_shared<analysis::TargetAnalysis>(
            analysis::analyzeTarget(*loaded.reader, cancel.get()));
        cancel->throwIfCancelled();

        const auto pathStr = path.u8string();
        const std::string utf8Path(reinterpret_cast<const char*>(pathStr.data()), pathStr.size());
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            targetReader_ = loaded.reader;
            targetAnalysis_ = ta;
            targetPath_ = utf8Path;
        }

        const juce::String info =
            "TARGET: " + fromUtf8(loaded.displayName) + " [" + fromUtf8(loaded.formatLabel) + " " +
            juce::String(loaded.sourceHz) + "Hz, 이벤트 " + juce::String(ta->events.size()) + "개]";
        juce::MessageManager::callAsync([this, info, serial] {
            targetLabel_.setText(info, juce::dontSendNotification);
            if (serial == serialCounter_.load(std::memory_order_acquire) && mode_ == core::Mode::Resynth) {
                renderCurrentAsync(true);
            } else {
                setStatus("TARGET 분석 완료 (SOURCE 및 KIT 유지됨).");
            }
        });
    });
}

void MainComponent::renderCurrentAsync(bool swapAtBoundary) {
    const auto mode = mode_;
    const auto macros = macros_;
    const auto fid = fidelity_;
    const auto bpmMilli = bpmMilli_;
    const auto bars = bars_;
    const auto rSeed = rhythmSeed_;
    const auto rRev = rhythmRev_;
    const auto kSeed = kitSeed_;
    const auto kRev = kitRev_;
    const auto rId = rhythmId_;
    const auto catCopy = catalog_;
    const bool catOk = catalogLoaded_;

    runAsync([this, swapAtBoundary, mode, macros, fid, bpmMilli, bars, rSeed, rRev, kSeed, kRev,
              rId, catCopy, catOk](std::shared_ptr<core::CancelToken> cancel, std::uint64_t serial) {
        std::shared_ptr<io::SourceReader> sr;
        std::shared_ptr<analysis::SourceIndex> si;
        std::shared_ptr<analysis::TargetAnalysis> ta;
        app::ActiveKit prevKit;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            sr = sourceReader_;
            si = sourceIndex_;
            ta = targetAnalysis_;
            prevKit = activeKit_;
        }
        if (!sr || !si) return;

        if (mode == core::Mode::Drumulize) {
            if (!catOk) {
                throw core::EngineError(core::ErrorCode::CatalogMissing, "리듬 뱅크가 없습니다.");
            }
            const auto* pat = catCopy.findById(rId);
            if (!pat) pat = &catCopy.selectDeterministic(rSeed, rRev, bars);

            // Re-prepare shots only if macro settings changed (cached PreparedShot stays untouched otherwise).
            std::vector<std::string> forcedIds;
            for (const auto& s : prevKit.slots) forcedIds.push_back(s.candidateId);
            auto kit = app::buildActiveKit(*sr, *si, macros, kSeed, kRev, &prevKit, true, {},
                                           forcedIds, cancel.get());
            auto loopRes = std::make_shared<app::LoopRenderResult>(app::renderDrumulizeLoop(
                kit, *pat, catCopy.version(), bpmMilli, bars, rSeed, rRev, kRev, macros, cancel.get()));
            cancel->throwIfCancelled();
            if (serial != serialCounter_.load(std::memory_order_acquire)) return;

            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                activeKit_ = kit;
                lastLoop_ = loopRes;
            }
            if (loopRes->ok) {
                submitBufferToPlayer(loopRes->loopPcm, loopRes->sampleRate, serial, swapAtBoundary);
                auto peaks = buildWaveformPeaks(loopRes->loopPcm);
                juce::MessageManager::callAsync([this, peaks, loopRes, kit] {
                    waveform_.setPeaks(peaks);
                    rhythmInfoLabel_.setText("리듬: " + fromUtf8(loopRes->pattern.name) + " (" +
                                                 fromUtf8(loopRes->pattern.id) + ")",
                                             juce::dontSendNotification);
                    for (int i = 0; i < app::kKitSlotCount; ++i) {
                        const auto& sl = kit.slots[static_cast<std::size_t>(i)];
                        slotRows_[static_cast<std::size_t>(i)].idLabel.setText(
                            sl.filled ? fromUtf8(sl.candidateId) : "(비어 있음)",
                            juce::dontSendNotification);
                    }
                    setStatus("LoopReady — " + juce::String(loopRes->bpmMilli / 1000.0, 1) + " BPM / " +
                              juce::String(loopRes->bars) + "마디 (Peak " +
                              juce::String(loopRes->peak, 3) + ")");
                });
            }
        } else {
            if (!ta) {
                juce::MessageManager::callAsync(
                    [this] { setStatus("RESYNTH: TARGET 드럼 루프를 선택하세요."); });
                return;
            }
            std::vector<rendering::SourceMaterial> pool;
            const int fs = sr->info().engineHz;
            for (const auto& c : si->candidates) {
                cancel->throwIfCancelled();
                const auto win = analysis::gatherWindow(
                    *sr, si->probes[static_cast<std::size_t>(c.binIndex)], c.attack);
                auto parts = core::ref::split(win.pcm, fs);
                auto shot = std::make_shared<const rendering::PreparedShot>(
                    rendering::prepareShot(c.id, sr->info().contentFingerprint, c.attack, win, parts,
                                           fs, macros, c.timbre));
                rendering::SourceMaterial sm;
                sm.candidateId = c.id;
                sm.sourceFingerprint = sr->info().contentFingerprint;
                sm.impactFrame = win.base + win.hit;
                sm.localHit = win.hit;
                sm.attack = c.attack;
                sm.parts = std::move(parts);
                sm.timbre = c.timbre;
                sm.prepared = std::move(shot);
                pool.push_back(std::move(sm));
            }
            auto rRes = std::make_shared<rendering::ResynthResult>(
                rendering::renderResynth(*ta, pool, fs, fid, macros, cancel.get()));
            cancel->throwIfCancelled();
            if (serial != serialCounter_.load(std::memory_order_acquire)) return;

            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                lastResynth_ = rRes;
                lastResynthHz_ = fs;
            }
            if (rRes->ok && rRes->status == core::ErrorCode::Ok) {
                submitBufferToPlayer(rRes->pcm, fs, serial, swapAtBoundary);
                auto peaks = buildWaveformPeaks(rRes->pcm);
                juce::MessageManager::callAsync([this, peaks, rRes] {
                    waveform_.setPeaks(peaks);
                    setStatus("RESYNTH 완료 — 이벤트 " + juce::String(rRes->placements.size()) +
                              "개 (Peak " + juce::String(rRes->peak, 3) + ")");
                });
            } else {
                const juce::String msg = fromUtf8(
                    std::string(core::errorCodeString(rRes->status)) + ": " + rRes->reason);
                juce::MessageManager::callAsync([this, msg] { setStatus(msg, true); });
            }
        }
    });
}

void MainComponent::replaceKitOrRhythmAsync(bool newRhythm, bool newKit, int singleSlot) {
    if (!sourceReader_ || !sourceIndex_) {
        setStatus("먼저 SOURCE 음원을 불러오세요.", true);
        return;
    }

    const bool doRhythm = newRhythm && !rhythmLocked_ && catalogLoaded_;
    const bool doKit = newKit && !kitLocked_;
    const bool doSlot = (singleSlot >= 0) && !slotLocks_[static_cast<std::size_t>(singleSlot)];

    if (!doRhythm && !doKit && !doSlot) {
        setStatus("NO_ALTERNATIVE — 모든 변경 대상이 잠겨 있어 현재 결과를 유지합니다.", true);
        return;
    }

    pushUndo(captureUndo());
    if (doRhythm) {
        const auto prevPat = catalog_.findById(rhythmId_);
        const std::string prevHash = prevPat ? prevPat->timingHash : "";
        ++rhythmRev_;
        const auto& next = catalog_.selectDeterministic(rhythmSeed_, rhythmRev_, bars_, prevHash);
        rhythmId_ = next.id;
    }

    if (doKit || doSlot) {
        ++kitRev_;
        std::shared_ptr<io::SourceReader> sr;
        std::shared_ptr<analysis::SourceIndex> si;
        app::ActiveKit prevKit;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            sr = sourceReader_;
            si = sourceIndex_;
            prevKit = activeKit_;
        }
        if (doSlot) {
            core::ErrorCode code = core::ErrorCode::Ok;
            std::string reason;
            if (!app::replaceSingleKitSlot(*sr, *si, macros_, kitSeed_, kitRev_,
                                           static_cast<rhythm::SlotRole>(singleSlot), prevKit, code,
                                           reason)) {
                setStatus(fromUtf8(std::string(core::errorCodeString(code)) + ": " + reason), true);
                return;
            }
        } else {
            prevKit = app::buildActiveKit(*sr, *si, macros_, kitSeed_, kitRev_, &prevKit, false,
                                          slotLocks_);
        }
        std::lock_guard<std::mutex> lock(stateMutex_);
        activeKit_ = prevKit;
    }
    renderCurrentAsync(true);
}

MainComponent::UndoEntry MainComponent::captureUndo() const {
    UndoEntry u;
    u.mode = mode_;
    u.bpmMilli = bpmMilli_;
    u.bars = bars_;
    u.rhythmSeed = rhythmSeed_;
    u.kitSeed = kitSeed_;
    u.rhythmRev = rhythmRev_;
    u.kitRev = kitRev_;
    u.rhythmId = rhythmId_;
    u.rhythmLocked = rhythmLocked_;
    u.kitLocked = kitLocked_;
    u.slotLocks = slotLocks_;
    u.macros = macros_;
    u.fidelity = fidelity_;
    u.sensitivity = sensitivity_;
    for (int i = 0; i < app::kKitSlotCount; ++i) {
        u.candidateIds[static_cast<std::size_t>(i)] =
            activeKit_.slots[static_cast<std::size_t>(i)].candidateId;
    }
    return u;
}

void MainComponent::pushUndo(const UndoEntry& e) {
    undoStack_.push_back(e);
    if (undoStack_.size() > 64) undoStack_.erase(undoStack_.begin());
    redoStack_.clear();
}

void MainComponent::applyUndo(const UndoEntry& e) {
    mode_ = e.mode;
    bpmMilli_ = e.bpmMilli;
    bars_ = e.bars;
    rhythmSeed_ = e.rhythmSeed;
    kitSeed_ = e.kitSeed;
    rhythmRev_ = e.rhythmRev;
    kitRev_ = e.kitRev;
    rhythmId_ = e.rhythmId;
    rhythmLocked_ = e.rhythmLocked;
    kitLocked_ = e.kitLocked;
    slotLocks_ = e.slotLocks;
    macros_ = e.macros;
    fidelity_ = e.fidelity;
    sensitivity_ = e.sensitivity;

    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        for (int i = 0; i < app::kKitSlotCount; ++i) {
            activeKit_.slots[static_cast<std::size_t>(i)].candidateId =
                e.candidateIds[static_cast<std::size_t>(i)];
        }
    }
    syncControlsFromState();
    renderCurrentAsync(true);
}

void MainComponent::performUndo() {
    if (undoStack_.empty()) return;
    redoStack_.push_back(captureUndo());
    const auto prev = undoStack_.back();
    undoStack_.pop_back();
    applyUndo(prev);
}

void MainComponent::performRedo() {
    if (redoStack_.empty()) return;
    undoStack_.push_back(captureUndo());
    const auto next = redoStack_.back();
    redoStack_.pop_back();
    applyUndo(next);
}

void MainComponent::syncControlsFromState() {
    suppressControlCallbacks_ = true;
    modeDrumBtn_.setColour(juce::TextButton::buttonColourId,
                           mode_ == core::Mode::Drumulize ? accentBlue() : panelBg());
    modeResynthBtn_.setColour(juce::TextButton::buttonColourId,
                              mode_ == core::Mode::Resynth ? accentBlue() : panelBg());
    fidelitySld_.setEnabled(mode_ == core::Mode::Resynth);
    bpmSlider_.setValue(bpmMilli_ / 1000.0, juce::dontSendNotification);
    barsCombo_.setSelectedId(bars_, juce::dontSendNotification);
    seedEdit_.setText(std::to_string(rhythmSeed_), false);
    rhythmLockBtn_.setToggleState(rhythmLocked_, juce::dontSendNotification);
    kitLockBtn_.setToggleState(kitLocked_, juce::dontSendNotification);
    for (int i = 0; i < app::kKitSlotCount; ++i) {
        slotRows_[static_cast<std::size_t>(i)].lockBtn.setToggleState(
            slotLocks_[static_cast<std::size_t>(i)], juce::dontSendNotification);
    }
    identitySld_.setValue(macros_.identity * 100.0, juce::dontSendNotification);
    charSld_.setValue(macros_.character * 100.0, juce::dontSendNotification);
    punchSld_.setValue(macros_.punch * 100.0, juce::dontSendNotification);
    decaySld_.setValue(macros_.decay * 100.0, juce::dontSendNotification);
    dirtSld_.setValue(macros_.dirt * 100.0, juce::dontSendNotification);
    sensSld_.setValue(sensitivity_, juce::dontSendNotification);
    fidelitySld_.setValue(fidelity_ * 100.0, juce::dontSendNotification);
    materialPad_.setXY(macros_.materialX, macros_.materialY);
    suppressControlCallbacks_ = false;
}

void MainComponent::previewRawAudio(bool isSource) {
    std::shared_ptr<io::SourceReader> r;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        r = isSource ? sourceReader_ : targetReader_;
    }
    if (!r) {
        setStatus(isSource ? "SOURCE가 없습니다." : "TARGET이 없습니다.", true);
        return;
    }
    const auto& inf = r->info();
    const core::Frame take = std::min<core::Frame>(inf.engineFrames,
                                                   static_cast<core::Frame>(inf.engineHz) * 4);
    drum::Channels buf(static_cast<std::size_t>(inf.channels),
                       drum::Signal(static_cast<std::size_t>(take), 0.0));
    r->read(0, take, buf, 0);
    std::vector<float> l(static_cast<std::size_t>(take)), rCh(static_cast<std::size_t>(take));
    for (core::Frame i = 0; i < take; ++i) {
        l[static_cast<std::size_t>(i)] = static_cast<float>(buf[0][static_cast<std::size_t>(i)]);
        rCh[static_cast<std::size_t>(i)] =
            static_cast<float>((buf.size() > 1) ? buf[1][static_cast<std::size_t>(i)] : buf[0][static_cast<std::size_t>(i)]);
    }
    player_.triggerPreview(l.data(), rCh.data(), static_cast<std::size_t>(take));
}

void MainComponent::previewKitSlot(int slotIdx) {
    std::shared_ptr<const rendering::PreparedShot> shot;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (slotIdx >= 0 && slotIdx < app::kKitSlotCount) {
            shot = activeKit_.slots[static_cast<std::size_t>(slotIdx)].shot;
        }
    }
    if (!shot || shot->pcm.empty() || shot->pcm[0].empty()) {
        setStatus("미리 들을 원샷이 없습니다.", true);
        return;
    }
    const std::size_t n = shot->pcm[0].size();
    std::vector<float> l(n), r(n);
    for (std::size_t i = 0; i < n; ++i) {
        l[i] = static_cast<float>(shot->pcm[0][i]);
        r[i] = static_cast<float>((shot->pcm.size() > 1) ? shot->pcm[1][i] : shot->pcm[0][i]);
    }
    player_.triggerPreview(l.data(), r.data(), n);
}

juce::File MainComponent::materializeDragFile(int slotIdx) {
    try {
        std::filesystem::create_directories(tempDragDir_);
        const auto fmt = exportPcm24_ ? io::WavFormat::Pcm24 : io::WavFormat::Float32;
        if (slotIdx < 0) {
            std::shared_ptr<app::LoopRenderResult> lp;
            std::shared_ptr<rendering::ResynthResult> rs;
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                lp = lastLoop_;
                rs = lastResynth_;
            }
            if (mode_ == core::Mode::Drumulize && lp && lp->ok) {
                const auto p = tempDragDir_ / "drumulizer_loop.wav";
                io::writeWavAtomic(p, lp->loopPcm, lp->sampleRate, fmt, false);
                return juce::File(fromUtf8(std::string(reinterpret_cast<const char*>(p.u8string().data()),
                                                       p.u8string().size())));
            }
            if (mode_ == core::Mode::Resynth && rs && rs->ok) {
                const auto p = tempDragDir_ / "drumulizer_resynth.wav";
                int rHz = 48000;
                {
                    std::lock_guard<std::mutex> lock(stateMutex_);
                    rHz = lastResynthHz_;
                }
                io::writeWavAtomic(p, rs->pcm, rHz, fmt, false);
                return juce::File(fromUtf8(std::string(reinterpret_cast<const char*>(p.u8string().data()),
                                                       p.u8string().size())));
            }
            return {};
        }
        std::shared_ptr<const rendering::PreparedShot> shot;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            shot = activeKit_.slots[static_cast<std::size_t>(slotIdx)].shot;
        }
        if (!shot || shot->pcm.empty()) return {};
        const auto fname = app::sanitizeWindowsFileName(
                               std::string(rhythm::slotRoleName(static_cast<rhythm::SlotRole>(slotIdx))) +
                               "_" + shot->candidateId) +
                           ".wav";
        const auto p = tempDragDir_ / fname;
        io::writeWavAtomic(p, shot->pcm, shot->sampleRate, fmt, false);
        return juce::File(fromUtf8(std::string(reinterpret_cast<const char*>(p.u8string().data()),
                                               p.u8string().size())));
    } catch (...) {
        return {};
    }
}

void MainComponent::exportBundleAsync(app::BundleExportOptions opts) {
    const auto initDir = fromUtf8(std::string(reinterpret_cast<const char*>(lastExportDir_.u8string().data()),
                                              lastExportDir_.u8string().size()));
    fileChooser_ = std::make_unique<juce::FileChooser>("저장할 폴더 선택", juce::File(initDir));
    fileChooser_->launchAsync(
        juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
        [this, opts](const juce::FileChooser& fc) {
            const auto dir = fc.getResult();
            if (!dir.isDirectory()) return;
            const auto outBase = toFsPath(dir) / "Drumulizer_Export";
            lastExportDir_ = toFsPath(dir);

            std::shared_ptr<app::LoopRenderResult> lp;
            std::shared_ptr<rendering::ResynthResult> rs;
            const auto macros = macros_;
            const auto mode = mode_;
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                lp = lastLoop_;
                rs = lastResynth_;
            }

            runAsync([this, outBase, opts, lp, rs, macros, mode](std::shared_ptr<core::CancelToken>,
                                                                  std::uint64_t) {
                if (mode == core::Mode::Resynth && rs && rs->ok && opts.exportLoop &&
                    !opts.exportKit && !opts.exportStems && !opts.exportMidi) {
                    std::filesystem::create_directories(outBase);
                    int rHz = 48000;
                    {
                        std::lock_guard<std::mutex> lock(stateMutex_);
                        rHz = lastResynthHz_;
                    }
                    const auto w = io::writeWavAtomic(outBase / "resynth.wav", rs->pcm,
                                                      rHz, opts.format, true);
                    const auto u8 = w.finalPath.u8string();
                    const std::string pStr(reinterpret_cast<const char*>(u8.data()), u8.size());
                    juce::MessageManager::callAsync([this, pStr] {
                        setStatus("RESYNTH 저장 완료: " + fromUtf8(pStr));
                    });
                    return;
                }
                if (!lp || !lp->ok) {
                    throw core::EngineError(core::ErrorCode::NoCandidate, "내보낼 루프 결과가 없습니다.");
                }
                const auto res = app::exportLoopBundle(outBase, *lp, macros, opts);
                if (!res.ok) throw core::EngineError(core::ErrorCode::ExportIo, res.errorMessage);
                const auto u8 = res.outputDir.u8string();
                const std::string pStr(reinterpret_cast<const char*>(u8.data()), u8.size());
                juce::MessageManager::callAsync([this, pStr] {
                    setStatus("내보내기 완료: " + fromUtf8(pStr));
                });
            });
        });
}

void MainComponent::saveSessionDialog() {
    fileChooser_ = std::make_unique<juce::FileChooser>("세션 저장", juce::File{}, "*.json");
    fileChooser_->launchAsync(
        juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
        [this](const juce::FileChooser& fc) {
            const auto f = fc.getResult();
            if (f == juce::File{}) return;
            try {
                app::SessionFileState s;
                s.mode = mode_;
                s.bpmMilli = bpmMilli_;
                s.bars = bars_;
                s.rhythmSeed = rhythmSeed_;
                s.kitSeed = kitSeed_;
                s.rhythmRevision = rhythmRev_;
                s.kitRevision = kitRev_;
                s.catalogVersion = catalog_.version();
                s.rhythmId = rhythmId_;
                s.rhythmLocked = rhythmLocked_;
                s.kitLocked = kitLocked_;
                s.slotLocks = slotLocks_;
                s.macros = macros_;
                s.fidelity = fidelity_;
                s.sensitivity = sensitivity_;
                s.exportFormat = exportPcm24_ ? "pcm24" : "float32";
                {
                    std::lock_guard<std::mutex> lock(stateMutex_);
                    s.sourcePath = sourcePath_;
                    s.targetPath = targetPath_;
                    if (sourceReader_) s.sourceFingerprint = sourceReader_->info().contentFingerprint;
                    if (targetReader_) s.targetFingerprint = targetReader_->info().contentFingerprint;
                    for (int i = 0; i < app::kKitSlotCount; ++i) {
                        s.kitCandidateIds[static_cast<std::size_t>(i)] =
                            activeKit_.slots[static_cast<std::size_t>(i)].candidateId;
                    }
                }
                app::saveSessionJson(toFsPath(f), s);
                setStatus("세션 저장 완료: " + f.getFileName());
            } catch (const std::exception& e) {
                setStatus(juce::String("세션 저장 실패: ") + e.what(), true);
            }
        });
}

void MainComponent::openSessionDialog() {
    fileChooser_ = std::make_unique<juce::FileChooser>("세션 열기", juce::File{}, "*.json");
    fileChooser_->launchAsync(
        juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [this](const juce::FileChooser& fc) {
            const auto f = fc.getResult();
            if (!f.existsAsFile()) return;
            try {
                const auto s = app::loadSessionJson(toFsPath(f));
                mode_ = s.mode;
                bpmMilli_ = s.bpmMilli;
                bars_ = s.bars;
                rhythmSeed_ = s.rhythmSeed;
                kitSeed_ = s.kitSeed;
                rhythmRev_ = s.rhythmRevision;
                kitRev_ = s.kitRevision;
                rhythmId_ = s.rhythmId;
                rhythmLocked_ = s.rhythmLocked;
                kitLocked_ = s.kitLocked;
                slotLocks_ = s.slotLocks;
                macros_ = s.macros;
                fidelity_ = s.fidelity;
                sensitivity_ = s.sensitivity;
                exportPcm24_ = (s.exportFormat == "pcm24");
                formatCombo_.setSelectedId(exportPcm24_ ? 2 : 1, juce::dontSendNotification);
                syncControlsFromState();
                if (!s.sourcePath.empty()) {
                    loadSourceAsync(std::filesystem::path(std::u8string(
                        reinterpret_cast<const char8_t*>(s.sourcePath.data()), s.sourcePath.size())));
                }
                if (!s.targetPath.empty()) {
                    loadTargetAsync(std::filesystem::path(std::u8string(
                        reinterpret_cast<const char8_t*>(s.targetPath.data()), s.targetPath.size())));
                }
                setStatus("세션 복원 중: " + f.getFileName());
            } catch (const std::exception& e) {
                setStatus(juce::String("세션 열기 실패: ") + e.what(), true);
            }
        });
}

void MainComponent::paint(juce::Graphics& g) {
    g.fillAll(bgDark());
    auto drawCard = [&](juce::Rectangle<int> r, const juce::String& title) {
        g.setColour(panelBg());
        g.fillRoundedRectangle(r.toFloat(), 6.0f);
        g.setColour(juce::Colour(0xff3e4654));
        g.drawRoundedRectangle(r.toFloat().reduced(0.5f), 6.0f, 1.0f);
        if (title.isNotEmpty()) {
            g.setColour(accentAmber());
            g.setFont(12.0f);
            g.drawText(title, r.getX() + 10, r.getY() + 4, r.getWidth() - 20, 18,
                       juce::Justification::left);
        }
    };

    const int w = getWidth();
    const int pad = 10;
    drawCard({pad, 52, w - pad * 2, 74}, "입력 (Drag & Drop 또는 파일 선택)");
    drawCard({pad, 134, w - pad * 2, 114}, "재생 / 출력 장치");
    const int midY = 256;
    const int midH = getHeight() - midY - 76;
    const int leftW = (w - pad * 3) / 2;
    drawCard({pad, midY, leftW, midH}, "DRUMULIZE 리듬 & 활성 KIT (4슬롯)");
    drawCard({pad * 2 + leftW, midY, w - pad * 3 - leftW, midH}, "사운드 디자인 (실시간 DSP 매크로)");
    drawCard({pad, getHeight() - 68, w - pad * 2, 58}, "내보내기 / DAW 드래그");
}

void MainComponent::resized() {
    const int w = getWidth();
    const int pad = 10;

    // Top bar
    modeDrumBtn_.setBounds(pad, 10, 110, 32);
    modeResynthBtn_.setBounds(pad + 116, 10, 100, 32);
    openSessionBtn_.setBounds(pad + 230, 10, 90, 32);
    saveSessionBtn_.setBounds(pad + 326, 10, 90, 32);
    undoBtn_.setBounds(pad + 422, 10, 125, 32);
    redoBtn_.setBounds(pad + 553, 10, 80, 32);
    statusLabel_.setBounds(pad + 643, 10, w - (pad * 2 + 643), 32);

    // Input drop zone
    sourceLabel_.setBounds(pad + 12, 74, w - 340, 22);
    sourceOpenBtn_.setBounds(w - 230, 72, 110, 24);
    sourcePreviewBtn_.setBounds(w - 114, 72, 92, 24);

    targetLabel_.setBounds(pad + 12, 100, w - 340, 22);
    targetOpenBtn_.setBounds(w - 230, 98, 110, 24);
    targetPreviewBtn_.setBounds(w - 114, 98, 92, 24);

    // Transport bar
    int tx = pad + 12;
    playBtn_.setBounds(tx, 158, 66, 26); tx += 72;
    pauseBtn_.setBounds(tx, 158, 66, 26); tx += 72;
    stopBtn_.setBounds(tx, 158, 66, 26); tx += 72;
    loopToggle_.setBounds(tx, 158, 66, 26); tx += 70;
    volumeLabel_.setBounds(tx, 158, 36, 26); tx += 36;
    volumeSlider_.setBounds(tx, 158, 110, 26); tx += 116;
    timeReadout_.setBounds(tx, 158, 155, 26); tx += 162;
    deviceCombo_.setBounds(tx, 158, std::max(140, w - tx - 122), 26);
    reconnectBtn_.setBounds(w - 114, 158, 92, 26);
    waveform_.setBounds(pad + 12, 190, w - pad * 2 - 24, 50);

    // Middle left: DRUMULIZE + KIT
    const int midY = 256;
    const int leftW = (w - pad * 3) / 2;
    int lx = pad + 12;
    int ly = midY + 26;
    const int bw = (leftW - 24 - 18) / 4;
    genBtn_.setBounds(lx, ly, bw, 26);
    newRhythmBtn_.setBounds(lx + (bw + 6), ly, bw, 26);
    newKitBtn_.setBounds(lx + (bw + 6) * 2, ly, bw, 26);
    newBothBtn_.setBounds(lx + (bw + 6) * 3, ly, bw, 26);
    ly += 32;

    rhythmLockBtn_.setBounds(lx, ly, 112, 24);
    kitLockBtn_.setBounds(lx + 116, ly, 92, 24);
    bpmLabel_.setBounds(lx + 214, ly, 36, 24);
    bpmSlider_.setBounds(lx + 250, ly, leftW - 274, 24);
    ly += 30;

    barsLabel_.setBounds(lx, ly, 38, 24);
    barsCombo_.setBounds(lx + 38, ly, 90, 24);
    seedLabel_.setBounds(lx + 138, ly, 38, 24);
    seedEdit_.setBounds(lx + 178, ly, 120, 24);
    customRhythmBtn_.setBounds(lx + leftW - 114, ly, 90, 24);
    ly += 28;
    rhythmInfoLabel_.setBounds(lx, ly, leftW - 24, 20);
    ly += 28;

    // 4 Active KIT rows
    for (int i = 0; i < app::kKitSlotCount; ++i) {
        auto& r = slotRows_[static_cast<std::size_t>(i)];
        const int rowY = ly + i * 44;
        r.roleLabel.setBounds(lx, rowY, 64, 30);
        r.idLabel.setBounds(lx + 66, rowY, std::max(80, leftW - 340), 30);
        int rx = lx + leftW - 266;
        r.previewBtn.setBounds(rx, rowY + 2, 48, 26); rx += 52;
        r.replaceBtn.setBounds(rx, rowY + 2, 48, 26); rx += 52;
        r.lockBtn.setBounds(rx, rowY + 2, 56, 26); rx += 60;
        r.dragBtn.setBounds(rx, rowY + 2, 82, 26);
    }

    // Middle right: Sound Design macros + Material XY pad
    const int rxBase = pad * 2 + leftW + 12;
    const int rw = w - pad * 3 - leftW - 24;
    int ry = midY + 26;
    auto placeMacro = [&](juce::Label& l, juce::Slider& s) {
        l.setBounds(rxBase, ry, 130, 22);
        s.setBounds(rxBase + 132, ry, rw - 132, 22);
        ry += 28;
    };
    placeMacro(identityLbl_, identitySld_);
    placeMacro(charLbl_, charSld_);
    placeMacro(punchLbl_, punchSld_);
    placeMacro(decayLbl_, decaySld_);
    placeMacro(dirtLbl_, dirtSld_);
    placeMacro(sensLbl_, sensSld_);
    placeMacro(fidelityLbl_, fidelitySld_);
    materialPad_.setBounds(rxBase, ry + 6, rw, std::max(140, (getHeight() - 78) - (ry + 12)));

    // Export bottom bar
    const int ey = getHeight() - 46;
    int ex = pad + 12;
    formatCombo_.setBounds(ex, ey, 118, 28); ex += 126;
    expLoopBtn_.setBounds(ex, ey, 94, 28); ex += 100;
    expKitBtn_.setBounds(ex, ey, 90, 28); ex += 96;
    expStemsBtn_.setBounds(ex, ey, 98, 28); ex += 104;
    expMidiBtn_.setBounds(ex, ey, 90, 28); ex += 96;
    expAllBtn_.setBounds(ex, ey, 128, 28); ex += 136;
    dragLoopBtn_.setBounds(ex, ey, std::max(120, w - ex - pad - 12), 28);
}

} // namespace d2::ui
