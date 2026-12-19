#include "MainComponent.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace d2::ui {
namespace {

std::filesystem::path toFsPath(const juce::File& f) {
    const auto s = f.getFullPathName().toStdString();
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

juce::File fromFsPath(const std::filesystem::path& p) {
    const auto s = p.u8string();
    return juce::File(juce::String::fromUTF8(reinterpret_cast<const char*>(s.data()),
                                             static_cast<int>(s.size())));
}

std::string fsToUtf8(const std::filesystem::path& p) {
    const auto s = p.u8string();
    return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

std::filesystem::path utf8ToFs(const std::string& s) {
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

std::filesystem::path exeDir() {
    return toFsPath(juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory());
}

juce::File prefsFile() {
    return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
        .getChildFile("Drumulizer")
        .getChildFile("preferences.txt");
}

juce::String formatTimeMs(double sec) {
    sec = std::max(0.0, sec);
    const int totalMs = static_cast<int>(std::llround(sec * 1000.0));
    const int mins = totalMs / 60000;
    const int secs = (totalMs % 60000) / 1000;
    const int ms = totalMs % 1000;
    return juce::String::formatted("%02d:%02d.%03d", mins, secs, ms);
}

v1::Key roleKey(rhythm::SlotRole r) noexcept {
    switch (r) {
    case rhythm::SlotRole::Kick: return v1::Key::Kick;
    case rhythm::SlotRole::Snare: return v1::Key::Snare;
    case rhythm::SlotRole::Hat: return v1::Key::Hat;
    case rhythm::SlotRole::Texture: return v1::Key::Texture;
    }
    return v1::Key::Texture;
}

} // namespace

// ---------------- DetailsContent ----------------
void MainComponent::DetailsContent::paint(juce::Graphics& g) {
    g.fillAll(col::paperLight());
    // Clean horizontal dividers between Rhythm / Sound / Sensitivity sections
    g.setColour(col::ink());
    if (showRhythm && rhythmHdr.isVisible()) {
        g.fillRect(10, soundHdr.getY() - 8, getWidth() - 20, 2);
    }
    g.fillRect(10, sensLbl.getY() - 10, getWidth() - 20, 2);
}

void MainComponent::DetailsContent::resized() {
    const int w = getWidth();
    const int pad = 12;
    const int innerW = std::max(200, w - pad * 2);
    int y = 10;

    if (showRhythm) {
        rhythmHdr.setBounds(pad, y, innerW, 24); y += 28;
        patternNameLbl.setBounds(pad, y, innerW, 22); y += 26;
        seedLbl.setBounds(pad, y, 64, 30);
        seedEdit.setBounds(pad + 68, y, innerW - 68, 30); y += 36;
        importRhythmBtn.setBounds(pad, y, innerW, 36); y += 50;
    }

    soundHdr.setBounds(pad, y, innerW, 24); y += 28;
    auto placeRow = [&](juce::Label& l, juce::Slider& s) {
        l.setBounds(pad, y, 92, 26);
        s.setBounds(pad + 94, y, innerW - 94, 26);
        y += 32;
    };
    placeRow(charLbl, charSld);
    placeRow(punchLbl, punchSld);
    placeRow(decayLbl, decaySld);
    placeRow(dirtLbl, dirtSld);

    matLbl.setBounds(pad, y, innerW, 22); y += 24;
    const int padH = std::clamp(innerW - 24, 150, 220);
    materialPad.setBounds(pad, y, innerW, padH); y += padH + 20;

    sensLbl.setBounds(pad, y, 96, 26);
    sensSld.setBounds(pad + 98, y, innerW - 98, 26); y += 30;
    sensHintLbl.setBounds(pad, y, innerW, 36); y += 44;

    setSize(w, y);
}

// ---------------- MainComponent ----------------
MainComponent::MainComponent(const LaunchOptions& opts) : launchOpts_(opts) {
    setLookAndFeel(&look_);

    tempDragDir_ = toFsPath(juce::File::getSpecialLocation(juce::File::tempDirectory)
                                .getChildFile("drumulizer_v2_drag"));
    std::error_code ec;
    std::filesystem::create_directories(tempDragDir_, ec);
    lastExportDir_ = toFsPath(juce::File::getSpecialLocation(juce::File::userDesktopDirectory));

    // Read saved locale BEFORE initial catalog/status messages! (START_HERE.md 6)
    loadLocalePreference(opts.langOverride);

    if (opts.modeOverride.equalsIgnoreCase("resynth")) mode_ = core::Mode::Resynth;
    else mode_ = core::Mode::Drumulize;

    setupControls();
    loadCatalog();
    initAudioDevice(opts.noAudioDevice);

    if (!look_.hasDenki()) {
        setMessage(v1::Key::FontError, StatusBadge::Error, "Embedded DenkiChip.otf failed to load");
    }

    refreshLanguage();
    updateLayoutAndVisibility();

    addKeyListener(this);
    setWantsKeyboardFocus(true);

    const int initW = opts.initWidth > 0 ? opts.initWidth : 1160;
    const int initH = opts.initHeight > 0 ? opts.initHeight : 800;
    setSize(initW, initH);
    startTimerHz(25);

    // Optional automated launch arguments for real QA testing & screenshot capture (no mock states!)
    if (opts.simulateErrorCode.equalsIgnoreCase("catalog")) {
        catalogLoaded_ = false;
        setMessage(v1::Key::CatalogMissing, StatusBadge::Error, "Catalog file missing (QA check)",
                   core::ErrorCode::CatalogMissing);
    }
    if (opts.initialTarget.isNotEmpty()) {
        requestLoadTarget(toFsPath(juce::File(opts.initialTarget)), 0, -1, false);
    }
    if (opts.initialSource.isNotEmpty()) {
        requestLoadSource(toFsPath(juce::File(opts.initialSource)), 0, -1, false);
    }
    if (opts.openDetails) {
        detailsOpen_ = true;
        updateLayoutAndVisibility();
    }
    if (opts.capturePngPath.isNotEmpty()) {
        captureScheduled_ = true;
        captureCountdown_ = 12;
    }
}

MainComponent::~MainComponent() {
    shuttingDown_.store(true, std::memory_order_release);
    stopTimer();
    removeKeyListener(this);
    {
        std::lock_guard<std::mutex> lock(cancelMutex_);
        if (sourceCancel_) sourceCancel_->cancel();
        if (targetCancel_) targetCancel_->cancel();
        if (renderCancel_) renderCancel_->cancel();
    }
    deviceManager_.removeAudioCallback(this);
    deviceManager_.closeAudioDevice();

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (activeWorkers_.load(std::memory_order_acquire) > 0 &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    // Must detach LookAndFeel before destroying children (START_HERE.md 4).
    setLookAndFeel(nullptr);
}

juce::String MainComponent::textFor(v1::Key key) const {
    return u8(v1::tr(locale_, key));
}

void MainComponent::loadLocalePreference(const juce::String& overrideStr) {
    std::string saved;
    if (overrideStr.isNotEmpty()) {
        saved = overrideStr.toLowerCase().toStdString();
    } else {
        const auto pf = prefsFile();
        if (pf.existsAsFile()) {
            juce::StringArray lines;
            pf.readLines(lines);
            for (const auto& line : lines) {
                if (line.startsWith("drumulizer.preference.locale=")) {
                    saved = line.fromFirstOccurrenceOf("=", false, false).trim().toLowerCase().toStdString();
                }
            }
        }
    }
    const auto sysLower = juce::SystemStats::getDisplayLanguage().toLowerCase().toStdString();
    locale_ = v1::resolve(saved, sysLower);
}

void MainComponent::saveLocalePreference() {
    const auto pf = prefsFile();
    pf.getParentDirectory().createDirectory();
    const juce::String content =
        juce::String("drumulizer.preference.locale=") + (locale_ == v1::Locale::En ? "en\n" : "ko\n");
    pf.replaceWithText(content, false, false, "\n");
}

void MainComponent::setLocale(v1::Locale lang, bool persist) {
    if (locale_ == lang) return;
    juce::PopupMenu::dismissAllActiveMenus();
    locale_ = lang;
    if (persist) saveLocalePreference();
    // Zero reanalysis, zero Undo entry, zero device restart (START_HERE.md 6)!
    refreshLanguage();
}

void MainComponent::setMessage(v1::Key key, StatusBadge badge, const std::string& techDetail,
                               core::ErrorCode code) {
    statusKey_ = key;
    badge_ = badge;
    lastErrorCode_ = code;
    lastTechDetail_ = techDetail;
    hasCustomStatus_ = false;
    statusLineLbl_.setText(textFor(key), juce::dontSendNotification);
    statusLineLbl_.setColour(juce::Label::textColourId,
                             badge == StatusBadge::Error ? col::danger() : col::ink());

    const bool showAction = (badge == StatusBadge::Error) &&
                            (!techDetail.empty() || code == core::ErrorCode::DeviceLost);
    const bool visChanged = (statusDetailBtn_.isVisible() != showAction);
    statusDetailBtn_.setVisible(showAction);
    statusDetailBtn_.setButtonText(
        textFor(code == core::ErrorCode::DeviceLost ? v1::Key::AudioOutput : v1::Key::DetailsError));
    if (visChanged) resized();
    repaint(headerArea_);
}

void MainComponent::setStatusRaw(const juce::String& line, StatusBadge badge) {
    badge_ = badge;
    hasCustomStatus_ = true;
    statusLineLbl_.setText(line, juce::dontSendNotification);
    statusLineLbl_.setColour(juce::Label::textColourId,
                             badge == StatusBadge::Error ? col::danger() : col::ink());
    statusDetailBtn_.setVisible(false);
    repaint(headerArea_);
}

bool MainComponent::hasReadyResult() const {
    if (mode_ == core::Mode::Drumulize) {
        return lastLoop_ != nullptr && lastLoop_->ok && !lastLoop_->loopPcm.empty();
    }
    return lastResynth_ != nullptr && lastResynth_->ok &&
           lastResynth_->status == core::ErrorCode::Ok && !lastResynth_->pcm.empty();
}

v1::State MainComponent::currentActionState() const {
    const bool allLocked = std::all_of(slotLocks_.begin(), slotLocks_.end(), [](bool b) { return b; });
    return {mode_ == core::Mode::Resynth, hasReadyResult(), isBusy(), catalogLoaded_,
            rhythmLocked_, kitLocked_, allLocked};
}

void MainComponent::applyVariationUi(v1::State s) {
    const auto op = v1::variation(s);
    const bool show = !s.resynth && s.catalog && (s.ready || s.busy);
    varyBtn_.setVisible(show);
    varyMenuBtn_.setVisible(show);
    varyBtn_.setEnabled(op.enabled());
    varyMenuBtn_.setEnabled(s.ready && !s.busy);
    if (show) {
        varyBtn_.setButtonText(textFor(s.busy ? v1::Key::Working : op.label()));
    }
}

void MainComponent::setupControls() {
    auto styleLbl = [&](juce::Label& l, float sz = 16.0f, juce::Colour c = col::ink()) {
        l.setFont(look_.font(sz));
        l.setColour(juce::Label::textColourId, c);
        addAndMakeVisible(l);
    };

    // Header
    styleLbl(statusLineLbl_, 15.0f, col::inkSoft());
    statusLineLbl_.setJustificationType(juce::Justification::centredLeft);
    addChildComponent(statusDetailBtn_);
    statusDetailBtn_.onClick = [this] {
        if (lastErrorCode_ == core::ErrorCode::DeviceLost) openOverlay(OverlayKind::AudioOutput);
        else openOverlay(OverlayKind::ErrorDetails);
    };

    langKoBtn_.setButtonText(textFor(v1::Key::Ko));
    langKoBtn_.getProperties().set(props::role, "lang");
    addAndMakeVisible(langKoBtn_);
    langKoBtn_.onClick = [this] { setLocale(v1::Locale::Ko, true); };

    langEnBtn_.setButtonText(textFor(v1::Key::En));
    langEnBtn_.getProperties().set(props::role, "lang");
    addAndMakeVisible(langEnBtn_);
    langEnBtn_.onClick = [this] { setLocale(v1::Locale::En, true); };

    menuBtn_.getProperties().set(props::role, "menu");
    addAndMakeVisible(menuBtn_);
    menuBtn_.onClick = [this] { showMainMenu(); };

    // Mode bar
    modeDrumBtn_.getProperties().set(props::role, "tab");
    addAndMakeVisible(modeDrumBtn_);
    modeDrumBtn_.onClick = [this] {
        if (mode_ == core::Mode::Drumulize) return;
        mode_ = core::Mode::Drumulize;
        refreshLanguage();
        updateLayoutAndVisibility();
        if (sourceReader_ && sourceIndex_ && !lastLoop_) requestRender(false);
        else if (lastLoop_ && lastLoop_->ok) {
            submitBufferToPlayer(lastLoop_->loopPcm, lastLoop_->sampleRate, resultVersion_, true);
            waveformView_.setPeaks(buildWaveformPeaks(lastLoop_->loopPcm), false);
            setMessage(v1::Key::ReadyLoop, StatusBadge::Ready);
        } else if (sourceReader_) {
            setMessage(catalogLoaded_ ? v1::Key::Rendering : v1::Key::ReadyKit,
                       catalogLoaded_ ? StatusBadge::Working : StatusBadge::Error);
        } else {
            setMessage(v1::Key::NeedSource, StatusBadge::Ready);
        }
    };

    modeResynthBtn_.getProperties().set(props::role, "tab");
    addAndMakeVisible(modeResynthBtn_);
    modeResynthBtn_.onClick = [this] {
        if (mode_ == core::Mode::Resynth) return;
        mode_ = core::Mode::Resynth;
        refreshLanguage();
        updateLayoutAndVisibility();
        if (lastResynth_ && lastResynth_->ok && lastResynth_->status == core::ErrorCode::Ok) {
            submitBufferToPlayer(lastResynth_->pcm, lastResynthHz_, resultVersion_, true);
            waveformView_.setPeaks(buildWaveformPeaks(lastResynth_->pcm), true);
            setMessage(v1::Key::ReadyResynth, StatusBadge::Ready);
        } else if (sourceReader_ && targetAnalysis_) {
            requestRender(false);
        } else if (!sourceReader_) {
            setMessage(v1::Key::NeedSource, StatusBadge::Ready);
        } else {
            setMessage(v1::Key::NeedTarget, StatusBadge::Ready);
            waveformView_.setPeaks({}, true);
        }
    };

    addAndMakeVisible(exportBtn_);
    exportBtn_.onClick = [this] { showExportMenu(); };

    // Drop surfaces & slim rows
    addAndMakeVisible(sourceDrop_);
    sourceDrop_.onClick = [this] {
        fileChooser_ = std::make_unique<juce::FileChooser>(
            textFor(v1::Key::OpenSource), juce::File{}, "*.wav;*.wave;*.mp3;*.flac");
        fileChooser_->launchAsync(juce::FileBrowserComponent::openMode |
                                      juce::FileBrowserComponent::canSelectFiles,
                                  [this](const juce::FileChooser& fc) {
                                      const auto f = fc.getResult();
                                      if (f.existsAsFile()) requestLoadSource(toFsPath(f));
                                  });
    };

    addAndMakeVisible(targetDrop_);
    targetDrop_.onClick = [this] {
        fileChooser_ = std::make_unique<juce::FileChooser>(
            textFor(v1::Key::OpenTarget), juce::File{}, "*.wav;*.wave;*.mp3;*.flac");
        fileChooser_->launchAsync(juce::FileBrowserComponent::openMode |
                                      juce::FileBrowserComponent::canSelectFiles,
                                  [this](const juce::FileChooser& fc) {
                                      const auto f = fc.getResult();
                                      if (f.existsAsFile()) requestLoadTarget(toFsPath(f));
                                  });
    };

    addChildComponent(sourceRow_);
    sourceRow_.onReplace = sourceDrop_.onClick;
    sourceRow_.onPreview = [this] { previewRawAudio(true); };

    addChildComponent(targetRow_);
    targetRow_.onReplace = targetDrop_.onClick;
    targetRow_.onPreview = [this] { previewRawAudio(false); };

    // Waveform view
    addChildComponent(waveformView_);
    waveformView_.dragFileProvider = [this] { return getPreparedDragFile(-1); };

    // Transport bar
    addChildComponent(playBtn_);
    playBtn_.onClick = [this] { togglePlayPause(); };
    addChildComponent(stopBtn_);
    stopBtn_.onClick = [this] {
        player_.requestStop();
        refreshLanguage();
    };
    addChildComponent(loopToggle_);
    loopToggle_.setToggleState(true, juce::dontSendNotification);
    loopToggle_.onClick = [this] { player_.setLooping(loopToggle_.getToggleState()); };

    volumeLbl_.setFont(look_.font(15.0f));
    volumeLbl_.setColour(juce::Label::textColourId, col::ink());
    addChildComponent(volumeLbl_);

    volumeSlider_.setRange(0.0, 1.25, 0.01);
    volumeSlider_.setValue(0.85, juce::dontSendNotification);
    volumeSlider_.setSliderStyle(juce::Slider::LinearHorizontal);
    volumeSlider_.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    volumeSlider_.onValueChange = [this] {
        player_.setMasterGain(static_cast<float>(volumeSlider_.getValue()));
    };
    addChildComponent(volumeSlider_);

    timeReadout_.setFont(look_.font(15.0f));
    timeReadout_.setColour(juce::Label::textColourId, col::ink());
    timeReadout_.setJustificationType(juce::Justification::centredRight);
    timeReadout_.setText("00:00.000 / 00:00.000", juce::dontSendNotification);
    addChildComponent(timeReadout_);

    // Primary control row
    varyBtn_.getProperties().set(props::role, "primary");
    addChildComponent(varyBtn_);
    varyBtn_.onClick = [this] {
        const auto op = v1::variation(currentActionState());
        if (op.enabled()) requestVariation(op.rhythm, op.kit);
    };
    varyMenuBtn_.onClick = [this] { showVariationMenu(); };
    addChildComponent(varyMenuBtn_);

    bpmLbl_.setFont(look_.font(15.0f));
    addChildComponent(bpmLbl_);
    bpmSlider_.setRange(60.0, 240.0, 0.1);
    bpmSlider_.setValue(120.0, juce::dontSendNotification);
    bpmSlider_.setDoubleClickReturnValue(true, 120.0);
    bpmSlider_.setSliderStyle(juce::Slider::LinearHorizontal);
    bpmSlider_.setTextBoxStyle(juce::Slider::TextBoxRight, false, 62, 28);
    bpmSlider_.onDragStart = [this] { pushUndo(captureUndo()); };
    bpmSlider_.onValueChange = [this] {
        if (suppressCallbacks_) return;
        bpmMilli_ = static_cast<int>(std::llround(bpmSlider_.getValue() * 1000.0));
    };
    bpmSlider_.onDragEnd = [this] {
        if (mode_ == core::Mode::Drumulize && sourceReader_) requestRender(true);
    };
    addChildComponent(bpmSlider_);

    barsLbl_.setFont(look_.font(15.0f));
    addChildComponent(barsLbl_);
    barsCombo_.onChange = [this] {
        if (suppressCallbacks_) return;
        const int nextBars = barsCombo_.getSelectedId();
        if (nextBars <= 0 || nextBars == bars_) return;
        pushUndo(captureUndo());
        bars_ = nextBars;
        if (mode_ == core::Mode::Drumulize && sourceReader_) requestRender(true);
    };
    addChildComponent(barsCombo_);

    identityLbl_.setFont(look_.font(14.0f));
    identityLbl_.setJustificationType(juce::Justification::centred);
    addChildComponent(identityLbl_);
    identityKnob_.setRange(0.0, 100.0, 1.0);
    identityKnob_.setValue(55.0, juce::dontSendNotification);
    identityKnob_.setDoubleClickReturnValue(true, 55.0);
    identityKnob_.setSliderStyle(juce::Slider::RotaryVerticalDrag);
    identityKnob_.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 48, 18);
    identityKnob_.onDragStart = [this] { pushUndo(captureUndo()); };
    identityKnob_.onValueChange = [this] {
        if (suppressCallbacks_) return;
        macros_.identity = identityKnob_.getValue() / 100.0;
    };
    identityKnob_.onDragEnd = [this] { requestRender(true); };
    addChildComponent(identityKnob_);

    fidelityLbl_.setFont(look_.font(14.0f));
    fidelityLbl_.setJustificationType(juce::Justification::centred);
    addChildComponent(fidelityLbl_);
    fidelityKnob_.setRange(0.0, 100.0, 1.0);
    fidelityKnob_.setValue(70.0, juce::dontSendNotification);
    fidelityKnob_.setDoubleClickReturnValue(true, 70.0);
    fidelityKnob_.setSliderStyle(juce::Slider::RotaryVerticalDrag);
    fidelityKnob_.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 48, 18);
    fidelityKnob_.onDragStart = [this] { pushUndo(captureUndo()); };
    fidelityKnob_.onValueChange = [this] {
        if (suppressCallbacks_) return;
        fidelity_ = fidelityKnob_.getValue() / 100.0;
    };
    fidelityKnob_.onDragEnd = [this] { requestRender(true); };
    addChildComponent(fidelityKnob_);

    addChildComponent(detailsToggleBtn_);
    detailsToggleBtn_.onClick = [this] {
        detailsOpener_ = &detailsToggleBtn_;
        detailsOpen_ = !detailsOpen_;
        updateLayoutAndVisibility();
    };

    // 4 Kit Role Pads
    for (int i = 0; i < app::kKitSlotCount; ++i) {
        kitPads_[static_cast<std::size_t>(i)] = std::make_unique<KitPad>(i);
        auto* pad = kitPads_[static_cast<std::size_t>(i)].get();
        pad->onPreview = [this, i] { previewKitSlot(i); };
        pad->onOpenMenu = [this, i] { showKitSlotMenu(i); };
        pad->dragFileProvider = [this, i] { return getPreparedDragFile(i); };
        addChildComponent(pad);
    }

    // Details drawer
    detailsHeaderLbl_.setFont(look_.font(18.0f));
    addChildComponent(detailsHeaderLbl_);
    addChildComponent(detailsCloseBtn_);
    detailsCloseBtn_.onClick = [this] {
        detailsOpen_ = false;
        updateLayoutAndVisibility();
        if (detailsOpener_) detailsOpener_->grabKeyboardFocus();
    };
    detailsViewport_.setViewedComponent(&detailsContent_, false);
    detailsViewport_.setScrollBarsShown(true, false);
    addChildComponent(detailsViewport_);

    auto addDLabel = [&](juce::Label& l, float sz = 15.0f, juce::Colour c = col::ink()) {
        l.setFont(look_.font(sz));
        l.setColour(juce::Label::textColourId, c);
        detailsContent_.addAndMakeVisible(l);
    };
    addDLabel(detailsContent_.rhythmHdr, 17.0f, col::cobalt());
    addDLabel(detailsContent_.patternNameLbl, 14.0f, col::inkSoft());
    addDLabel(detailsContent_.seedLbl, 15.0f);
    detailsContent_.seedEdit.setColour(juce::TextEditor::textColourId, col::ink());
    detailsContent_.seedEdit.setColour(juce::TextEditor::backgroundColourId, col::paperLight());
    detailsContent_.seedEdit.setColour(juce::TextEditor::outlineColourId, col::ink());
    detailsContent_.seedEdit.setFont(look_.font(15.0f));
    detailsContent_.seedEdit.setText("42", false);
    detailsContent_.seedEdit.applyColourToAllText(col::ink(), true);
    detailsContent_.seedEdit.setInputRestrictions(20, "0123456789");
    detailsContent_.seedEdit.onReturnKey = [this] {
        const auto txt = detailsContent_.seedEdit.getText().trim().toStdString();
        if (txt.empty()) return;
        try {
            const auto nextSeed = std::stoull(txt);
            pushUndo(captureUndo());
            rhythmSeed_ = nextSeed;
            kitSeed_ = nextSeed;
            if (catalogLoaded_) {
                rhythmId_ = catalog_.selectDeterministic(rhythmSeed_, rhythmRev_, bars_).id;
            }
            requestRender(true);
        } catch (...) {
            setMessage(v1::Key::SeedInvalid, StatusBadge::Error);
        }
    };
    detailsContent_.addAndMakeVisible(detailsContent_.seedEdit);
    detailsContent_.addAndMakeVisible(detailsContent_.importRhythmBtn);
    detailsContent_.importRhythmBtn.onClick = [this] {
        fileChooser_ = std::make_unique<juce::FileChooser>(
            textFor(v1::Key::ImportRhythm), juce::File{}, "*.json");
        fileChooser_->launchAsync(juce::FileBrowserComponent::openMode |
                                      juce::FileBrowserComponent::canSelectFiles,
                                  [this](const juce::FileChooser& fc) {
                                      const auto f = fc.getResult();
                                      if (!f.existsAsFile()) return;
                                      try {
                                          catalog_.addUserPatternFromFile(toFsPath(f));
                                          catalogLoaded_ = true;
                                          setMessage(v1::Key::Imported, StatusBadge::Ready);
                                          applyVariationUi(currentActionState());
                                      } catch (const std::exception& e) {
                                          setMessage(v1::Key::CatalogInvalid, StatusBadge::Error,
                                                     e.what(), core::ErrorCode::CatalogInvalid);
                                      }
                                  });
    };

    addDLabel(detailsContent_.soundHdr, 17.0f, col::tomato());
    auto setupDSlider = [&](juce::Label& l, juce::Slider& s, double init, std::function<void(double)> setter) {
        addDLabel(l, 15.0f);
        s.setRange(0.0, 100.0, 1.0);
        s.setValue(init, juce::dontSendNotification);
        s.setDoubleClickReturnValue(true, init);
        s.setSliderStyle(juce::Slider::LinearHorizontal);
        s.setTextBoxStyle(juce::Slider::TextBoxRight, false, 48, 22);
        s.onDragStart = [this] { pushUndo(captureUndo()); };
        s.onValueChange = [this, setter, &s] {
            if (suppressCallbacks_) return;
            setter(s.getValue());
        };
        s.onDragEnd = [this] { requestRender(true); };
        detailsContent_.addAndMakeVisible(s);
    };
    setupDSlider(detailsContent_.charLbl, detailsContent_.charSld, 50.0,
                 [this](double v) { macros_.character = v / 100.0; });
    setupDSlider(detailsContent_.punchLbl, detailsContent_.punchSld, 60.0,
                 [this](double v) { macros_.punch = v / 100.0; });
    setupDSlider(detailsContent_.decayLbl, detailsContent_.decaySld, 40.0,
                 [this](double v) { macros_.decay = v / 100.0; });
    setupDSlider(detailsContent_.dirtLbl, detailsContent_.dirtSld, 0.0,
                 [this](double v) { macros_.dirt = v / 100.0; });

    addDLabel(detailsContent_.matLbl, 15.0f);
    detailsContent_.addAndMakeVisible(detailsContent_.materialPad);
    detailsContent_.materialPad.onChange = [this](double x, double y, bool commit) {
        if (commit) {
            if (std::abs(macros_.materialX - x) > 1e-4 || std::abs(macros_.materialY - y) > 1e-4) {
                pushUndo(captureUndo());
                macros_.materialX = x;
                macros_.materialY = y;
                requestRender(true);
            }
        }
    };

    setupDSlider(detailsContent_.sensLbl, detailsContent_.sensSld, 50.0,
                 [this](double v) { sensitivity_ = v; });
    detailsContent_.sensSld.onDragEnd = [this] {
        std::string sp;
        core::Frame f0 = 0, f1 = -1;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            sp = sourcePath_;
            f0 = sourceFirst_;
            f1 = sourceEnd_;
        }
        if (!sp.empty()) requestLoadSource(utf8ToFs(sp), f0, f1, false);
    };
    addDLabel(detailsContent_.sensHintLbl, 14.0f, col::inkSoft());
    detailsContent_.sensHintLbl.setJustificationType(juce::Justification::topLeft);

    // Inline modal overlay controls
    overlayTitleLbl_.setFont(look_.font(20.0f));
    addChildComponent(overlayTitleLbl_);
    addChildComponent(overlayCloseBtn_);
    overlayCloseBtn_.onClick = [this] { closeOverlay(); };
    overlayActionBtn_.getProperties().set(props::role, "primary");
    addChildComponent(overlayActionBtn_);
    addChildComponent(deviceCombo_);
    deviceCombo_.onChange = [this] {
        if (suppressCallbacks_) return;
        const auto name = deviceCombo_.getText();
        if (name.isEmpty()) return;
        juce::AudioDeviceManager::AudioDeviceSetup setup;
        deviceManager_.getAudioDeviceSetup(setup);
        setup.outputDeviceName = name;
        const auto err = deviceManager_.setAudioDeviceSetup(setup, true);
        if (err.isNotEmpty()) {
            audioDeviceOk_ = false;
            setMessage(v1::Key::DeviceLost, StatusBadge::Error, err.toStdString(),
                       core::ErrorCode::DeviceLost);
        } else {
            audioDeviceOk_ = true;
            setMessage(hasReadyResult()
                           ? (mode_ == core::Mode::Resynth ? v1::Key::ReadyResynth : v1::Key::ReadyLoop)
                           : v1::Key::NeedSource,
                       StatusBadge::Ready);
        }
    };
    overlayText_.setMultiLine(true);
    overlayText_.setReadOnly(true);
    overlayText_.setScrollbarsShown(true);
    overlayText_.setFont(look_.font(15.0f));
    addChildComponent(overlayText_);

    rangeStartLbl_.setFont(look_.font(15.0f));
    rangeEndLbl_.setFont(look_.font(15.0f));
    rangeHintLbl_.setFont(look_.font(14.0f));
    rangeHintLbl_.setColour(juce::Label::textColourId, col::inkSoft());
    rangeStartEdit_.setFont(look_.font(15.0f));
    rangeEndEdit_.setFont(look_.font(15.0f));
    rangeStartEdit_.setInputRestrictions(12, "0123456789.");
    rangeEndEdit_.setInputRestrictions(12, "0123456789.");
    addChildComponent(rangeStartLbl_);
    addChildComponent(rangeEndLbl_);
    addChildComponent(rangeHintLbl_);
    addChildComponent(rangeStartEdit_);
    addChildComponent(rangeEndEdit_);
}

void MainComponent::loadCatalog() {
    const auto bank = rhythm::RhythmCatalog::findDefaultBankPath(exeDir());
    if (bank.empty()) {
        catalogLoaded_ = false;
        setMessage(v1::Key::CatalogMissing, StatusBadge::Error, "resources/rhythm_bank.json not found",
                   core::ErrorCode::CatalogMissing);
        return;
    }
    try {
        catalog_ = rhythm::RhythmCatalog::loadFromFile(bank);
        catalogLoaded_ = true;
        rhythmId_ = catalog_.selectDeterministic(rhythmSeed_, rhythmRev_, bars_).id;
        setMessage(v1::Key::NeedSource, StatusBadge::Ready);
    } catch (const std::exception& e) {
        catalogLoaded_ = false;
        setMessage(v1::Key::CatalogInvalid, StatusBadge::Error, e.what(),
                   core::ErrorCode::CatalogInvalid);
    }
}

void MainComponent::initAudioDevice(bool skipOpen) {
    if (skipOpen) {
        audioDeviceOk_ = false;
        return;
    }
    const auto err = deviceManager_.initialise(0, 2, nullptr, true);
    if (err.isNotEmpty()) {
        audioDeviceOk_ = false;
        setMessage(v1::Key::DeviceLost, StatusBadge::Error, err.toStdString(),
                   core::ErrorCode::DeviceLost);
    } else {
        audioDeviceOk_ = true;
    }
    deviceManager_.addAudioCallback(this);
    populateDeviceCombo();
}

void MainComponent::populateDeviceCombo() {
    juce::ScopedValueSetter<bool> guard(suppressCallbacks_, true);
    deviceCombo_.clear(juce::dontSendNotification);
    juce::String activeName;
    if (auto* dev = deviceManager_.getCurrentAudioDevice()) {
        activeName = dev->getName();
        currentDeviceRate_ = static_cast<int>(dev->getCurrentSampleRate());
    }
    int id = 1, activeId = 0;
    if (auto* type = deviceManager_.getCurrentDeviceTypeObject()) {
        for (const auto& name : type->getDeviceNames(false)) {
            deviceCombo_.addItem(name, id);
            if (name == activeName) activeId = id;
            ++id;
        }
    }
    if (activeId > 0) deviceCombo_.setSelectedId(activeId, juce::dontSendNotification);
}

void MainComponent::refreshLanguage() {
    juce::ScopedValueSetter<bool> guard(suppressCallbacks_, true);
    using K = v1::Key;

    langKoBtn_.setButtonText(textFor(K::Ko));
    langEnBtn_.setButtonText(textFor(K::En));
    langKoBtn_.getProperties().set(props::selected, locale_ == v1::Locale::Ko);
    langEnBtn_.getProperties().set(props::selected, locale_ == v1::Locale::En);
    menuBtn_.setButtonText(textFor(K::Menu));

    modeDrumBtn_.setButtonText(textFor(K::Drumulize));
    modeResynthBtn_.setButtonText(textFor(K::Resynth));
    modeDrumBtn_.getProperties().set(props::selected, mode_ == core::Mode::Drumulize);
    modeResynthBtn_.getProperties().set(props::selected, mode_ == core::Mode::Resynth);
    exportBtn_.setButtonText(textFor(K::Export));

    // Inputs
    sourceDrop_.setContent(textFor(K::DropSource), textFor(K::Source),
                           u8("WAV / MP3 / FLAC  \xc2\xb7  max 600s"), false);
    targetDrop_.setContent(textFor(K::DropTarget), textFor(K::Target),
                           u8("WAV / MP3 / FLAC  \xc2\xb7  max 30s"), true);
    if (!sourceDisplayName_.empty()) {
        sourceRow_.setData(textFor(K::Source), u8(sourceDisplayName_), u8(sourcePath_),
                           textFor(K::Change), textFor(K::Listen), false);
    }
    if (!targetDisplayName_.empty()) {
        targetRow_.setData(textFor(K::Target), u8(targetDisplayName_), u8(targetPath_),
                           textFor(K::Change), textFor(K::Listen), true);
    }

    // Waveform & Transport
    waveformView_.setHeaderText(textFor(K::Result), textFor(K::DragWav), textFor(K::DragHint));
    playBtn_.setButtonText(textFor(player_.isPlaying() ? K::Pause : K::Play));
    stopBtn_.setButtonText(textFor(K::Stop));
    loopToggle_.setButtonText(textFor(K::Loop));
    volumeLbl_.setText(textFor(K::Volume), juce::dontSendNotification);

    // Primary row
    bpmLbl_.setText(textFor(K::Bpm), juce::dontSendNotification);
    barsLbl_.setText(textFor(K::Bars), juce::dontSendNotification);
    barsCombo_.clear(juce::dontSendNotification);
    for (int n : {1, 2, 4, 8}) {
        auto lbl = textFor(n == 1 ? K::OneBar : K::BarCount);
        barsCombo_.addItem(lbl.replace("{n}", juce::String(n)), n);
    }
    barsCombo_.setSelectedId(bars_, juce::dontSendNotification);

    identityLbl_.setText(textFor(K::Identity), juce::dontSendNotification);
    identityKnob_.setTooltip(textFor(K::IdentityHint));
    fidelityLbl_.setText(textFor(K::Fidelity), juce::dontSendNotification);
    fidelityKnob_.setTooltip(textFor(K::FidelityHint));
    detailsToggleBtn_.setButtonText(textFor(K::Detail));
    detailsHeaderLbl_.setText(textFor(K::Detail), juce::dontSendNotification);
    detailsCloseBtn_.setButtonText(textFor(K::Close));

    // Details drawer
    detailsContent_.rhythmHdr.setText(textFor(K::Rhythm), juce::dontSendNotification);
    if (const auto* pat = catalogLoaded_ ? catalog_.findById(rhythmId_) : nullptr) {
        detailsContent_.patternNameLbl.setText(u8(pat->name), juce::dontSendNotification);
    } else {
        detailsContent_.patternNameLbl.setText("-", juce::dontSendNotification);
    }
    detailsContent_.seedLbl.setText(textFor(K::Seed), juce::dontSendNotification);
    detailsContent_.importRhythmBtn.setButtonText(textFor(K::ImportRhythm));
    detailsContent_.soundHdr.setText(textFor(K::Sound), juce::dontSendNotification);
    detailsContent_.charLbl.setText(textFor(K::Character), juce::dontSendNotification);
    detailsContent_.punchLbl.setText(textFor(K::Punch), juce::dontSendNotification);
    detailsContent_.decayLbl.setText(textFor(K::Decay), juce::dontSendNotification);
    detailsContent_.dirtLbl.setText(textFor(K::Dirt), juce::dontSendNotification);
    detailsContent_.matLbl.setText(textFor(K::Material), juce::dontSendNotification);
    detailsContent_.materialPad.setLabels(textFor(K::Mechanical), textFor(K::Digital),
                                          textFor(K::Degraded), textFor(K::Alien),
                                          textFor(K::Auto));
    detailsContent_.sensLbl.setText(textFor(K::Sensitivity), juce::dontSendNotification);
    detailsContent_.sensHintLbl.setText(textFor(K::RescanHint), juce::dontSendNotification);

    // Kit pads
    for (int i = 0; i < app::kKitSlotCount; ++i) {
        const auto& sl = activeKit_.slots[static_cast<std::size_t>(i)];
        const bool dragReady = sl.filled && !cachedDragSlotPaths_[static_cast<std::size_t>(i)].empty();
        kitPads_[static_cast<std::size_t>(i)]->setData(
            textFor(roleKey(static_cast<rhythm::SlotRole>(i))), sl.filled,
            kitLocked_ || slotLocks_[static_cast<std::size_t>(i)], dragReady, textFor(K::More));
    }

    // Status message refresh (unless custom raw string)
    if (!hasCustomStatus_) {
        statusLineLbl_.setText(textFor(statusKey_), juce::dontSendNotification);
        statusDetailBtn_.setButtonText(
            textFor(lastErrorCode_ == core::ErrorCode::DeviceLost ? K::AudioOutput : K::DetailsError));
    }

    // Overlay labels
    overlayCloseBtn_.setButtonText(textFor(K::Close));
    rangeStartLbl_.setText(textFor(K::Start), juce::dontSendNotification);
    rangeEndLbl_.setText(textFor(K::End), juce::dontSendNotification);

    applyVariationUi(currentActionState());
    exportBtn_.setEnabled(mode_ == core::Mode::Resynth
                              ? v1::accepts(currentActionState(), v1::Output::Resynth)
                              : v1::accepts(currentActionState(), v1::Output::Loop));
    waveformView_.setDragEnabled(hasReadyResult() && !cachedDragLoopPath_.empty());
    repaint();
}

void MainComponent::updateLayoutAndVisibility() {
    const bool isResynth = (mode_ == core::Mode::Resynth);
    const bool hasSrc = (sourceReader_ != nullptr);
    const bool hasTgt = (targetReader_ != nullptr);
    const bool ready = hasReadyResult();
    const bool showResultArea = isResynth ? (hasSrc && hasTgt && ready) : (hasSrc && (ready || isBusy()));

    sourceDrop_.setVisible(!hasSrc);
    sourceRow_.setVisible(hasSrc);
    targetDrop_.setVisible(isResynth && !hasTgt);
    targetRow_.setVisible(isResynth && hasTgt);

    waveformView_.setVisible(showResultArea);
    playBtn_.setVisible(showResultArea);
    stopBtn_.setVisible(showResultArea);
    loopToggle_.setVisible(showResultArea);
    volumeLbl_.setVisible(showResultArea);
    volumeSlider_.setVisible(showResultArea);
    timeReadout_.setVisible(showResultArea);
    playBtn_.setEnabled(ready);
    stopBtn_.setEnabled(ready);
    waveformView_.setDragEnabled(ready && !cachedDragLoopPath_.empty());

    const bool showPrimary = showResultArea || (isResynth && hasSrc && hasTgt);
    bpmLbl_.setVisible(!isResynth && showPrimary);
    bpmSlider_.setVisible(!isResynth && showPrimary);
    barsLbl_.setVisible(!isResynth && showPrimary);
    barsCombo_.setVisible(!isResynth && showPrimary);
    identityLbl_.setVisible(showPrimary);
    identityKnob_.setVisible(showPrimary);
    fidelityLbl_.setVisible(isResynth && showPrimary);
    fidelityKnob_.setVisible(isResynth && showPrimary);
    detailsToggleBtn_.setVisible(hasSrc);
    detailsToggleBtn_.getProperties().set(props::selected, detailsOpen_);

    applyVariationUi(currentActionState());
    exportBtn_.setEnabled(isResynth ? v1::accepts(currentActionState(), v1::Output::Resynth)
                                    : v1::accepts(currentActionState(), v1::Output::Loop));

    const bool showKitPads = (!isResynth && hasSrc && (ready || activeKit_.filledCount > 0));
    for (int i = 0; i < app::kKitSlotCount; ++i) {
        kitPads_[static_cast<std::size_t>(i)]->setVisible(showKitPads &&
                                                          !(detailsOpen_ && getWidth() < 1080));
    }

    detailsHeaderLbl_.setVisible(detailsOpen_);
    detailsCloseBtn_.setVisible(detailsOpen_);
    detailsViewport_.setVisible(detailsOpen_);
    detailsContent_.showRhythm = !isResynth;
    detailsContent_.rhythmHdr.setVisible(!isResynth);
    detailsContent_.patternNameLbl.setVisible(!isResynth);
    detailsContent_.seedLbl.setVisible(!isResynth);
    detailsContent_.seedEdit.setVisible(!isResynth);
    detailsContent_.importRhythmBtn.setVisible(!isResynth);

    const bool hasOv = (overlayKind_ != OverlayKind::None);
    overlayTitleLbl_.setVisible(hasOv);
    overlayCloseBtn_.setVisible(hasOv);
    overlayActionBtn_.setVisible(hasOv && (overlayKind_ == OverlayKind::AudioOutput ||
                                           overlayKind_ == OverlayKind::RangeTrim));
    deviceCombo_.setVisible(overlayKind_ == OverlayKind::AudioOutput);
    overlayText_.setVisible(overlayKind_ == OverlayKind::About ||
                            overlayKind_ == OverlayKind::ErrorDetails);
    const bool isRng = (overlayKind_ == OverlayKind::RangeTrim);
    rangeStartLbl_.setVisible(isRng);
    rangeEndLbl_.setVisible(isRng);
    rangeHintLbl_.setVisible(isRng);
    rangeStartEdit_.setVisible(isRng);
    rangeEndEdit_.setVisible(isRng);

    resized();
    repaint();
}

void MainComponent::paint(juce::Graphics& g) {
    g.fillAll(col::paper());

    // Header identity strip (surfaceRaised + tomato checker left mark + 4px ink divider)
    g.setColour(col::surfaceRaised());
    g.fillRect(headerArea_);
    patterns::drawChecker(g, checkerArea_, col::tomato(), col::ink().withAlpha(0.18f), 8);
    g.setColour(col::ink());
    g.fillRect(checkerArea_.getRight(), headerArea_.getY(), v1::inkset::emphasis, headerArea_.getHeight());
    g.fillRect(headerArea_.getX(), headerArea_.getBottom() - v1::inkset::border,
               headerArea_.getWidth(), v1::inkset::border);

    // Title
    const bool compact = (getWidth() < 1080 || getHeight() < 740);
    g.setFont(look_.font(compact ? 26.0f : 34.0f));
    g.setColour(col::ink());
    g.drawText(juce::String("DRUMULIZER / v") + JUCE_APPLICATION_VERSION_STRING,
               checkerArea_.getRight() + 16, headerArea_.getY() + (compact ? 6 : 12),
               480, compact ? 32 : 40, juce::Justification::centredLeft, false);

    // Non-interactive status badge
    juce::Colour bCol = col::success();
    v1::Key bKey = v1::Key::Ready;
    if (badge_ == StatusBadge::Working) { bCol = col::cobalt(); bKey = v1::Key::Working; }
    else if (badge_ == StatusBadge::Error) { bCol = col::danger(); bKey = v1::Key::Error; }
    g.setColour(bCol);
    g.fillRect(statusBadgeArea_);
    g.setColour(col::ink());
    g.drawRect(statusBadgeArea_, 2);
    g.setFont(look_.font(15.0f));
    g.setColour(col::paperLight());
    g.drawText(textFor(bKey), statusBadgeArea_, juce::Justification::centred, false);

    // Mode bar divider
    g.setColour(col::ink());
    g.fillRect(modeBarArea_.getX(), modeBarArea_.getBottom() - 2, modeBarArea_.getWidth(), 2);

    // Transport strip box (when visible)
    if (playBtn_.isVisible() && !transportArea_.isEmpty()) {
        patterns::drawPanelBox(g, transportArea_.withTrimmedRight(3).withTrimmedBottom(3),
                               col::surfaceRaised(), false);
    }

    // Primary control row box (when visible)
    if (identityKnob_.isVisible() && !primaryRowArea_.isEmpty()) {
        patterns::drawPanelBox(g, primaryRowArea_.withTrimmedRight(3).withTrimmedBottom(3),
                               col::paperLight(), false);
    }

    // Details drawer frame
    if (detailsOpen_ && !detailsArea_.isEmpty()) {
        patterns::drawPanelBox(g, detailsArea_.withTrimmedRight(4).withTrimmedBottom(4),
                               col::paperLight(), true);
        g.setColour(col::ink());
        g.fillRect(detailsArea_.getX(), detailsArea_.getY() + 38,
                   detailsArea_.getWidth() - 4, 2);
    }

    // Inline overlay modal dim + panel
    if (overlayKind_ != OverlayKind::None && !overlayCardArea_.isEmpty()) {
        g.setColour(col::ink().withAlpha(0.55f));
        g.fillRect(getLocalBounds());
        patterns::drawPanelBox(g, overlayCardArea_, col::paperLight(), true);
        g.setColour(col::ink());
        g.fillRect(overlayCardArea_.getX(), overlayCardArea_.getY() + 42,
                   overlayCardArea_.getWidth(), 2);
    }
}

void MainComponent::resized() {
    auto area = getLocalBounds();
    const bool compact = (area.getWidth() < 1080 || area.getHeight() < 740);
    const int margin = compact ? 12 : 16;
    const int gap = compact ? 8 : 12;
    const int hdrH = compact ? 72 : 92;
    const int markW = compact ? 72 : 96;
    const int modeH = compact ? 36 : 40;
    const int rowH = compact ? 48 : 56;
    const int transH = compact ? 40 : 44;

    // 1. Header strip
    headerArea_ = area.removeFromTop(hdrH);
    checkerArea_ = headerArea_.withWidth(markW);
    auto hdrRight = headerArea_.withTrimmedLeft(markW + 16 + 4).reduced(12, 8);
    menuBtn_.setBounds(hdrRight.removeFromRight(84).withSizeKeepingCentre(84, 36));
    hdrRight.removeFromRight(8);
    langEnBtn_.setBounds(hdrRight.removeFromRight(92).withSizeKeepingCentre(92, 36));
    hdrRight.removeFromRight(4);
    langKoBtn_.setBounds(hdrRight.removeFromRight(92).withSizeKeepingCentre(92, 36));
    hdrRight.removeFromRight(10);
    statusBadgeArea_ = hdrRight.removeFromRight(92).withSizeKeepingCentre(92, 32);

    // Status line sits directly under title
    const int statusY = headerArea_.getY() + (compact ? 42 : 54);
    const int statusW = std::max(120, hdrRight.getRight() - (checkerArea_.getRight() + 16) - 10);
    int btnW = statusDetailBtn_.isVisible() ? 110 : 0;
    statusLineLbl_.setBounds(checkerArea_.getRight() + 16, statusY,
                             std::max(80, statusW - btnW - (btnW > 0 ? 8 : 0)), 26);
    if (btnW > 0) {
        statusDetailBtn_.setBounds(statusLineLbl_.getRight() + 8, statusY - 2, btnW, 30);
    }

    // 2. Mode bar
    modeBarArea_ = area.removeFromTop(modeH + 10).reduced(margin, 5);
    modeDrumBtn_.setBounds(modeBarArea_.getX(), modeBarArea_.getY(), 126, modeH - 2);
    modeResynthBtn_.setBounds(modeDrumBtn_.getRight() + 6, modeBarArea_.getY(), 126, modeH - 2);
    exportBtn_.setBounds(modeBarArea_.getRight() - 134, modeBarArea_.getY(), 134, modeH - 2);

    // 3. Body with optional Details drawer
    auto body = area.reduced(margin, gap / 2);
    body.removeFromBottom(margin / 2);

    detailsArea_ = {};
    if (detailsOpen_ && body.getWidth() - 320 - gap >= 680) {
        detailsArea_ = body.removeFromRight(320);
        body.removeFromRight(gap);
        detailsHeaderLbl_.setBounds(detailsArea_.getX() + 12, detailsArea_.getY() + 6, 200, 28);
        detailsCloseBtn_.setBounds(detailsArea_.getRight() - 84, detailsArea_.getY() + 6, 72, 26);
        detailsViewport_.setBounds(detailsArea_.withTrimmedTop(42).reduced(2, 2).withTrimmedRight(4).withTrimmedBottom(4));
        detailsContent_.setSize(detailsViewport_.getWidth() - 16, detailsContent_.getHeight());
        detailsContent_.resized();
    }

    const bool isResynth = (mode_ == core::Mode::Resynth);
    const bool hasSrc = (sourceReader_ != nullptr);
    const bool hasTgt = (targetReader_ != nullptr);
    const bool showResult = waveformView_.isVisible();

    // 4. Empty state fills entire body with large DropSurface(s)
    if (!showResult && !(isResynth && hasSrc && hasTgt)) {
        if (!isResynth) {
            sourceArea_ = body;
            targetArea_ = {};
            sourceDrop_.setBounds(sourceArea_);
        } else {
            const int halfW = (body.getWidth() - gap) / 2;
            sourceArea_ = body.withWidth(halfW);
            targetArea_ = body.withTrimmedLeft(halfW + gap);
            if (!hasSrc) sourceDrop_.setBounds(sourceArea_);
            else sourceRow_.setBounds(sourceArea_.withHeight(rowH));
            if (!hasTgt) targetDrop_.setBounds(targetArea_);
            else targetRow_.setBounds(targetArea_.withHeight(rowH));
        }
        transportArea_ = {};
        primaryRowArea_ = {};
        kitRowArea_ = {};
        return;
    }

    // 5. Loaded state: slim input row(s) at top
    if (!isResynth) {
        sourceArea_ = body.removeFromTop(rowH);
        targetArea_ = {};
        sourceRow_.setBounds(sourceArea_);
    } else {
        auto inRow = body.removeFromTop(rowH);
        const int halfW = (inRow.getWidth() - gap) / 2;
        sourceArea_ = inRow.withWidth(halfW);
        targetArea_ = inRow.withTrimmedLeft(halfW + gap);
        sourceRow_.setBounds(sourceArea_);
        targetRow_.setBounds(targetArea_);
    }
    body.removeFromTop(gap);

    // Bottom section: either Kit pads OR compact Details drawer
    if (detailsOpen_ && detailsArea_.isEmpty()) {
        const int drawH = std::clamp(body.getHeight() - 104 - transH - 84 - gap * 4, 180, 236);
        detailsArea_ = body.removeFromBottom(drawH);
        body.removeFromBottom(gap);
        detailsHeaderLbl_.setBounds(detailsArea_.getX() + 12, detailsArea_.getY() + 6, 200, 28);
        detailsCloseBtn_.setBounds(detailsArea_.getRight() - 84, detailsArea_.getY() + 6, 72, 26);
        detailsViewport_.setBounds(detailsArea_.withTrimmedTop(42).reduced(2, 2).withTrimmedRight(4).withTrimmedBottom(4));
        detailsContent_.setSize(detailsViewport_.getWidth() - 16, detailsContent_.getHeight());
        detailsContent_.resized();
        kitRowArea_ = {};
    } else if (!isResynth && kitPads_[0]->isVisible()) {
        const int padH = compact ? 64 : 78;
        kitRowArea_ = body.removeFromBottom(padH);
        body.removeFromBottom(gap);
        const int pw = (kitRowArea_.getWidth() - gap * 3) / 4;
        for (int i = 0; i < app::kKitSlotCount; ++i) {
            kitPads_[static_cast<std::size_t>(i)]->setBounds(
                kitRowArea_.getX() + i * (pw + gap), kitRowArea_.getY(), pw, padH);
        }
    } else {
        kitRowArea_ = {};
    }

    // Primary control row
    const int priH = compact ? 84 : 96;
    primaryRowArea_ = body.removeFromBottom(priH);
    body.removeFromBottom(gap);
    {
        auto pIn = primaryRowArea_.reduced(10, 8).withTrimmedRight(3).withTrimmedBottom(3);
        detailsToggleBtn_.setBounds(pIn.removeFromRight(116).withSizeKeepingCentre(116, 40));
        pIn.removeFromRight(10);

        if (isResynth) {
            auto fidCol = pIn.removeFromRight(92);
            fidelityLbl_.setBounds(fidCol.removeFromTop(18));
            fidelityKnob_.setBounds(fidCol);
            pIn.removeFromRight(14);
        }
        auto idCol = pIn.removeFromRight(92);
        identityLbl_.setBounds(idCol.removeFromTop(18));
        identityKnob_.setBounds(idCol);
        pIn.removeFromRight(14);

        if (!isResynth) {
            const int varyW = compact ? 132 : 148;
            auto vBtnRect = pIn.removeFromLeft(varyW).withSizeKeepingCentre(varyW, 44);
            varyBtn_.setBounds(vBtnRect);
            varyMenuBtn_.setBounds(pIn.removeFromLeft(34).withSizeKeepingCentre(34, 44));
            pIn.removeFromLeft(14);

            auto bpmRow = pIn.removeFromTop(pIn.getHeight() / 2);
            bpmLbl_.setBounds(bpmRow.removeFromLeft(46).withSizeKeepingCentre(46, 26));
            bpmSlider_.setBounds(bpmRow.withSizeKeepingCentre(std::max(120, bpmRow.getWidth() - 4), 30));

            auto barRow = pIn;
            barsLbl_.setBounds(barRow.removeFromLeft(46).withSizeKeepingCentre(46, 26));
            barsCombo_.setBounds(barRow.removeFromLeft(126).withSizeKeepingCentre(126, 32));
        }
    }

    // Transport bar
    transportArea_ = body.removeFromBottom(transH);
    body.removeFromBottom(gap);
    {
        auto tIn = transportArea_.reduced(8, 4).withTrimmedRight(3).withTrimmedBottom(3);
        playBtn_.setBounds(tIn.removeFromLeft(96)); tIn.removeFromLeft(6);
        stopBtn_.setBounds(tIn.removeFromLeft(78)); tIn.removeFromLeft(10);
        loopToggle_.setBounds(tIn.removeFromLeft(88)); tIn.removeFromLeft(8);
        volumeLbl_.setBounds(tIn.removeFromLeft(48));
        volumeSlider_.setBounds(tIn.removeFromLeft(116));
        timeReadout_.setBounds(tIn);
    }

    // Result Waveform gets all remaining height!
    waveformView_.setBounds(body);

    // Inline overlay modal positioning
    if (overlayKind_ != OverlayKind::None) {
        const int cw = std::min(560, getWidth() - 40);
        const int ch = (overlayKind_ == OverlayKind::About || overlayKind_ == OverlayKind::ErrorDetails) ? 340 : 220;
        overlayCardArea_ = getLocalBounds().withSizeKeepingCentre(cw, ch);
        overlayTitleLbl_.setBounds(overlayCardArea_.getX() + 14, overlayCardArea_.getY() + 8, cw - 110, 28);
        overlayCloseBtn_.setBounds(overlayCardArea_.getRight() - 88, overlayCardArea_.getY() + 7, 74, 28);
        auto inner = overlayCardArea_.withTrimmedTop(54).reduced(16, 10);
        if (overlayKind_ == OverlayKind::AudioOutput) {
            deviceCombo_.setBounds(inner.removeFromTop(38));
            inner.removeFromTop(14);
            overlayActionBtn_.setBounds(inner.removeFromTop(38).withWidth(160));
        } else if (overlayKind_ == OverlayKind::About || overlayKind_ == OverlayKind::ErrorDetails) {
            overlayText_.setBounds(inner);
        } else if (overlayKind_ == OverlayKind::RangeTrim) {
            rangeHintLbl_.setBounds(inner.removeFromTop(26));
            inner.removeFromTop(8);
            auto r1 = inner.removeFromTop(34);
            rangeStartLbl_.setBounds(r1.removeFromLeft(72));
            rangeStartEdit_.setBounds(r1.removeFromLeft(120));
            r1.removeFromLeft(20);
            rangeEndLbl_.setBounds(r1.removeFromLeft(72));
            rangeEndEdit_.setBounds(r1.removeFromLeft(120));
            inner.removeFromTop(16);
            overlayActionBtn_.setBounds(inner.removeFromTop(38).withWidth(140));
        }
    } else {
        overlayCardArea_ = {};
    }
}

void MainComponent::showMainMenu() {
    juce::PopupMenu m;
    m.setLookAndFeel(&look_);
    m.addItem(1, textFor(v1::Key::OpenSession));
    m.addItem(2, textFor(v1::Key::SaveSession));
    m.addSeparator();
    m.addItem(3, textFor(v1::Key::Undo), !undoStack_.empty());
    m.addItem(4, textFor(v1::Key::Redo), !redoStack_.empty());
    m.addSeparator();
    m.addItem(5, textFor(v1::Key::AudioOutput));
    m.addItem(6, textFor(v1::Key::About));

    m.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&menuBtn_),
                    [this](int res) {
                        switch (res) {
                        case 1: openSessionDialog(); break;
                        case 2: saveSessionDialog(); break;
                        case 3: performUndo(); break;
                        case 4: performRedo(); break;
                        case 5: openOverlay(OverlayKind::AudioOutput); break;
                        case 6: openOverlay(OverlayKind::About); break;
                        default: break;
                        }
                    });
}

void MainComponent::showExportMenu() {
    const auto s = currentActionState();
    juce::PopupMenu m;
    m.setLookAndFeel(&look_);
    if (mode_ == core::Mode::Resynth) {
        m.addItem(10, textFor(v1::Key::ExportResynth), v1::accepts(s, v1::Output::Resynth));
    } else {
        m.addItem(1, textFor(v1::Key::ExportLoop), v1::accepts(s, v1::Output::Loop));
        m.addItem(2, textFor(v1::Key::ExportKit), v1::accepts(s, v1::Output::Kit));
        m.addItem(3, textFor(v1::Key::ExportStems), v1::accepts(s, v1::Output::Stems));
        m.addItem(4, textFor(v1::Key::Midi), v1::accepts(s, v1::Output::Midi));
        m.addItem(5, textFor(v1::Key::ExportAll), v1::accepts(s, v1::Output::All));
    }
    m.addSeparator();
    m.addItem(20, "WAV Float32", true, exportFormat_ == io::WavFormat::Float32);
    m.addItem(21, "WAV PCM24", true, exportFormat_ == io::WavFormat::Pcm24);

    m.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&exportBtn_),
                    [this](int res) {
                        if (res == 20) { exportFormat_ = io::WavFormat::Float32; prepareDragCacheAsync(); return; }
                        if (res == 21) { exportFormat_ = io::WavFormat::Pcm24; prepareDragCacheAsync(); return; }
                        if (res == 10) { exportResynthAsync(exportFormat_); return; }
                        app::BundleExportOptions o;
                        o.exportLoop = false;
                        o.exportKit = false;
                        o.exportStems = false;
                        o.exportMidi = false;
                        o.exportManifest = true;
                        o.format = exportFormat_;
                        if (res == 1) o.exportLoop = true;
                        else if (res == 2) o.exportKit = true;
                        else if (res == 3) o.exportStems = true;
                        else if (res == 4) o.exportMidi = true;
                        else if (res == 5) {
                            o.exportLoop = o.exportKit = o.exportStems = o.exportMidi = true;
                        } else return;
                        exportBundleAsync(o);
                    });
}

void MainComponent::showVariationMenu() {
    const auto s = currentActionState();
    const auto op = v1::variation(s);
    juce::PopupMenu m;
    m.setLookAndFeel(&look_);
    // Hide exact duplicate of primary button when both unlocked
    if (!(op.rhythm && op.kit)) {
        m.addItem(1, textFor(v1::Key::NewLoop), s.ready && !s.busy && !rhythmLocked_ && !kitLocked_);
    }
    if (!(op.rhythm && !op.kit)) {
        m.addItem(2, textFor(v1::Key::NewRhythm), s.ready && !s.busy && !rhythmLocked_);
    }
    if (!(!op.rhythm && op.kit)) {
        m.addItem(3, textFor(v1::Key::NewKit),
                  s.ready && !s.busy && !kitLocked_ &&
                      !std::all_of(slotLocks_.begin(), slotLocks_.end(), [](bool b) { return b; }));
    }
    m.addSeparator();
    m.addItem(10, textFor(v1::Key::LockRhythm), true, rhythmLocked_);
    m.addItem(11, textFor(v1::Key::LockKit), true, kitLocked_);

    m.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&varyMenuBtn_),
                    [this](int res) {
                        if (res == 1) requestVariation(true, true);
                        else if (res == 2) requestVariation(true, false);
                        else if (res == 3) requestVariation(false, true);
                        else if (res == 10) {
                            pushUndo(captureUndo());
                            rhythmLocked_ = !rhythmLocked_;
                            applyVariationUi(currentActionState());
                        } else if (res == 11) {
                            pushUndo(captureUndo());
                            kitLocked_ = !kitLocked_;
                            applyVariationUi(currentActionState());
                            refreshLanguage();
                        }
                    });
}

void MainComponent::showKitSlotMenu(int slotIdx) {
    const bool locked = slotLocks_[static_cast<std::size_t>(slotIdx)];
    juce::PopupMenu m;
    m.setLookAndFeel(&look_);
    m.addItem(1, textFor(v1::Key::Replace), !kitLocked_ && !locked && !isBusy());
    m.addItem(2, textFor(locked ? v1::Key::Unlock : v1::Key::Lock));
    m.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(kitPads_[static_cast<std::size_t>(slotIdx)].get()),
                    [this, slotIdx, locked](int res) {
                        if (res == 1) requestVariation(false, false, slotIdx);
                        else if (res == 2) {
                            pushUndo(captureUndo());
                            slotLocks_[static_cast<std::size_t>(slotIdx)] = !locked;
                            refreshLanguage();
                        }
                    });
}

void MainComponent::openOverlay(OverlayKind kind) {
    overlayKind_ = kind;
    if (kind == OverlayKind::AudioOutput) {
        overlayTitleLbl_.setText(textFor(v1::Key::AudioOutput), juce::dontSendNotification);
        overlayActionBtn_.setButtonText(textFor(v1::Key::Reconnect));
        overlayActionBtn_.onClick = [this] {
            deviceManager_.closeAudioDevice();
            initAudioDevice(false);
        };
        populateDeviceCombo();
    } else if (kind == OverlayKind::About) {
        overlayTitleLbl_.setText(textFor(v1::Key::About), juce::dontSendNotification);
        const juce::String fontInfo =
            look_.hasDenki() ? "Font: x10y12pxDenkiChipHangul (embedded OTF, SIL OFL 1.1)"
                             : "Font: FALLBACK (DenkiChip.otf failed)";
        overlayText_.setText(
            "DRUMULIZER v" JUCE_APPLICATION_VERSION_STRING "\n"
            "Offline C++20 / JUCE 8 Standalone Windows x64\n\n" +
            fontInfo + "\n"
            "Audio Engine: Preserved Fuzzy STN baseline + Native WASAPI\n"
            "Network / Cloud / Telemetry: NONE (100% offline)\n\n"
            "Third-Party Licenses:\n"
            "- JUCE 8.0.9 (AGPLv3 / Commercial)\n"
            "- x10y12pxDenkiChipHangul (SIL OFL 1.1)\n"
            "See licenses/ folder alongside executable.",
            false);
    } else if (kind == OverlayKind::ErrorDetails) {
        overlayTitleLbl_.setText(textFor(v1::Key::DetailsError), juce::dontSendNotification);
        const juce::String detail =
            "Code: " + u8(core::errorCodeString(lastErrorCode_)) + "\n" +
            "Message: " + textFor(statusKey_) + "\n" +
            (lastTechDetail_.empty() ? "" : ("\nDiagnostic:\n" + u8(lastTechDetail_)));
        overlayText_.setText(detail, false);
    }
    updateLayoutAndVisibility();
    overlayCloseBtn_.grabKeyboardFocus();
}

void MainComponent::closeOverlay() {
    overlayKind_ = OverlayKind::None;
    updateLayoutAndVisibility();
}

void MainComponent::showRangeTrimOverlay(const std::filesystem::path& path, core::Role role,
                                         int hz, core::Frame totalFrames) {
    pendingRangePath_ = path;
    pendingRangeRole_ = role;
    pendingRangeHz_ = hz;
    pendingRangeTotal_ = totalFrames;
    const double totalSec = static_cast<double>(totalFrames) / std::max(1, hz);
    const double maxSec = (role == core::Role::Source) ? 600.0 : 30.0;

    overlayKind_ = OverlayKind::RangeTrim;
    overlayTitleLbl_.setText(textFor(v1::Key::Range), juce::dontSendNotification);
    rangeHintLbl_.setText(textFor(role == core::Role::Source ? v1::Key::SourceRange : v1::Key::TargetRange),
                          juce::dontSendNotification);
    rangeStartEdit_.setText("0.00", false);
    rangeEndEdit_.setText(juce::String(std::min(totalSec, maxSec), 2), false);
    overlayActionBtn_.setButtonText(textFor(v1::Key::Apply));
    overlayActionBtn_.onClick = [this] {
        const double sSec = rangeStartEdit_.getText().getDoubleValue();
        const double eSec = rangeEndEdit_.getText().getDoubleValue();
        const core::Frame f0 = static_cast<core::Frame>(std::llround(sSec * pendingRangeHz_));
        const core::Frame f1 = static_cast<core::Frame>(std::llround(eSec * pendingRangeHz_));
        const auto dec = core::decideRange(pendingRangeRole_, pendingRangeHz_, pendingRangeTotal_, f0, f1);
        if (dec != core::RangeDecision::Ready) {
            setMessage(dec == core::RangeDecision::TooShort ? v1::Key::TooShort : v1::Key::RangeRequired,
                       StatusBadge::Error);
            return;
        }
        const auto p = pendingRangePath_;
        const auto r = pendingRangeRole_;
        closeOverlay();
        if (r == core::Role::Source) requestLoadSource(p, f0, f1, false);
        else requestLoadTarget(p, f0, f1, false);
    };
    updateLayoutAndVisibility();
    rangeStartEdit_.grabKeyboardFocus();
}

bool MainComponent::validateAudioPath(const std::filesystem::path& p, std::string& outErr) {
    int hz = 0, ch = 0;
    core::Frame tot = 0;
    std::string fmt;
    return inspectAudioMetadata(p, hz, ch, tot, fmt, outErr);
}

void MainComponent::runWorker(std::shared_ptr<core::CancelToken> cancel,
                              std::function<void(std::shared_ptr<core::CancelToken>)> fn) {
    if (shuttingDown_.load(std::memory_order_acquire)) return;
    activeWorkers_.fetch_add(1, std::memory_order_acq_rel);
    repaint(headerArea_);
    std::thread([this, cancel, fn = std::move(fn)] {
        try {
            fn(cancel);
        } catch (const core::EngineError& e) {
            if (e.code() != core::ErrorCode::Cancelled && !shuttingDown_.load()) {
                const auto key = v1::errorText(e.code()).value_or(v1::Key::Unknown);
                const std::string detail = e.what();
                const auto code = e.code();
                juce::MessageManager::callAsync([this, key, detail, code] {
                    setMessage(key, StatusBadge::Error, detail, code);
                    updateLayoutAndVisibility();
                });
            }
        } catch (const std::exception& e) {
            if (!shuttingDown_.load()) {
                const std::string detail = e.what();
                juce::MessageManager::callAsync([this, detail] {
                    setMessage(v1::Key::Unknown, StatusBadge::Error, detail, core::ErrorCode::InputInvalid);
                    updateLayoutAndVisibility();
                });
            }
        }
        activeWorkers_.fetch_sub(1, std::memory_order_acq_rel);
        if (!shuttingDown_.load()) {
            juce::MessageManager::callAsync([this] {
                applyVariationUi(currentActionState());
                repaint(headerArea_);
            });
        }
    }).detach();
}

void MainComponent::requestLoadSource(const std::filesystem::path& path, core::Frame f0,
                                      core::Frame f1, bool checkRange) {
    if (checkRange) {
        int hz = 0, ch = 0;
        core::Frame tot = 0;
        std::string fmt, err;
        if (!inspectAudioMetadata(path, hz, ch, tot, fmt, err)) {
            setMessage(v1::Key::UnsupportedFormat, StatusBadge::Error, err,
                       core::ErrorCode::UnsupportedFormat);
            return;
        }
        if (f1 < 0 && tot > static_cast<core::Frame>(hz) * 600) {
            showRangeTrimOverlay(path, core::Role::Source, hz, tot);
            return;
        }
    }

    auto cancel = std::make_shared<core::CancelToken>();
    const auto mySerial = ++sourceSerial_;
    {
        std::lock_guard<std::mutex> lock(cancelMutex_);
        if (sourceCancel_) sourceCancel_->cancel();
        sourceCancel_ = cancel;
    }

    const auto sens = sensitivity_;
    const auto macros = macros_;
    const auto kSeed = kitSeed_;
    const auto kRev = kitRev_;
    const auto rSeed = rhythmSeed_;
    const auto rRev = rhythmRev_;
    const auto bars = bars_;
    const auto bpmMilli = bpmMilli_;
    const auto rId = rhythmId_;
    const auto catCopy = catalog_;
    const bool catOk = catalogLoaded_;
    const auto mode = mode_;

    sourceDrop_.setBusyText(u8(fsToUtf8(path.filename())), textFor(v1::Key::LoadingSource));
    setMessage(v1::Key::LoadingSource, StatusBadge::Working);

    runWorker(cancel, [this, path, f0, f1, mySerial, sens, macros, kSeed, kRev, rSeed, rRev,
                       bars, bpmMilli, rId, catCopy, catOk, mode](auto tok) {
        auto loaded = loadAudioFile(path, core::Role::Source, f0, f1, tok.get());
        tok->throwIfCancelled();

        auto idx = std::make_shared<analysis::SourceIndex>(
            analysis::scanSource(*loaded.reader, {12, sens}, tok.get()));
        tok->throwIfCancelled();
        if (idx->silent) throw core::EngineError(core::ErrorCode::Silent, "Source is silent");
        if (idx->candidates.empty()) throw core::EngineError(core::ErrorCode::NoCandidate, "No candidates");

        auto kit = app::buildActiveKit(*loaded.reader, *idx, macros, kSeed, kRev, nullptr, false, {}, {},
                                       tok.get());
        tok->throwIfCancelled();
        if (mySerial != sourceSerial_.load(std::memory_order_acquire)) return;

        std::shared_ptr<app::LoopRenderResult> loopRes;
        std::vector<float> peaks;
        if (mode == core::Mode::Drumulize && catOk) {
            const auto* pat = catCopy.findById(rId);
            if (!pat) pat = &catCopy.selectDeterministic(rSeed, rRev, bars);
            loopRes = std::make_shared<app::LoopRenderResult>(app::renderDrumulizeLoop(
                kit, *pat, catCopy.version(), bpmMilli, bars, rSeed, rRev, kRev, macros, tok.get()));
            if (loopRes->ok) peaks = buildWaveformPeaks(loopRes->loopPcm);
        }

        tok->throwIfCancelled();
        if (mySerial != sourceSerial_.load(std::memory_order_acquire)) return;

        bool hasTargetReady = false;
        std::uint64_t newVer = 0;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            sourceReader_ = loaded.reader;
            sourceIndex_ = idx;
            sourcePath_ = fsToUtf8(path);
            sourceDisplayName_ = loaded.displayName;
            sourceFirst_ = loaded.reader->info().firstSourceFrame;
            sourceEnd_ = loaded.reader->info().endSourceFrame;
            activeKit_ = kit;
            lastLoop_ = loopRes;
            lastResynth_.reset(); // invalidate old resynth for new source
            newVer = ++resultVersion_;
            hasTargetReady = (targetAnalysis_ != nullptr);
        }

        if (loopRes && loopRes->ok) {
            submitBufferToPlayer(loopRes->loopPcm, loopRes->sampleRate, newVer, false);
            prepareDragCacheAsync();
        }

        juce::MessageManager::callAsync([this, peaks, loopRes, catOk, hasTargetReady, mySerial] {
            if (mySerial != sourceSerial_.load(std::memory_order_acquire)) return;
            sourceDrop_.setBusyText({}, {});
            if (!peaks.empty()) waveformView_.setPeaks(peaks, false);
            if (mode_ == core::Mode::Resynth) {
                if (hasTargetReady) requestRender(false);
                else setMessage(v1::Key::NeedTarget, StatusBadge::Ready);
            } else if (loopRes && loopRes->ok) {
                setMessage(v1::Key::ReadyLoop, StatusBadge::Ready);
            } else if (!catOk) {
                setMessage(v1::Key::ReadyKit, StatusBadge::Error, {}, core::ErrorCode::CatalogMissing);
            }
            refreshLanguage();
            updateLayoutAndVisibility();
        });
    });
}

void MainComponent::requestLoadTarget(const std::filesystem::path& path, core::Frame f0,
                                      core::Frame f1, bool checkRange) {
    if (checkRange) {
        int hz = 0, ch = 0;
        core::Frame tot = 0;
        std::string fmt, err;
        if (!inspectAudioMetadata(path, hz, ch, tot, fmt, err)) {
            setMessage(v1::Key::UnsupportedFormat, StatusBadge::Error, err,
                       core::ErrorCode::UnsupportedFormat);
            return;
        }
        if (f1 < 0 && tot > static_cast<core::Frame>(hz) * 30) {
            showRangeTrimOverlay(path, core::Role::Target, hz, tot);
            return;
        }
    }

    auto cancel = std::make_shared<core::CancelToken>();
    const auto mySerial = ++targetSerial_;
    {
        std::lock_guard<std::mutex> lock(cancelMutex_);
        if (targetCancel_) targetCancel_->cancel();
        targetCancel_ = cancel;
    }

    targetDrop_.setBusyText(u8(fsToUtf8(path.filename())), textFor(v1::Key::LoadingTarget));
    setMessage(v1::Key::LoadingTarget, StatusBadge::Working);

    runWorker(cancel, [this, path, f0, f1, mySerial](auto tok) {
        auto loaded = loadAudioFile(path, core::Role::Target, f0, f1, tok.get());
        auto ta = std::make_shared<analysis::TargetAnalysis>(
            analysis::analyzeTarget(*loaded.reader, tok.get()));
        tok->throwIfCancelled();
        if (mySerial != targetSerial_.load(std::memory_order_acquire)) return;

        bool hasSrc = false;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            targetReader_ = loaded.reader;
            targetAnalysis_ = ta;
            targetPath_ = fsToUtf8(path);
            targetDisplayName_ = loaded.displayName;
            targetFirst_ = loaded.reader->info().firstSourceFrame;
            targetEnd_ = loaded.reader->info().endSourceFrame;
            lastResynth_.reset();
            hasSrc = (sourceReader_ != nullptr && sourceIndex_ != nullptr);
        }

        juce::MessageManager::callAsync([this, hasSrc, mySerial] {
            if (mySerial != targetSerial_.load(std::memory_order_acquire)) return;
            targetDrop_.setBusyText({}, {});
            refreshLanguage();
            updateLayoutAndVisibility();
            if (hasSrc && mode_ == core::Mode::Resynth) {
                requestRender(false);
            } else if (!hasSrc) {
                setMessage(v1::Key::NeedSource, StatusBadge::Ready);
            }
        });
    });
}

void MainComponent::requestRender(bool swapAtBoundary) {
    auto cancel = std::make_shared<core::CancelToken>();
    const auto mySerial = ++renderSerial_;
    {
        std::lock_guard<std::mutex> lock(cancelMutex_);
        if (renderCancel_) renderCancel_->cancel();
        renderCancel_ = cancel;
    }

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

    setMessage(v1::Key::Rendering, StatusBadge::Working);

    runWorker(cancel, [this, swapAtBoundary, mySerial, mode, macros, fid, bpmMilli, bars,
                       rSeed, rRev, kSeed, kRev, rId, catCopy, catOk](auto tok) {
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
                throw core::EngineError(core::ErrorCode::CatalogMissing, "Rhythm catalog missing");
            }
            const auto* pat = catCopy.findById(rId);
            if (!pat) pat = &catCopy.selectDeterministic(rSeed, rRev, bars);
            std::vector<std::string> forcedIds;
            for (const auto& sl : prevKit.slots) forcedIds.push_back(sl.candidateId);
            auto kit = app::buildActiveKit(*sr, *si, macros, kSeed, kRev, &prevKit, true, {},
                                           forcedIds, tok.get());
            auto lp = std::make_shared<app::LoopRenderResult>(app::renderDrumulizeLoop(
                kit, *pat, catCopy.version(), bpmMilli, bars, rSeed, rRev, kRev, macros, tok.get()));
            tok->throwIfCancelled();
            if (mySerial != renderSerial_.load(std::memory_order_acquire) || mode_ != mode) return;

            std::uint64_t ver = 0;
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                activeKit_ = kit;
                lastLoop_ = lp;
                ver = ++resultVersion_;
            }
            if (lp->ok) {
                submitBufferToPlayer(lp->loopPcm, lp->sampleRate, ver, swapAtBoundary);
                auto peaks = buildWaveformPeaks(lp->loopPcm);
                prepareDragCacheAsync();
                juce::MessageManager::callAsync([this, peaks, mySerial] {
                    if (mySerial != renderSerial_.load(std::memory_order_acquire)) return;
                    waveformView_.setPeaks(peaks, false);
                    setMessage(v1::Key::ReadyLoop, StatusBadge::Ready);
                    refreshLanguage();
                    updateLayoutAndVisibility();
                });
            }
        } else {
            if (!ta) {
                juce::MessageManager::callAsync([this] {
                    setMessage(v1::Key::NeedTarget, StatusBadge::Ready);
                    updateLayoutAndVisibility();
                });
                return;
            }
            const int fs = sr->info().engineHz;
            std::vector<rendering::SourceMaterial> pool;
            for (const auto& c : si->candidates) {
                tok->throwIfCancelled();
                const auto win = analysis::gatherWindow(
                    *sr, si->probes[static_cast<std::size_t>(c.binIndex)], c.attack);
                auto parts = core::ref::split(win.pcm, fs);
                auto shot = std::make_shared<const rendering::PreparedShot>(
                    rendering::prepareShot(c.id, sr->info().contentFingerprint, c.attack, win,
                                           parts, fs, macros, c.timbre));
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
            auto rs = std::make_shared<rendering::ResynthResult>(
                rendering::renderResynth(*ta, pool, fs, fid, macros, tok.get()));
            tok->throwIfCancelled();
            if (mySerial != renderSerial_.load(std::memory_order_acquire) || mode_ != mode) return;

            if (!rs->ok || rs->status != core::ErrorCode::Ok) {
                throw core::EngineError(rs->status, rs->reason);
            }
            std::uint64_t ver = 0;
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                lastResynth_ = rs;
                lastResynthHz_ = fs;
                ver = ++resultVersion_;
            }
            submitBufferToPlayer(rs->pcm, fs, ver, swapAtBoundary);
            auto peaks = buildWaveformPeaks(rs->pcm);
            prepareDragCacheAsync();
            juce::MessageManager::callAsync([this, peaks, mySerial] {
                if (mySerial != renderSerial_.load(std::memory_order_acquire)) return;
                waveformView_.setPeaks(peaks, true);
                setMessage(v1::Key::ReadyResynth, StatusBadge::Ready);
                refreshLanguage();
                updateLayoutAndVisibility();
            });
        }
    });
}

void MainComponent::requestVariation(bool newRhythm, bool newKit, int singleSlot) {
    if (!sourceReader_ || !sourceIndex_) return;
    const bool doRhythm = newRhythm && !rhythmLocked_ && catalogLoaded_;
    const bool doKit = newKit && !kitLocked_;
    const bool doSlot = (singleSlot >= 0) && !kitLocked_ && !slotLocks_[static_cast<std::size_t>(singleSlot)];
    if (!doRhythm && !doKit && !doSlot) {
        setMessage(v1::Key::NoAlternative, StatusBadge::Error, {}, core::ErrorCode::NoAlternative);
        return;
    }

    auto undoSnap = captureUndo();
    auto cancel = std::make_shared<core::CancelToken>();
    const auto mySerial = ++renderSerial_;
    {
        std::lock_guard<std::mutex> lock(cancelMutex_);
        if (renderCancel_) renderCancel_->cancel();
        renderCancel_ = cancel;
    }

    const auto prevRhythmId = rhythmId_;
    const auto rSeed = rhythmSeed_;
    const auto nextRRev = doRhythm ? (rhythmRev_ + 1) : rhythmRev_;
    const auto kSeed = kitSeed_;
    const auto nextKRev = (doKit || doSlot) ? (kitRev_ + 1) : kitRev_;
    const auto bars = bars_;
    const auto bpmMilli = bpmMilli_;
    const auto macros = macros_;
    const auto slotLocks = slotLocks_;
    const auto catCopy = catalog_;

    setMessage(v1::Key::Rendering, StatusBadge::Working);

    // Move heavy buildActiveKit / replaceSingleKitSlot off UI thread (START_HERE.md 5.2)!
    runWorker(cancel, [this, undoSnap, mySerial, doRhythm, doKit, doSlot, singleSlot, prevRhythmId,
                       rSeed, nextRRev, kSeed, nextKRev, bars, bpmMilli, macros, slotLocks,
                       catCopy](auto tok) {
        std::shared_ptr<io::SourceReader> sr;
        std::shared_ptr<analysis::SourceIndex> si;
        app::ActiveKit prevKit;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            sr = sourceReader_;
            si = sourceIndex_;
            prevKit = activeKit_;
        }
        if (!sr || !si) return;

        std::string nextRhythmId = prevRhythmId;
        if (doRhythm) {
            const auto* prevPat = catCopy.findById(prevRhythmId);
            const std::string prevHash = prevPat ? prevPat->timingHash : "";
            const auto& nextPat = catCopy.selectDeterministic(rSeed, nextRRev, bars, prevHash);
            if (nextPat.timingHash == prevHash && !doKit && !doSlot) {
                throw core::EngineError(core::ErrorCode::NoAlternative, "No alternative rhythm pattern");
            }
            nextRhythmId = nextPat.id;
        }

        app::ActiveKit nextKit = prevKit;
        if (doSlot) {
            core::ErrorCode code = core::ErrorCode::Ok;
            std::string reason;
            if (!app::replaceSingleKitSlot(*sr, *si, macros, kSeed, nextKRev,
                                           static_cast<rhythm::SlotRole>(singleSlot), nextKit,
                                           code, reason)) {
                throw core::EngineError(code, reason);
            }
        } else if (doKit) {
            nextKit = app::buildActiveKit(*sr, *si, macros, kSeed, nextKRev, &prevKit, false,
                                          slotLocks, {}, tok.get());
        }

        const auto* pat = catCopy.findById(nextRhythmId);
        if (!pat) throw core::EngineError(core::ErrorCode::CatalogInvalid, "Pattern missing");
        auto lp = std::make_shared<app::LoopRenderResult>(app::renderDrumulizeLoop(
            nextKit, *pat, catCopy.version(), bpmMilli, bars, rSeed, nextRRev, nextKRev, macros,
            tok.get()));
        tok->throwIfCancelled();
        if (mySerial != renderSerial_.load(std::memory_order_acquire)) return;

        std::uint64_t ver = 0;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            activeKit_ = nextKit;
            lastLoop_ = lp;
            ver = ++resultVersion_;
        }
        submitBufferToPlayer(lp->loopPcm, lp->sampleRate, ver, true);
        auto peaks = buildWaveformPeaks(lp->loopPcm);
        prepareDragCacheAsync();

        juce::MessageManager::callAsync([this, undoSnap, nextRhythmId, nextRRev, nextKRev, peaks,
                                         mySerial] {
            if (mySerial != renderSerial_.load(std::memory_order_acquire)) return;
            pushUndo(undoSnap);
            rhythmId_ = nextRhythmId;
            rhythmRev_ = nextRRev;
            kitRev_ = nextKRev;
            waveformView_.setPeaks(peaks, false);
            setMessage(v1::Key::ReadyLoop, StatusBadge::Ready);
            refreshLanguage();
            updateLayoutAndVisibility();
        });
    });
}

void MainComponent::prepareDragCacheAsync() {
    const auto fmt = exportFormat_;
    const auto mode = mode_;
    std::shared_ptr<app::LoopRenderResult> lp;
    std::shared_ptr<rendering::ResynthResult> rs;
    app::ActiveKit kit;
    std::uint64_t ver = 0;
    int rHz = 48000;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        lp = lastLoop_;
        rs = lastResynth_;
        kit = activeKit_;
        ver = resultVersion_;
        rHz = lastResynthHz_;
    }

    auto dir = tempDragDir_ / ("v" + std::to_string(ver));
    std::thread([this, dir, fmt, mode, lp, rs, kit, ver, rHz] {
        try {
            std::filesystem::create_directories(dir);
            std::string loopPath;
            std::array<std::string, app::kKitSlotCount> slotPaths{};
            if (mode == core::Mode::Drumulize && lp && lp->ok) {
                const auto w = io::writeWavAtomic(dir / "drumulizer_loop.wav", lp->loopPcm,
                                                  lp->sampleRate, fmt, false);
                loopPath = fsToUtf8(w.finalPath);
            } else if (mode == core::Mode::Resynth && rs && rs->ok) {
                const auto w = io::writeWavAtomic(dir / "drumulizer_resynth.wav", rs->pcm, rHz, fmt, false);
                loopPath = fsToUtf8(w.finalPath);
            }
            for (int i = 0; i < app::kKitSlotCount; ++i) {
                const auto& sl = kit.slots[static_cast<std::size_t>(i)];
                if (sl.filled && sl.shot && !sl.shot->pcm.empty()) {
                    const auto fname = app::sanitizeWindowsFileName(
                        std::string(rhythm::slotRoleName(sl.role)) + "_" + sl.candidateId) + ".wav";
                    const auto w = io::writeWavAtomic(dir / fname, sl.shot->pcm,
                                                      sl.shot->sampleRate, fmt, false);
                    slotPaths[static_cast<std::size_t>(i)] = fsToUtf8(w.finalPath);
                }
            }
            if (!shuttingDown_.load()) {
                std::lock_guard<std::mutex> lock(stateMutex_);
                if (ver == resultVersion_) {
                    cachedDragLoopPath_ = loopPath;
                    cachedDragSlotPaths_ = slotPaths;
                    cachedDragVersion_ = ver;
                }
                juce::MessageManager::callAsync([this] {
                    waveformView_.setDragEnabled(hasReadyResult() && !cachedDragLoopPath_.empty());
                    refreshLanguage();
                });
            }
        } catch (...) {}
    }).detach();
}

juce::File MainComponent::getPreparedDragFile(int slotIdx) {
    std::lock_guard<std::mutex> lock(stateMutex_);
    if (slotIdx < 0) {
        return cachedDragLoopPath_.empty() ? juce::File{} : fromFsPath(utf8ToFs(cachedDragLoopPath_));
    }
    const auto& s = cachedDragSlotPaths_[static_cast<std::size_t>(slotIdx)];
    return s.empty() ? juce::File{} : fromFsPath(utf8ToFs(s));
}

void MainComponent::exportBundleAsync(app::BundleExportOptions opts) {
    const auto snapVer = resultVersion_;
    std::shared_ptr<app::LoopRenderResult> lp;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        lp = lastLoop_;
    }
    if (mode_ != core::Mode::Drumulize || !lp || !lp->ok) return;

    fileChooser_ = std::make_unique<juce::FileChooser>(
        textFor(v1::Key::ExportFolder), fromFsPath(lastExportDir_));
    fileChooser_->launchAsync(
        juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
        [this, opts, lp, snapVer](const juce::FileChooser& fc) {
            const auto dir = fc.getResult();
            if (!dir.isDirectory()) return;
            if (snapVer != resultVersion_) {
                setMessage(v1::Key::StaleResult, StatusBadge::Error);
                return;
            }
            lastExportDir_ = toFsPath(dir);
            const auto outBase = lastExportDir_ / "Drumulizer_Export";
            const auto macros = macros_;
            setMessage(v1::Key::Exporting, StatusBadge::Working);
            auto cancel = std::make_shared<core::CancelToken>();
            runWorker(cancel, [this, outBase, lp, macros, opts](auto) {
                const auto res = app::exportLoopBundle(outBase, *lp, macros, opts);
                if (!res.ok) throw core::EngineError(core::ErrorCode::ExportIo, res.errorMessage);
                juce::MessageManager::callAsync([this] {
                    setMessage(v1::Key::Saved, StatusBadge::Ready);
                });
            });
        });
}

void MainComponent::exportResynthAsync(io::WavFormat fmt) {
    const auto snapVer = resultVersion_;
    std::shared_ptr<rendering::ResynthResult> rs;
    int rHz = 48000;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        rs = lastResynth_;
        rHz = lastResynthHz_;
    }
    if (mode_ != core::Mode::Resynth || !rs || !rs->ok || rs->status != core::ErrorCode::Ok) return;

    fileChooser_ = std::make_unique<juce::FileChooser>(
        textFor(v1::Key::ExportFolder), fromFsPath(lastExportDir_));
    fileChooser_->launchAsync(
        juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
        [this, fmt, rs, rHz, snapVer](const juce::FileChooser& fc) {
            const auto dir = fc.getResult();
            if (!dir.isDirectory()) return;
            if (snapVer != resultVersion_) {
                setMessage(v1::Key::StaleResult, StatusBadge::Error);
                return;
            }
            lastExportDir_ = toFsPath(dir);
            const auto outPath = lastExportDir_ / "drumulizer_resynth.wav";
            setMessage(v1::Key::Exporting, StatusBadge::Working);
            auto cancel = std::make_shared<core::CancelToken>();
            runWorker(cancel, [this, outPath, rs, rHz, fmt](auto) {
                io::writeWavAtomic(outPath, rs->pcm, rHz, fmt, true);
                juce::MessageManager::callAsync([this] {
                    setMessage(v1::Key::Saved, StatusBadge::Ready);
                });
            });
        });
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
    refreshLanguage();
    updateLayoutAndVisibility();
    requestRender(true);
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
    juce::ScopedValueSetter<bool> guard(suppressCallbacks_, true);
    bpmSlider_.setValue(bpmMilli_ / 1000.0, juce::dontSendNotification);
    barsCombo_.setSelectedId(bars_, juce::dontSendNotification);
    identityKnob_.setValue(macros_.identity * 100.0, juce::dontSendNotification);
    fidelityKnob_.setValue(fidelity_ * 100.0, juce::dontSendNotification);
    detailsContent_.seedEdit.setText(std::to_string(rhythmSeed_), false);
    detailsContent_.charSld.setValue(macros_.character * 100.0, juce::dontSendNotification);
    detailsContent_.punchSld.setValue(macros_.punch * 100.0, juce::dontSendNotification);
    detailsContent_.decaySld.setValue(macros_.decay * 100.0, juce::dontSendNotification);
    detailsContent_.dirtSld.setValue(macros_.dirt * 100.0, juce::dontSendNotification);
    detailsContent_.sensSld.setValue(sensitivity_, juce::dontSendNotification);
    detailsContent_.materialPad.setXY(macros_.materialX, macros_.materialY);
}

void MainComponent::togglePlayPause() {
    if (!hasReadyResult()) return;
    player_.setPlaying(!player_.isPlaying());
    playBtn_.setButtonText(textFor(player_.isPlaying() ? v1::Key::Pause : v1::Key::Play));
}

void MainComponent::previewRawAudio(bool isSource) {
    std::shared_ptr<io::SourceReader> r;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        r = isSource ? sourceReader_ : targetReader_;
    }
    if (!r) return;
    const auto& inf = r->info();
    const core::Frame take = std::min<core::Frame>(inf.engineFrames,
                                                   static_cast<core::Frame>(inf.engineHz) * 4);
    drum::Channels buf(static_cast<std::size_t>(inf.channels),
                       drum::Signal(static_cast<std::size_t>(take), 0.0));
    r->read(0, take, buf, 0);
    std::vector<float> l(static_cast<std::size_t>(take)), rCh(static_cast<std::size_t>(take));
    for (core::Frame i = 0; i < take; ++i) {
        l[static_cast<std::size_t>(i)] = static_cast<float>(buf[0][static_cast<std::size_t>(i)]);
        rCh[static_cast<std::size_t>(i)] = static_cast<float>(
            (buf.size() > 1) ? buf[1][static_cast<std::size_t>(i)] : buf[0][static_cast<std::size_t>(i)]);
    }
    player_.triggerPreview(l.data(), rCh.data(), static_cast<std::size_t>(take));
}

void MainComponent::previewKitSlot(int slotIdx) {
    std::shared_ptr<const rendering::PreparedShot> shot;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        shot = activeKit_.slots[static_cast<std::size_t>(slotIdx)].shot;
    }
    if (!shot || shot->pcm.empty() || shot->pcm[0].empty()) return;
    const std::size_t n = shot->pcm[0].size();
    std::vector<float> l(n), r(n);
    for (std::size_t i = 0; i < n; ++i) {
        l[i] = static_cast<float>(shot->pcm[0][i]);
        r[i] = static_cast<float>((shot->pcm.size() > 1) ? shot->pcm[1][i] : shot->pcm[0][i]);
    }
    player_.triggerPreview(l.data(), r.data(), n);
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

void MainComponent::saveSessionDialog() {
    fileChooser_ = std::make_unique<juce::FileChooser>(
        textFor(v1::Key::SaveSession), juce::File{}, "*.json");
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
                s.exportFormat = (exportFormat_ == io::WavFormat::Pcm24) ? "pcm24" : "float32";
                {
                    std::lock_guard<std::mutex> lock(stateMutex_);
                    s.sourcePath = sourcePath_;
                    s.targetPath = targetPath_;
                    s.sourceFirstFrame = sourceFirst_;
                    s.sourceEndFrame = sourceEnd_;
                    s.targetFirstFrame = targetFirst_;
                    s.targetEndFrame = targetEnd_;
                    if (sourceReader_) s.sourceFingerprint = sourceReader_->info().contentFingerprint;
                    if (targetReader_) s.targetFingerprint = targetReader_->info().contentFingerprint;
                    for (int i = 0; i < app::kKitSlotCount; ++i) {
                        s.kitCandidateIds[static_cast<std::size_t>(i)] =
                            activeKit_.slots[static_cast<std::size_t>(i)].candidateId;
                    }
                }
                app::saveSessionJson(toFsPath(f), s);
                setMessage(v1::Key::Saved, StatusBadge::Ready);
            } catch (const std::exception& e) {
                setMessage(v1::Key::SessionError, StatusBadge::Error, e.what(), core::ErrorCode::ExportIo);
            }
        });
}

void MainComponent::openSessionDialog() {
    fileChooser_ = std::make_unique<juce::FileChooser>(
        textFor(v1::Key::OpenSession), juce::File{}, "*.json");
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
                exportFormat_ = (s.exportFormat == "pcm24") ? io::WavFormat::Pcm24 : io::WavFormat::Float32;
                syncControlsFromState();
                setMessage(v1::Key::Restoring, StatusBadge::Working);
                refreshLanguage();
                updateLayoutAndVisibility();
                // Role-separated loaders: neither cancels the other! (START_HERE.md 5.1)
                if (!s.targetPath.empty()) {
                    requestLoadTarget(utf8ToFs(s.targetPath), s.targetFirstFrame, s.targetEndFrame, false);
                }
                if (!s.sourcePath.empty()) {
                    requestLoadSource(utf8ToFs(s.sourcePath), s.sourceFirstFrame, s.sourceEndFrame, false);
                }
            } catch (const std::exception& e) {
                setMessage(v1::Key::SessionError, StatusBadge::Error, e.what(), core::ErrorCode::InputInvalid);
            }
        });
}

void MainComponent::audioDeviceAboutToStart(juce::AudioIODevice* device) {
    if (device) currentDeviceRate_ = static_cast<int>(device->getCurrentSampleRate());
}

void MainComponent::audioDeviceStopped() {}

void MainComponent::audioDeviceIOCallbackWithContext(const float* const*, int,
                                                     float* const* outputChannelData,
                                                     int numOutputChannels, int numSamples,
                                                     const juce::AudioIODeviceCallbackContext&) {
    if (numOutputChannels <= 0 || numSamples <= 0 || !outputChannelData[0]) return;
    float* outL = outputChannelData[0];
    float* outR = (numOutputChannels >= 2 && outputChannelData[1]) ? outputChannelData[1] : outL;
    player_.processBlock(outL, outR, static_cast<std::size_t>(numSamples));
    for (int ch = 2; ch < numOutputChannels; ++ch) {
        if (outputChannelData[ch]) std::fill_n(outputChannelData[ch], numSamples, 0.0f);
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

void MainComponent::fileDragMove(const juce::StringArray&, int x, int y) {
    const auto drop = v1::route(mode_ == core::Mode::Resynth,
                                sourceArea_.contains(x, y), targetArea_.contains(x, y));
    sourceDrop_.setDragHover(drop == v1::Drop::Source);
    sourceRow_.setDragHover(drop == v1::Drop::Source);
    targetDrop_.setDragHover(drop == v1::Drop::Target);
    targetRow_.setDragHover(drop == v1::Drop::Target);
}

void MainComponent::fileDragExit(const juce::StringArray&) {
    sourceDrop_.setDragHover(false);
    sourceRow_.setDragHover(false);
    targetDrop_.setDragHover(false);
    targetRow_.setDragHover(false);
}

void MainComponent::filesDropped(const juce::StringArray& files, int x, int y) {
    fileDragExit(files);
    if (files.size() != 1) {
        setMessage(v1::Key::SingleOnly, StatusBadge::Error);
        return;
    }
    const juce::File f(files[0]);
    const auto ext = f.getFileExtension().toLowerCase();
    if (ext == ".json") {
        if (mode_ == core::Mode::Drumulize) {
            try {
                catalog_.addUserPatternFromFile(toFsPath(f));
                catalogLoaded_ = true;
                setMessage(v1::Key::Imported, StatusBadge::Ready);
                applyVariationUi(currentActionState());
            } catch (const std::exception& e) {
                setMessage(v1::Key::CatalogInvalid, StatusBadge::Error, e.what(),
                           core::ErrorCode::CatalogInvalid);
            }
        } else {
            setMessage(v1::Key::WrongDrop, StatusBadge::Error);
        }
        return;
    }
    // Exact geometry routing via shared cached rectangles (START_HERE.md 5.1)!
    const auto drop = v1::route(mode_ == core::Mode::Resynth,
                                sourceArea_.contains(x, y), targetArea_.contains(x, y));
    switch (drop) {
    case v1::Drop::Source: requestLoadSource(toFsPath(f)); break;
    case v1::Drop::Target: requestLoadTarget(toFsPath(f)); break;
    case v1::Drop::Reject: setMessage(v1::Key::WrongDrop, StatusBadge::Error); break;
    }
}

void MainComponent::timerCallback() {
    player_.reclaim();

    // V16: only update time/playhead when state actually changes (zero idle full-window repaints!)
    const std::size_t cur = player_.playheadFrame();
    std::size_t tot = player_.totalFrames();
    int dispRate = std::max(1, currentDeviceRate_);
    if (tot == 0 && hasReadyResult()) {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (mode_ == core::Mode::Drumulize && lastLoop_ && lastLoop_->ok) {
            tot = static_cast<std::size_t>(lastLoop_->outputFrames);
            dispRate = std::max(1, lastLoop_->sampleRate);
        } else if (mode_ == core::Mode::Resynth && lastResynth_ && lastResynth_->ok &&
                   !lastResynth_->pcm.empty()) {
            tot = lastResynth_->pcm[0].size();
            dispRate = std::max(1, lastResynthHz_);
        }
    }
    const bool playing = player_.isPlaying();
    if (cur != lastTimerFrame_ || tot != lastTimerTotal_ || playing != lastTimerPlaying_) {
        lastTimerFrame_ = cur;
        lastTimerTotal_ = tot;
        lastTimerPlaying_ = playing;
        const double sr = static_cast<double>(dispRate);
        if (timeReadout_.isVisible()) {
            timeReadout_.setText(formatTimeMs(static_cast<double>(cur) / sr) + " / " +
                                     formatTimeMs(static_cast<double>(tot) / sr),
                                 juce::dontSendNotification);
        }
        if (waveformView_.isVisible()) {
            waveformView_.setProgress(tot > 0 ? static_cast<double>(cur) / static_cast<double>(tot) : 0.0);
        }
        playBtn_.setButtonText(textFor(playing ? v1::Key::Pause : v1::Key::Play));
    }

    // Real-window self-capture mode (strictly for automated QA screenshot verification)
    if (captureScheduled_ && !isBusy()) {
        if (--captureCountdown_ <= 0) {
            captureScheduled_ = false;
            const auto img = createComponentSnapshot(getLocalBounds(), true, 1.0f);
            juce::File outF(launchOpts_.capturePngPath);
            outF.getParentDirectory().createDirectory();
            outF.deleteFile();
            juce::FileOutputStream fos(outF);
            if (fos.openedOk()) {
                juce::PNGImageFormat png;
                png.writeImageToStream(img, fos);
            }
            juce::JUCEApplication::getInstance()->systemRequestedQuit();
        }
    }
}

bool MainComponent::keyPressed(const juce::KeyPress& key, juce::Component* orig) {
    // Esc closes overlay or Details drawer and restores focus (START_HERE.md 2.3)
    if (key == juce::KeyPress::escapeKey) {
        if (overlayKind_ != OverlayKind::None) { closeOverlay(); return true; }
        if (detailsOpen_) {
            detailsOpen_ = false;
            updateLayoutAndVisibility();
            if (detailsOpener_) detailsOpener_->grabKeyboardFocus();
            return true;
        }
        return false;
    }

    // Yield Space / Ctrl+Z to TextEditor while typing (START_HERE.md 5.3)
    if (dynamic_cast<juce::TextEditor*>(orig) != nullptr) return false;

    if (key == juce::KeyPress::spaceKey) {
        togglePlayPause();
        return true;
    }
    if (key.getModifiers().isCommandDown() && key.getKeyCode() == 'Z') {
        if (key.getModifiers().isShiftDown()) performRedo();
        else performUndo();
        return true;
    }
    return false;
}

} // namespace d2::ui
