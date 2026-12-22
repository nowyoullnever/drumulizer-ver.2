#include "MainComponent.hpp"

#include <algorithm>
#include <cctype>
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

std::string macroSignature(core::Mode m, int bpmMilli, int bars, const rendering::MacroSettings& mc,
                           double fid, double var, rendering::VariationVersion varVer,
                           const rendering::ImprintSettings& imp, rhythm::SequenceVersion seqVer,
                           std::uint64_t rSeed, std::uint64_t kSeed, const std::string& rId) {
    std::ostringstream oss;
    oss << std::hexfloat << static_cast<int>(m) << '|' << bpmMilli << '|' << bars << '|' << mc.identity
        << '|' << mc.character << '|' << mc.punch << '|' << mc.decay << '|' << mc.dirt << '|'
        << mc.materialX << '|' << mc.materialY << '|' << fid << '|' << var << '|'
        << static_cast<int>(varVer) << '|' << static_cast<int>(imp.version) << '|' << imp.amount
        << '|' << static_cast<int>(seqVer) << '|' << rSeed << '|' << kSeed << '|' << rId;
    return oss.str();
}

std::vector<std::filesystem::path> scanFolderAudio(const std::filesystem::path& root,
                                                   bool includeSubdirs,
                                                   std::size_t maxCount = 4000) {
    std::vector<std::filesystem::path> out;
    std::error_code ec;
    if (!std::filesystem::is_directory(root, ec)) return out;

    auto accept = [&](const std::filesystem::directory_entry& e) {
        std::error_code dec;
        if (!e.is_regular_file(dec)) return;
        const auto ext = e.path().extension().u8string();
        std::string extUtf8(reinterpret_cast<const char*>(ext.data()), ext.size());
        if (stable::isSupportedAudioExtension(extUtf8)) {
            out.push_back(e.path());
        }
    };

    if (!includeSubdirs) {
        for (const auto& entry : std::filesystem::directory_iterator(
                 root, std::filesystem::directory_options::skip_permission_denied, ec)) {
            if (out.size() >= maxCount) break;
            accept(entry);
        }
    } else {
        // Explicit bounded recursion without following symlink loops!
        std::filesystem::recursive_directory_iterator it(
            root, std::filesystem::directory_options::skip_permission_denied, ec);
        std::filesystem::recursive_directory_iterator end;
        for (; it != end; it.increment(ec)) {
            if (ec) { ec.clear(); continue; }
            if (it.depth() > 6 || out.size() >= maxCount) {
                it.disable_recursion_pending();
                if (out.size() >= maxCount) break;
                continue;
            }
            accept(*it);
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

std::string keyPressToString(const juce::KeyPress& k) {
    const auto mods = k.getModifiers();
    const bool ctrl = mods.isCtrlDown() || mods.isCommandDown();
    const bool shift = mods.isShiftDown();
    const bool alt = mods.isAltDown();
    const int code = k.getKeyCode();

    // Never treat AltGr (Ctrl+Alt on Windows European/KR layouts) as Ctrl+Alt shortcut during typing.
    std::string out;
    if (ctrl) out += "Ctrl+";
    if (alt) out += "Alt+";
    if (shift) out += "Shift+";

    if (code == juce::KeyPress::spaceKey) out += "Space";
    else if (code == juce::KeyPress::escapeKey) out += "Esc";
    else if (code == juce::KeyPress::F1Key) out += "F1";
    else if (code == juce::KeyPress::F2Key) out += "F2";
    else if (code == juce::KeyPress::F3Key) out += "F3";
    else if (code == juce::KeyPress::F4Key) out += "F4";
    else if (code == juce::KeyPress::F5Key) out += "F5";
    else if (code == juce::KeyPress::F6Key) out += "F6";
    else if (code == juce::KeyPress::F7Key) out += "F7";
    else if (code == juce::KeyPress::F8Key) out += "F8";
    else if (code == juce::KeyPress::F9Key) out += "F9";
    else if (code == juce::KeyPress::F10Key) out += "F10";
    else if (code == juce::KeyPress::F11Key) out += "F11";
    else if (code == juce::KeyPress::F12Key) out += "F12";
    else if (code >= 'a' && code <= 'z') out.push_back(static_cast<char>(code - 'a' + 'A'));
    else if (code >= 'A' && code <= 'Z') out.push_back(static_cast<char>(code));
    else if (code >= '0' && code <= '9') out.push_back(static_cast<char>(code));
    else if (code == '!' && shift) return ctrl ? "Ctrl+Shift+1" : (alt ? "Alt+Shift+1" : "Shift+1");
    else if (code == '@' && shift) return ctrl ? "Ctrl+Shift+2" : (alt ? "Alt+Shift+2" : "Shift+2");
    else if (code == '#' && shift) return ctrl ? "Ctrl+Shift+3" : (alt ? "Alt+Shift+3" : "Shift+3");
    else if (code == '$' && shift) return ctrl ? "Ctrl+Shift+4" : (alt ? "Alt+Shift+4" : "Shift+4");
    else {
        const auto desc = k.getTextDescription().toUpperCase().toStdString();
        if (desc.empty()) return {};
        return desc;
    }
    return out;
}

std::string cmdIdToKey(stable::CommandId id) {
    return "cmd_" + std::to_string(static_cast<int>(id));
}

bool isToggleOrActionCommand(stable::CommandId id) {
    return id != stable::CommandId::Count;
}

} // namespace

// ---------------- DetailsContent ----------------
void MainComponent::DetailsContent::paint(juce::Graphics& g) {
    g.fillAll(col::paperLight());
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
    placeRow(imprintLbl, imprintSld);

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

    // Per-instance unique temp drag cache directory (never collides across multiple app instances!)
    const auto instId = juce::Uuid().toString().substring(0, 12);
    tempDragDir_ = toFsPath(juce::File::getSpecialLocation(juce::File::tempDirectory)
                                .getChildFile("drumulizer_v2_drag_" + instId));
    std::error_code ec;
    std::filesystem::create_directories(tempDragDir_, ec);
    lastExportDir_ = toFsPath(juce::File::getSpecialLocation(juce::File::userDesktopDirectory));

    // Create managed workers (1 input, 1 replaceable render, 1 aux) — zero detached threads!
    inputWorker_ = std::make_unique<ManagedWorker>(false);
    renderWorker_ = std::make_unique<ManagedWorker>(true);
    auxWorker_ = std::make_unique<ManagedWorker>(false);

    // Load saved locale, shortcuts, recent files, swap mode BEFORE UI messages.
    loadPreferences(opts.langOverride);

    if (opts.modeOverride.equalsIgnoreCase("resynth")) mode_ = core::Mode::Resynth;
    else mode_ = core::Mode::Drumulize;

    setupControls();
    setupOverlayControls();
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

    if (opts.simulateErrorCode.equalsIgnoreCase("catalog")) {
        catalogLoaded_ = false;
        setMessage(v1::Key::CatalogMissing, StatusBadge::Error, "Catalog file missing (QA check)",
                   core::ErrorCode::CatalogMissing);
    }
    if (opts.initialTarget.isNotEmpty()) {
        requestLoadTarget(toFsPath(juce::File(opts.initialTarget)), 0, -1, false, false);
    }
    if (opts.initialSource.isNotEmpty()) {
        requestLoadSource(toFsPath(juce::File(opts.initialSource)), 0, -1, false, false);
    }
    if (opts.openDetails) {
        detailsOpen_ = true;
        updateLayoutAndVisibility();
    }
    if (opts.openShortcuts) {
        openOverlay(OverlayKind::Shortcuts);
    } else if (opts.openAudioModal) {
        openOverlay(OverlayKind::AudioOutput);
    }
    if (opts.capturePngPath.isNotEmpty()) {
        captureScheduled_ = true;
        captureCountdown_ = 14;
    }
}

MainComponent::~MainComponent() {
    // Fixed deterministic shutdown order (P0 §2.3):
    // 1. Mark shutting down & stop UI timer / keyboard listener
    shuttingDown_.store(true, std::memory_order_release);
    stopTimer();
    removeKeyListener(this);
    juce::PopupMenu::dismissAllActiveMenus();

    // 2. Remove audio callback & close device BEFORE stopping workers/freeing buffers
    deviceManager_.removeAudioCallback(this);
    deviceManager_.closeAudioDevice();

    // 3. Cancel every active token
    {
        std::lock_guard<std::mutex> lock(cancelMutex_);
        if (sourceCancel_) sourceCancel_->cancel();
        if (targetCancel_) targetCancel_->cancel();
        if (renderCancel_) renderCancel_->cancel();
        if (dragCancel_) dragCancel_->cancel();
        if (exportCancel_) exportCancel_->cancel();
        if (rangeCancel_) rangeCancel_->cancel();
    }

    // 4. Join all managed worker threads cleanly (NO detach, NO 3s sleep!)
    inputWorker_.reset();
    renderWorker_.reset();
    auxWorker_.reset();
    fileChooser_.reset();

    // 5. Clean up only our own instance's temporary drag cache directory
    std::error_code ec;
    if (!tempDragDir_.empty()) std::filesystem::remove_all(tempDragDir_, ec);

    // 6. Detach LookAndFeel before child destruction
    setLookAndFeel(nullptr);
}

bool MainComponent::requestClose() {
    if (!dirty_) return true;
    juce::Component::SafePointer<MainComponent> safe(this);
    promptUnsavedAction([safe] {
        if (!safe) return;
        safe->dirty_ = false;
        juce::JUCEApplication::getInstance()->systemRequestedQuit();
    });
    return false;
}

juce::String MainComponent::textFor(v1::Key key) const {
    return u8(v1::tr(locale_, key));
}

juce::String MainComponent::paramLabel(stable::EditParam p) const {
    using K = v1::Key;
    switch (p) {
    case stable::EditParam::Identity: return textFor(K::Identity);
    case stable::EditParam::Fidelity: return textFor(K::Fidelity);
    case stable::EditParam::Variety: return textFor(K::Variety);
    case stable::EditParam::Imprint: return textFor(K::Imprint);
    case stable::EditParam::Character: return textFor(K::Character);
    case stable::EditParam::Punch: return textFor(K::Punch);
    case stable::EditParam::Decay: return textFor(K::Decay);
    case stable::EditParam::Dirt: return textFor(K::Dirt);
    case stable::EditParam::Material: return textFor(K::Material);
    case stable::EditParam::Bpm: return textFor(K::Bpm);
    case stable::EditParam::Bars: return textFor(K::Bars);
    case stable::EditParam::Seed: return textFor(K::Seed);
    case stable::EditParam::Sensitivity: return textFor(K::Sensitivity);
    case stable::EditParam::Rhythm: return textFor(K::Rhythm);
    case stable::EditParam::Kit: return textFor(K::Kit);
    case stable::EditParam::Slot0: return textFor(K::Kick);
    case stable::EditParam::Slot1: return textFor(K::Snare);
    case stable::EditParam::Slot2: return textFor(K::Hat);
    case stable::EditParam::Slot3: return textFor(K::Texture);
    case stable::EditParam::Restore: return textFor(K::Undo);
    default: return textFor(K::Sound);
    }
}

juce::String MainComponent::commandLabel(stable::CommandId id) const {
    using C = stable::CommandId;
    using K = v1::Key;
    switch (id) {
    case C::PlayPause: return textFor(K::Play) + " / " + textFor(K::Pause);
    case C::PlayFromStart: return textFor(K::PlayFromStart);
    case C::CloseOrCancel: return textFor(K::Close) + " / " + textFor(K::Cancel);
    case C::OpenSource: return textFor(K::OpenSource);
    case C::OpenTarget: return textFor(K::OpenTarget);
    case C::OpenSession: return textFor(K::OpenSession);
    case C::SaveSession: return textFor(K::SaveSession);
    case C::SaveSessionAs: return textFor(K::SaveSessionAs);
    case C::Export: return textFor(K::Export);
    case C::Undo: return textFor(K::Undo);
    case C::Redo: return textFor(K::Redo);
    case C::Vary: return textFor(K::NewLoop);
    case C::NewRhythm: return textFor(K::NewRhythm);
    case C::NewKit: return textFor(K::NewKit);
    case C::PreviewPad1: return textFor(K::Kick) + " " + textFor(K::Listen);
    case C::PreviewPad2: return textFor(K::Snare) + " " + textFor(K::Listen);
    case C::PreviewPad3: return textFor(K::Hat) + " " + textFor(K::Listen);
    case C::PreviewPad4: return textFor(K::Texture) + " " + textFor(K::Listen);
    case C::ReplacePad1: return textFor(K::Kick) + " " + textFor(K::Replace);
    case C::ReplacePad2: return textFor(K::Snare) + " " + textFor(K::Replace);
    case C::ReplacePad3: return textFor(K::Hat) + " " + textFor(K::Replace);
    case C::ReplacePad4: return textFor(K::Texture) + " " + textFor(K::Replace);
    case C::ToggleLockPad1: return textFor(K::Kick) + " " + textFor(K::Lock);
    case C::ToggleLockPad2: return textFor(K::Snare) + " " + textFor(K::Lock);
    case C::ToggleLockPad3: return textFor(K::Hat) + " " + textFor(K::Lock);
    case C::ToggleLockPad4: return textFor(K::Texture) + " " + textFor(K::Lock);
    case C::ToggleLoop: return textFor(K::Loop);
    case C::ToggleDetails: return textFor(K::Detail);
    case C::RecallA: return textFor(K::CompareA);
    case C::RecallB: return textFor(K::CompareB);
    case C::StoreA: return textFor(K::StoreA);
    case C::StoreB: return textFor(K::StoreB);
    case C::ShortcutsHelp: return textFor(K::Shortcuts);
    default: return {};
    }
}

juce::String MainComponent::commandScope(stable::CommandId id) const {
    using C = stable::CommandId;
    using K = v1::Key;
    switch (id) {
    case C::CloseOrCancel: return textFor(K::ScopeGlobal);
    case C::OpenTarget: return textFor(K::ScopeResynth);
    case C::Vary:
    case C::NewRhythm:
    case C::NewKit:
    case C::PreviewPad1: case C::PreviewPad2: case C::PreviewPad3: case C::PreviewPad4:
    case C::ReplacePad1: case C::ReplacePad2: case C::ReplacePad3: case C::ReplacePad4:
    case C::ToggleLockPad1: case C::ToggleLockPad2: case C::ToggleLockPad3: case C::ToggleLockPad4:
        return textFor(K::ScopeDrum);
    default: return textFor(K::ScopeBoth);
    }
}

void MainComponent::loadPreferences(const juce::String& langOverride) {
    std::string savedLocale;
    const auto pf = prefsFile();
    if (pf.existsAsFile()) {
        juce::StringArray lines;
        pf.readLines(lines);
        for (const auto& line : lines) {
            if (line.startsWith("drumulizer.preference.locale=")) {
                savedLocale = line.fromFirstOccurrenceOf("=", false, false).trim().toLowerCase().toStdString();
            } else if (line.startsWith("drumulizer.preference.swap=")) {
                const auto v = line.fromFirstOccurrenceOf("=", false, false).trim().toLowerCase();
                swapMode_ = (v == "loopend") ? stable::SwapMode::LoopEnd : stable::SwapMode::Immediate;
            } else if (line.startsWith("drumulizer.shortcut.")) {
                const auto rest = line.fromFirstOccurrenceOf("drumulizer.shortcut.", false, false);
                const auto k = rest.upToFirstOccurrenceOf("=", false, false).trim();
                const auto v = rest.fromFirstOccurrenceOf("=", false, false).trim();
                if (k.startsWith("cmd_")) {
                    const int idx = k.substring(4).getIntValue();
                    if (idx >= 0 && idx < static_cast<int>(stable::CommandId::Count)) {
                        shortcuts_.setRaw(static_cast<stable::CommandId>(idx), v.toStdString());
                    }
                }
            } else if (line.startsWith("drumulizer.recent=")) {
                const auto parts = juce::StringArray::fromTokens(
                    line.fromFirstOccurrenceOf("=", false, false), "\t", "");
                if (parts.size() >= 4) {
                    stable::RecentFileEntry e;
                    e.role = (parts[0] == "target") ? core::Role::Target : core::Role::Source;
                    e.firstFrame = parts[1].getLargeIntValue();
                    e.endFrame = parts[2].getLargeIntValue();
                    e.pathUtf8 = parts[3].toStdString();
                    if (!e.pathUtf8.empty()) recentFiles_.push(e);
                }
            }
        }
    }
    if (langOverride.isNotEmpty()) savedLocale = langOverride.toLowerCase().toStdString();
    const auto sysLower = juce::SystemStats::getDisplayLanguage().toLowerCase().toStdString();
    locale_ = v1::resolve(savedLocale, sysLower);
}

void MainComponent::savePreferences() {
    const auto pf = prefsFile();
    pf.getParentDirectory().createDirectory();
    juce::String out;
    out << "drumulizer.preference.locale=" << (locale_ == v1::Locale::En ? "en\n" : "ko\n");
    out << "drumulizer.preference.swap=" << (swapMode_ == stable::SwapMode::LoopEnd ? "loopend\n" : "immediate\n");
    for (const auto& b : shortcuts_.all()) {
        if (b.keyText != b.defaultKeyText) {
            out << "drumulizer.shortcut." << cmdIdToKey(b.id) << "=" << b.keyText << "\n";
        }
    }
    // Save recent files in oldest->newest order so load restores exact order
    const auto& rf = recentFiles_.items();
    for (auto it = rf.rbegin(); it != rf.rend(); ++it) {
        out << "drumulizer.recent=" << (it->role == core::Role::Target ? "target" : "source")
            << "\t" << it->firstFrame << "\t" << it->endFrame << "\t" << u8(it->pathUtf8) << "\n";
    }
    pf.replaceWithText(out, false, false, "\n");
}

void MainComponent::setLocale(v1::Locale lang, bool persist) {
    if (locale_ == lang) return;
    juce::PopupMenu::dismissAllActiveMenus();
    locale_ = lang;
    if (persist) savePreferences();
    // Zero reanalysis, zero Undo entry, zero device restart!
    refreshLanguage();
    if (overlayKind_ == OverlayKind::Shortcuts) rebuildShortcutsList();
}

void MainComponent::setMessage(v1::Key key, StatusBadge badge, const std::string& techDetail,
                               core::ErrorCode code) {
    statusKey_ = key;
    badge_ = badge;
    lastErrorCode_ = code;
    lastTechDetail_ = techDetail;
    hasCustomStatus_ = false;
    hasActiveError_ = (badge == StatusBadge::Error);
    statusLineLbl_.setText(textFor(key), juce::dontSendNotification);
    statusLineLbl_.setColour(juce::Label::textColourId,
                             badge == StatusBadge::Error ? col::danger() : col::ink());

    const bool showAction = (badge == StatusBadge::Error) &&
                            (!techDetail.empty() || code == core::ErrorCode::DeviceLost);
    statusDetailBtn_.setVisible(showAction);
    statusDetailBtn_.setButtonText(
        textFor(code == core::ErrorCode::DeviceLost ? v1::Key::AudioOutput : v1::Key::DetailsError));
    cancelWorkBtn_.setVisible(isBusy() && !showAction);
    applyNowBtn_.setVisible(player_.hasPendingBoundarySwap());
    resized();
    repaint(headerArea_);
}

void MainComponent::setStatusRaw(const juce::String& line, StatusBadge badge, bool preserveError) {
    if (preserveError && hasActiveError_ && badge != StatusBadge::Error) return;
    badge_ = badge;
    hasCustomStatus_ = true;
    if (badge == StatusBadge::Error) hasActiveError_ = true;
    statusLineLbl_.setText(line, juce::dontSendNotification);
    statusLineLbl_.setColour(juce::Label::textColourId,
                             badge == StatusBadge::Error ? col::danger() : col::ink());
    statusDetailBtn_.setVisible(badge == StatusBadge::Error && !lastTechDetail_.empty());
    cancelWorkBtn_.setVisible(isBusy() && badge == StatusBadge::Working);
    applyNowBtn_.setVisible(player_.hasPendingBoundarySwap());
    resized();
    repaint(headerArea_);
}

void MainComponent::updateBusyStatusText() {
    if (!isBusy()) return;
    const auto elapsedSec = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - workStartTime_).count();
    juce::String msg;
    if (sourceInFlight_.load(std::memory_order_acquire) > 0) {
        msg = textFor(v1::Key::LoadingSource);
    } else if (targetInFlight_.load(std::memory_order_acquire) > 0) {
        msg = textFor(v1::Key::LoadingTarget);
    } else {
        const auto& items = pendingChanges_.items();
        if (items.size() == 1) {
            msg = textFor(v1::Key::ApplyingOne).replace("{a}", paramLabel(items[0]));
        } else if (items.size() == 2) {
            msg = textFor(v1::Key::ApplyingTwo)
                      .replace("{a}", paramLabel(items[0]))
                      .replace("{b}", paramLabel(items[1]));
        } else if (items.size() >= 3) {
            msg = textFor(v1::Key::ApplyingMany)
                      .replace("{a}", paramLabel(items[0]))
                      .replace("{b}", paramLabel(items[1]))
                      .replace("{n}", juce::String(static_cast<int>(items.size() - 2)));
        } else {
            msg = textFor(v1::Key::Rendering);
        }
    }
    if (elapsedSec >= 0.5) {
        msg = textFor(v1::Key::WorkingStage)
                  .replace("{a}", msg)
                  .replace("{t}", juce::String(elapsedSec, 1));
    }
    setStatusRaw(msg, StatusBadge::Working, false);
    if (waveformView_.isVisible() && !hasReadyResult()) {
        waveformView_.setProcessingMessage(msg);
    }
}

bool MainComponent::hasReadyResult() const {
    if (mode_ == core::Mode::Drumulize) {
        return lastLoop_ != nullptr && lastLoop_->ok && !lastLoop_->loopPcm.empty();
    }
    return lastResynth_ != nullptr && lastResynth_->ok &&
           lastResynth_->status == core::ErrorCode::Ok && !lastResynth_->pcm.empty();
}

stable::Token MainComponent::currentToken() const {
    stable::Token t;
    t.session = sessionEpoch_;
    t.stamp.mode = mode_;
    t.stamp.source = sourceRev_;
    t.stamp.target = targetRev_;
    t.stamp.kit = kitVersion_;
    t.stamp.rhythm = rhythmVersion_;
    t.stamp.controls = controlsVersion_;
    t.stamp.format = 0; // format is intentionally NOT part of acoustic render identity!
    t.stamp.serial = renderSerialCounter_;
    return t;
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

void MainComponent::markDirty() { dirty_ = true; }

void MainComponent::clearTransportForMissingModeInput() {
    player_.clearLoop();
    handoff_.resetForDeviceEpoch();
    retryDelivery_.reset();
    waveformView_.setPeaks({}, mode_ == core::Mode::Resynth);
    waveformView_.setDragEnabled(false);
    waveformView_.setPendingBadge({});
    applyNowBtn_.setVisible(false);
    lastTimerFrame_ = std::numeric_limits<std::size_t>::max();
    lastTimerTotal_ = std::numeric_limits<std::size_t>::max();
}

void MainComponent::onMacroGestureStart(stable::EditParam p) {
    if (suppressCallbacks_) return;
    if (!gestureActive_) {
        gestureActive_ = true;
        gestureParam_ = p;
        gestureUndoSnap_ = captureUndo();
        gestureChanged_ = false;
        previewPending_ = false;
        previewRenderedSameAsEnd_ = false;
        lastPreviewTime_ = std::chrono::steady_clock::now() - std::chrono::milliseconds(100);
    }
}

void MainComponent::onMacroGestureValue(stable::EditParam p, bool valueChanged) {
    if (suppressCallbacks_ || !valueChanged) return;
    if (!gestureActive_) {
        onMacroGestureStart(p);
    }
    gestureChanged_ = true;
    previewRenderedSameAsEnd_ = false;
    pendingChanges_.add(p);
    const auto now = std::chrono::steady_clock::now();
    const auto sinceMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - lastPreviewTime_).count();
    if (sinceMs >= 75) {
        lastPreviewTime_ = now;
        previewPending_ = false;
        requestRender(true, false, p);
    } else {
        previewPending_ = true;
    }
}

void MainComponent::onMacroGestureEnd(stable::EditParam p) {
    if (suppressCallbacks_) return;
    const bool changed = gestureChanged_;
    const auto undoSnap = gestureUndoSnap_;
    gestureActive_ = false;
    gestureChanged_ = false;
    previewPending_ = false;
    gestureParam_ = stable::EditParam::None;
    if (!changed) return;

    // Push exactly ONE Undo entry per completed gesture!
    pushUndo(undoSnap);
    markDirty();

    // Avoid duplicate re-render if preview already rendered the exact same final signature.
    const auto curSig = macroSignature(mode_, bpmMilli_, bars_, macros_, fidelity_, variety_,
                                       variationVersion_, imprint_, sequenceVersion_,
                                       rhythmSeed_, kitSeed_, rhythmId_);
    if (previewRenderedSameAsEnd_ && curSig == lastPreviewSignature_) {
        pendingChanges_.clear();
        recordCurrentResultInHistory();
        prepareDragCacheAsync();
        return;
    }
    requestRender(false, false, p);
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

    addChildComponent(cancelWorkBtn_);
    cancelWorkBtn_.onClick = [this] { cancelLatestActiveWork(); };

    addChildComponent(applyNowBtn_);
    applyNowBtn_.onClick = [this] {
        player_.applyPendingNow();
        applyNowBtn_.setVisible(false);
        waveformView_.setPendingBadge({});
        resized();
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
        ++controlsVersion_;
        refreshLanguage();
        updateLayoutAndVisibility();
        if (sourceReader_ && sourceIndex_ && lastLoop_ && lastLoop_->ok) {
            committedToken_ = currentToken();
            waveformView_.setPeaks(buildWaveformPeaks(lastLoop_->loopPcm), false);
            waveformView_.setProcessingMessage({});
            queueBufferSubmission(lastLoop_->loopPcm, lastLoop_->sampleRate, committedToken_, false);
            prepareDragCacheAsync();
            setMessage(v1::Key::ReadyLoop, StatusBadge::Ready);
        } else if (sourceReader_ && sourceIndex_) {
            clearTransportForMissingModeInput();
            requestRender(false, false);
        } else {
            clearTransportForMissingModeInput();
            setMessage(v1::Key::NeedSource, StatusBadge::Ready);
        }
    };

    modeResynthBtn_.getProperties().set(props::role, "tab");
    addAndMakeVisible(modeResynthBtn_);
    modeResynthBtn_.onClick = [this] {
        if (mode_ == core::Mode::Resynth) return;
        mode_ = core::Mode::Resynth;
        ++controlsVersion_;
        refreshLanguage();
        updateLayoutAndVisibility();
        if (sourceReader_ && targetAnalysis_ && lastResynth_ && lastResynth_->ok &&
            lastResynth_->status == core::ErrorCode::Ok) {
            committedToken_ = currentToken();
            waveformView_.setPeaks(buildWaveformPeaks(lastResynth_->pcm), true);
            waveformView_.setProcessingMessage({});
            queueBufferSubmission(lastResynth_->pcm, lastResynthHz_, committedToken_, false);
            prepareDragCacheAsync();
            setMessage(v1::Key::ReadyResynth, StatusBadge::Ready);
        } else if (sourceReader_ && targetAnalysis_) {
            clearTransportForMissingModeInput();
            waveformView_.setProcessingMessage(textFor(v1::Key::Rendering));
            requestRender(false, false);
        } else {
            // Immediately stop previous Drumulize audio & clear drag handle (P0 QA-04)!
            clearTransportForMissingModeInput();
            if (!sourceReader_) setMessage(v1::Key::NeedSource, StatusBadge::Ready);
            else setMessage(v1::Key::NeedTarget, StatusBadge::Ready);
        }
    };

    addAndMakeVisible(exportBtn_);
    exportBtn_.onClick = [this] { showExportMenu(); };

    // Drop surfaces & slim rows
    addAndMakeVisible(sourceDrop_);
    sourceDrop_.onClick = [this] { executeCommand(stable::CommandId::OpenSource); };

    addAndMakeVisible(targetDrop_);
    targetDrop_.onClick = [this] { executeCommand(stable::CommandId::OpenTarget); };

    addChildComponent(sourceRow_);
    sourceRow_.onReplace = [this] { executeCommand(stable::CommandId::OpenSource); };
    sourceRow_.onPreview = [this] { previewRawAudio(true); };
    sourceRow_.onMoreMenu = [this] { showInputRowMenu(true); };

    addChildComponent(targetRow_);
    targetRow_.onReplace = [this] { executeCommand(stable::CommandId::OpenTarget); };
    targetRow_.onPreview = [this] { previewRawAudio(false); };
    targetRow_.onMoreMenu = [this] { showInputRowMenu(false); };

    // Waveform view
    addChildComponent(waveformView_);
    waveformView_.dragFileProvider = [this] { return getPreparedDragFile(-1); };

    // Transport bar
    addChildComponent(playBtn_);
    playBtn_.onClick = [this] { togglePlayPause(); };
    addChildComponent(stopBtn_);
    stopBtn_.onClick = [this] { stopTransport(); };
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
        // Immediate gain only — zero reanalysis, zero render, zero Undo!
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
    varyBtn_.onClick = [this] { executeCommand(stable::CommandId::Vary); };
    varyMenuBtn_.onClick = [this] { showVariationMenu(); };
    addChildComponent(varyMenuBtn_);

    auto wireContinuousSlider = [&](juce::Slider& s, stable::EditParam ep,
                                    std::function<bool(double)> applyVal) {
        s.onDragStart = [this, ep] { onMacroGestureStart(ep); };
        s.onValueChange = [this, ep, applyVal, &s] {
            if (suppressCallbacks_) return;
            const bool changed = applyVal(s.getValue());
            if (!changed) return;
            // Handle non-drag changes (wheel, keyboard arrows, numeric Enter, double-click) too!
            if (s.isMouseButtonDown()) {
                onMacroGestureValue(ep, true);
            } else {
                onMacroGestureStart(ep);
                gestureChanged_ = true;
                pendingChanges_.add(ep);
                onMacroGestureEnd(ep);
            }
        };
        s.onDragEnd = [this, ep] { onMacroGestureEnd(ep); };
    };

    bpmLbl_.setFont(look_.font(15.0f));
    addChildComponent(bpmLbl_);
    bpmSlider_.setRange(60.0, 240.0, 0.1);
    bpmSlider_.setValue(120.0, juce::dontSendNotification);
    bpmSlider_.setDoubleClickReturnValue(true, 120.0);
    bpmSlider_.setSliderStyle(juce::Slider::LinearHorizontal);
    bpmSlider_.setTextBoxStyle(juce::Slider::TextBoxRight, false, 62, 28);
    wireContinuousSlider(bpmSlider_, stable::EditParam::Bpm, [this](double v) {
        const int nm = static_cast<int>(std::llround(v * 1000.0));
        if (nm == bpmMilli_) return false;
        bpmMilli_ = nm;
        return true;
    });
    addChildComponent(bpmSlider_);

    barsLbl_.setFont(look_.font(15.0f));
    addChildComponent(barsLbl_);
    barsCombo_.onChange = [this] {
        if (suppressCallbacks_ || rhythmLocked_) return;
        const int nextBars = barsCombo_.getSelectedId();
        if (nextBars <= 0 || nextBars == bars_) return;
        pushUndo(captureUndo());
        bars_ = nextBars;
        lastResolvedSequence_.reset();
        markDirty();
        pendingChanges_.add(stable::EditParam::Bars);
        if (mode_ == core::Mode::Drumulize && sourceReader_) {
            requestRender(false, swapMode_ == stable::SwapMode::LoopEnd, stable::EditParam::Bars);
        }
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
    wireContinuousSlider(identityKnob_, stable::EditParam::Identity, [this](double v) {
        const double nv = v / 100.0;
        if (std::abs(nv - macros_.identity) < 1e-6) return false;
        macros_.identity = nv;
        return true;
    });
    addChildComponent(identityKnob_);

    varietyLbl_.setFont(look_.font(14.0f));
    varietyLbl_.setJustificationType(juce::Justification::centred);
    addChildComponent(varietyLbl_);
    varietyKnob_.setRange(0.0, 100.0, 1.0);
    varietyKnob_.setValue(50.0, juce::dontSendNotification);
    varietyKnob_.setDoubleClickReturnValue(true, 50.0);
    varietyKnob_.setSliderStyle(juce::Slider::RotaryVerticalDrag);
    varietyKnob_.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 48, 18);
    wireContinuousSlider(varietyKnob_, stable::EditParam::Variety, [this](double v) {
        const double nv = std::clamp(v / 100.0, 0.0, 1.0);
        if (std::abs(nv - variety_) < 1e-6 &&
            (nv <= 0.0 || variationVersion_ != rendering::VariationVersion::OffV0)) {
            return false;
        }
        variety_ = nv;
        if (nv > 0.0 && variationVersion_ == rendering::VariationVersion::OffV0) {
            variationVersion_ = rendering::VariationVersion::TakesV2;
        }
        return true;
    });
    addChildComponent(varietyKnob_);

    fidelityLbl_.setFont(look_.font(14.0f));
    fidelityLbl_.setJustificationType(juce::Justification::centred);
    addChildComponent(fidelityLbl_);
    fidelityKnob_.setRange(0.0, 100.0, 1.0);
    fidelityKnob_.setValue(70.0, juce::dontSendNotification);
    fidelityKnob_.setDoubleClickReturnValue(true, 70.0);
    fidelityKnob_.setSliderStyle(juce::Slider::RotaryVerticalDrag);
    fidelityKnob_.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 48, 18);
    wireContinuousSlider(fidelityKnob_, stable::EditParam::Fidelity, [this](double v) {
        const double nv = v / 100.0;
        if (std::abs(nv - fidelity_) < 1e-6) return false;
        fidelity_ = nv;
        return true;
    });
    addChildComponent(fidelityKnob_);

    addChildComponent(detailsToggleBtn_);
    detailsToggleBtn_.onClick = [this] { executeCommand(stable::CommandId::ToggleDetails); };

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
            if (nextSeed == rhythmSeed_ && nextSeed == kitSeed_) return;
            pushUndo(captureUndo());
            rhythmSeed_ = nextSeed;
            kitSeed_ = nextSeed;
            markDirty();
            if (catalogLoaded_) {
                rhythmId_ = catalog_.selectDeterministic(rhythmSeed_, rhythmRev_, bars_).id;
            }
            pendingChanges_.add(stable::EditParam::Seed);
            requestRender(false, swapMode_ == stable::SwapMode::LoopEnd, stable::EditParam::Seed);
        } catch (...) {
            setMessage(v1::Key::SeedInvalid, StatusBadge::Error);
        }
    };
    detailsContent_.addAndMakeVisible(detailsContent_.seedEdit);
    detailsContent_.addAndMakeVisible(detailsContent_.importRhythmBtn);
    detailsContent_.importRhythmBtn.onClick = [this] {
        juce::Component::SafePointer<MainComponent> safe(this);
        fileChooser_ = std::make_unique<juce::FileChooser>(
            textFor(v1::Key::ImportRhythm), juce::File{}, "*.json");
        fileChooser_->launchAsync(
            juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
            [safe](const juce::FileChooser& fc) {
                if (!safe) return;
                const auto f = fc.getResult();
                if (!f.existsAsFile()) return;
                try {
                    safe->catalog_.addUserPatternFromFile(toFsPath(f));
                    safe->catalogLoaded_ = true;
                    safe->setMessage(v1::Key::Imported, StatusBadge::Ready);
                    safe->applyVariationUi(safe->currentActionState());
                } catch (const std::exception& e) {
                    safe->setMessage(v1::Key::CatalogInvalid, StatusBadge::Error,
                                     e.what(), core::ErrorCode::CatalogInvalid);
                }
            });
    };

    addDLabel(detailsContent_.soundHdr, 17.0f, col::tomato());
    auto setupDSlider = [&](juce::Label& l, juce::Slider& s, double init,
                            stable::EditParam ep, std::function<bool(double)> setter) {
        addDLabel(l, 15.0f);
        s.setRange(0.0, 100.0, 1.0);
        s.setValue(init, juce::dontSendNotification);
        s.setDoubleClickReturnValue(true, init);
        s.setSliderStyle(juce::Slider::LinearHorizontal);
        s.setTextBoxStyle(juce::Slider::TextBoxRight, false, 48, 22);
        wireContinuousSlider(s, ep, std::move(setter));
        detailsContent_.addAndMakeVisible(s);
    };
    setupDSlider(detailsContent_.charLbl, detailsContent_.charSld, 50.0, stable::EditParam::Character,
                 [this](double v) {
                     const double nv = v / 100.0;
                     if (std::abs(nv - macros_.character) < 1e-6) return false;
                     macros_.character = nv;
                     return true;
                 });
    setupDSlider(detailsContent_.punchLbl, detailsContent_.punchSld, 60.0, stable::EditParam::Punch,
                 [this](double v) {
                     const double nv = v / 100.0;
                     if (std::abs(nv - macros_.punch) < 1e-6) return false;
                     macros_.punch = nv;
                     return true;
                 });
    setupDSlider(detailsContent_.decayLbl, detailsContent_.decaySld, 40.0, stable::EditParam::Decay,
                 [this](double v) {
                     const double nv = v / 100.0;
                     if (std::abs(nv - macros_.decay) < 1e-6) return false;
                     macros_.decay = nv;
                     return true;
                 });
    setupDSlider(detailsContent_.dirtLbl, detailsContent_.dirtSld, 0.0, stable::EditParam::Dirt,
                 [this](double v) {
                     const double nv = v / 100.0;
                     if (std::abs(nv - macros_.dirt) < 1e-6) return false;
                     macros_.dirt = nv;
                     return true;
                 });
    setupDSlider(detailsContent_.imprintLbl, detailsContent_.imprintSld, 35.0,
                 stable::EditParam::Imprint, [this](double v) {
                     const double nv = std::clamp(v / 100.0, 0.0, 1.0);
                     if (std::abs(nv - imprint_.amount) < 1e-6 &&
                         (nv <= 0.0 || imprint_.version != rendering::ImprintVersion::OffV0)) {
                         return false;
                     }
                     imprint_.amount = nv;
                     if (nv > 0.0 && imprint_.version == rendering::ImprintVersion::OffV0) {
                         imprint_.version = rendering::ImprintVersion::ImprintV2;
                     }
                     return true;
                 });

    addDLabel(detailsContent_.matLbl, 15.0f);
    detailsContent_.addAndMakeVisible(detailsContent_.materialPad);
    detailsContent_.materialPad.onGestureStart = [this] { onMacroGestureStart(stable::EditParam::Material); };
    detailsContent_.materialPad.onChange = [this](double x, double y, bool commit) {
        const bool diff = std::abs(macros_.materialX - x) > 1e-4 || std::abs(macros_.materialY - y) > 1e-4;
        if (diff) {
            macros_.materialX = x;
            macros_.materialY = y;
        }
        const auto param = stable::EditParam::Material;
        if (!commit) {
            onMacroGestureValue(param, diff);
            return;
        }
        // Keyboard and double-click send a single final event without a drag.
        if (diff) {
            gestureChanged_ = true;
            previewRenderedSameAsEnd_ = false;
            pendingChanges_.add(param);
        }
        onMacroGestureEnd(param);
    };

    // Sensitivity re-selects from cached BaseSourceScan without re-opening or re-scanning file (SOUND-P1 §6.1)!
    addDLabel(detailsContent_.sensLbl, 15.0f);
    detailsContent_.sensSld.setRange(0.0, 100.0, 1.0);
    detailsContent_.sensSld.setValue(50.0, juce::dontSendNotification);
    detailsContent_.sensSld.setDoubleClickReturnValue(true, 50.0);
    detailsContent_.sensSld.setSliderStyle(juce::Slider::LinearHorizontal);
    detailsContent_.sensSld.setTextBoxStyle(juce::Slider::TextBoxRight, false, 48, 22);
    detailsContent_.sensSld.onDragStart = [this] { onMacroGestureStart(stable::EditParam::Sensitivity); };
    detailsContent_.sensSld.onValueChange = [this] {
        if (suppressCallbacks_) return;
        const double nv = detailsContent_.sensSld.getValue();
        if (std::abs(nv - sensitivity_) < 1e-6) return;
        if (detailsContent_.sensSld.isMouseButtonDown()) {
            sensitivity_ = nv;
            gestureChanged_ = true;
        } else {
            // Keyboard arrows, wheel, direct numeric Enter, double-click all follow the same path!
            pushUndo(captureUndo());
            sensitivity_ = nv;
            markDirty();
            requestReselectSensitivity();
        }
    };
    detailsContent_.sensSld.onDragEnd = [this] {
        if (!gestureChanged_) { gestureActive_ = false; return; }
        gestureActive_ = false;
        gestureChanged_ = false;
        pushUndo(gestureUndoSnap_);
        markDirty();
        requestReselectSensitivity();
    };
    detailsContent_.addAndMakeVisible(detailsContent_.sensSld);
    addDLabel(detailsContent_.sensHintLbl, 14.0f, col::inkSoft());
    detailsContent_.sensHintLbl.setJustificationType(juce::Justification::topLeft);
}

void MainComponent::setupOverlayControls() {
    // Dedicated top-layer OverlayHost (ALWAYS last z-order, independent of body empty state!)
    addChildComponent(overlayHost_);
    overlayHost_.onBackgroundClick = [this] {
        if (overlayKind_ != OverlayKind::UnsavedConfirm && !rebindingCmd_) closeOverlay();
    };
    overlayHost_.onLayoutCard = [this](juce::Rectangle<int> card) {
        if (overlayKind_ == OverlayKind::None || card.isEmpty()) return;
        const int cw = card.getWidth();
        overlayTitleLbl_.setBounds(card.getX() + 14, card.getY() + 8, cw - 110, 28);
        overlayCloseBtn_.setBounds(card.getRight() - 88, card.getY() + 7, 74, 28);
        auto inner = card.withTrimmedTop(50).reduced(16, 10);

        if (overlayKind_ == OverlayKind::AudioOutput) {
            deviceCombo_.setBounds(inner.removeFromTop(38));
            inner.removeFromTop(12);
            auto srRow = inner.removeFromTop(34);
            swapModeLbl_.setBounds(srRow.removeFromLeft(110));
            swapModeCombo_.setBounds(srRow);
            inner.removeFromTop(16);
            overlayActionBtn_.setBounds(inner.removeFromTop(38).withWidth(170));
        } else if (overlayKind_ == OverlayKind::About || overlayKind_ == OverlayKind::ErrorDetails) {
            overlayText_.setBounds(inner);
        } else if (overlayKind_ == OverlayKind::RangeTrim) {
            rangeHintLbl_.setBounds(inner.removeFromTop(24));
            inner.removeFromTop(6);
            rangeCanvas_.setBounds(inner.removeFromTop(std::max(100, inner.getHeight() - 122)));
            inner.removeFromTop(8);
            auto r1 = inner.removeFromTop(32);
            rangeStartLbl_.setBounds(r1.removeFromLeft(46));
            rangeStartEdit_.setBounds(r1.removeFromLeft(96));
            r1.removeFromLeft(12);
            rangeEndLbl_.setBounds(r1.removeFromLeft(46));
            rangeEndEdit_.setBounds(r1.removeFromLeft(96));
            r1.removeFromLeft(12);
            rangeLenLbl_.setBounds(r1);
            inner.removeFromTop(10);
            auto r2 = inner.removeFromTop(36);
            rangePreviewBtn_.setBounds(r2.removeFromLeft(156));
            overlayActionBtn_.setBounds(r2.removeFromRight(130));
        } else if (overlayKind_ == OverlayKind::Shortcuts) {
            auto bot = inner.removeFromBottom(38);
            overlayActionBtn_.setBounds(bot.removeFromRight(150));
            rangeHintLbl_.setBounds(bot);
            inner.removeFromBottom(8);
            shortcutsViewport_.setBounds(inner);
            shortcutsListComp_.setSize(std::max(200, inner.getWidth() - 18),
                                       std::max(100, static_cast<int>(shortcutRowLabels_.size()) * 32 + 8));
            int ry = 4;
            for (std::size_t i = 0; i < shortcutRowLabels_.size(); ++i) {
                const int rw = shortcutsListComp_.getWidth();
                shortcutRowLabels_[i]->setBounds(6, ry, rw - 154, 26);
                shortcutRebindBtns_[i]->setBounds(rw - 144, ry, 136, 26);
                ry += 32;
            }
        } else if (overlayKind_ == OverlayKind::FolderPicker) {
            folderHintLbl_.setBounds(inner.removeFromTop(24));
            inner.removeFromTop(6);
            auto topRow = inner.removeFromTop(32);
            folderSearchEdit_.setBounds(topRow.removeFromLeft(std::max(140, topRow.getWidth() - 165)));
            topRow.removeFromLeft(8);
            folderSubdirToggle_.setBounds(topRow);
            inner.removeFromTop(8);
            folderListCombo_.setBounds(inner.removeFromTop(34));
            inner.removeFromTop(10);
            auto nav = inner.removeFromTop(36);
            folderPrevBtn_.setBounds(nav.removeFromLeft(82));
            nav.removeFromLeft(6);
            folderNextBtn_.setBounds(nav.removeFromLeft(82));
            nav.removeFromLeft(10);
            folderPreviewBtn_.setBounds(nav.removeFromLeft(126));
            overlayActionBtn_.setBounds(nav.removeFromRight(146));
        } else if (overlayKind_ == OverlayKind::UnsavedConfirm) {
            overlayText_.setBounds(inner.removeFromTop(std::max(60, inner.getHeight() - 50)));
            inner.removeFromTop(10);
            auto btns = inner.removeFromTop(38);
            overlayActionBtn_.setBounds(btns.removeFromLeft(130));
            btns.removeFromLeft(10);
            overlayAltBtn_.setBounds(btns.removeFromLeft(130));
        }
    };

    overlayTitleLbl_.setFont(look_.font(20.0f));
    overlayHost_.addChildComponent(overlayTitleLbl_);
    overlayHost_.addChildComponent(overlayCloseBtn_);
    overlayCloseBtn_.onClick = [this] { closeOverlay(); };

    overlayActionBtn_.getProperties().set(props::role, "primary");
    overlayHost_.addChildComponent(overlayActionBtn_);
    overlayHost_.addChildComponent(overlayAltBtn_);

    overlayHost_.addChildComponent(deviceCombo_);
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
            hasActiveError_ = false;
            rescheduleDeviceResample();
            setMessage(hasReadyResult()
                           ? (mode_ == core::Mode::Resynth ? v1::Key::ReadyResynth : v1::Key::ReadyLoop)
                           : v1::Key::NeedSource,
                       StatusBadge::Ready);
        }
    };

    swapModeLbl_.setFont(look_.font(15.0f));
    overlayHost_.addChildComponent(swapModeLbl_);
    overlayHost_.addChildComponent(swapModeCombo_);
    swapModeCombo_.onChange = [this] {
        if (suppressCallbacks_) return;
        const int id = swapModeCombo_.getSelectedId();
        swapMode_ = (id == 2) ? stable::SwapMode::LoopEnd : stable::SwapMode::Immediate;
        savePreferences();
        if (swapMode_ == stable::SwapMode::Immediate && player_.hasPendingBoundarySwap()) {
            player_.applyPendingNow();
        }
    };

    overlayText_.setMultiLine(true);
    overlayText_.setReadOnly(true);
    overlayText_.setScrollbarsShown(true);
    overlayText_.setFont(look_.font(15.0f));
    overlayHost_.addChildComponent(overlayText_);

    // Range editor controls
    overlayHost_.addChildComponent(rangeCanvas_);
    rangeCanvas_.onRangeChanged = [this](std::int64_t f0, std::int64_t f1) {
        pendingRangeFirst_ = f0;
        pendingRangeEnd_ = f1;
        const double sr = static_cast<double>(std::max(1, pendingRangeHz_));
        juce::ScopedValueSetter<bool> guard(suppressCallbacks_, true);
        rangeStartEdit_.setText(juce::String(static_cast<double>(f0) / sr, 3), false);
        rangeEndEdit_.setText(juce::String(static_cast<double>(f1) / sr, 3), false);
        rangeLenLbl_.setText(textFor(v1::Key::RangeLength) + ": " +
                                 juce::String(static_cast<double>(f1 - f0) / sr, 2) + "s",
                             juce::dontSendNotification);
    };

    rangeStartLbl_.setFont(look_.font(14.0f));
    rangeEndLbl_.setFont(look_.font(14.0f));
    rangeLenLbl_.setFont(look_.font(14.0f));
    rangeHintLbl_.setFont(look_.font(14.0f));
    rangeHintLbl_.setColour(juce::Label::textColourId, col::inkSoft());
    rangeStartEdit_.setFont(look_.font(14.0f));
    rangeEndEdit_.setFont(look_.font(14.0f));
    rangeStartEdit_.setInputRestrictions(14, "0123456789.");
    rangeEndEdit_.setInputRestrictions(14, "0123456789.");
    auto syncEditsToCanvas = [this] {
        if (suppressCallbacks_) return;
        const double sr = static_cast<double>(std::max(1, pendingRangeHz_));
        const core::Frame f0 = std::clamp<core::Frame>(
            static_cast<core::Frame>(std::llround(rangeStartEdit_.getText().getDoubleValue() * sr)),
            0, pendingRangeTotal_);
        const core::Frame f1 = std::clamp<core::Frame>(
            static_cast<core::Frame>(std::llround(rangeEndEdit_.getText().getDoubleValue() * sr)),
            f0, pendingRangeTotal_);
        pendingRangeFirst_ = f0;
        pendingRangeEnd_ = f1;
        rangeCanvas_.setSelection(f0, f1);
        rangeLenLbl_.setText(textFor(v1::Key::RangeLength) + ": " +
                                 juce::String(static_cast<double>(f1 - f0) / sr, 2) + "s",
                             juce::dontSendNotification);
    };
    rangeStartEdit_.onTextChange = syncEditsToCanvas;
    rangeEndEdit_.onTextChange = syncEditsToCanvas;
    rangePreviewBtn_.onClick = [this] { previewRangeSlice(); };
    overlayHost_.addChildComponent(rangeStartLbl_);
    overlayHost_.addChildComponent(rangeEndLbl_);
    overlayHost_.addChildComponent(rangeLenLbl_);
    overlayHost_.addChildComponent(rangeHintLbl_);
    overlayHost_.addChildComponent(rangeStartEdit_);
    overlayHost_.addChildComponent(rangeEndEdit_);
    overlayHost_.addChildComponent(rangePreviewBtn_);

    // Shortcuts F1 modal
    shortcutsViewport_.setViewedComponent(&shortcutsListComp_, false);
    shortcutsViewport_.setScrollBarsShown(true, false);
    overlayHost_.addChildComponent(shortcutsViewport_);

    // Folder picker modal
    folderHintLbl_.setFont(look_.font(14.0f));
    folderHintLbl_.setColour(juce::Label::textColourId, col::inkSoft());
    folderSearchEdit_.setFont(look_.font(14.0f));
    folderSearchEdit_.onTextChange = [this] { rebuildFolderPickerList(); };
    folderSubdirToggle_.onClick = [this] {
        if (!folderRootDir_.empty()) {
            folderAllFiles_ = scanFolderAudio(folderRootDir_, folderSubdirToggle_.getToggleState());
            rebuildFolderPickerList();
        }
    };
    folderPrevBtn_.onClick = [this] {
        const int cur = folderListCombo_.getSelectedItemIndex();
        if (cur > 0) folderListCombo_.setSelectedItemIndex(cur - 1, juce::dontSendNotification);
    };
    folderNextBtn_.onClick = [this] {
        const int cur = folderListCombo_.getSelectedItemIndex();
        if (cur >= 0 && cur + 1 < folderListCombo_.getNumItems()) {
            folderListCombo_.setSelectedItemIndex(cur + 1, juce::dontSendNotification);
        }
    };
    folderPreviewBtn_.onClick = [this] {
        const int idx = folderListCombo_.getSelectedItemIndex();
        if (idx < 0 || static_cast<std::size_t>(idx) >= folderFilteredFiles_.size()) return;
        const auto p = folderFilteredFiles_[static_cast<std::size_t>(idx)];
        const int devHz = std::max(8000, currentDeviceRate_.load(std::memory_order_acquire));
        juce::Component::SafePointer<MainComponent> safe(this);
        auxWorker_->post([safe, p, devHz] {
            int sHz = 48000;
            auto slice = readPreviewSlice(p, 0, 48000 * 4, sHz, nullptr);
            if (slice.empty()) return;
            auto conv = std::make_shared<stable::DeviceStereoBuffer>(
                stable::resampleStereoForDevice(slice, sHz, devHz, device::LoopPlaybackEngine::kMaxPreviewFrames));
            juce::MessageManager::callAsync([safe, conv] {
                if (!safe || conv->left.empty()) return;
                safe->player_.triggerPreview(conv->left.data(), conv->right.data(), conv->left.size());
            });
        });
    };
    overlayHost_.addChildComponent(folderHintLbl_);
    overlayHost_.addChildComponent(folderSearchEdit_);
    overlayHost_.addChildComponent(folderSubdirToggle_);
    overlayHost_.addChildComponent(folderListCombo_);
    overlayHost_.addChildComponent(folderPrevBtn_);
    overlayHost_.addChildComponent(folderNextBtn_);
    overlayHost_.addChildComponent(folderPreviewBtn_);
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
    audioDeviceDisabledByFlag_ = skipOpen;
    if (skipOpen) {
        audioDeviceOk_ = false;
        setMessage(v1::Key::NoDeviceExportOk, StatusBadge::Ready);
        return;
    }
    // Always remove before re-adding to guarantee single callback registration across reconnects!
    deviceManager_.removeAudioCallback(this);
    const auto err = deviceManager_.initialise(0, 2, nullptr, true);
    if (err.isNotEmpty()) {
        audioDeviceOk_ = false;
        setMessage(v1::Key::DeviceLost, StatusBadge::Error, err.toStdString(),
                   core::ErrorCode::DeviceLost);
    } else {
        audioDeviceOk_ = true;
        deviceManager_.addAudioCallback(this);
    }
    populateDeviceCombo();
}

void MainComponent::populateDeviceCombo() {
    juce::ScopedValueSetter<bool> guard(suppressCallbacks_, true);
    deviceCombo_.clear(juce::dontSendNotification);
    juce::String activeName;
    if (auto* dev = deviceManager_.getCurrentAudioDevice()) {
        activeName = dev->getName();
        const int sr = static_cast<int>(dev->getCurrentSampleRate());
        if (sr > 0) currentDeviceRate_.store(sr, std::memory_order_release);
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

    swapModeCombo_.clear(juce::dontSendNotification);
    swapModeCombo_.addItem(textFor(v1::Key::SwapImmediate), 1);
    swapModeCombo_.addItem(textFor(v1::Key::SwapLoopEnd), 2);
    swapModeCombo_.setSelectedId(swapMode_ == stable::SwapMode::LoopEnd ? 2 : 1,
                                 juce::dontSendNotification);
}

void MainComponent::rescheduleDeviceResample() {
    std::shared_ptr<app::LoopRenderResult> lp;
    std::shared_ptr<rendering::ResynthResult> rs;
    int rHz = 48000;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        lp = lastLoop_;
        rs = lastResynth_;
        rHz = lastResynthHz_;
    }
    const auto tok = committedToken_.stamp.serial > 0 ? committedToken_ : currentToken();
    if (mode_ == core::Mode::Drumulize && lp && lp->ok) {
        queueBufferSubmission(lp->loopPcm, lp->sampleRate, tok, false);
    } else if (mode_ == core::Mode::Resynth && rs && rs->ok && rs->status == core::ErrorCode::Ok) {
        queueBufferSubmission(rs->pcm, rHz, tok, false);
    }
}

void MainComponent::refreshLanguage() {
    juce::ScopedValueSetter<bool> guard(suppressCallbacks_, true);
    using K = v1::Key;

    langKoBtn_.setButtonText(textFor(K::Ko));
    langEnBtn_.setButtonText(textFor(K::En));
    langKoBtn_.getProperties().set(props::selected, locale_ == v1::Locale::Ko);
    langEnBtn_.getProperties().set(props::selected, locale_ == v1::Locale::En);
    menuBtn_.setButtonText(textFor(K::Menu));
    cancelWorkBtn_.setButtonText(textFor(K::Cancel));
    applyNowBtn_.setButtonText(textFor(K::ApplyNow));

    modeDrumBtn_.setButtonText(textFor(K::Drumulize));
    modeResynthBtn_.setButtonText(textFor(K::Resynth));
    modeDrumBtn_.getProperties().set(props::selected, mode_ == core::Mode::Drumulize);
    modeResynthBtn_.getProperties().set(props::selected, mode_ == core::Mode::Resynth);
    exportBtn_.setButtonText(textFor(K::Export));

    // Inputs
    sourceDrop_.setContent(textFor(K::DropSource), textFor(K::Source),
                           u8("WAV / MP3 / FLAC  \xc2\xb7  max 600s"), false);
    targetDrop_.setContent(textFor(K::DropTarget), textFor(K::Target),
                           u8("WAV / MP3 / FLAC  \xc2\xb7  max 180s (3m)"), true);
    if (!sourceDisplayName_.empty()) {
        sourceRow_.setData(textFor(K::Source), u8(sourceDisplayName_), u8(sourcePath_),
                           textFor(K::Change), textFor(K::Listen), false, textFor(K::More));
    }
    if (!targetDisplayName_.empty()) {
        targetRow_.setData(textFor(K::Target), u8(targetDisplayName_), u8(targetPath_),
                           textFor(K::Change), textFor(K::Listen), true, textFor(K::More));
    }

    // Waveform & Transport
    waveformView_.setHeaderText(textFor(K::Result), textFor(K::DragWav), textFor(K::DragHint));
    waveformView_.setPreparingWav(dragCachePreparing_, textFor(K::PreparingWav));
    playBtn_.setButtonText(textFor(player_.isPlaying() ? K::Pause : K::Play));
    stopBtn_.setButtonText(textFor(K::Stop));
    loopToggle_.setButtonText(textFor(K::Loop));
    volumeLbl_.setText(textFor(K::Volume), juce::dontSendNotification);

    // Primary row
    bpmLbl_.setText(textFor(K::Bpm), juce::dontSendNotification);
    barsLbl_.setText(textFor(K::Bars), juce::dontSendNotification);
    barsCombo_.clear(juce::dontSendNotification);
    for (int n : {1, 2, 4, 8, 16}) {
        auto lbl = textFor(n == 1 ? K::OneBar : K::BarCount);
        barsCombo_.addItem(lbl.replace("{n}", juce::String(n)), n);
    }
    barsCombo_.setSelectedId(bars_, juce::dontSendNotification);
    barsCombo_.setEnabled(!rhythmLocked_);

    identityLbl_.setText(textFor(K::Identity), juce::dontSendNotification);
    identityKnob_.setTooltip(textFor(K::IdentityHint));
    varietyLbl_.setText(textFor(K::Variety), juce::dontSendNotification);
    varietyKnob_.setTooltip(textFor(K::VarietyHint));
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
    detailsContent_.imprintLbl.setText(textFor(K::Imprint), juce::dontSendNotification);
    detailsContent_.imprintSld.setTooltip(textFor(K::ImprintHint));
    detailsContent_.matLbl.setText(textFor(K::Material), juce::dontSendNotification);
    detailsContent_.materialPad.setLabels(textFor(K::Mechanical), textFor(K::Digital),
                                          textFor(K::Degraded), textFor(K::Alien),
                                          textFor(K::Auto));
    detailsContent_.sensLbl.setText(textFor(K::Sensitivity), juce::dontSendNotification);
    detailsContent_.sensHintLbl.setText(textFor(K::RescanHint), juce::dontSendNotification);

    // Kit pads
    for (int i = 0; i < app::kKitSlotCount; ++i) {
        const auto& sl = activeKit_.slots[static_cast<std::size_t>(i)];
        const bool keyValid = cachedSlotKeys_[static_cast<std::size_t>(i)].valid() &&
                              cachedSlotKeys_[static_cast<std::size_t>(i)].result == committedToken_ &&
                              cachedSlotKeys_[static_cast<std::size_t>(i)].format ==
                                  (exportFormat_ == io::WavFormat::Pcm24 ? 1u : 0u);
        const bool dragReady = sl.filled && keyValid &&
                               !cachedDragSlotPaths_[static_cast<std::size_t>(i)].empty();
        kitPads_[static_cast<std::size_t>(i)]->setData(
            textFor(roleKey(static_cast<rhythm::SlotRole>(i))), sl.filled,
            kitLocked_ || slotLocks_[static_cast<std::size_t>(i)], dragReady, textFor(K::More),
            bodyLocks_[static_cast<std::size_t>(i)] || attackLocks_[static_cast<std::size_t>(i)]);
    }

    // Status message refresh (keep live busy message localized immediately on language switch!)
    if (isBusy()) {
        updateBusyStatusText();
    } else if (!hasCustomStatus_) {
        statusLineLbl_.setText(textFor(statusKey_), juce::dontSendNotification);
        statusDetailBtn_.setButtonText(
            textFor(lastErrorCode_ == core::ErrorCode::DeviceLost ? K::AudioOutput : K::DetailsError));
    }

    // Overlay labels
    overlayCloseBtn_.setButtonText(textFor(K::Close));
    swapModeLbl_.setText(textFor(K::SwapMode), juce::dontSendNotification);
    rangeStartLbl_.setText(textFor(K::Start), juce::dontSendNotification);
    rangeEndLbl_.setText(textFor(K::End), juce::dontSendNotification);
    rangePreviewBtn_.setButtonText(textFor(K::RangePreview));
    folderSubdirToggle_.setButtonText(textFor(K::IncludeSubfolders));
    folderPrevBtn_.setButtonText(textFor(K::Prev));
    folderNextBtn_.setButtonText(textFor(K::Next));
    folderPreviewBtn_.setButtonText(textFor(K::Listen));
    folderHintLbl_.setText(textFor(K::FolderHint), juce::dontSendNotification);
    if (overlayKind_ == OverlayKind::AudioOutput) {
        overlayTitleLbl_.setText(textFor(K::AudioOutput), juce::dontSendNotification);
        overlayActionBtn_.setButtonText(textFor(K::Reconnect));
        populateDeviceCombo();
    } else if (overlayKind_ == OverlayKind::RangeTrim) {
        overlayTitleLbl_.setText(textFor(K::EditRange), juce::dontSendNotification);
        overlayActionBtn_.setButtonText(textFor(K::Apply));
        rangeHintLbl_.setText(textFor(pendingRangeRole_ == core::Role::Source
                                          ? K::SourceRange : K::TargetRange) +
                                  "  (" + textFor(K::RangeZoomHint) + ")",
                              juce::dontSendNotification);
    } else if (overlayKind_ == OverlayKind::Shortcuts) {
        overlayTitleLbl_.setText(textFor(K::Shortcuts), juce::dontSendNotification);
        overlayActionBtn_.setButtonText(textFor(K::ShortcutReset));
    } else if (overlayKind_ == OverlayKind::FolderPicker) {
        overlayTitleLbl_.setText(textFor(K::FolderPicker), juce::dontSendNotification);
        overlayActionBtn_.setButtonText(textFor(K::SelectOne));
    }

    applyVariationUi(currentActionState());
    exportBtn_.setEnabled(mode_ == core::Mode::Resynth
                              ? v1::accepts(currentActionState(), v1::Output::Resynth)
                              : v1::accepts(currentActionState(), v1::Output::Loop));
    const bool loopDragOk = hasReadyResult() && !dragCachePreparing_ &&
                            cachedLoopKey_.valid() &&
                            cachedLoopKey_.result == committedToken_ &&
                            cachedLoopKey_.format == (exportFormat_ == io::WavFormat::Pcm24 ? 1u : 0u) &&
                            !cachedDragLoopPath_.empty();
    waveformView_.setDragEnabled(loopDragOk);
    repaint();
}

void MainComponent::updateLayoutAndVisibility() {
    const bool isResynth = (mode_ == core::Mode::Resynth);
    const bool hasSrc = (sourceReader_ != nullptr);
    const bool hasTgt = (targetReader_ != nullptr);
    const bool ready = hasReadyResult();
    // Transfer keeps waveform frame visible when BOTH inputs loaded & processing (P0 §4.1)!
    const bool showResultArea = isResynth ? (hasSrc && hasTgt) : (hasSrc && (ready || isBusy()));

    sourceDrop_.setVisible(!hasSrc);
    sourceRow_.setVisible(hasSrc);
    targetDrop_.setVisible(isResynth && !hasTgt);
    targetRow_.setVisible(isResynth && hasTgt);
    sourceRow_.setBusy(sourceInFlight_.load(std::memory_order_acquire) > 0);
    targetRow_.setBusy(targetInFlight_.load(std::memory_order_acquire) > 0);

    waveformView_.setVisible(showResultArea);
    playBtn_.setVisible(showResultArea);
    stopBtn_.setVisible(showResultArea);
    loopToggle_.setVisible(showResultArea);
    volumeLbl_.setVisible(showResultArea);
    volumeSlider_.setVisible(showResultArea);
    timeReadout_.setVisible(showResultArea);
    playBtn_.setEnabled(ready && audioDeviceOk_);
    stopBtn_.setEnabled(ready);
    if (!ready && showResultArea) {
        waveformView_.setProcessingMessage(isBusy() ? statusLineLbl_.getText() : textFor(v1::Key::Rendering));
    } else if (ready) {
        waveformView_.setProcessingMessage({});
    }

    const bool loopDragOk = ready && !dragCachePreparing_ && cachedLoopKey_.valid() &&
                            cachedLoopKey_.result == committedToken_ &&
                            cachedLoopKey_.format == (exportFormat_ == io::WavFormat::Pcm24 ? 1u : 0u) &&
                            !cachedDragLoopPath_.empty();
    waveformView_.setDragEnabled(loopDragOk);

    const bool showPrimary = showResultArea;
    bpmLbl_.setVisible(!isResynth && showPrimary);
    bpmSlider_.setVisible(!isResynth && showPrimary);
    barsLbl_.setVisible(!isResynth && showPrimary);
    barsCombo_.setVisible(!isResynth && showPrimary);
    barsCombo_.setEnabled(!rhythmLocked_);
    identityLbl_.setVisible(showPrimary);
    identityKnob_.setVisible(showPrimary);
    varietyLbl_.setVisible(showPrimary);
    varietyKnob_.setVisible(showPrimary);
    fidelityLbl_.setVisible(isResynth && showPrimary);
    fidelityKnob_.setVisible(isResynth && showPrimary);
    detailsToggleBtn_.setVisible(hasSrc);
    detailsToggleBtn_.getProperties().set(props::selected, detailsOpen_);

    applyVariationUi(currentActionState());
    exportBtn_.setEnabled(isResynth ? v1::accepts(currentActionState(), v1::Output::Resynth)
                                    : v1::accepts(currentActionState(), v1::Output::Loop));

    // Unified compact/side-drawer layout decision (no mismatch between 1080 and bodyWidth-320!)
    const bool sideDetails = detailsOpen_ && (getWidth() - 320 - 44 >= 640);
    const bool showKitPads = (!isResynth && hasSrc && (ready || activeKit_.filledCount > 0)) &&
                             !(detailsOpen_ && !sideDetails);
    for (int i = 0; i < app::kKitSlotCount; ++i) {
        kitPads_[static_cast<std::size_t>(i)]->setVisible(showKitPads);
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

    // OverlayHost visibility decoupled completely from body empty state!
    const bool hasOv = (overlayKind_ != OverlayKind::None);
    overlayHost_.setVisible(hasOv);
    if (hasOv) overlayHost_.toFront(false);

    overlayTitleLbl_.setVisible(hasOv);
    overlayCloseBtn_.setVisible(hasOv);
    overlayActionBtn_.setVisible(hasOv && overlayKind_ != OverlayKind::About &&
                                 overlayKind_ != OverlayKind::ErrorDetails);
    overlayAltBtn_.setVisible(hasOv && overlayKind_ == OverlayKind::UnsavedConfirm);
    deviceCombo_.setVisible(overlayKind_ == OverlayKind::AudioOutput);
    swapModeLbl_.setVisible(overlayKind_ == OverlayKind::AudioOutput);
    swapModeCombo_.setVisible(overlayKind_ == OverlayKind::AudioOutput);
    overlayText_.setVisible(overlayKind_ == OverlayKind::About ||
                            overlayKind_ == OverlayKind::ErrorDetails ||
                            overlayKind_ == OverlayKind::UnsavedConfirm);

    const bool isRng = (overlayKind_ == OverlayKind::RangeTrim);
    rangeCanvas_.setVisible(isRng);
    rangeStartLbl_.setVisible(isRng);
    rangeEndLbl_.setVisible(isRng);
    rangeLenLbl_.setVisible(isRng);
    rangeHintLbl_.setVisible(isRng || overlayKind_ == OverlayKind::Shortcuts);
    rangeStartEdit_.setVisible(isRng);
    rangeEndEdit_.setVisible(isRng);
    rangePreviewBtn_.setVisible(isRng);

    shortcutsViewport_.setVisible(overlayKind_ == OverlayKind::Shortcuts);

    const bool isFld = (overlayKind_ == OverlayKind::FolderPicker);
    folderHintLbl_.setVisible(isFld);
    folderSearchEdit_.setVisible(isFld);
    folderSubdirToggle_.setVisible(isFld);
    folderListCombo_.setVisible(isFld);
    folderPrevBtn_.setVisible(isFld);
    folderNextBtn_.setVisible(isFld);
    folderPreviewBtn_.setVisible(isFld);

    cancelWorkBtn_.setVisible(isBusy() && !statusDetailBtn_.isVisible());
    applyNowBtn_.setVisible(player_.hasPendingBoundarySwap());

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
               440, compact ? 32 : 40, juce::Justification::centredLeft, false);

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

    // Transport strip box
    if (playBtn_.isVisible() && !transportArea_.isEmpty()) {
        patterns::drawPanelBox(g, transportArea_.withTrimmedRight(3).withTrimmedBottom(3),
                               col::surfaceRaised(), false);
    }

    // Primary control row box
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
}

void MainComponent::resized() {
    auto area = getLocalBounds();
    const bool compact = (area.getWidth() < 1080 || area.getHeight() < 740);
    const int margin = compact ? 12 : 16;
    const int gap = compact ? 8 : 12;
    const int hdrH = compact ? 72 : 92;
    const int markW = compact ? 72 : 96;
    const int modeH = compact ? 36 : 40;
    const int rowH = compact ? 48 : 54;
    const int transH = compact ? 40 : 44;

    // 1. Header strip
    headerArea_ = area.removeFromTop(hdrH);
    checkerArea_ = headerArea_.withWidth(markW);
    auto hdrRight = headerArea_.withTrimmedLeft(markW + 16 + 4).reduced(12, 8);
    menuBtn_.setBounds(hdrRight.removeFromRight(84).withSizeKeepingCentre(84, 36));
    hdrRight.removeFromRight(6);
    langEnBtn_.setBounds(hdrRight.removeFromRight(88).withSizeKeepingCentre(88, 36));
    hdrRight.removeFromRight(4);
    langKoBtn_.setBounds(hdrRight.removeFromRight(88).withSizeKeepingCentre(88, 36));
    hdrRight.removeFromRight(8);
    statusBadgeArea_ = hdrRight.removeFromRight(88).withSizeKeepingCentre(88, 32);

    // Status line + optional inline action button (Error details / Cancel / Apply now)
    const int statusY = headerArea_.getY() + (compact ? 42 : 54);
    const int statusAvail = std::max(140, hdrRight.getRight() - (checkerArea_.getRight() + 16) - 8);
    int actionW = 0;
    if (statusDetailBtn_.isVisible()) actionW = 104;
    else if (applyNowBtn_.isVisible()) actionW = 104;
    else if (cancelWorkBtn_.isVisible()) actionW = 76;

    statusLineLbl_.setBounds(checkerArea_.getRight() + 16, statusY,
                             std::max(80, statusAvail - actionW - (actionW > 0 ? 8 : 0)), 26);
    if (statusDetailBtn_.isVisible()) {
        statusDetailBtn_.setBounds(statusLineLbl_.getRight() + 8, statusY - 2, actionW, 28);
    } else if (applyNowBtn_.isVisible()) {
        applyNowBtn_.setBounds(statusLineLbl_.getRight() + 8, statusY - 2, actionW, 28);
    } else if (cancelWorkBtn_.isVisible()) {
        cancelWorkBtn_.setBounds(statusLineLbl_.getRight() + 8, statusY - 2, actionW, 28);
    }

    // 2. Mode bar
    modeBarArea_ = area.removeFromTop(modeH + 10).reduced(margin, 5);
    modeDrumBtn_.setBounds(modeBarArea_.getX(), modeBarArea_.getY(), 126, modeH - 2);
    modeResynthBtn_.setBounds(modeDrumBtn_.getRight() + 6, modeBarArea_.getY(), 126, modeH - 2);
    exportBtn_.setBounds(modeBarArea_.getRight() - 134, modeBarArea_.getY(), 134, modeH - 2);

    // 3. Body with optional Details drawer
    auto body = area.reduced(margin, gap / 2);
    body.removeFromBottom(margin / 2);

    const bool sideDetails = detailsOpen_ && (getWidth() - 320 - 44 >= 640);
    detailsArea_ = {};
    if (sideDetails) {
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

    // 4. Empty or single-input Transfer state
    if (!showResult) {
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
    } else {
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
        if (detailsOpen_ && !sideDetails) {
            const int drawH = std::clamp(body.getHeight() - 104 - transH - 84 - gap * 4, 170, 232);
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
                auto fidCol = pIn.removeFromRight(88);
                fidelityLbl_.setBounds(fidCol.removeFromTop(18));
                fidelityKnob_.setBounds(fidCol);
                pIn.removeFromRight(10);
            }
            auto varCol = pIn.removeFromRight(88);
            varietyLbl_.setBounds(varCol.removeFromTop(18));
            varietyKnob_.setBounds(varCol);
            pIn.removeFromRight(10);

            auto idCol = pIn.removeFromRight(88);
            identityLbl_.setBounds(idCol.removeFromTop(18));
            identityKnob_.setBounds(idCol);
            pIn.removeFromRight(12);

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

        waveformView_.setBounds(body);
    }

    // 6. OverlayHost ALWAYS positioned last — NEVER skipped by empty/single-input Transfer states!
    overlayHost_.setBounds(getLocalBounds());
    if (overlayKind_ != OverlayKind::None) {
        int cw = std::min(580, getWidth() - 40);
        int ch = 260;
        if (overlayKind_ == OverlayKind::About || overlayKind_ == OverlayKind::ErrorDetails) ch = 350;
        else if (overlayKind_ == OverlayKind::RangeTrim) { cw = std::min(720, getWidth() - 40); ch = std::min(430, getHeight() - 40); }
        else if (overlayKind_ == OverlayKind::Shortcuts) { cw = std::min(640, getWidth() - 40); ch = std::min(520, getHeight() - 40); }
        else if (overlayKind_ == OverlayKind::FolderPicker) { cw = std::min(620, getWidth() - 40); ch = 260; }
        else if (overlayKind_ == OverlayKind::UnsavedConfirm) ch = 210;
        overlayHost_.setCardBounds(getLocalBounds().withSizeKeepingCentre(cw, ch));
        overlayHost_.toFront(false);
    } else {
        overlayHost_.setCardBounds({});
    }
}

bool MainComponent::canExecuteCommand(stable::CommandId id) const {
    using C = stable::CommandId;
    const auto s = currentActionState();
    switch (id) {
    case C::PlayPause:
    case C::PlayFromStart: return s.ready && audioDeviceOk_;
    case C::CloseOrCancel: return true;
    case C::OpenSource: return true;
    case C::OpenTarget: return s.resynth;
    case C::OpenSession:
    case C::SaveSession:
    case C::SaveSessionAs: return true;
    case C::Export: return s.resynth ? v1::accepts(s, v1::Output::Resynth) : v1::accepts(s, v1::Output::Loop);
    case C::Undo: return !undoStack_.empty();
    case C::Redo: return !redoStack_.empty();
    case C::Vary: return v1::variation(s).enabled();
    case C::NewRhythm: return !s.resynth && s.ready && !s.busy && s.catalog && !rhythmLocked_;
    case C::NewKit: return !s.resynth && s.ready && !s.busy && !kitLocked_ &&
                             !std::all_of(slotLocks_.begin(), slotLocks_.end(), [](bool b) { return b; });
    case C::PreviewPad1: case C::PreviewPad2: case C::PreviewPad3: case C::PreviewPad4: {
        const int idx = static_cast<int>(id) - static_cast<int>(C::PreviewPad1);
        return !s.resynth && activeKit_.slots[static_cast<std::size_t>(idx)].filled;
    }
    case C::ReplacePad1: case C::ReplacePad2: case C::ReplacePad3: case C::ReplacePad4: {
        const int idx = static_cast<int>(id) - static_cast<int>(C::ReplacePad1);
        return !s.resynth && s.ready && !s.busy && !kitLocked_ && !slotLocks_[static_cast<std::size_t>(idx)];
    }
    case C::ToggleLockPad1: case C::ToggleLockPad2: case C::ToggleLockPad3: case C::ToggleLockPad4:
        return !s.resynth && sourceReader_ != nullptr;
    case C::ToggleLoop: return s.ready || sourceReader_ != nullptr;
    case C::ToggleDetails: return sourceReader_ != nullptr;
    case C::RecallA: case C::RecallB: return true; // shows empty-slot guidance if empty
    case C::StoreA: case C::StoreB: return s.ready && !s.busy;
    case C::ShortcutsHelp: return true;
    default: return false;
    }
}

void MainComponent::executeCommand(stable::CommandId id) {
    using C = stable::CommandId;
    if (!canExecuteCommand(id)) return;
    juce::Component::SafePointer<MainComponent> safe(this);

    switch (id) {
    case C::PlayPause: togglePlayPause(); break;
    case C::PlayFromStart: playFromStart(); break;
    case C::CloseOrCancel: handleEscapeHierarchy(); break;
    case C::OpenSource:
        fileChooser_ = std::make_unique<juce::FileChooser>(
            textFor(v1::Key::OpenSource), juce::File{}, "*.wav;*.wave;*.mp3;*.flac");
        fileChooser_->launchAsync(
            juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
            [safe](const juce::FileChooser& fc) {
                if (!safe) return;
                const auto f = fc.getResult();
                if (f.existsAsFile()) safe->requestLoadSource(toFsPath(f));
            });
        break;
    case C::OpenTarget:
        fileChooser_ = std::make_unique<juce::FileChooser>(
            textFor(v1::Key::OpenTarget), juce::File{}, "*.wav;*.wave;*.mp3;*.flac");
        fileChooser_->launchAsync(
            juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
            [safe](const juce::FileChooser& fc) {
                if (!safe) return;
                const auto f = fc.getResult();
                if (f.existsAsFile()) safe->requestLoadTarget(toFsPath(f));
            });
        break;
    case C::OpenSession:
        promptUnsavedAction([safe] { if (safe) safe->openSessionDialog(); });
        break;
    case C::SaveSession: saveSessionDialog(false); break;
    case C::SaveSessionAs: saveSessionDialog(true); break;
    case C::Export: showExportMenu(); break;
    case C::Undo: performUndo(); break;
    case C::Redo: performRedo(); break;
    case C::Vary: {
        const auto op = v1::variation(currentActionState());
        if (op.enabled()) requestVariation(op.rhythm, op.kit);
        break;
    }
    case C::NewRhythm: requestVariation(true, false); break;
    case C::NewKit: requestVariation(false, true); break;
    case C::PreviewPad1: case C::PreviewPad2: case C::PreviewPad3: case C::PreviewPad4:
        previewKitSlot(static_cast<int>(id) - static_cast<int>(C::PreviewPad1));
        break;
    case C::ReplacePad1: case C::ReplacePad2: case C::ReplacePad3: case C::ReplacePad4:
        requestVariation(false, false, static_cast<int>(id) - static_cast<int>(C::ReplacePad1));
        break;
    case C::ToggleLockPad1: case C::ToggleLockPad2: case C::ToggleLockPad3: case C::ToggleLockPad4: {
        const int idx = static_cast<int>(id) - static_cast<int>(C::ToggleLockPad1);
        pushUndo(captureUndo());
        slotLocks_[static_cast<std::size_t>(idx)] = !slotLocks_[static_cast<std::size_t>(idx)];
        markDirty();
        refreshLanguage();
        break;
    }
    case C::ToggleLoop:
        loopToggle_.setToggleState(!loopToggle_.getToggleState(), juce::dontSendNotification);
        player_.setLooping(loopToggle_.getToggleState());
        break;
    case C::ToggleDetails:
        detailsOpener_ = &detailsToggleBtn_;
        detailsOpen_ = !detailsOpen_;
        updateLayoutAndVisibility();
        break;
    case C::RecallA: recallAB(0); break;
    case C::RecallB: recallAB(1); break;
    case C::StoreA: storeAB(0); break;
    case C::StoreB: storeAB(1); break;
    case C::ShortcutsHelp: openOverlay(OverlayKind::Shortcuts); break;
    default: break;
    }
}

bool MainComponent::handleEscapeHierarchy() {
    // Esc hierarchy (SHORTCUTS.csv): popup -> rebind -> modal -> details -> cancel latest active work.
    if (juce::PopupMenu::dismissAllActiveMenus()) return true;
    if (rebindingCmd_) {
        rebindingCmd_.reset();
        rebuildShortcutsList();
        return true;
    }
    if (overlayKind_ != OverlayKind::None) {
        closeOverlay();
        return true;
    }
    if (detailsOpen_) {
        detailsOpen_ = false;
        updateLayoutAndVisibility();
        if (detailsOpener_) detailsOpener_->grabKeyboardFocus();
        return true;
    }
    if (isBusy()) {
        cancelLatestActiveWork();
        return true;
    }
    return false;
}

void MainComponent::showMainMenu() {
    juce::PopupMenu m;
    m.setLookAndFeel(&look_);
    auto sc = [&](stable::CommandId id) {
        const auto k = shortcuts_.keyFor(id);
        return k.empty() ? juce::String{} : ("  [" + u8(k) + "]");
    };
    m.addItem(1, textFor(v1::Key::OpenSession) + sc(stable::CommandId::OpenSession));
    m.addItem(2, textFor(v1::Key::SaveSession) + sc(stable::CommandId::SaveSession));
    m.addItem(3, textFor(v1::Key::SaveSessionAs) + sc(stable::CommandId::SaveSessionAs));
    m.addSeparator();

    // Recent files submenu (no main-thread network probing!)
    juce::PopupMenu recentFilesMenu;
    recentFilesMenu.setLookAndFeel(&look_);
    const auto& rf = recentFiles_.items();
    if (rf.empty()) {
        recentFilesMenu.addItem(9000, textFor(v1::Key::NoRecent), false);
    } else {
        for (std::size_t i = 0; i < rf.size(); ++i) {
            const auto name = fromFsPath(utf8ToFs(rf[i].pathUtf8)).getFileName();
            const auto tag = (rf[i].role == core::Role::Target) ? "[T] " : "[S] ";
            recentFilesMenu.addItem(1000 + static_cast<int>(i), tag + elideFileNameMiddle(name, 34));
        }
        recentFilesMenu.addSeparator();
        recentFilesMenu.addItem(1099, textFor(v1::Key::ClearRecent));
    }
    m.addSubMenu(textFor(v1::Key::RecentFiles), recentFilesMenu);

    // Recent results submenu (max 10 metadata, LRU shared PCM)
    juce::PopupMenu recentResMenu;
    recentResMenu.setLookAndFeel(&look_);
    const auto& rr = recentResults_.items();
    if (rr.empty()) {
        recentResMenu.addItem(9001, textFor(v1::Key::NoRecent), false);
    } else {
        for (std::size_t i = 0; i < rr.size(); ++i) {
            const auto lbl = juce::String("#") + juce::String(rr[i].id) + "  " +
                             (rr[i].meta.mode == core::Mode::Resynth ? textFor(v1::Key::Resynth)
                                                                     : textFor(v1::Key::Drumulize)) +
                             "  " + juce::String(rr[i].meta.bpmMilli / 1000.0, 1) + " BPM";
            recentResMenu.addItem(2000 + static_cast<int>(i), lbl);
        }
    }
    m.addSubMenu(textFor(v1::Key::RecentResults), recentResMenu);

    m.addSeparator();
    m.addItem(4, textFor(v1::Key::Undo) + sc(stable::CommandId::Undo), canExecuteCommand(stable::CommandId::Undo));
    m.addItem(5, textFor(v1::Key::Redo) + sc(stable::CommandId::Redo), canExecuteCommand(stable::CommandId::Redo));
    m.addSeparator();
    m.addItem(10, textFor(v1::Key::StoreA) + sc(stable::CommandId::StoreA), canExecuteCommand(stable::CommandId::StoreA));
    m.addItem(11, textFor(v1::Key::CompareA) + sc(stable::CommandId::RecallA));
    m.addItem(12, textFor(v1::Key::StoreB) + sc(stable::CommandId::StoreB), canExecuteCommand(stable::CommandId::StoreB));
    m.addItem(13, textFor(v1::Key::CompareB) + sc(stable::CommandId::RecallB));
    m.addSeparator();
    m.addItem(20, textFor(v1::Key::SwapImmediate), true, swapMode_ == stable::SwapMode::Immediate);
    m.addItem(21, textFor(v1::Key::SwapLoopEnd), true, swapMode_ == stable::SwapMode::LoopEnd);
    m.addSeparator();
    m.addItem(30, textFor(v1::Key::AudioOutput));
    m.addItem(31, textFor(v1::Key::Shortcuts) + sc(stable::CommandId::ShortcutsHelp));
    m.addItem(32, textFor(v1::Key::About));

    juce::Component::SafePointer<MainComponent> safe(this);
    m.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&menuBtn_),
                    [safe](int res) {
                        if (!safe) return;
                        if (res == 1) safe->executeCommand(stable::CommandId::OpenSession);
                        else if (res == 2) safe->executeCommand(stable::CommandId::SaveSession);
                        else if (res == 3) safe->executeCommand(stable::CommandId::SaveSessionAs);
                        else if (res == 4) safe->executeCommand(stable::CommandId::Undo);
                        else if (res == 5) safe->executeCommand(stable::CommandId::Redo);
                        else if (res == 10) safe->storeAB(0);
                        else if (res == 11) safe->recallAB(0);
                        else if (res == 12) safe->storeAB(1);
                        else if (res == 13) safe->recallAB(1);
                        else if (res == 20) { safe->swapMode_ = stable::SwapMode::Immediate; safe->savePreferences(); }
                        else if (res == 21) { safe->swapMode_ = stable::SwapMode::LoopEnd; safe->savePreferences(); }
                        else if (res == 30) safe->openOverlay(OverlayKind::AudioOutput);
                        else if (res == 31) safe->openOverlay(OverlayKind::Shortcuts);
                        else if (res == 32) safe->openOverlay(OverlayKind::About);
                        else if (res == 1099) { safe->recentFiles_.clear(); safe->savePreferences(); }
                        else if (res >= 1000 && res < 1099) {
                            const auto idx = static_cast<std::size_t>(res - 1000);
                            if (idx < safe->recentFiles_.items().size()) {
                                const auto e = safe->recentFiles_.items()[idx];
                                const auto p = utf8ToFs(e.pathUtf8);
                                if (e.role == core::Role::Target) {
                                    safe->requestLoadTarget(p, e.firstFrame, e.endFrame, false, true);
                                } else {
                                    safe->requestLoadSource(p, e.firstFrame, e.endFrame, false, true);
                                }
                            }
                        } else if (res >= 2000 && res < 2050) {
                            const auto idx = static_cast<std::size_t>(res - 2000);
                            if (idx < safe->recentResults_.items().size()) {
                                safe->recallRecentResult(safe->recentResults_.items()[idx].id);
                            }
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

    juce::Component::SafePointer<MainComponent> safe(this);
    m.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&exportBtn_),
                    [safe](int res) {
                        if (!safe) return;
                        if (res == 20) {
                            safe->exportFormat_ = io::WavFormat::Float32;
                            safe->prepareDragCacheAsync();
                            return;
                        }
                        if (res == 21) {
                            safe->exportFormat_ = io::WavFormat::Pcm24;
                            safe->prepareDragCacheAsync();
                            return;
                        }
                        const auto curState = safe->currentActionState();
                        if (res == 10) {
                            if (v1::accepts(curState, v1::Output::Resynth)) {
                                safe->exportResynthAsync(safe->exportFormat_);
                            }
                            return;
                        }
                        app::BundleExportOptions o;
                        o.exportLoop = o.exportKit = o.exportStems = o.exportMidi = false;
                        o.exportManifest = true;
                        o.format = safe->exportFormat_;
                        if (res == 1 && v1::accepts(curState, v1::Output::Loop)) o.exportLoop = true;
                        else if (res == 2 && v1::accepts(curState, v1::Output::Kit)) o.exportKit = true;
                        else if (res == 3 && v1::accepts(curState, v1::Output::Stems)) o.exportStems = true;
                        else if (res == 4 && v1::accepts(curState, v1::Output::Midi)) o.exportMidi = true;
                        else if (res == 5 && v1::accepts(curState, v1::Output::All)) {
                            o.exportLoop = o.exportKit = o.exportStems = o.exportMidi = true;
                        } else return;
                        safe->exportBundleAsync(o);
                    });
}

void MainComponent::showVariationMenu() {
    const auto s = currentActionState();
    const auto op = v1::variation(s);
    juce::PopupMenu m;
    m.setLookAndFeel(&look_);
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

    juce::Component::SafePointer<MainComponent> safe(this);
    m.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&varyMenuBtn_),
                    [safe](int res) {
                        if (!safe) return;
                        if (res == 1) safe->requestVariation(true, true);
                        else if (res == 2) safe->requestVariation(true, false);
                        else if (res == 3) safe->requestVariation(false, true);
                        else if (res == 10) {
                            safe->pushUndo(safe->captureUndo());
                            safe->rhythmLocked_ = !safe->rhythmLocked_;
                            safe->markDirty();
                            safe->barsCombo_.setEnabled(!safe->rhythmLocked_);
                            safe->applyVariationUi(safe->currentActionState());
                        } else if (res == 11) {
                            safe->pushUndo(safe->captureUndo());
                            safe->kitLocked_ = !safe->kitLocked_;
                            safe->markDirty();
                            safe->applyVariationUi(safe->currentActionState());
                            safe->refreshLanguage();
                        }
                    });
}

void MainComponent::showKitSlotMenu(int slotIdx) {
    const bool locked = slotLocks_[static_cast<std::size_t>(slotIdx)];
    const bool bodyLocked = bodyLocks_[static_cast<std::size_t>(slotIdx)];
    const bool attackLocked = attackLocks_[static_cast<std::size_t>(slotIdx)];
    const bool anyBodyLock = bodyLocked || attackLocked;
    const bool canModify = !kitLocked_ && !locked && !isBusy() && hasReadyResult();

    app::KitSlot slotCopy;
    std::vector<app::HitChoice> curChoices;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        slotCopy = activeKit_.slots[static_cast<std::size_t>(slotIdx)];
        if (lastLoop_) curChoices = lastLoop_->hitChoices;
    }

    juce::PopupMenu m;
    m.setLookAndFeel(&look_);
    // Body or Attack+Body lock turns Replace into Replace Surface (SOUND-P2 §4, P5.5 C2).
    m.addItem(1, textFor(anyBodyLock && !locked ? v1::Key::ReplaceSurface : v1::Key::Replace), canModify);
    if (!anyBodyLock || locked) {
        m.addItem(4, textFor(v1::Key::ReplaceSurface),
                  canModify && assemblyVersion_ == rendering::AssemblyVersion::LayersV1);
    }
    m.addSeparator();
    m.addItem(3, textFor(bodyLocked && !attackLocked ? v1::Key::UnlockBody : v1::Key::LockBody),
              !kitLocked_ && !locked);
    m.addItem(5, textFor(attackLocked ? v1::Key::UnlockAttackBody : v1::Key::LockAttackBody),
              !kitLocked_ && !locked);
    m.addItem(2, textFor(locked ? v1::Key::Unlock : v1::Key::Lock));

    if (slotCopy.filled && slotCopy.shot) {
        juce::PopupMenu aud;
        aud.setLookAndFeel(&look_);
        const auto preTag = " (" + textFor(v1::Key::PreShape) + ")";
        aud.addItem(100, textFor(v1::Key::LayerAll));
        aud.addItem(101, textFor(v1::Key::LayerBody) + preTag);
        if (slotCopy.plan.layers[1].has_value()) aud.addItem(102, textFor(v1::Key::LayerAttack) + preTag);
        if (slotCopy.plan.layers[2].has_value()) aud.addItem(103, textFor(v1::Key::LayerTexture) + preTag);
        if (slotCopy.plan.layers[3].has_value()) aud.addItem(104, textFor(v1::Key::LayerTail) + preTag);
        m.addSeparator();
        m.addSubMenu(textFor(v1::Key::AuditionLayers), aud);
    }

    // SOUND-P4 §5: Audition Variants submenu listing ONLY currently used takes for this slot.
    std::vector<std::string> usedTakeIdsOrdered;
    bool hasUsedRelatedBody = false;
    {
        std::unordered_set<std::string> usedSet;
        for (const auto& hc : curChoices) {
            if (static_cast<int>(hc.role) == slotIdx) usedSet.insert(hc.takeId);
        }
        for (const auto& t : slotCopy.takes) {
            if (!t.shot || t.shot->pcm.empty()) continue;
            if (!usedSet.empty() && !usedSet.contains(t.id)) continue;
            if (usedSet.empty() && t.kind != app::TakeKind::Primary) continue;
            usedTakeIdsOrdered.push_back(t.id);
            if (t.kind == app::TakeKind::RelatedBody) hasUsedRelatedBody = true;
        }
    }
    if (!usedTakeIdsOrdered.empty()) {
        juce::PopupMenu varMenu;
        varMenu.setLookAndFeel(&look_);
        for (std::size_t k = 0; k < usedTakeIdsOrdered.size(); ++k) {
            const auto& tid = usedTakeIdsOrdered[k];
            v1::Key kindKey = v1::Key::TakePrimary;
            for (const auto& t : slotCopy.takes) {
                if (t.id == tid) {
                    if (t.kind == app::TakeKind::Surface) kindKey = v1::Key::TakeSurface;
                    else if (t.kind == app::TakeKind::RelatedBody) kindKey = v1::Key::TakeRelatedBody;
                    break;
                }
            }
            varMenu.addItem(200 + static_cast<int>(k), u8(tid) + " (" + textFor(kindKey) + ")");
        }
        m.addSubMenu(textFor(v1::Key::AuditionVariants), varMenu);
    }

    juce::Component::SafePointer<MainComponent> safe(this);
    m.showMenuAsync(
        juce::PopupMenu::Options().withTargetComponent(kitPads_[static_cast<std::size_t>(slotIdx)].get()),
        [safe, slotIdx, locked, bodyLocked, attackLocked, anyBodyLock, usedTakeIdsOrdered](int res) {
            if (!safe) return;
            if (res == 1) {
                if (anyBodyLock && !locked) safe->requestReplaceSurface(slotIdx);
                else safe->requestVariation(false, false, slotIdx);
            } else if (res == 4) {
                safe->requestReplaceSurface(slotIdx);
            } else if (res == 3) {
                // C2: Preserve current playback at lock moment; filter conflicting alternatives on next explicit reassignment.
                safe->pushUndo(safe->captureUndo());
                const bool nextBodyLock = !(bodyLocked && !attackLocked);
                safe->bodyLocks_[static_cast<std::size_t>(slotIdx)] = nextBodyLock;
                safe->attackLocks_[static_cast<std::size_t>(slotIdx)] = false;
                {
                    std::lock_guard<std::mutex> lock(safe->stateMutex_);
                    auto& sl = safe->activeKit_.slots[static_cast<std::size_t>(slotIdx)];
                    sl.bodyLocked = nextBodyLock;
                    sl.attackLocked = false;
                    sl.plan.bodyLocked = nextBodyLock;
                    sl.plan.attackLocked = false;
                }
                safe->markDirty();
                safe->refreshLanguage();
            } else if (res == 5) {
                safe->pushUndo(safe->captureUndo());
                const bool nextAtkLock = !attackLocked;
                safe->attackLocks_[static_cast<std::size_t>(slotIdx)] = nextAtkLock;
                safe->bodyLocks_[static_cast<std::size_t>(slotIdx)] = nextAtkLock;
                {
                    std::lock_guard<std::mutex> lock(safe->stateMutex_);
                    auto& sl = safe->activeKit_.slots[static_cast<std::size_t>(slotIdx)];
                    sl.attackLocked = nextAtkLock;
                    sl.bodyLocked = nextAtkLock;
                    sl.plan.attackLocked = nextAtkLock;
                    sl.plan.bodyLocked = nextAtkLock;
                }
                safe->markDirty();
                safe->refreshLanguage();
            } else if (res == 2) {
                safe->pushUndo(safe->captureUndo());
                safe->slotLocks_[static_cast<std::size_t>(slotIdx)] = !locked;
                {
                    std::lock_guard<std::mutex> lock(safe->stateMutex_);
                    safe->activeKit_.slots[static_cast<std::size_t>(slotIdx)].locked = !locked;
                }
                safe->markDirty();
                safe->refreshLanguage();
            } else if (res == 100) {
                safe->auditionSlotLayer(slotIdx, std::nullopt);
            } else if (res == 101) {
                safe->auditionSlotLayer(slotIdx, rendering::Layer::Body);
            } else if (res == 102) {
                safe->auditionSlotLayer(slotIdx, rendering::Layer::Attack);
            } else if (res == 103) {
                safe->auditionSlotLayer(slotIdx, rendering::Layer::Texture);
            } else if (res == 104) {
                safe->auditionSlotLayer(slotIdx, rendering::Layer::Tail);
            } else if (res >= 200 && res < 200 + static_cast<int>(usedTakeIdsOrdered.size())) {
                safe->auditionSlotTake(slotIdx, usedTakeIdsOrdered[static_cast<std::size_t>(res - 200)]);
            }
        });
}

void MainComponent::showInputRowMenu(bool isSource) {
    std::string pathStr;
    core::Frame total = 0, f0 = 0, f1 = -1;
    int hz = 48000;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (isSource && sourceReader_) {
            pathStr = sourcePath_;
            total = sourceTotalFrames_ > 0 ? sourceTotalFrames_ : sourceReader_->info().totalSourceFrames;
            f0 = sourceFirst_;
            f1 = sourceEnd_ >= 0 ? sourceEnd_ : total;
            hz = sourceReader_->info().sourceHz;
        } else if (!isSource && targetReader_) {
            pathStr = targetPath_;
            total = targetTotalFrames_ > 0 ? targetTotalFrames_ : targetReader_->info().totalSourceFrames;
            f0 = targetFirst_;
            f1 = targetEnd_ >= 0 ? targetEnd_ : total;
            hz = targetReader_->info().sourceHz;
        }
    }
    if (pathStr.empty()) return;

    juce::PopupMenu m;
    m.setLookAndFeel(&look_);
    m.addItem(1, textFor(v1::Key::EditRange));
    m.addItem(2, textFor(v1::Key::Change));
    m.addItem(3, textFor(v1::Key::Listen));

    juce::Component::SafePointer<MainComponent> safe(this);
    m.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(isSource ? &sourceRow_ : &targetRow_),
                    [safe, isSource, pathStr, hz, total, f0, f1](int res) {
                        if (!safe) return;
                        if (res == 1) {
                            safe->showRangeTrimOverlay(utf8ToFs(pathStr),
                                                       isSource ? core::Role::Source : core::Role::Target,
                                                       hz, total, f0, f1, true);
                        } else if (res == 2) {
                            safe->executeCommand(isSource ? stable::CommandId::OpenSource
                                                          : stable::CommandId::OpenTarget);
                        } else if (res == 3) {
                            safe->previewRawAudio(isSource);
                        }
                    });
}

void MainComponent::openOverlay(OverlayKind kind) {
    if (overlayKind_ == OverlayKind::None) {
        overlayOpener_ = juce::Component::getCurrentlyFocusedComponent();
    }
    overlayKind_ = kind;
    rebindingCmd_.reset();
    if (kind == OverlayKind::AudioOutput) {
        overlayTitleLbl_.setText(textFor(v1::Key::AudioOutput), juce::dontSendNotification);
        overlayActionBtn_.setButtonText(textFor(v1::Key::Reconnect));
        overlayActionBtn_.onClick = [this] {
            deviceManager_.closeAudioDevice();
            initAudioDevice(false);
            if (audioDeviceOk_) {
                deviceEpoch_.fetch_add(1, std::memory_order_acq_rel);
                handoff_.resetForDeviceEpoch();
                rescheduleDeviceResample();
            }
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
            "Swap Mode: " + textFor(swapMode_ == stable::SwapMode::LoopEnd
                                        ? v1::Key::SwapLoopEnd : v1::Key::SwapImmediate) + "\n"
            "Device Sample Rate: " + juce::String(currentDeviceRate_.load()) + " Hz\n"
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
    } else if (kind == OverlayKind::Shortcuts) {
        overlayTitleLbl_.setText(textFor(v1::Key::Shortcuts), juce::dontSendNotification);
        overlayActionBtn_.setButtonText(textFor(v1::Key::ShortcutReset));
        overlayActionBtn_.onClick = [this] {
            shortcuts_.resetDefaults();
            rebindingCmd_.reset();
            savePreferences();
            rebuildShortcutsList();
        };
        rebuildShortcutsList();
    }
    updateLayoutAndVisibility();
    overlayCloseBtn_.grabKeyboardFocus();
}

void MainComponent::closeOverlay() {
    rebindingCmd_.reset();
    {
        std::lock_guard<std::mutex> lock(cancelMutex_);
        if (rangeCancel_) rangeCancel_->cancel();
    }
    pendingUnsavedProceed_ = nullptr;
    overlayKind_ = OverlayKind::None;
    updateLayoutAndVisibility();
    if (overlayOpener_ && overlayOpener_->isShowing()) {
        overlayOpener_->grabKeyboardFocus();
    } else {
        grabKeyboardFocus();
    }
    overlayOpener_ = nullptr;
}

void MainComponent::rebuildShortcutsList() {
    shortcutRowLabels_.clear();
    shortcutRebindBtns_.clear();
    shortcutsListComp_.removeAllChildren();

    const auto& all = shortcuts_.all();
    for (const auto& b : all) {
        auto lbl = std::make_unique<juce::Label>();
        lbl->setFont(look_.font(14.0f));
        lbl->setColour(juce::Label::textColourId, col::ink());
        lbl->setText(commandLabel(b.id) + "  (" + commandScope(b.id) + ")",
                     juce::dontSendNotification);
        shortcutsListComp_.addAndMakeVisible(*lbl);

        auto btn = std::make_unique<juce::TextButton>();
        const bool isRebind = (rebindingCmd_ && *rebindingCmd_ == b.id);
        btn->setButtonText(isRebind ? textFor(v1::Key::ShortcutPressKey)
                                    : (b.keyText.empty() ? "-" : u8(b.keyText)));
        btn->getProperties().set(props::selected, isRebind);
        const auto cid = b.id;
        btn->onClick = [this, cid] {
            rebindingCmd_ = cid;
            rangeHintLbl_.setText(textFor(v1::Key::ShortcutPressKey), juce::dontSendNotification);
            rebuildShortcutsList();
        };
        shortcutsListComp_.addAndMakeVisible(*btn);

        shortcutRowLabels_.push_back(std::move(lbl));
        shortcutRebindBtns_.push_back(std::move(btn));
    }
    if (!rebindingCmd_) {
        rangeHintLbl_.setText(textFor(v1::Key::Shortcuts), juce::dontSendNotification);
    }
    resized();
}

void MainComponent::showRangeTrimOverlay(const std::filesystem::path& path, core::Role role,
                                         int hz, core::Frame totalFrames,
                                         core::Frame initialFirst, core::Frame initialEnd,
                                         bool fromExisting) {
    pendingRangePath_ = path;
    pendingRangeRole_ = role;
    pendingRangeHz_ = std::max(1, hz);
    pendingRangeTotal_ = std::max<core::Frame>(1, totalFrames);
    pendingRangeFromExisting_ = fromExisting;

    const double totalSec = static_cast<double>(pendingRangeTotal_) / pendingRangeHz_;
    const double maxSec = (role == core::Role::Source) ? 600.0 : 180.0;
    const core::Frame defEnd = (initialEnd > 0)
                                   ? std::min(pendingRangeTotal_, initialEnd)
                                   : std::min(pendingRangeTotal_,
                                              static_cast<core::Frame>(std::llround(maxSec * pendingRangeHz_)));
    pendingRangeFirst_ = std::clamp<core::Frame>(initialFirst, 0, std::max<core::Frame>(0, defEnd - 1));
    pendingRangeEnd_ = std::clamp<core::Frame>(defEnd, pendingRangeFirst_ + 1, pendingRangeTotal_);

    {
        juce::ScopedValueSetter<bool> guard(suppressCallbacks_, true);
        rangeStartEdit_.setText(juce::String(static_cast<double>(pendingRangeFirst_) / pendingRangeHz_, 3), false);
        rangeEndEdit_.setText(juce::String(static_cast<double>(pendingRangeEnd_) / pendingRangeHz_, 3), false);
        rangeLenLbl_.setText(textFor(v1::Key::RangeLength) + ": " +
                                 juce::String(static_cast<double>(pendingRangeEnd_ - pendingRangeFirst_) /
                                              pendingRangeHz_, 2) + "s",
                             juce::dontSendNotification);
        rangeHintLbl_.setText(textFor(role == core::Role::Source ? v1::Key::SourceRange
                                                                 : v1::Key::TargetRange) +
                                  "  (" + textFor(v1::Key::RangeZoomHint) + ")",
                              juce::dontSendNotification);
    }

    rangeCanvas_.setOverview({}, {}, pendingRangeTotal_, pendingRangeFirst_, pendingRangeEnd_);
    overlayTitleLbl_.setText(textFor(v1::Key::EditRange), juce::dontSendNotification);
    overlayActionBtn_.setButtonText(textFor(v1::Key::Apply));
    overlayActionBtn_.onClick = [this] {
        // Use exact integer frames directly when edited by canvas; re-parse only valid textbox edits!
        const double sSec = rangeStartEdit_.getText().getDoubleValue();
        const double eSec = rangeEndEdit_.getText().getDoubleValue();
        core::Frame f0 = pendingRangeFirst_;
        core::Frame f1 = pendingRangeEnd_;
        if (std::abs(sSec - static_cast<double>(f0) / pendingRangeHz_) > 0.002) {
            f0 = static_cast<core::Frame>(std::llround(sSec * pendingRangeHz_));
        }
        if (std::abs(eSec - static_cast<double>(f1) / pendingRangeHz_) > 0.002) {
            f1 = static_cast<core::Frame>(std::llround(eSec * pendingRangeHz_));
        }
        const auto dec = core::decideRange(pendingRangeRole_, pendingRangeHz_, pendingRangeTotal_, f0, f1);
        if (dec != core::RangeDecision::Ready) {
            rangeHintLbl_.setText(textFor(dec == core::RangeDecision::TooShort
                                              ? v1::Key::TooShort : v1::Key::RangeInvalid),
                                  juce::dontSendNotification);
            return;
        }
        const auto p = pendingRangePath_;
        const auto r = pendingRangeRole_;
        closeOverlay();
        if (r == core::Role::Source) requestLoadSource(p, f0, f1, false);
        else requestLoadTarget(p, f0, f1, false);
    };

    // Load min/max peak overview in background without keeping full file PCM in RAM!
    auto rTok = std::make_shared<core::CancelToken>();
    {
        std::lock_guard<std::mutex> lock(cancelMutex_);
        if (rangeCancel_) rangeCancel_->cancel();
        rangeCancel_ = rTok;
    }
    juce::Component::SafePointer<MainComponent> safe(this);
    auxWorker_->post([safe, path, rTok] {
        auto ov = buildFilePeakOverview(path, 1024, rTok.get());
        if (rTok->isCancelled()) return;
        juce::MessageManager::callAsync([safe, ov = std::move(ov), rTok] {
            if (!safe || rTok->isCancelled() || safe->overlayKind_ != OverlayKind::RangeTrim) return;
            if (ov.totalFrames > 0) {
                safe->pendingRangeTotal_ = ov.totalFrames;
                safe->rangeCanvas_.setOverview(ov.mins, ov.maxs, ov.totalFrames,
                                               safe->pendingRangeFirst_, safe->pendingRangeEnd_);
            }
        });
    });

    (void)totalSec;
    openOverlay(OverlayKind::RangeTrim);
    rangeStartEdit_.grabKeyboardFocus();
}

void MainComponent::previewRangeSlice() {
    const auto p = pendingRangePath_;
    const auto f0 = pendingRangeFirst_;
    const auto f1 = pendingRangeEnd_;
    const int devHz = std::max(8000, currentDeviceRate_.load(std::memory_order_acquire));
    if (f1 <= f0 || p.empty()) return;
    juce::Component::SafePointer<MainComponent> safe(this);
    auxWorker_->post([safe, p, f0, f1, devHz] {
        int sHz = 48000;
        auto slice = readPreviewSlice(p, f0, f1, sHz, nullptr);
        if (slice.empty()) return;
        auto conv = std::make_shared<stable::DeviceStereoBuffer>(
            stable::resampleStereoForDevice(slice, sHz, devHz, device::LoopPlaybackEngine::kMaxPreviewFrames));
        juce::MessageManager::callAsync([safe, conv] {
            if (!safe || conv->left.empty()) return;
            safe->player_.triggerPreview(conv->left.data(), conv->right.data(), conv->left.size());
        });
    });
}

void MainComponent::showFolderPicker(const std::vector<std::filesystem::path>& files,
                                     core::Role role, const std::filesystem::path& rootDir) {
    folderRole_ = role;
    folderRootDir_ = rootDir;
    folderAllFiles_ = files;
    folderSearchEdit_.clear();
    folderSubdirToggle_.setToggleState(false, juce::dontSendNotification);
    folderSubdirToggle_.setEnabled(!rootDir.empty());
    rebuildFolderPickerList();

    overlayTitleLbl_.setText(textFor(v1::Key::FolderPicker), juce::dontSendNotification);
    overlayActionBtn_.setButtonText(textFor(v1::Key::SelectOne));
    overlayActionBtn_.onClick = [this] {
        const int idx = folderListCombo_.getSelectedItemIndex();
        if (idx < 0 || static_cast<std::size_t>(idx) >= folderFilteredFiles_.size()) return;
        const auto p = folderFilteredFiles_[static_cast<std::size_t>(idx)];
        const auto r = folderRole_;
        closeOverlay();
        if (r == core::Role::Source) requestLoadSource(p);
        else requestLoadTarget(p);
    };
    openOverlay(OverlayKind::FolderPicker);
    folderSearchEdit_.grabKeyboardFocus();
}

void MainComponent::rebuildFolderPickerList() {
    const auto q = folderSearchEdit_.getText().trim().toLowerCase();
    folderFilteredFiles_.clear();
    folderListCombo_.clear(juce::dontSendNotification);
    int id = 1;
    for (const auto& p : folderAllFiles_) {
        const auto name = fromFsPath(p).getFileName();
        if (q.isEmpty() || name.toLowerCase().contains(q)) {
            folderFilteredFiles_.push_back(p);
            folderListCombo_.addItem(elideFileNameMiddle(name, 48), id++);
        }
    }
    if (folderListCombo_.getNumItems() > 0) {
        folderListCombo_.setSelectedItemIndex(0, juce::dontSendNotification);
        overlayActionBtn_.setEnabled(true);
    } else {
        folderListCombo_.setText(textFor(v1::Key::FolderEmpty), juce::dontSendNotification);
        overlayActionBtn_.setEnabled(false);
    }
}

void MainComponent::promptUnsavedAction(std::function<void()> proceed) {
    if (!dirty_) {
        if (proceed) proceed();
        return;
    }
    pendingUnsavedProceed_ = std::move(proceed);
    overlayTitleLbl_.setText(textFor(v1::Key::UnsavedChanges), juce::dontSendNotification);
    overlayText_.setText(textFor(v1::Key::UnsavedChanges), false);
    overlayActionBtn_.setButtonText(textFor(v1::Key::SaveSession));
    overlayAltBtn_.setButtonText(textFor(v1::Key::Discard));
    overlayActionBtn_.onClick = [this] {
        auto cb = std::move(pendingUnsavedProceed_);
        closeOverlay();
        saveSessionDialog(false, std::move(cb));
    };
    overlayAltBtn_.onClick = [this] {
        auto cb = std::move(pendingUnsavedProceed_);
        dirty_ = false;
        closeOverlay();
        if (cb) cb();
    };
    openOverlay(OverlayKind::UnsavedConfirm);
}

bool MainComponent::validateAudioPath(const std::filesystem::path& p, std::string& outErr) {
    int hz = 0, ch = 0;
    core::Frame tot = 0;
    std::string fmt;
    return inspectAudioMetadata(p, hz, ch, tot, fmt, outErr);
}

void MainComponent::cancelLatestActiveWork() {
    bool cancelled = false;
    {
        std::lock_guard<std::mutex> lock(cancelMutex_);
        if (renderInFlight_.load() > 0 && renderCancel_) {
            renderCancel_->cancel();
            ++renderSerial_;
            cancelled = true;
        } else if (sourceInFlight_.load() > 0 && sourceCancel_) {
            sourceCancel_->cancel();
            ++sourceSerial_;
            cancelled = true;
        } else if (targetInFlight_.load() > 0 && targetCancel_) {
            targetCancel_->cancel();
            ++targetSerial_;
            cancelled = true;
        } else if (exportCancel_) {
            exportCancel_->cancel();
            cancelled = true;
        }
    }
    if (cancelled) {
        pendingChanges_.clear();
        setMessage(v1::Key::CancelChange, StatusBadge::Ready);
        updateLayoutAndVisibility();
    }
}

void MainComponent::requestLoadSource(const std::filesystem::path& path, core::Frame f0,
                                      core::Frame f1, bool checkRange, bool recordRecent) {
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

    // Increment render serial too so any in-flight render for the old source is discarded!
    const auto myRenderSerial = ++renderSerial_;
    {
        std::lock_guard<std::mutex> lock(cancelMutex_);
        if (renderCancel_) renderCancel_->cancel();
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
    const auto asmVer = assemblyVersion_;
    const auto shpVer = shapeVersion_;
    const auto varVer = rendering::VariationVersion::TakesV2;
    const double variety = variety_;
    const rendering::ImprintSettings impSet{rendering::ImprintVersion::ImprintV2, imprint_.amount};
    const auto seqVer = rhythm::SequenceVersion::PhraseV1;
    const auto bLocks = bodyLocks_;
    const auto catCopy = catalog_;
    const bool catOk = catalogLoaded_;
    const auto mode = mode_;
    const auto mySession = sessionEpoch_;
    const auto devHz = std::max(8000, currentDeviceRate_.load(std::memory_order_acquire));

    auto busyTok = std::make_shared<BusyToken>(sourceInFlight_, activeBusyCount_);
    workStartTime_ = std::chrono::steady_clock::now();
    hasActiveError_ = false;
    sourceDrop_.setBusyText(u8(fsToUtf8(path.filename())), textFor(v1::Key::LoadingSource));
    updateBusyStatusText();
    updateLayoutAndVisibility();

    juce::Component::SafePointer<MainComponent> safe(this);
    inputWorker_->post([safe, prep = preparation_, path, f0, f1, mySerial, myRenderSerial, sens, macros,
                        kSeed, kRev, rSeed, rRev, bars, bpmMilli, rId, variety, varVer, impSet, seqVer,
                        catCopy, catOk, mode, mySession, devHz, recordRecent, cancel, busyTok] {
        try {
            if (!safe || safe->shuttingDown_.load())
                return;
            auto loaded = loadAudioFile(path, core::Role::Source, f0, f1, cancel.get());
            cancel->throwIfCancelled();

            auto idx = prep->scan(*loaded.reader, {12, sens, analysis::SelectionVersion::MultiV2}, cancel.get());
            cancel->throwIfCancelled();
            if (idx->silent)
                throw core::EngineError(core::ErrorCode::Silent, "Source is silent");
            if (idx->candidates.empty())
                throw core::EngineError(core::ErrorCode::NoCandidate, "No candidates");

            auto kit = app::buildActiveKit(*loaded.reader, *idx, macros, kSeed, kRev, nullptr, false, {},
                                           {}, cancel.get(), prep.get(), rendering::AssemblyVersion::LayersV1,
                                           {}, {}, rendering::ShapeVersion::ShapeV2, false, impSet);
            cancel->throwIfCancelled();
            if (mySerial != safe->sourceSerial_.load(std::memory_order_acquire))
                return;

            std::shared_ptr<app::LoopRenderResult> loopRes;
            std::vector<float> peaks;
            if (mode == core::Mode::Drumulize && catOk) {
                const auto* pat = catCopy.findById(rId);
                if (!pat)
                    pat = &catCopy.selectDeterministic(rSeed, rRev, bars);
                const auto resolvedSeq =
                    rhythm::resolveSequence(catCopy, *pat, bars, rSeed, rRev, seqVer);
                app::prepareLoopTakes(*loaded.reader, *idx, kit, *pat, bpmMilli, bars, macros, kSeed,
                                      variety, varVer, rendering::AssemblyVersion::LayersV1,
                                      rendering::ShapeVersion::ShapeV2, prep.get(), cancel.get(),
                                      nullptr, false, {}, impSet, &resolvedSeq);
                loopRes = std::make_shared<app::LoopRenderResult>(app::renderDrumulizeLoop(
                    kit, *pat, catCopy.version(), bpmMilli, bars, rSeed, rRev, kRev, macros,
                    cancel.get(), variety, varVer, nullptr, {}, &resolvedSeq, false));
                if (loopRes->ok)
                    peaks = buildWaveformPeaks(loopRes->loopPcm);
            }
            cancel->throwIfCancelled();
            if (mySerial != safe->sourceSerial_.load(std::memory_order_acquire))
                return;

            std::shared_ptr<stable::DeviceStereoBuffer> devBuf;
            if (loopRes && loopRes->ok) {
                devBuf = std::make_shared<stable::DeviceStereoBuffer>(
                    stable::resampleStereoForDevice(loopRes->loopPcm, loopRes->sampleRate, devHz,
                                                    device::LoopPlaybackEngine::kMaxLoopFrames));
            }

            juce::MessageManager::callAsync(
                [safe, loaded, idx, kit, loopRes, peaks, devBuf, path, catOk, mySerial,
                 myRenderSerial, mySession, recordRecent, mode] {
                    if (!safe || safe->shuttingDown_.load()) return;
                    if (mySerial != safe->sourceSerial_.load(std::memory_order_acquire) ||
                        mySession != safe->sessionEpoch_) return;

                    safe->sourceDrop_.setBusyText({}, {});
                    bool hasTargetReady = false;
                    {
                        std::lock_guard<std::mutex> lock(safe->stateMutex_);
                        safe->sourceReader_ = loaded.reader;
                        safe->sourceIndex_ = idx;
                        safe->sourcePath_ = fsToUtf8(path);
                        safe->sourceDisplayName_ = loaded.displayName;
                        safe->sourceTotalFrames_ = loaded.totalFrames;
                        safe->sourceFirst_ = loaded.selectedFirstFrame;
                        safe->sourceEnd_ = loaded.selectedEndFrame;
                        safe->activeKit_ = kit;
                        safe->lastLoop_ = loopRes;
                        safe->lastResynth_.reset();
                        safe->lastPeaks_ = peaks;
                        safe->lastHitChoices_ = loopRes ? loopRes->hitChoices : std::vector<app::HitChoice>{};
                        if (loopRes) safe->lastResolvedSequence_ = loopRes->sequence;
                        else safe->lastResolvedSequence_.reset();
                        hasTargetReady = (safe->targetAnalysis_ != nullptr);
                    }
                    safe->sourceSelectionVersion_ = analysis::SelectionVersion::MultiV2;
                    safe->assemblyVersion_ = rendering::AssemblyVersion::LayersV1;
                    safe->shapeVersion_ = rendering::ShapeVersion::ShapeV2;
                    safe->variationVersion_ = rendering::VariationVersion::TakesV2;
                    safe->imprint_.version = rendering::ImprintVersion::ImprintV2;
                    safe->sequenceVersion_ = rhythm::SequenceVersion::PhraseV1;
                    safe->bodyLocks_ = {};
                    safe->attackLocks_ = {};
                    ++safe->sourceRev_;
                    ++safe->kitVersion_;
                    safe->renderSerialCounter_ = myRenderSerial;
                    safe->committedToken_ = safe->currentToken();
                    safe->markDirty();

                    if (recordRecent) {
                        safe->recentFiles_.push({fsToUtf8(path), core::Role::Source,
                                                 loaded.selectedFirstFrame, loaded.selectedEndFrame});
                        safe->savePreferences();
                    }

                    if (safe->mode_ == core::Mode::Resynth) {
                        if (hasTargetReady) {
                            safe->clearTransportForMissingModeInput();
                            safe->requestRender(false, false);
                        } else {
                            safe->clearTransportForMissingModeInput();
                            safe->setMessage(v1::Key::NeedTarget, StatusBadge::Ready);
                        }
                    } else if (loopRes && loopRes->ok && mode == core::Mode::Drumulize &&
                               myRenderSerial == safe->renderSerial_) {
                        safe->waveformView_.setPeaks(peaks, false);
                        safe->waveformView_.setProcessingMessage({});
                        if (devBuf && !devBuf->left.empty()) {
                            const auto ticket = ++safe->nextTicket_;
                            stable::Delivery d{safe->committedToken_, safe->deviceEpoch_.load(), ticket};
                            const bool ok = safe->player_.submitLoop(
                                devBuf->left.data(), devBuf->right.data(), devBuf->left.size(),
                                devBuf->deviceHz, ticket, false);
                            if (!safe->handoff_.submitted(d, ok)) {
                                safe->retryDelivery_ = ReadyDelivery{d, devBuf, false};
                            }
                        }
                        safe->recordCurrentResultInHistory();
                        safe->prepareDragCacheAsync();
                        safe->setMessage(v1::Key::ReadyLoop, StatusBadge::Ready);
                    } else if (!catOk) {
                        safe->setMessage(v1::Key::ReadyKit, StatusBadge::Error, {},
                                         core::ErrorCode::CatalogMissing);
                    } else {
                        safe->requestRender(false, false);
                    }
                    safe->refreshLanguage();
                    safe->updateLayoutAndVisibility();
                });
        } catch (const core::EngineError& e) {
            if (!safe || safe->shuttingDown_.load())
                return;
            if (mySerial != safe->sourceSerial_.load(std::memory_order_acquire))
                return;
            if (e.code() == core::ErrorCode::Cancelled)
                return;
            const auto key = v1::errorText(e.code()).value_or(v1::Key::Unknown);
            const std::string detail = e.what();
            const auto code = e.code();
            juce::MessageManager::callAsync([safe, key, detail, code, mySerial] {
                if (!safe || mySerial != safe->sourceSerial_.load(std::memory_order_acquire)) return;
                safe->sourceDrop_.setBusyText({}, {});
                safe->setMessage(key, StatusBadge::Error, detail, code);
                safe->updateLayoutAndVisibility();
            });
        } catch (const std::exception& e) {
            if (!safe || safe->shuttingDown_.load())
                return;
            if (mySerial != safe->sourceSerial_.load(std::memory_order_acquire))
                return;
            const std::string detail = e.what();
            juce::MessageManager::callAsync([safe, detail, mySerial] {
                if (!safe || mySerial != safe->sourceSerial_.load(std::memory_order_acquire)) return;
                safe->sourceDrop_.setBusyText({}, {});
                safe->setMessage(v1::Key::Unknown, StatusBadge::Error, detail, core::ErrorCode::InputInvalid);
                safe->updateLayoutAndVisibility();
            });
        }
    });
}

void MainComponent::requestLoadTarget(const std::filesystem::path& path, core::Frame f0,
                                      core::Frame f1, bool checkRange, bool recordRecent) {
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

    const auto mySession = sessionEpoch_;
    auto busyTok = std::make_shared<BusyToken>(targetInFlight_, activeBusyCount_);
    workStartTime_ = std::chrono::steady_clock::now();
    hasActiveError_ = false;
    targetDrop_.setBusyText(u8(fsToUtf8(path.filename())), textFor(v1::Key::LoadingTarget));
    updateBusyStatusText();
    updateLayoutAndVisibility();

    juce::Component::SafePointer<MainComponent> safe(this);
    inputWorker_->post([safe, prep = preparation_, path, f0, f1, mySerial, mySession, recordRecent,
                        cancel, busyTok] {
        try {
            if (!safe || safe->shuttingDown_.load())
                return;
            auto loaded = loadAudioFile(path, core::Role::Target, f0, f1, cancel.get());
            auto ta = prep->target(*loaded.reader, cancel.get());
            cancel->throwIfCancelled();
            if (mySerial != safe->targetSerial_.load(std::memory_order_acquire))
                return;

            juce::MessageManager::callAsync(
                [safe, loaded, ta, path, mySerial, mySession, recordRecent] {
                    if (!safe || safe->shuttingDown_.load()) return;
                    if (mySerial != safe->targetSerial_.load(std::memory_order_acquire) ||
                        mySession != safe->sessionEpoch_) return;

                    safe->targetDrop_.setBusyText({}, {});
                    bool hasSrc = false;
                    {
                        std::lock_guard<std::mutex> lock(safe->stateMutex_);
                        safe->targetReader_ = loaded.reader;
                        safe->targetAnalysis_ = ta;
                        safe->targetPath_ = fsToUtf8(path);
                        safe->targetDisplayName_ = loaded.displayName;
                        safe->targetTotalFrames_ = loaded.totalFrames;
                        safe->targetFirst_ = loaded.selectedFirstFrame;
                        safe->targetEnd_ = loaded.selectedEndFrame;
                        safe->lastResynth_.reset();
                        hasSrc = (safe->sourceReader_ != nullptr && safe->sourceIndex_ != nullptr);
                    }
                    ++safe->targetRev_;
                    safe->markDirty();

                    if (recordRecent) {
                        safe->recentFiles_.push({fsToUtf8(path), core::Role::Target,
                                                 loaded.selectedFirstFrame, loaded.selectedEndFrame});
                        safe->savePreferences();
                    }

                    safe->refreshLanguage();
                    safe->updateLayoutAndVisibility();
                    if (hasSrc && safe->mode_ == core::Mode::Resynth) {
                        safe->requestRender(false, false);
                    } else if (!hasSrc) {
                        safe->setMessage(v1::Key::NeedSource, StatusBadge::Ready);
                    }
                });
        } catch (const core::EngineError& e) {
            if (!safe || safe->shuttingDown_.load())
                return;
            if (mySerial != safe->targetSerial_.load(std::memory_order_acquire))
                return;
            if (e.code() == core::ErrorCode::Cancelled)
                return;
            const auto key = v1::errorText(e.code()).value_or(v1::Key::Unknown);
            const std::string detail = e.what();
            const auto code = e.code();
            juce::MessageManager::callAsync([safe, key, detail, code, mySerial] {
                if (!safe || mySerial != safe->targetSerial_.load(std::memory_order_acquire)) return;
                safe->targetDrop_.setBusyText({}, {});
                safe->setMessage(key, StatusBadge::Error, detail, code);
                safe->updateLayoutAndVisibility();
            });
        } catch (const std::exception& e) {
            if (!safe || safe->shuttingDown_.load())
                return;
            if (mySerial != safe->targetSerial_.load(std::memory_order_acquire))
                return;
            const std::string detail = e.what();
            juce::MessageManager::callAsync([safe, detail, mySerial] {
                if (!safe || mySerial != safe->targetSerial_.load(std::memory_order_acquire)) return;
                safe->targetDrop_.setBusyText({}, {});
                safe->setMessage(v1::Key::Unknown, StatusBadge::Error, detail, core::ErrorCode::InputInvalid);
                safe->updateLayoutAndVisibility();
            });
        }
    });
}

void MainComponent::requestReselectSensitivity() {
    std::shared_ptr<io::SourceReader> sr;
    std::shared_ptr<const analysis::TargetAnalysis> ta;
    app::ActiveKit prevKit;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        sr = sourceReader_;
        ta = targetAnalysis_;
        prevKit = activeKit_;
    }
    if (!sr) return;

    auto cancel = std::make_shared<core::CancelToken>();
    const auto mySerial = ++renderSerial_;
    renderSerialCounter_ = mySerial;
    {
        std::lock_guard<std::mutex> lock(cancelMutex_);
        if (renderCancel_) {
            renderCancel_->cancel();
            ++preparation_->stats.cancellations;
        }
        renderCancel_ = cancel;
    }

    pendingChanges_.add(stable::EditParam::Sensitivity);
    ++controlsVersion_;
    const auto myToken = currentToken();

    analysis::IndexOptions iopts;
    iopts.regions = 12;
    iopts.sensitivity = sensitivity_;
    iopts.selection = sourceSelectionVersion_;
    // Preserve locked, body-locked, and currently selected kit contributor IDs across sensitivity changes (P1/P2)!
    for (int i = 0; i < app::kKitSlotCount; ++i) {
        const auto& sl = prevKit.slots[static_cast<std::size_t>(i)];
        const bool fullL = kitLocked_ || slotLocks_[static_cast<std::size_t>(i)];
        const bool bodyL = bodyLocks_[static_cast<std::size_t>(i)];
        if (!sl.candidateId.empty() && (fullL || bodyL || sl.filled)) {
            iopts.protectedCandidateIds.push_back(sl.candidateId);
        }
        if (fullL) {
            for (const auto& optL : sl.plan.layers) {
                if (optL.has_value() && !optL->candidateId.empty()) {
                    iopts.protectedCandidateIds.push_back(optL->candidateId);
                }
            }
            // SOUND-P4 §5: Protect all locked take Body and contributor IDs across P1 reselection!
            for (const auto& t : sl.takes) {
                if (!t.plan.bodyId.empty()) iopts.protectedCandidateIds.push_back(t.plan.bodyId);
                for (const auto& optL : t.plan.layers) {
                    if (optL.has_value() && !optL->candidateId.empty()) {
                        iopts.protectedCandidateIds.push_back(optL->candidateId);
                    }
                }
            }
        }
    }

    const auto mode = mode_;
    const auto macros = macros_;
    const auto fid = fidelity_;
    const double variety = variety_;
    const auto varVer = variationVersion_;
    const auto impSet = imprint_;
    const auto bpmMilli = bpmMilli_;
    const auto bars = bars_;
    const auto rSeed = rhythmSeed_;
    const auto rRev = rhythmRev_;
    const auto kSeed = kitSeed_;
    const auto kRev = kitRev_;
    const auto rId = rhythmId_;
    const auto kLocked = kitLocked_;
    const auto sLocks = slotLocks_;
    const auto bLocks = bodyLocks_;
    const auto aLocks = attackLocks_;
    const auto seqVer = sequenceVersion_;
    const auto savedSeq = lastResolvedSequence_;
    const auto asmVer = assemblyVersion_;
    const auto shpVer = shapeVersion_;
    const auto catCopy = catalog_;
    const bool catOk = catalogLoaded_;
    const int devHz = std::max(8000, currentDeviceRate_.load(std::memory_order_acquire));

    auto busyTok = std::make_shared<BusyToken>(renderInFlight_, activeBusyCount_);
    workStartTime_ = std::chrono::steady_clock::now();
    hasActiveError_ = false;
    updateBusyStatusText();

    juce::Component::SafePointer<MainComponent> safe(this);
    renderWorker_->post([safe, prep = preparation_, cancel, busyTok, sr, ta, prevKit, iopts, mySerial,
                         myToken, mode, macros, fid, variety, varVer, impSet, bpmMilli, bars, rSeed,
                         rRev, kSeed, kRev, rId, kLocked, sLocks, bLocks, aLocks, seqVer, savedSeq,
                         asmVer, shpVer, catCopy, catOk, devHz] {
        try {
            if (!safe || safe->shuttingDown_.load()) return;
            auto idx = prep->scan(*sr, iopts, cancel.get());
            cancel->throwIfCancelled();
            if (mySerial != safe->renderSerial_.load(std::memory_order_acquire)) return;
            if (idx->silent) throw core::EngineError(core::ErrorCode::Silent, "Source is silent");
            if (idx->candidates.empty()) throw core::EngineError(core::ErrorCode::NoCandidate, "No candidates");

            std::vector<std::string> forcedIds;
            for (int i = 0; i < app::kKitSlotCount; ++i) {
                const auto& sl = prevKit.slots[static_cast<std::size_t>(i)];
                forcedIds.push_back((kLocked || sLocks[static_cast<std::size_t>(i)]) ? sl.candidateId : "");
            }
            auto kit = app::buildActiveKit(*sr, *idx, macros, kSeed, kRev, &prevKit, kLocked, sLocks,
                                           forcedIds, cancel.get(), prep.get(), asmVer, bLocks, {},
                                           shpVer, false, impSet, aLocks);
            cancel->throwIfCancelled();

            if (mode == core::Mode::Drumulize) {
                if (!catOk) throw core::EngineError(core::ErrorCode::CatalogMissing, "Rhythm catalog missing");
                const auto* pat = catCopy.findById(rId);
                if (!pat) pat = &catCopy.selectDeterministic(rSeed, rRev, bars);
                const auto resolvedSeq =
                    (savedSeq && savedSeq->bars == bars && savedSeq->basePatternId == pat->id)
                        ? *savedSeq
                        : rhythm::resolveSequence(catCopy, *pat, bars, rSeed, rRev, seqVer);
                app::prepareLoopTakes(*sr, *idx, kit, *pat, bpmMilli, bars, macros, kSeed, variety,
                                      varVer, asmVer, shpVer, prep.get(), cancel.get(), nullptr,
                                      false, {}, impSet, &resolvedSeq);
                auto lp = std::make_shared<app::LoopRenderResult>(app::renderDrumulizeLoop(
                    kit, *pat, catCopy.version(), bpmMilli, bars, rSeed, rRev, kRev, macros,
                    cancel.get(), variety, varVer, nullptr, {}, &resolvedSeq, false));
                cancel->throwIfCancelled();
                if (!lp->ok) throw core::EngineError(lp->status, lp->reason);
                auto peaks = buildWaveformPeaks(lp->loopPcm);
                auto devBuf = std::make_shared<stable::DeviceStereoBuffer>(
                    stable::resampleStereoForDevice(lp->loopPcm, lp->sampleRate, devHz,
                                                    device::LoopPlaybackEngine::kMaxLoopFrames));
                juce::MessageManager::callAsync([safe, idx, kit, lp, peaks, devBuf, mySerial, myToken] {
                    if (!safe || safe->shuttingDown_.load()) return;
                    if (mySerial != safe->renderSerial_.load(std::memory_order_acquire) ||
                        safe->mode_ != core::Mode::Drumulize) return;
                    {
                        std::lock_guard<std::mutex> lock(safe->stateMutex_);
                        safe->sourceIndex_ = idx;
                        safe->activeKit_ = kit;
                        safe->lastLoop_ = lp;
                        safe->lastResynth_.reset();
                        safe->lastPeaks_ = peaks;
                        safe->lastHitChoices_ = lp->hitChoices;
                        safe->lastResolvedSequence_ = lp->sequence;
                    }
                    safe->committedToken_ = myToken;
                    const auto ticket = ++safe->nextTicket_;
                    stable::Delivery d{myToken, safe->deviceEpoch_.load(), ticket};
                    const bool ok = safe->player_.submitLoop(devBuf->left.data(), devBuf->right.data(),
                                                             devBuf->left.size(), devBuf->deviceHz,
                                                             ticket, false);
                    if (!safe->handoff_.submitted(d, ok)) {
                        safe->retryDelivery_ = ReadyDelivery{d, devBuf, false};
                    }
                    safe->pendingChanges_.clear();
                    safe->waveformView_.setPeaks(peaks, false);
                    safe->recordCurrentResultInHistory();
                    safe->prepareDragCacheAsync();
                    safe->setMessage(v1::Key::ReadyLoop, StatusBadge::Ready);
                    safe->refreshLanguage();
                    safe->updateLayoutAndVisibility();
                });
            } else if (ta) {
                const int fs = sr->info().engineHz;
                std::vector<rendering::SourceMaterial> pool;
                for (const auto& c : idx->candidates) {
                    pool.push_back(prep->material(*sr, *idx, c, macros, cancel.get(), asmVer, shpVer, impSet));
                }
                const double effVar = (varVer != rendering::VariationVersion::OffV0) ? variety : 0.0;
                auto surfProv = prep->makeTransferSurfaceProvider(*sr, *idx, macros, cancel.get(),
                                                                  asmVer, shpVer, impSet);
                auto rs = std::make_shared<rendering::ResynthResult>(
                    rendering::renderResynth(*ta, pool, fs, fid, macros, cancel.get(), effVar, kSeed,
                                             surfProv));
                cancel->throwIfCancelled();
                if (!rs->ok || rs->status != core::ErrorCode::Ok) {
                    throw core::EngineError(rs->status, rs->reason);
                }
                auto peaks = buildWaveformPeaks(rs->pcm);
                auto devBuf = std::make_shared<stable::DeviceStereoBuffer>(
                    stable::resampleStereoForDevice(rs->pcm, fs, devHz,
                                                    device::LoopPlaybackEngine::kMaxLoopFrames));
                juce::MessageManager::callAsync([safe, idx, kit, rs, fs, peaks, devBuf, mySerial, myToken] {
                    if (!safe || safe->shuttingDown_.load()) return;
                    if (mySerial != safe->renderSerial_.load(std::memory_order_acquire) ||
                        safe->mode_ != core::Mode::Resynth) return;
                    {
                        std::lock_guard<std::mutex> lock(safe->stateMutex_);
                        safe->sourceIndex_ = idx;
                        safe->activeKit_ = kit;
                        safe->lastResynth_ = rs;
                        safe->lastResynthHz_ = fs;
                        safe->lastPeaks_ = peaks;
                    }
                    safe->committedToken_ = myToken;
                    const auto ticket = ++safe->nextTicket_;
                    stable::Delivery d{myToken, safe->deviceEpoch_.load(), ticket};
                    const bool ok = safe->player_.submitLoop(devBuf->left.data(), devBuf->right.data(),
                                                             devBuf->left.size(), devBuf->deviceHz,
                                                             ticket, false);
                    if (!safe->handoff_.submitted(d, ok)) {
                        safe->retryDelivery_ = ReadyDelivery{d, devBuf, false};
                    }
                    safe->pendingChanges_.clear();
                    safe->waveformView_.setPeaks(peaks, true);
                    safe->recordCurrentResultInHistory();
                    safe->prepareDragCacheAsync();
                    safe->setMessage(v1::Key::ReadyResynth, StatusBadge::Ready);
                    safe->refreshLanguage();
                    safe->updateLayoutAndVisibility();
                });
            } else {
                juce::MessageManager::callAsync([safe, idx, kit, mySerial] {
                    if (!safe || mySerial != safe->renderSerial_.load(std::memory_order_acquire)) return;
                    {
                        std::lock_guard<std::mutex> lock(safe->stateMutex_);
                        safe->sourceIndex_ = idx;
                        safe->activeKit_ = kit;
                    }
                    safe->pendingChanges_.clear();
                    safe->setMessage(v1::Key::NeedTarget, StatusBadge::Ready);
                    safe->refreshLanguage();
                    safe->updateLayoutAndVisibility();
                });
            }
        } catch (const core::EngineError& e) {
            if (!safe || safe->shuttingDown_.load() || e.code() == core::ErrorCode::Cancelled) return;
            if (mySerial != safe->renderSerial_.load(std::memory_order_acquire)) return;
            const auto key = v1::errorText(e.code()).value_or(v1::Key::Unknown);
            const std::string detail = e.what();
            const auto code = e.code();
            juce::MessageManager::callAsync([safe, key, detail, code, mySerial] {
                if (!safe || mySerial != safe->renderSerial_.load(std::memory_order_acquire)) return;
                safe->pendingChanges_.clear();
                safe->setMessage(key, StatusBadge::Error, detail, code);
                safe->updateLayoutAndVisibility();
            });
        }
    });
}

void MainComponent::requestReplaceSurface(int slotIdx) {
    if (slotIdx < 0 || slotIdx >= app::kKitSlotCount || !sourceReader_ || !sourceIndex_) return;
    if (kitLocked_ || slotLocks_[static_cast<std::size_t>(slotIdx)]) {
        setMessage(v1::Key::NoSurfaceAlternative, StatusBadge::Error, {}, core::ErrorCode::NoAlternative);
        return;
    }

    auto undoSnap = captureUndo();
    auto cancel = std::make_shared<core::CancelToken>();
    const auto mySerial = ++renderSerial_;
    renderSerialCounter_ = mySerial;
    {
        std::lock_guard<std::mutex> lock(cancelMutex_);
        if (renderCancel_) renderCancel_->cancel();
        renderCancel_ = cancel;
    }

    ++kitVersion_;
    pendingChanges_.add(static_cast<stable::EditParam>(static_cast<int>(stable::EditParam::Slot0) + slotIdx));
    const auto myToken = currentToken();

    const auto rId = rhythmId_;
    const auto rSeed = rhythmSeed_;
    const auto rRev = rhythmRev_;
    const auto kSeed = kitSeed_;
    const auto kRev = kitRev_;
    const auto bars = bars_;
    const auto bpmMilli = bpmMilli_;
    const auto macros = macros_;
    const auto asmVer = assemblyVersion_;
    const auto shpVer = shapeVersion_;
    const double variety = variety_;
    const auto varVer = variationVersion_;
    const auto impSet = imprint_;
    const auto seqVer = sequenceVersion_;
    const auto savedSeq = lastResolvedSequence_;
    const auto catCopy = catalog_;
    const bool waitBoundary = (swapMode_ == stable::SwapMode::LoopEnd) &&
                              player_.isPlaying() && player_.isLooping();
    const int devHz = std::max(8000, currentDeviceRate_.load(std::memory_order_acquire));

    std::shared_ptr<io::SourceReader> sr;
    std::shared_ptr<const analysis::SourceIndex> si;
    app::ActiveKit prevKit;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        sr = sourceReader_;
        si = sourceIndex_;
        prevKit = activeKit_;
    }

    auto busyTok = std::make_shared<BusyToken>(renderInFlight_, activeBusyCount_);
    workStartTime_ = std::chrono::steady_clock::now();
    hasActiveError_ = false;
    updateBusyStatusText();

    juce::Component::SafePointer<MainComponent> safe(this);
    renderWorker_->post([safe, prep = preparation_, cancel, undoSnap, mySerial, myToken, waitBoundary,
                         slotIdx, rId, rSeed, rRev, kSeed, kRev, bars, bpmMilli, macros, asmVer,
                         shpVer, variety, varVer, impSet, seqVer, savedSeq, catCopy, devHz, sr, si,
                         prevKit, busyTok] {
        try {
            if (!safe || safe->shuttingDown_.load()) return;
            app::ActiveKit nextKit = prevKit;
            core::ErrorCode code = core::ErrorCode::Ok;
            std::string reason;
            // C2: Material XY selection bias applies ONLY on explicit New Kit / slot replace / surface replace!
            if (!app::replaceSlotSurface(*sr, *si, macros, kSeed,
                                         static_cast<rhythm::SlotRole>(slotIdx), nextKit, code, reason,
                                         prep.get(), cancel.get(), shpVer, impSet, true)) {
                throw core::EngineError(code, reason);
            }
            const auto* pat = catCopy.findById(rId);
            if (!pat) throw core::EngineError(core::ErrorCode::CatalogInvalid, "Pattern missing");
            const auto resolvedSeq =
                (savedSeq && savedSeq->bars == bars && savedSeq->basePatternId == pat->id)
                    ? *savedSeq
                    : rhythm::resolveSequence(catCopy, *pat, bars, rSeed, rRev, seqVer);
            app::prepareLoopTakes(*sr, *si, nextKit, *pat, bpmMilli, bars, macros, kSeed, variety,
                                  varVer, asmVer, shpVer, prep.get(), cancel.get(), nullptr, false,
                                  {}, impSet, &resolvedSeq);
            auto lp = std::make_shared<app::LoopRenderResult>(app::renderDrumulizeLoop(
                nextKit, *pat, catCopy.version(), bpmMilli, bars, rSeed, rRev, kRev, macros,
                cancel.get(), variety, varVer, nullptr, {}, &resolvedSeq, false));
            cancel->throwIfCancelled();
            if (mySerial != safe->renderSerial_.load(std::memory_order_acquire)) return;

            auto peaks = buildWaveformPeaks(lp->loopPcm);
            auto devBuf = std::make_shared<stable::DeviceStereoBuffer>(
                stable::resampleStereoForDevice(lp->loopPcm, lp->sampleRate, devHz,
                                                device::LoopPlaybackEngine::kMaxLoopFrames));
            juce::MessageManager::callAsync(
                [safe, undoSnap, nextKit, lp, peaks, devBuf, mySerial, myToken, waitBoundary,
                 busyTok]() mutable {
                    if (!safe || safe->shuttingDown_.load()) return;
                    if (mySerial != safe->renderSerial_.load(std::memory_order_acquire)) return;
                    safe->pushUndo(undoSnap);
                    safe->markDirty();
                    {
                        std::lock_guard<std::mutex> lock(safe->stateMutex_);
                        safe->activeKit_ = nextKit;
                        safe->lastLoop_ = lp;
                        safe->lastPeaks_ = peaks;
                        safe->lastHitChoices_ = lp->hitChoices;
                    }
                    safe->committedToken_ = myToken;
                    const auto ticket = ++safe->nextTicket_;
                    stable::Delivery d{myToken, safe->deviceEpoch_.load(), ticket};
                    const bool ok = safe->player_.submitLoop(
                        devBuf->left.data(), devBuf->right.data(), devBuf->left.size(),
                        devBuf->deviceHz, ticket, waitBoundary);
                    if (!safe->handoff_.submitted(d, ok)) {
                        safe->retryDelivery_ = ReadyDelivery{d, devBuf, waitBoundary};
                    }
                    safe->pendingChanges_.clear();
                    safe->waveformView_.setPeaks(peaks, false);
                    safe->recordCurrentResultInHistory();
                    safe->prepareDragCacheAsync();
                    safe->setMessage(v1::Key::ReadyLoop, StatusBadge::Ready);
                    busyTok.reset();
                    safe->refreshLanguage();
                    safe->updateLayoutAndVisibility();
                });
        } catch (const core::EngineError& e) {
            if (!safe || safe->shuttingDown_.load()) return;
            if (mySerial != safe->renderSerial_.load(std::memory_order_acquire)) return;
            if (e.code() == core::ErrorCode::Cancelled) return;
            const auto key = (e.code() == core::ErrorCode::NoAlternative)
                                 ? v1::Key::NoSurfaceAlternative
                                 : v1::errorText(e.code()).value_or(v1::Key::Unknown);
            const std::string detail = e.what();
            const auto code = e.code();
            juce::MessageManager::callAsync([safe, key, detail, code, mySerial, busyTok]() mutable {
                if (!safe || mySerial != safe->renderSerial_.load(std::memory_order_acquire)) return;
                safe->pendingChanges_.clear();
                safe->setMessage(key, StatusBadge::Error, detail, code);
                busyTok.reset();
                safe->updateLayoutAndVisibility();
            });
        }
    });
}

void MainComponent::auditionSlotLayer(int slotIdx, std::optional<rendering::Layer> onlyLayer) {
    if (slotIdx < 0 || slotIdx >= app::kKitSlotCount) return;
    std::shared_ptr<io::SourceReader> sr;
    std::shared_ptr<const analysis::SourceIndex> si;
    app::KitSlot slotCopy;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        sr = sourceReader_;
        si = sourceIndex_;
        slotCopy = activeKit_.slots[static_cast<std::size_t>(slotIdx)];
    }
    if (!sr || !si || !slotCopy.filled || !slotCopy.shot) return;
    if (!onlyLayer.has_value()) {
        previewKitSlot(slotIdx);
        return;
    }
    const auto plan = slotCopy.plan;
    const auto macros = macros_;
    const auto shpVer = shapeVersion_;
    const auto impSet = imprint_;
    const int srHz = slotCopy.shot->sampleRate;
    const int devHz = std::max(8000, currentDeviceRate_.load(std::memory_order_acquire));
    juce::Component::SafePointer<MainComponent> safe(this);
    auxWorker_->post([safe, prep = preparation_, sr, si, plan, onlyLayer, macros, shpVer, impSet, srHz, devHz] {
        try {
            const auto pcm = prep->auditionLayer(*sr, *si, plan, onlyLayer, macros, nullptr, shpVer, impSet);
            if (pcm.empty() || pcm[0].empty()) return;
            auto conv = std::make_shared<stable::DeviceStereoBuffer>(
                stable::resampleStereoForDevice(pcm, srHz, devHz,
                                                device::LoopPlaybackEngine::kMaxPreviewFrames));
            juce::MessageManager::callAsync([safe, conv] {
                if (!safe || conv->left.empty()) return;
                safe->player_.triggerPreview(conv->left.data(), conv->right.data(), conv->left.size());
            });
        } catch (...) {
        }
    });
}

void MainComponent::auditionSlotTake(int slotIdx, const std::string& takeId) {
    if (slotIdx < 0 || slotIdx >= app::kKitSlotCount || takeId.empty()) return;
    std::shared_ptr<const rendering::PreparedShot> shot;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        const auto& sl = activeKit_.slots[static_cast<std::size_t>(slotIdx)];
        for (const auto& t : sl.takes) {
            if (t.id == takeId && t.shot && !t.shot->pcm.empty() && !t.shot->pcm[0].empty()) {
                shot = t.shot;
                break;
            }
        }
    }
    if (!shot) return;
    const int devHz = std::max(8000, currentDeviceRate_.load(std::memory_order_acquire));
    juce::Component::SafePointer<MainComponent> safe(this);
    auxWorker_->post([safe, shot, devHz] {
        auto conv = std::make_shared<stable::DeviceStereoBuffer>(
            stable::resampleStereoForDevice(shot->pcm, shot->sampleRate, devHz,
                                            device::LoopPlaybackEngine::kMaxPreviewFrames));
        juce::MessageManager::callAsync([safe, conv] {
            if (!safe || conv->left.empty()) return;
            safe->player_.triggerPreview(conv->left.data(), conv->right.data(), conv->left.size());
        });
    });
}

void MainComponent::requestRender(bool isPreview, bool structuralSwap, stable::EditParam editParam) {
    if (!sourceReader_ || !sourceIndex_) return;
    auto cancel = std::make_shared<core::CancelToken>();
    const auto mySerial = ++renderSerial_;
    renderSerialCounter_ = mySerial;
    {
        std::lock_guard<std::mutex> lock(cancelMutex_);
        if (renderCancel_ && renderInFlight_.load() > 0) {
            renderCancel_->cancel();
            ++preparation_->stats.cancellations;
        }
        renderCancel_ = cancel;
    }

    if (editParam != stable::EditParam::None) pendingChanges_.add(editParam);
    ++controlsVersion_;
    const auto myToken = currentToken();
    const auto sig = macroSignature(mode_, bpmMilli_, bars_, macros_, fidelity_, variety_,
                                    variationVersion_, imprint_, sequenceVersion_,
                                    rhythmSeed_, kitSeed_, rhythmId_);

    const auto mode = mode_;
    const auto macros = macros_;
    const auto fid = fidelity_;
    const double variety = variety_;
    const auto varVer = variationVersion_;
    const auto impSet = imprint_;
    const auto seqVer = sequenceVersion_;
    const auto bpmMilli = bpmMilli_;
    const auto bars = bars_;
    const auto rSeed = rhythmSeed_;
    const auto rRev = rhythmRev_;
    const auto kSeed = kitSeed_;
    const auto kRev = kitRev_;
    const auto rId = rhythmId_;
    const auto kLocked = kitLocked_;
    const auto sLocks = slotLocks_;
    const auto asmVer = assemblyVersion_;
    const auto shpVer = shapeVersion_;
    const auto bLocks = bodyLocks_;
    const auto aLocks = attackLocks_;
    const auto catCopy = catalog_;
    const bool catOk = catalogLoaded_;
    const bool waitBoundary = structuralSwap && (swapMode_ == stable::SwapMode::LoopEnd) &&
                              player_.isPlaying() && player_.isLooping();
    const int devHz = std::max(8000, currentDeviceRate_.load(std::memory_order_acquire));
    const bool isMacroOnly =
        (editParam == stable::EditParam::Identity || editParam == stable::EditParam::Character ||
         editParam == stable::EditParam::Punch || editParam == stable::EditParam::Decay ||
         editParam == stable::EditParam::Dirt || editParam == stable::EditParam::Material ||
         editParam == stable::EditParam::Imprint);
    const bool keepTakePlans = isMacroOnly || kLocked;

    std::shared_ptr<io::SourceReader> sr;
    std::shared_ptr<const analysis::SourceIndex> si;
    std::shared_ptr<const analysis::TargetAnalysis> ta;
    app::ActiveKit prevKit;
    std::vector<app::HitChoice> prevChoices;
    std::optional<rhythm::ResolvedSequence> savedSeq;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        sr = sourceReader_;
        si = sourceIndex_;
        ta = targetAnalysis_;
        prevKit = activeKit_;
        if (isMacroOnly || editParam == stable::EditParam::Restore) {
            prevChoices = lastHitChoices_;
        }
        if (editParam != stable::EditParam::Bars && editParam != stable::EditParam::Seed) {
            savedSeq = lastResolvedSequence_;
        }
    }

    auto busyTok = std::make_shared<BusyToken>(renderInFlight_, activeBusyCount_);
    workStartTime_ = std::chrono::steady_clock::now();
    hasActiveError_ = false;
    updateBusyStatusText();

    juce::Component::SafePointer<MainComponent> safe(this);
    renderWorker_->post([safe, prep = preparation_, cancel, mySerial, myToken, sig, isPreview,
                         waitBoundary, mode, macros, fid, variety, varVer, impSet, seqVer, savedSeq,
                         bpmMilli, bars, rSeed, rRev, kSeed, kRev, rId, kLocked, sLocks, asmVer,
                         shpVer, bLocks, aLocks, keepTakePlans, prevChoices, catCopy, catOk, devHz,
                         sr, si, ta, prevKit, busyTok] {
        try {
            if (!safe || safe->shuttingDown_.load())
                return;
            if (mySerial != safe->renderSerial_.load(std::memory_order_acquire))
                return;

            if (mode == core::Mode::Drumulize) {
                if (!catOk) {
                    throw core::EngineError(core::ErrorCode::CatalogMissing, "Rhythm catalog missing");
                }
                const auto* pat = catCopy.findById(rId);
                if (!pat)
                    pat = &catCopy.selectDeterministic(rSeed, rRev, bars);
                const auto resolvedSeq =
                    (savedSeq && savedSeq->bars == bars && savedSeq->basePatternId == pat->id)
                        ? *savedSeq
                        : rhythm::resolveSequence(catCopy, *pat, bars, rSeed, rRev, seqVer);
                std::vector<std::string> forcedIds;
                for (const auto& sl : prevKit.slots)
                    forcedIds.push_back(sl.candidateId);
                // Preserve selected Body + Surface + Takes across internal re-renders while keeping user kitLocked distinct (SOUND-P4/P5 §5)!
                auto kit = app::buildActiveKit(*sr, *si, macros, kSeed, kRev, &prevKit, kLocked,
                                               sLocks, forcedIds, cancel.get(), prep.get(), asmVer,
                                               bLocks, {}, shpVer, true, impSet, aLocks);
                const auto* preserveCh = prevChoices.empty() ? nullptr : &prevChoices;
                app::prepareLoopTakes(*sr, *si, kit, *pat, bpmMilli, bars, macros, kSeed, variety,
                                      varVer, asmVer, shpVer, prep.get(), cancel.get(), preserveCh,
                                      keepTakePlans, {}, impSet, &resolvedSeq);
                auto lp = std::make_shared<app::LoopRenderResult>(app::renderDrumulizeLoop(
                    kit, *pat, catCopy.version(), bpmMilli, bars, rSeed, rRev, kRev, macros,
                    cancel.get(), variety, varVer, preserveCh, {}, &resolvedSeq, false));
                cancel->throwIfCancelled();
                if (mySerial != safe->renderSerial_.load(std::memory_order_acquire))
                    return;
                if (!lp->ok)
                    throw core::EngineError(lp->status, lp->reason);

                auto peaks = buildWaveformPeaks(lp->loopPcm);
                auto devBuf = std::make_shared<stable::DeviceStereoBuffer>(
                    stable::resampleStereoForDevice(lp->loopPcm, lp->sampleRate, devHz,
                                                    device::LoopPlaybackEngine::kMaxLoopFrames));
                juce::MessageManager::callAsync(
                    [safe, kit, lp, peaks, devBuf, mySerial, myToken, sig, isPreview, waitBoundary, busyTok]() mutable {
                        if (!safe || safe->shuttingDown_.load()) return;
                        if (mySerial != safe->renderSerial_.load(std::memory_order_acquire) ||
                            !stable::accepts(safe->currentToken(), myToken)) {
                            ++safe->preparation_->stats.discarded;
                            return;
                        }
                        ++safe->preparation_->stats.published;

                        if (isPreview) {
                            safe->lastPreviewSignature_ = sig;
                            safe->previewRenderedSameAsEnd_ = true;
                        }
                        {
                            std::lock_guard<std::mutex> lock(safe->stateMutex_);
                            safe->activeKit_ = kit;
                            safe->lastLoop_ = lp;
                            safe->lastPeaks_ = peaks;
                            safe->lastHitChoices_ = lp->hitChoices;
                            safe->lastResolvedSequence_ = lp->sequence;
                        }
                        safe->committedToken_ = myToken;
                        const auto ticket = ++safe->nextTicket_;
                        stable::Delivery d{myToken, safe->deviceEpoch_.load(), ticket};
                        const bool ok = safe->player_.submitLoop(
                            devBuf->left.data(), devBuf->right.data(), devBuf->left.size(),
                            devBuf->deviceHz, ticket, waitBoundary);
                        if (!safe->handoff_.submitted(d, ok)) {
                            safe->retryDelivery_ = ReadyDelivery{d, devBuf, waitBoundary};
                        }
                        safe->waveformView_.setPeaks(peaks, false);
                        safe->waveformView_.setProcessingMessage({});
                        if (!isPreview) {
                            safe->pendingChanges_.clear();
                            safe->recordCurrentResultInHistory();
                            safe->prepareDragCacheAsync();
                            safe->setMessage(v1::Key::ReadyLoop, StatusBadge::Ready);
                        }
                        busyTok.reset();
                        safe->refreshLanguage();
                        safe->updateLayoutAndVisibility();
                    });
            } else {
                if (!ta) {
                    juce::MessageManager::callAsync([safe, mySerial, myToken] {
                        if (!safe || mySerial != safe->renderSerial_ ||
                            !stable::accepts(safe->currentToken(), myToken))
                            return;
                        safe->setMessage(v1::Key::NeedTarget, StatusBadge::Ready);
                        safe->updateLayoutAndVisibility();
                    });
                    return;
                }
                const int fs = sr->info().engineHz;
                std::vector<rendering::SourceMaterial> pool;
                for (const auto& c : si->candidates) {
                    cancel->throwIfCancelled();
                    pool.push_back(prep->material(*sr, *si, c, macros, cancel.get(), asmVer, shpVer, impSet));
                }
                const double effVar = (varVer != rendering::VariationVersion::OffV0) ? variety : 0.0;
                auto surfProv = prep->makeTransferSurfaceProvider(*sr, *si, macros, cancel.get(),
                                                                  asmVer, shpVer, impSet);
                auto rs = std::make_shared<rendering::ResynthResult>(
                    rendering::renderResynth(*ta, pool, fs, fid, macros, cancel.get(), effVar, kSeed,
                                             surfProv));
                cancel->throwIfCancelled();
                if (mySerial != safe->renderSerial_.load(std::memory_order_acquire))
                    return;
                if (!rs->ok || rs->status != core::ErrorCode::Ok) {
                    throw core::EngineError(rs->status, rs->reason);
                }

                auto peaks = buildWaveformPeaks(rs->pcm);
                auto devBuf = std::make_shared<stable::DeviceStereoBuffer>(
                    stable::resampleStereoForDevice(rs->pcm, fs, devHz,
                                                    device::LoopPlaybackEngine::kMaxLoopFrames));
                juce::MessageManager::callAsync(
                    [safe, rs, fs, peaks, devBuf, mySerial, myToken, sig, isPreview, busyTok]() mutable {
                        if (!safe || safe->shuttingDown_.load()) return;
                        if (mySerial != safe->renderSerial_.load(std::memory_order_acquire) ||
                            !stable::accepts(safe->currentToken(), myToken)) {
                            ++safe->preparation_->stats.discarded;
                            return;
                        }
                        ++safe->preparation_->stats.published;

                        if (isPreview) {
                            safe->lastPreviewSignature_ = sig;
                            safe->previewRenderedSameAsEnd_ = true;
                        }
                        {
                            std::lock_guard<std::mutex> lock(safe->stateMutex_);
                            safe->lastResynth_ = rs;
                            safe->lastResynthHz_ = fs;
                            safe->lastPeaks_ = peaks;
                        }
                        safe->committedToken_ = myToken;
                        const auto ticket = ++safe->nextTicket_;
                        stable::Delivery d{myToken, safe->deviceEpoch_.load(), ticket};
                        const bool ok = safe->player_.submitLoop(
                            devBuf->left.data(), devBuf->right.data(), devBuf->left.size(),
                            devBuf->deviceHz, ticket, false);
                        if (!safe->handoff_.submitted(d, ok)) {
                            safe->retryDelivery_ = ReadyDelivery{d, devBuf, false};
                        }
                        safe->waveformView_.setPeaks(peaks, true);
                        safe->waveformView_.setProcessingMessage({});
                        if (!isPreview) {
                            safe->pendingChanges_.clear();
                            safe->recordCurrentResultInHistory();
                            safe->prepareDragCacheAsync();
                            safe->setMessage(v1::Key::ReadyResynth, StatusBadge::Ready);
                        }
                        busyTok.reset();
                        safe->refreshLanguage();
                        safe->updateLayoutAndVisibility();
                    });
            }
        } catch (const core::EngineError& e) {
            if (!safe || safe->shuttingDown_.load())
                return;
            if (mySerial != safe->renderSerial_.load(std::memory_order_acquire))
                return;
            if (e.code() == core::ErrorCode::Cancelled)
                return;
            const auto key = v1::errorText(e.code()).value_or(v1::Key::Unknown);
            const std::string detail = e.what();
            const auto code = e.code();
            juce::MessageManager::callAsync([safe, key, detail, code, mySerial] {
                if (!safe || mySerial != safe->renderSerial_.load(std::memory_order_acquire)) return;
                safe->pendingChanges_.clear();
                safe->setMessage(key, StatusBadge::Error, detail, code);
                safe->updateLayoutAndVisibility();
            });
        } catch (const std::exception& e) {
            if (!safe || safe->shuttingDown_.load())
                return;
            if (mySerial != safe->renderSerial_.load(std::memory_order_acquire))
                return;
            const std::string detail = e.what();
            juce::MessageManager::callAsync([safe, detail, mySerial] {
                if (!safe || mySerial != safe->renderSerial_.load(std::memory_order_acquire)) return;
                safe->pendingChanges_.clear();
                safe->setMessage(v1::Key::Unknown, StatusBadge::Error, detail, core::ErrorCode::InputInvalid);
                safe->updateLayoutAndVisibility();
            });
        }
    });
}

void MainComponent::requestVariation(bool newRhythm, bool newKit, int singleSlot) {
    if (!sourceReader_ || !sourceIndex_) return;
    const bool doRhythm = newRhythm && !rhythmLocked_ && catalogLoaded_;
    const bool doKit = newKit && !kitLocked_;
    const bool doSlot = (singleSlot >= 0) && !kitLocked_ &&
                        !slotLocks_[static_cast<std::size_t>(singleSlot)];
    if (!doRhythm && !doKit && !doSlot) {
        setMessage(v1::Key::NoAlternative, StatusBadge::Error, {}, core::ErrorCode::NoAlternative);
        return;
    }

    auto undoSnap = captureUndo();
    auto cancel = std::make_shared<core::CancelToken>();
    const auto mySerial = ++renderSerial_;
    renderSerialCounter_ = mySerial;
    {
        std::lock_guard<std::mutex> lock(cancelMutex_);
        if (renderCancel_) renderCancel_->cancel();
        renderCancel_ = cancel;
    }

    // Record user intent IMMEDIATELY so subsequent macro edit never loses kit/rhythm change (P0 §2.1)!
    if (doRhythm) {
        ++rhythmRev_;
        ++rhythmVersion_;
        pendingChanges_.add(stable::EditParam::Rhythm);
    }
    if (doKit || doSlot) {
        ++kitRev_;
        ++kitVersion_;
        pendingChanges_.add(doSlot ? static_cast<stable::EditParam>(
                                         static_cast<int>(stable::EditParam::Slot0) + singleSlot)
                                   : stable::EditParam::Kit);
    }

    const auto prevRhythmId = rhythmId_;
    const auto rSeed = rhythmSeed_;
    const auto nextRRev = rhythmRev_;
    const auto kSeed = kitSeed_;
    const auto nextKRev = kitRev_;
    const auto bars = bars_;
    const auto bpmMilli = bpmMilli_;
    const auto macros = macros_;
    const auto slotLocks = slotLocks_;
    const auto bodyLocks = bodyLocks_;
    const auto attackLocks = attackLocks_;
    const auto asmVer = assemblyVersion_;
    const auto shpVer = shapeVersion_;
    const double variety = variety_;
    const auto varVer = variationVersion_;
    const auto impSet = imprint_;
    const auto seqVer = sequenceVersion_;
    const bool keepLockedTakes = kitLocked_ && !doKit && !doSlot;
    const auto catCopy = catalog_;
    const auto myToken = currentToken();
    const bool waitBoundary = (swapMode_ == stable::SwapMode::LoopEnd) &&
                              player_.isPlaying() && player_.isLooping();
    const int devHz = std::max(8000, currentDeviceRate_.load(std::memory_order_acquire));

    std::shared_ptr<io::SourceReader> sr;
    std::shared_ptr<const analysis::SourceIndex> si;
    app::ActiveKit prevKit;
    std::optional<rhythm::ResolvedSequence> prevSeq;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        sr = sourceReader_;
        si = sourceIndex_;
        prevKit = activeKit_;
        prevSeq = lastResolvedSequence_;
    }

    auto busyTok = std::make_shared<BusyToken>(renderInFlight_, activeBusyCount_);
    workStartTime_ = std::chrono::steady_clock::now();
    hasActiveError_ = false;
    updateBusyStatusText();

    juce::Component::SafePointer<MainComponent> safe(this);
    renderWorker_->post([safe, prep = preparation_, cancel, undoSnap, mySerial, myToken, waitBoundary,
                         doRhythm, doKit, doSlot, singleSlot, prevRhythmId, rSeed, nextRRev, kSeed,
                         nextKRev, bars, bpmMilli, macros, slotLocks, bodyLocks, attackLocks, asmVer,
                         shpVer, variety, varVer, impSet, seqVer, prevSeq, keepLockedTakes, catCopy,
                         devHz, sr, si, prevKit, busyTok] {
        try {
            if (!safe || safe->shuttingDown_.load())
                return;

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
                nextKit.slots[static_cast<std::size_t>(singleSlot)].bodyLocked =
                    bodyLocks[static_cast<std::size_t>(singleSlot)];
                nextKit.slots[static_cast<std::size_t>(singleSlot)].attackLocked =
                    attackLocks[static_cast<std::size_t>(singleSlot)];
                if (!app::replaceSingleKitSlot(*sr, *si, macros, kSeed, nextKRev,
                                               static_cast<rhythm::SlotRole>(singleSlot), nextKit, code,
                                               reason, prep.get(), cancel.get(), asmVer, shpVer, impSet,
                                               true)) {
                    throw core::EngineError(code, reason);
                }
            } else if (doKit) {
                nextKit = app::buildActiveKit(*sr, *si, macros, kSeed, nextKRev, &prevKit, false,
                                              slotLocks, {}, cancel.get(), prep.get(), asmVer, bodyLocks,
                                              {}, shpVer, false, impSet, attackLocks, true);
            }

            const auto* pat = catCopy.findById(nextRhythmId);
            if (!pat)
                throw core::EngineError(core::ErrorCode::CatalogInvalid, "Pattern missing");
            const std::string prevStructHash = prevSeq ? prevSeq->structureHash : std::string{};
            const auto resolvedSeq =
                (!doRhythm && prevSeq && prevSeq->bars == bars && prevSeq->basePatternId == pat->id)
                    ? *prevSeq
                    : rhythm::resolveSequence(catCopy, *pat, bars, rSeed, nextRRev, seqVer,
                                              doRhythm ? prevStructHash : std::string{});
            app::prepareLoopTakes(*sr, *si, nextKit, *pat, bpmMilli, bars, macros, kSeed, variety,
                                  varVer, asmVer, shpVer, prep.get(), cancel.get(), nullptr,
                                  keepLockedTakes, {}, impSet, &resolvedSeq);
            auto lp = std::make_shared<app::LoopRenderResult>(app::renderDrumulizeLoop(
                nextKit, *pat, catCopy.version(), bpmMilli, bars, rSeed, nextRRev, nextKRev, macros,
                cancel.get(), variety, varVer, nullptr, {}, &resolvedSeq, false));
            cancel->throwIfCancelled();
            if (mySerial != safe->renderSerial_.load(std::memory_order_acquire))
                return;

            auto peaks = buildWaveformPeaks(lp->loopPcm);
            auto devBuf = std::make_shared<stable::DeviceStereoBuffer>(
                stable::resampleStereoForDevice(lp->loopPcm, lp->sampleRate, devHz,
                                                device::LoopPlaybackEngine::kMaxLoopFrames));

            juce::MessageManager::callAsync(
                [safe, undoSnap, nextRhythmId, nextKit, lp, peaks, devBuf, mySerial, myToken, waitBoundary] {
                    if (!safe || safe->shuttingDown_.load()) return;
                    if (mySerial != safe->renderSerial_.load(std::memory_order_acquire)) return;
                    safe->pushUndo(undoSnap);
                    safe->rhythmId_ = nextRhythmId;
                    safe->markDirty();
                    {
                        std::lock_guard<std::mutex> lock(safe->stateMutex_);
                        safe->activeKit_ = nextKit;
                        safe->lastLoop_ = lp;
                        safe->lastPeaks_ = peaks;
                        safe->lastHitChoices_ = lp->hitChoices;
                        safe->lastResolvedSequence_ = lp->sequence;
                    }
                    safe->committedToken_ = myToken;
                    const auto ticket = ++safe->nextTicket_;
                    stable::Delivery d{myToken, safe->deviceEpoch_.load(), ticket};
                    const bool ok = safe->player_.submitLoop(
                        devBuf->left.data(), devBuf->right.data(), devBuf->left.size(),
                        devBuf->deviceHz, ticket, waitBoundary);
                    if (!safe->handoff_.submitted(d, ok)) {
                        safe->retryDelivery_ = ReadyDelivery{d, devBuf, waitBoundary};
                    }
                    safe->pendingChanges_.clear();
                    safe->waveformView_.setPeaks(peaks, false);
                    safe->recordCurrentResultInHistory();
                    safe->prepareDragCacheAsync();
                    safe->setMessage(v1::Key::ReadyLoop, StatusBadge::Ready);
                    safe->refreshLanguage();
                    safe->updateLayoutAndVisibility();
                });
        } catch (const core::EngineError& e) {
            if (!safe || safe->shuttingDown_.load())
                return;
            if (mySerial != safe->renderSerial_.load(std::memory_order_acquire))
                return;
            if (e.code() == core::ErrorCode::Cancelled)
                return;
            const auto key = v1::errorText(e.code()).value_or(v1::Key::Unknown);
            const std::string detail = e.what();
            const auto code = e.code();
            juce::MessageManager::callAsync([safe, undoSnap, key, detail, code, mySerial] {
                if (!safe || mySerial != safe->renderSerial_.load(std::memory_order_acquire)) return;
                // Restore revision intent on failure!
                safe->rhythmRev_ = undoSnap.rhythmRev;
                safe->kitRev_ = undoSnap.kitRev;
                safe->pendingChanges_.clear();
                safe->setMessage(key, StatusBadge::Error, detail, code);
                safe->updateLayoutAndVisibility();
            });
        }
    });
}

void MainComponent::prepareDragCacheAsync() {
    auto cancel = std::make_shared<core::CancelToken>();
    {
        std::lock_guard<std::mutex> lock(cancelMutex_);
        if (dragCancel_) dragCancel_->cancel();
        dragCancel_ = cancel;
    }

    const unsigned fmtId = (exportFormat_ == io::WavFormat::Pcm24) ? 1u : 0u;
    const auto fmt = exportFormat_;
    const auto mode = mode_;
    const auto tok = committedToken_;
    const auto gen = dragGenCounter_.fetch_add(1, std::memory_order_acq_rel) + 1;

    std::shared_ptr<app::LoopRenderResult> lp;
    std::shared_ptr<rendering::ResynthResult> rs;
    app::ActiveKit kit;
    int rHz = 48000;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        lp = lastLoop_;
        rs = lastResynth_;
        kit = activeKit_;
        rHz = lastResynthHz_;
    }

    // Immediately invalidate previous handles so user can never drag a stale/wrong-format WAV!
    dragCachePreparing_ = true;
    dragCacheError_.clear();
    cachedLoopKey_ = {};
    cachedDragLoopPath_.clear();
    for (int i = 0; i < app::kKitSlotCount; ++i) {
        cachedSlotKeys_[static_cast<std::size_t>(i)] = {};
        cachedDragSlotPaths_[static_cast<std::size_t>(i)].clear();
    }
    waveformView_.setPreparingWav(true, textFor(v1::Key::PreparingWav));
    waveformView_.setDragEnabled(false);

    // Unique per-generation directory — never overwrites an in-flight external drag file!
    const auto dir = tempDragDir_ / ("g" + std::to_string(gen) + "_m" + std::to_string(static_cast<int>(mode)));
    juce::Component::SafePointer<MainComponent> safe(this);
    auxWorker_->post([safe, cancel, dir, fmt, fmtId, mode, lp, rs, kit, rHz, tok, gen] {
        try {
            std::filesystem::create_directories(dir);
            std::string loopPath;
            std::array<std::string, app::kKitSlotCount> slotPaths{};

            if (mode == core::Mode::Drumulize && lp && lp->ok) {
                cancel->throwIfCancelled();
                const auto w = io::writeWavAtomic(dir / "drumulizer_loop.wav", lp->loopPcm,
                                                  lp->sampleRate, fmt, false);
                loopPath = fsToUtf8(w.finalPath);
            } else if (mode == core::Mode::Resynth && rs && rs->ok && rs->status == core::ErrorCode::Ok) {
                cancel->throwIfCancelled();
                const auto w = io::writeWavAtomic(dir / "drumulizer_resynth.wav", rs->pcm, rHz, fmt, false);
                loopPath = fsToUtf8(w.finalPath);
            }

            if (mode == core::Mode::Drumulize) {
                for (int i = 0; i < app::kKitSlotCount; ++i) {
                    cancel->throwIfCancelled();
                    const auto& sl = kit.slots[static_cast<std::size_t>(i)];
                    if (sl.filled && sl.shot && !sl.shot->pcm.empty()) {
                        const auto fname = app::sanitizeWindowsFileName(
                            std::string(rhythm::slotRoleName(sl.role)) + "_" + sl.candidateId) + ".wav";
                        const auto w = io::writeWavAtomic(dir / fname, sl.shot->pcm,
                                                          sl.shot->sampleRate, fmt, false);
                        slotPaths[static_cast<std::size_t>(i)] = fsToUtf8(w.finalPath);
                    }
                }
            }

            cancel->throwIfCancelled();
            juce::MessageManager::callAsync([safe, loopPath, slotPaths, tok, fmtId, gen, mode] {
                if (!safe || safe->shuttingDown_.load()) return;
                // Strict DragKey verification: ignore late completions from older generations/formats!
                if (gen != safe->dragGenCounter_.load(std::memory_order_acquire)) return;
                if (tok != safe->committedToken_ || mode != safe->mode_) return;
                if (fmtId != (safe->exportFormat_ == io::WavFormat::Pcm24 ? 1u : 0u)) return;

                safe->dragCachePreparing_ = false;
                safe->cachedDragLoopPath_ = loopPath;
                safe->cachedLoopKey_ = stable::DragKey{tok, fmtId, -1, gen};
                safe->cachedDragSlotPaths_ = slotPaths;
                for (int i = 0; i < app::kKitSlotCount; ++i) {
                    safe->cachedSlotKeys_[static_cast<std::size_t>(i)] =
                        slotPaths[static_cast<std::size_t>(i)].empty()
                            ? stable::DragKey{}
                            : stable::DragKey{tok, fmtId, i, gen};
                }
                safe->waveformView_.setPreparingWav(false, safe->textFor(v1::Key::PreparingWav));
                safe->refreshLanguage();
            });
        } catch (const core::EngineError& e) {
            if (e.code() == core::ErrorCode::Cancelled) return;
            const std::string err = e.what();
            juce::MessageManager::callAsync([safe, err, gen] {
                if (!safe || gen != safe->dragGenCounter_.load(std::memory_order_acquire)) return;
                safe->dragCachePreparing_ = false;
                safe->dragCacheError_ = err;
                safe->waveformView_.setPreparingWav(false, safe->textFor(v1::Key::PreparingWav));
                safe->setMessage(v1::Key::DragCacheError, StatusBadge::Error, err,
                                 core::ErrorCode::ExportIo);
            });
        } catch (const std::exception& e) {
            const std::string err = e.what();
            juce::MessageManager::callAsync([safe, err, gen] {
                if (!safe || gen != safe->dragGenCounter_.load(std::memory_order_acquire)) return;
                safe->dragCachePreparing_ = false;
                safe->dragCacheError_ = err;
                safe->waveformView_.setPreparingWav(false, safe->textFor(v1::Key::PreparingWav));
                safe->setMessage(v1::Key::DragCacheError, StatusBadge::Error, err,
                                 core::ErrorCode::ExportIo);
            });
        }
    });
}

juce::File MainComponent::getPreparedDragFile(int slotIdx) {
    if (dragCachePreparing_) return {};
    const unsigned curFmt = (exportFormat_ == io::WavFormat::Pcm24) ? 1u : 0u;
    if (slotIdx < 0) {
        if (!cachedLoopKey_.valid() || cachedLoopKey_.result != committedToken_ ||
            cachedLoopKey_.format != curFmt || cachedDragLoopPath_.empty()) return {};
        const auto f = fromFsPath(utf8ToFs(cachedDragLoopPath_));
        return f.existsAsFile() ? f : juce::File{};
    }
    if (slotIdx >= app::kKitSlotCount) return {};
    const auto& k = cachedSlotKeys_[static_cast<std::size_t>(slotIdx)];
    const auto& s = cachedDragSlotPaths_[static_cast<std::size_t>(slotIdx)];
    if (!k.valid() || k.result != committedToken_ || k.format != curFmt || s.empty()) return {};
    const auto f = fromFsPath(utf8ToFs(s));
    return f.existsAsFile() ? f : juce::File{};
}

void MainComponent::exportBundleAsync(app::BundleExportOptions opts) {
    const auto snapTok = committedToken_;
    const auto snapFmt = exportFormat_;
    std::shared_ptr<app::LoopRenderResult> lp;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        lp = lastLoop_;
    }
    if (mode_ != core::Mode::Drumulize || !lp || !lp->ok) return;

    juce::Component::SafePointer<MainComponent> safe(this);
    fileChooser_ = std::make_unique<juce::FileChooser>(
        textFor(v1::Key::ExportFolder), fromFsPath(lastExportDir_));
    fileChooser_->launchAsync(
        juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
        [safe, opts, lp, snapTok, snapFmt](const juce::FileChooser& fc) {
            if (!safe) return;
            const auto dir = fc.getResult();
            if (!dir.isDirectory()) return;
            // Verify result & format did NOT change while folder dialog was open!
            if (snapTok != safe->committedToken_ || snapFmt != safe->exportFormat_ ||
                safe->mode_ != core::Mode::Drumulize) {
                safe->setMessage(v1::Key::ResultChangedReselect, StatusBadge::Error);
                return;
            }
            safe->lastExportDir_ = toFsPath(dir);
            const auto outBase = safe->lastExportDir_ / "Drumulizer_Export";
            const auto macros = safe->macros_;
            auto exTok = std::make_shared<core::CancelToken>();
            {
                std::lock_guard<std::mutex> lock(safe->cancelMutex_);
                safe->exportCancel_ = exTok;
            }
            safe->setMessage(v1::Key::Exporting, StatusBadge::Working);
            safe->auxWorker_->post([safe, outBase, lp, macros, opts, exTok] {
                try {
                    const auto res = app::exportLoopBundle(outBase, *lp, macros, opts);
                    if (!res.ok) throw core::EngineError(core::ErrorCode::ExportIo, res.errorMessage);
                    juce::MessageManager::callAsync([safe] {
                        if (!safe) return;
                        safe->hasActiveError_ = false;
                        // Never overwrite active render status with Saved message!
                        if (!safe->isBusy()) safe->setMessage(v1::Key::Saved, StatusBadge::Ready);
                    });
                } catch (const std::exception& e) {
                    const std::string err = e.what();
                    juce::MessageManager::callAsync([safe, err] {
                        if (!safe) return;
                        safe->setMessage(v1::Key::ExportIo, StatusBadge::Error, err,
                                         core::ErrorCode::ExportIo);
                    });
                }
            });
        });
}

void MainComponent::exportResynthAsync(io::WavFormat fmt) {
    const auto snapTok = committedToken_;
    std::shared_ptr<rendering::ResynthResult> rs;
    int rHz = 48000;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        rs = lastResynth_;
        rHz = lastResynthHz_;
    }
    if (mode_ != core::Mode::Resynth || !rs || !rs->ok || rs->status != core::ErrorCode::Ok) return;

    juce::Component::SafePointer<MainComponent> safe(this);
    fileChooser_ = std::make_unique<juce::FileChooser>(
        textFor(v1::Key::ExportFolder), fromFsPath(lastExportDir_));
    fileChooser_->launchAsync(
        juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
        [safe, fmt, rs, rHz, snapTok](const juce::FileChooser& fc) {
            if (!safe) return;
            const auto dir = fc.getResult();
            if (!dir.isDirectory()) return;
            if (snapTok != safe->committedToken_ || fmt != safe->exportFormat_ ||
                safe->mode_ != core::Mode::Resynth) {
                safe->setMessage(v1::Key::ResultChangedReselect, StatusBadge::Error);
                return;
            }
            safe->lastExportDir_ = toFsPath(dir);
            const auto outPath = safe->lastExportDir_ / "drumulizer_resynth.wav";
            auto exTok = std::make_shared<core::CancelToken>();
            {
                std::lock_guard<std::mutex> lock(safe->cancelMutex_);
                safe->exportCancel_ = exTok;
            }
            safe->setMessage(v1::Key::Exporting, StatusBadge::Working);
            safe->auxWorker_->post([safe, outPath, rs, rHz, fmt] {
                try {
                    io::writeWavAtomic(outPath, rs->pcm, rHz, fmt, true);
                    juce::MessageManager::callAsync([safe] {
                        if (!safe) return;
                        safe->hasActiveError_ = false;
                        if (!safe->isBusy()) safe->setMessage(v1::Key::Saved, StatusBadge::Ready);
                    });
                } catch (const std::exception& e) {
                    const std::string err = e.what();
                    juce::MessageManager::callAsync([safe, err] {
                        if (!safe) return;
                        safe->setMessage(v1::Key::ExportIo, StatusBadge::Error, err,
                                         core::ErrorCode::ExportIo);
                    });
                }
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
    u.bodyLocks = bodyLocks_;
    u.attackLocks = attackLocks_;
    u.macros = macros_;
    u.fidelity = fidelity_;
    u.sensitivity = sensitivity_;
    u.variety = variety_;
    u.variationVersion = variationVersion_;
    u.imprint = imprint_;
    u.sequenceVersion = sequenceVersion_;
    u.resolvedSequence = lastResolvedSequence_;
    u.hitChoices = lastHitChoices_;
    u.resultId = activeResultId_;
    u.kitSnapshot = activeKit_; // stores actual PreparedShot shared_ptrs!
    u.sourceFirst = sourceFirst_;
    u.sourceEnd = sourceEnd_;
    u.targetFirst = targetFirst_;
    u.targetEnd = targetEnd_;
    if (sourceReader_) u.sourceFingerprint = sourceReader_->info().contentFingerprint;
    if (targetReader_) u.targetFingerprint = targetReader_->info().contentFingerprint;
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

void MainComponent::recordCurrentResultInHistory() {
    auto payload = std::make_shared<CachedPayload>();
    std::size_t bytes = 0;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        payload->loop = lastLoop_;
        payload->resynth = lastResynth_;
        payload->resynthHz = lastResynthHz_;
        payload->peaks = lastPeaks_;
        if (lastLoop_ && !lastLoop_->loopPcm.empty()) {
            bytes += lastLoop_->loopPcm.size() * lastLoop_->loopPcm[0].size() * sizeof(double);
        }
        if (lastResynth_ && !lastResynth_->pcm.empty()) {
            bytes += lastResynth_->pcm.size() * lastResynth_->pcm[0].size() * sizeof(double);
        }
    }
    activeResultId_ = ++resultIdCounter_;
    auto meta = captureUndo();
    meta.resultId = activeResultId_;
    recentResults_.record(activeResultId_, std::move(meta), std::move(payload), bytes);
}

void MainComponent::applySnapshot(const UndoEntry& e, std::shared_ptr<const CachedPayload> cached,
                                  bool isUndoRedo) {
    (void)isUndoRedo;
    renderSerialCounter_ = ++renderSerial_;
    {
        std::lock_guard lock(cancelMutex_);
        if (renderCancel_)
            renderCancel_->cancel();
    }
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
    bodyLocks_ = e.bodyLocks;
    attackLocks_ = e.attackLocks;
    macros_ = e.macros;
    fidelity_ = e.fidelity;
    variety_ = e.variety;
    variationVersion_ = e.variationVersion;
    imprint_ = e.imprint;
    sequenceVersion_ = e.sequenceVersion;
    lastResolvedSequence_ = e.resolvedSequence;
    const double prevSensitivity = sensitivity_;
    sensitivity_ = e.sensitivity;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        // Restore BOTH candidate IDs AND actual PreparedShot PCMs atomically (P0 §4.3)!
        if (e.kitSnapshot.filledCount > 0 ||
            e.kitSnapshot.sourceFingerprint == (sourceReader_ ? sourceReader_->info().contentFingerprint : "")) {
            activeKit_ = e.kitSnapshot;
        }
        for (int i = 0; i < app::kKitSlotCount; ++i) {
            activeKit_.slots[static_cast<std::size_t>(i)].candidateId =
                e.candidateIds[static_cast<std::size_t>(i)];
        }
        lastHitChoices_ = e.hitChoices;
    }
    syncControlsFromState();
    refreshLanguage();
    updateLayoutAndVisibility();

    if (cached && ((mode_ == core::Mode::Drumulize && cached->loop && cached->loop->ok) ||
                   (mode_ == core::Mode::Resynth && cached->resynth && cached->resynth->ok))) {
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            if (mode_ == core::Mode::Drumulize) lastLoop_ = cached->loop;
            else { lastResynth_ = cached->resynth; lastResynthHz_ = cached->resynthHz; }
            lastPeaks_ = cached->peaks;
        }
        ++controlsVersion_;
        committedToken_ = currentToken();
        activeResultId_ = e.resultId;
        waveformView_.setPeaks(cached->peaks, mode_ == core::Mode::Resynth);
        if (mode_ == core::Mode::Drumulize) {
            queueBufferSubmission(cached->loop->loopPcm, cached->loop->sampleRate, committedToken_, false);
        } else {
            queueBufferSubmission(cached->resynth->pcm, cached->resynthHz, committedToken_, false);
        }
        prepareDragCacheAsync();
        setMessage(mode_ == core::Mode::Resynth ? v1::Key::ReadyResynth : v1::Key::ReadyLoop,
                   StatusBadge::Ready);
    } else {
        setMessage(v1::Key::RestoringCache, StatusBadge::Working);
        if (std::abs(prevSensitivity - sensitivity_) > 1e-6) {
            requestReselectSensitivity();
        } else {
            requestRender(false, false, stable::EditParam::Restore);
        }
    }
}

void MainComponent::performUndo() {
    if (undoStack_.empty()) return;
    redoStack_.push_back(captureUndo());
    const auto prev = undoStack_.back();
    undoStack_.pop_back();
    std::shared_ptr<const CachedPayload> cached;
    if (prev.resultId > 0) {
        if (auto hit = recentResults_.get(prev.resultId)) cached = hit->pcm;
    }
    applySnapshot(prev, std::move(cached), true);
}

void MainComponent::performRedo() {
    if (redoStack_.empty()) return;
    undoStack_.push_back(captureUndo());
    const auto next = redoStack_.back();
    redoStack_.pop_back();
    std::shared_ptr<const CachedPayload> cached;
    if (next.resultId > 0) {
        if (auto hit = recentResults_.get(next.resultId)) cached = hit->pcm;
    }
    applySnapshot(next, std::move(cached), true);
}

void MainComponent::storeAB(int slot) {
    if (slot < 0 || slot > 1 || !hasReadyResult()) return;
    abSlots_[static_cast<std::size_t>(slot)] = captureUndo();
    setMessage(v1::Key::SlotStored, StatusBadge::Ready);
    setStatusRaw(textFor(v1::Key::SlotStored).replace("{s}", slot == 0 ? "A" : "B"),
                 StatusBadge::Ready, true);
}

void MainComponent::recallAB(int slot) {
    if (slot < 0 || slot > 1) return;
    const auto sName = (slot == 0) ? "A" : "B";
    const auto& entry = abSlots_[static_cast<std::size_t>(slot)];
    if (!entry) {
        setStatusRaw(textFor(v1::Key::SlotEmpty).replace("{s}", sName), StatusBadge::Ready, true);
        return;
    }
    const std::string curSrcFp = sourceReader_ ? sourceReader_->info().contentFingerprint : "";
    const std::string curTgtFp = targetReader_ ? targetReader_->info().contentFingerprint : "";
    const bool match = (entry->mode == mode_ && entry->sourceFingerprint == curSrcFp &&
                        entry->sourceFirst == sourceFirst_ && entry->sourceEnd == sourceEnd_ &&
                        (mode_ != core::Mode::Resynth ||
                         (entry->targetFingerprint == curTgtFp &&
                          entry->targetFirst == targetFirst_ && entry->targetEnd == targetEnd_)));
    if (!match) {
        setStatusRaw(textFor(v1::Key::SlotMismatch).replace("{s}", sName), StatusBadge::Error, false);
        return;
    }
    pushUndo(captureUndo());
    std::shared_ptr<const CachedPayload> cached;
    if (entry->resultId > 0) {
        if (auto hit = recentResults_.get(entry->resultId)) cached = hit->pcm;
    }
    applySnapshot(*entry, std::move(cached), false);
    setStatusRaw(textFor(v1::Key::SlotRecalled).replace("{s}", sName), StatusBadge::Ready, true);
}

void MainComponent::recallRecentResult(std::uint64_t id) {
    auto hit = recentResults_.get(id);
    if (!hit) return;
    pushUndo(captureUndo());
    applySnapshot(hit->meta, hit->pcm, false);
}

void MainComponent::syncControlsFromState() {
    juce::ScopedValueSetter<bool> guard(suppressCallbacks_, true);
    bpmSlider_.setValue(bpmMilli_ / 1000.0, juce::dontSendNotification);
    barsCombo_.setSelectedId(bars_, juce::dontSendNotification);
    identityKnob_.setValue(macros_.identity * 100.0, juce::dontSendNotification);
    varietyKnob_.setValue(variety_ * 100.0, juce::dontSendNotification);
    fidelityKnob_.setValue(fidelity_ * 100.0, juce::dontSendNotification);
    detailsContent_.seedEdit.setText(std::to_string(rhythmSeed_), false);
    detailsContent_.charSld.setValue(macros_.character * 100.0, juce::dontSendNotification);
    detailsContent_.punchSld.setValue(macros_.punch * 100.0, juce::dontSendNotification);
    detailsContent_.decaySld.setValue(macros_.decay * 100.0, juce::dontSendNotification);
    detailsContent_.dirtSld.setValue(macros_.dirt * 100.0, juce::dontSendNotification);
    detailsContent_.imprintSld.setValue(imprint_.amount * 100.0, juce::dontSendNotification);
    detailsContent_.sensSld.setValue(sensitivity_, juce::dontSendNotification);
    detailsContent_.materialPad.setXY(macros_.materialX, macros_.materialY);
}

void MainComponent::togglePlayPause() {
    if (!hasReadyResult() || !audioDeviceOk_) return;
    player_.setPlaying(!player_.isPlaying());
    playBtn_.setButtonText(textFor(player_.isPlaying() ? v1::Key::Pause : v1::Key::Play));
}

void MainComponent::playFromStart() {
    if (!hasReadyResult() || !audioDeviceOk_) return;
    player_.playFromStart();
    playBtn_.setButtonText(textFor(v1::Key::Pause));
}

void MainComponent::stopTransport() {
    player_.requestStop();
    playBtn_.setButtonText(textFor(v1::Key::Play));
}

void MainComponent::previewRawAudio(bool isSource) {
    std::shared_ptr<io::SourceReader> r;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        r = isSource ? sourceReader_ : targetReader_;
    }
    if (!r) return;
    const int devHz = std::max(8000, currentDeviceRate_.load(std::memory_order_acquire));
    juce::Component::SafePointer<MainComponent> safe(this);
    auxWorker_->post([safe, r, devHz] {
        const auto& inf = r->info();
        const core::Frame take = std::min<core::Frame>(inf.engineFrames,
                                                       static_cast<core::Frame>(inf.engineHz) * 4);
        if (take <= 0) return;
        drum::Channels buf(static_cast<std::size_t>(inf.channels),
                           drum::Signal(static_cast<std::size_t>(take), 0.0));
        r->read(0, take, buf, 0);
        auto conv = std::make_shared<stable::DeviceStereoBuffer>(
            stable::resampleStereoForDevice(buf, inf.engineHz, devHz,
                                            device::LoopPlaybackEngine::kMaxPreviewFrames));
        juce::MessageManager::callAsync([safe, conv] {
            if (!safe || conv->left.empty()) return;
            safe->player_.triggerPreview(conv->left.data(), conv->right.data(), conv->left.size());
        });
    });
}

void MainComponent::previewKitSlot(int slotIdx) {
    if (slotIdx < 0 || slotIdx >= app::kKitSlotCount) return;
    std::shared_ptr<const rendering::PreparedShot> shot;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        shot = activeKit_.slots[static_cast<std::size_t>(slotIdx)].shot;
    }
    if (!shot || shot->pcm.empty() || shot->pcm[0].empty()) return;
    const int devHz = std::max(8000, currentDeviceRate_.load(std::memory_order_acquire));
    juce::Component::SafePointer<MainComponent> safe(this);
    auxWorker_->post([safe, shot, devHz] {
        auto conv = std::make_shared<stable::DeviceStereoBuffer>(
            stable::resampleStereoForDevice(shot->pcm, shot->sampleRate, devHz,
                                            device::LoopPlaybackEngine::kMaxPreviewFrames));
        juce::MessageManager::callAsync([safe, conv] {
            if (!safe || conv->left.empty()) return;
            safe->player_.triggerPreview(conv->left.data(), conv->right.data(), conv->left.size());
        });
    });
}

void MainComponent::queueBufferSubmission(const drum::Channels& pcm, int renderHz,
                                          stable::Token requestTok, bool swapAtBoundary) {
    if (pcm.empty() || pcm[0].empty()) return;
    const int devHz = std::max(8000, currentDeviceRate_.load(std::memory_order_acquire));
    const auto epoch = deviceEpoch_.load(std::memory_order_acquire);
    juce::Component::SafePointer<MainComponent> safe(this);
    auxWorker_->post([safe, pcm, renderHz, devHz, epoch, requestTok, swapAtBoundary] {
        auto conv = std::make_shared<stable::DeviceStereoBuffer>(
            stable::resampleStereoForDevice(pcm, renderHz, devHz,
                                            device::LoopPlaybackEngine::kMaxLoopFrames));
        juce::MessageManager::callAsync([safe, conv, epoch, requestTok, swapAtBoundary] {
            if (!safe || safe->shuttingDown_.load()) return;
            if (epoch != safe->deviceEpoch_.load(std::memory_order_acquire)) return;
            if (conv->left.empty()) return;
            const auto ticket = ++safe->nextTicket_;
            stable::Delivery d{requestTok, epoch, ticket};
            const bool ok = safe->player_.submitLoop(conv->left.data(), conv->right.data(),
                                                     conv->left.size(), conv->deviceHz,
                                                     ticket, swapAtBoundary);
            if (!safe->handoff_.submitted(d, ok)) {
                safe->retryDelivery_ = ReadyDelivery{d, conv, swapAtBoundary};
            }
        });
    });
}

void MainComponent::flushRetrySubmission() {
    if (!retryDelivery_) return;
    const auto& r = *retryDelivery_;
    if (r.delivery.deviceEpoch != deviceEpoch_.load(std::memory_order_acquire)) {
        retryDelivery_.reset();
        return;
    }
    const bool ok = player_.submitLoop(r.buf->left.data(), r.buf->right.data(), r.buf->left.size(),
                                       r.buf->deviceHz, r.delivery.ticket, r.swapAtBoundary);
    if (handoff_.submitted(r.delivery, ok)) {
        retryDelivery_.reset();
    }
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

void MainComponent::saveSessionDialog(bool saveAs, std::function<void()> afterSave) {
    auto writeNow = [this](const std::filesystem::path& path) -> bool {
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
            s.bodyLocks = bodyLocks_;
            s.attackLocks = attackLocks_;
            s.macros = macros_;
            s.fidelity = fidelity_;
            s.sensitivity = sensitivity_;
            s.exportFormat = (exportFormat_ == io::WavFormat::Pcm24) ? "pcm24" : "float32";
            s.sourceSelectionVersion = std::string(analysis::selectionVersionString(sourceSelectionVersion_));
            s.assemblyVersion = std::string(rendering::assemblyVersionString(assemblyVersion_));
            s.shapeVersion = std::string(rendering::shapeVersionString(shapeVersion_));
            s.variationVersion = std::string(rendering::variationVersionString(variationVersion_));
            s.variety = variety_;
            s.imprintVersion = std::string(rendering::imprintVersionString(imprint_.version));
            s.imprint = imprint_.amount;
            s.sequenceVersion = std::string(rhythm::sequenceVersionString(sequenceVersion_));
            s.resolvedSequence = lastResolvedSequence_;
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                s.sourcePath = sourcePath_;
                s.targetPath = targetPath_;
                s.sourceFirstFrame = sourceFirst_;
                s.sourceEndFrame = sourceEnd_;
                s.targetFirstFrame = targetFirst_;
                s.targetEndFrame = targetEnd_;
                if (sourceReader_) {
                    s.sampleRate = sourceReader_->info().engineHz;
                    s.sourceFingerprint = sourceReader_->info().contentFingerprint;
                }
                if (targetReader_) s.targetFingerprint = targetReader_->info().contentFingerprint;
                for (int i = 0; i < app::kKitSlotCount; ++i) {
                    const auto& sl = activeKit_.slots[static_cast<std::size_t>(i)];
                    s.kitCandidateIds[static_cast<std::size_t>(i)] = sl.candidateId;
                    s.surfaceRevisions[static_cast<std::size_t>(i)] = sl.surfaceRevision;
                    s.slotRevisions[static_cast<std::size_t>(i)] = sl.slotRevision;
                    if (!sl.plan.bodyId.empty()) s.slotPlans[static_cast<std::size_t>(i)] = sl.plan;
                    s.slotTakes[static_cast<std::size_t>(i)] = sl.takes;
                }
                s.hitChoices = lastHitChoices_;
            }
            app::saveSessionJson(path, s);
            lastSessionPath_ = path;
            dirty_ = false;
            setMessage(v1::Key::Saved, StatusBadge::Ready);
            return true;
        } catch (const std::exception& e) {
            setMessage(v1::Key::SessionError, StatusBadge::Error, e.what(), core::ErrorCode::ExportIo);
            return false;
        }
    };

    if (!saveAs && !lastSessionPath_.empty()) {
        if (writeNow(lastSessionPath_) && afterSave) afterSave();
        return;
    }

    juce::Component::SafePointer<MainComponent> safe(this);
    fileChooser_ = std::make_unique<juce::FileChooser>(
        textFor(saveAs ? v1::Key::SaveSessionAs : v1::Key::SaveSession),
        lastSessionPath_.empty() ? juce::File{} : fromFsPath(lastSessionPath_), "*.json");
    fileChooser_->launchAsync(
        juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles |
            juce::FileBrowserComponent::warnAboutOverwriting,
        [safe, writeNow, afterSave](const juce::FileChooser& fc) {
            if (!safe) return;
            const auto f = fc.getResult();
            if (f == juce::File{}) return;
            if (writeNow(toFsPath(f)) && afterSave) afterSave();
        });
}

void MainComponent::openSessionDialog() {
    juce::Component::SafePointer<MainComponent> safe(this);
    fileChooser_ = std::make_unique<juce::FileChooser>(
        textFor(v1::Key::OpenSession), juce::File{}, "*.json");
    fileChooser_->launchAsync(
        juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [safe](const juce::FileChooser& fc) {
            if (!safe) return;
            const auto f = fc.getResult();
            if (!f.existsAsFile()) return;
            safe->performSessionLoad(toFsPath(f));
        });
}

void MainComponent::performSessionLoad(const std::filesystem::path& path) {
    // Load & validate into temporary state FIRST — never mix old Source with new Target (P0 §4.3)!
    const auto serial = ++renderSerial_;
    const auto srcSerial = ++sourceSerial_;
    const auto tgtSerial = ++targetSerial_;
    renderSerialCounter_ = serial;
    const auto token = currentToken();
    auto cancel = std::make_shared<core::CancelToken>();
    {
        std::lock_guard lock(cancelMutex_);
        if (sourceCancel_)
            sourceCancel_->cancel();
        if (targetCancel_)
            targetCancel_->cancel();
        if (renderCancel_)
            renderCancel_->cancel();
        sourceCancel_ = targetCancel_ = renderCancel_ = cancel;
    }
    auto busyTok = std::make_shared<BusyToken>(sourceInFlight_, activeBusyCount_);
    const auto catCopy = catalog_;
    const bool catOk = catalogLoaded_;
    const int devHz = std::max(8000, currentDeviceRate_.load(std::memory_order_acquire));
    setMessage(v1::Key::Restoring, StatusBadge::Working);

    juce::Component::SafePointer<MainComponent> safe(this);
    inputWorker_->post([safe, prep = preparation_, cancel, busyTok, serial, srcSerial, tgtSerial, token,
                        path, catCopy, catOk, devHz] {
        try {
            const auto s = app::loadSessionJson(path);

            // Validate referenced files exist before touching active session state!
            std::optional<LoadedAudio> newSrc, newTgt;
            std::shared_ptr<const analysis::SourceIndex> newIdx;
            std::shared_ptr<const analysis::TargetAnalysis> newTa;
            app::ActiveKit newKit;
            std::shared_ptr<app::LoopRenderResult> newLoop;
            std::shared_ptr<rendering::ResynthResult> newRs;
            std::vector<float> newPeaks;
            bool fingerprintMismatch = false;

            if (!s.sourcePath.empty()) {
                const auto sp = utf8ToFs(s.sourcePath);
                if (!std::filesystem::exists(sp)) {
                    throw core::EngineError(core::ErrorCode::NotFound, "Session source missing: " + s.sourcePath);
                }
                newSrc = loadAudioFile(sp, core::Role::Source, s.sourceFirstFrame, s.sourceEndFrame,
                                       cancel.get());
                if (!s.sourceFingerprint.empty() &&
                    newSrc->reader->info().contentFingerprint != s.sourceFingerprint) {
                    fingerprintMismatch = true;
                }
                const auto selVer = analysis::parseSelectionVersion(s.sourceSelectionVersion);
                const auto asmVer = rendering::parseAssemblyVersion(s.assemblyVersion);
                const auto shpVer = rendering::parseShapeVersion(s.shapeVersion);
                const rendering::ImprintSettings sesImp{
                    rendering::parseImprintVersion(s.imprintVersion), s.imprint};
                analysis::IndexOptions sesOpts;
                sesOpts.regions = 12;
                sesOpts.sensitivity = s.sensitivity;
                sesOpts.selection = selVer;
                for (const auto& cid : s.kitCandidateIds) {
                    if (!cid.empty()) sesOpts.protectedCandidateIds.push_back(cid);
                }
                for (const auto& optP : s.slotPlans) {
                    if (!optP.has_value()) continue;
                    if (!optP->bodyId.empty()) sesOpts.protectedCandidateIds.push_back(optP->bodyId);
                    for (const auto& optL : optP->layers) {
                        if (optL.has_value() && !optL->candidateId.empty()) {
                            sesOpts.protectedCandidateIds.push_back(optL->candidateId);
                        }
                    }
                }
                if (!fingerprintMismatch) {
                    for (const auto& takes : s.slotTakes) {
                        for (const auto& t : takes) {
                            if (!t.plan.bodyId.empty()) sesOpts.protectedCandidateIds.push_back(t.plan.bodyId);
                            for (const auto& optL : t.plan.layers) {
                                if (optL.has_value() && !optL->candidateId.empty()) {
                                    sesOpts.protectedCandidateIds.push_back(optL->candidateId);
                                }
                            }
                        }
                    }
                }
                newIdx = prep->scan(*newSrc->reader, sesOpts, cancel.get());
                std::vector<std::string> forced;
                for (const auto& cid : s.kitCandidateIds)
                    forced.push_back(cid);
                newKit =
                    app::buildActiveKit(*newSrc->reader, *newIdx, s.macros, s.kitSeed, s.kitRevision,
                                        nullptr, s.kitLocked, s.slotLocks, forced, cancel.get(), prep.get(),
                                        asmVer, s.bodyLocks, s.slotPlans, shpVer, false, sesImp,
                                        s.attackLocks);
                if (!fingerprintMismatch) {
                    for (int i = 0; i < app::kKitSlotCount; ++i) {
                        newKit.slots[static_cast<std::size_t>(i)].slotRevision =
                            s.slotRevisions[static_cast<std::size_t>(i)];
                        if (!s.slotTakes[static_cast<std::size_t>(i)].empty()) {
                            newKit.slots[static_cast<std::size_t>(i)].takes =
                                s.slotTakes[static_cast<std::size_t>(i)];
                        }
                    }
                }
            }
            if (!s.targetPath.empty()) {
                const auto tp = utf8ToFs(s.targetPath);
                if (!std::filesystem::exists(tp)) {
                    throw core::EngineError(core::ErrorCode::NotFound, "Session target missing: " + s.targetPath);
                }
                newTgt = loadAudioFile(tp, core::Role::Target, s.targetFirstFrame, s.targetEndFrame,
                                       cancel.get());
                if (!s.targetFingerprint.empty() &&
                    newTgt->reader->info().contentFingerprint != s.targetFingerprint) {
                    fingerprintMismatch = true;
                }
                newTa = prep->target(*newTgt->reader, cancel.get());
            }

            const auto varVer = rendering::parseVariationVersion(s.variationVersion);
            const auto seqVer = rhythm::parseSequenceVersion(s.sequenceVersion);
            const rendering::ImprintSettings sesImp{
                rendering::parseImprintVersion(s.imprintVersion), s.imprint};
            if (s.mode == core::Mode::Drumulize && newSrc && newIdx && catOk) {
                const auto* pat = catCopy.findById(s.rhythmId);
                if (!pat)
                    pat = &catCopy.selectDeterministic(s.rhythmSeed, s.rhythmRevision, s.bars);
                const auto resolvedSeq =
                    s.resolvedSequence.has_value()
                        ? *s.resolvedSequence
                        : rhythm::resolveSequence(catCopy, *pat, s.bars, s.rhythmSeed,
                                                  s.rhythmRevision, seqVer);
                const auto asmVer = rendering::parseAssemblyVersion(s.assemblyVersion);
                const auto shpVer = rendering::parseShapeVersion(s.shapeVersion);
                bool hasSavedTakes = false;
                if (!fingerprintMismatch) {
                    for (const auto& tk : s.slotTakes) {
                        if (!tk.empty()) { hasSavedTakes = true; break; }
                    }
                }
                const auto* savedChoices =
                    (!fingerprintMismatch && !s.hitChoices.empty()) ? &s.hitChoices : nullptr;
                app::prepareLoopTakes(*newSrc->reader, *newIdx, newKit, *pat, s.bpmMilli, s.bars,
                                      s.macros, s.kitSeed, s.variety, varVer, asmVer, shpVer,
                                      prep.get(), cancel.get(), savedChoices, hasSavedTakes, {}, sesImp,
                                      &resolvedSeq);
                newLoop = std::make_shared<app::LoopRenderResult>(app::renderDrumulizeLoop(
                    newKit, *pat, catCopy.version(), s.bpmMilli, s.bars, s.rhythmSeed, s.rhythmRevision,
                    s.kitRevision, s.macros, cancel.get(), s.variety, varVer, savedChoices, {},
                    &resolvedSeq, false));
                if (newLoop->ok)
                    newPeaks = buildWaveformPeaks(newLoop->loopPcm);
            } else if (s.mode == core::Mode::Resynth && newSrc && newIdx && newTa) {
                const int fs = newSrc->reader->info().engineHz;
                const auto asmVer = rendering::parseAssemblyVersion(s.assemblyVersion);
                const auto shpVer = rendering::parseShapeVersion(s.shapeVersion);
                std::vector<rendering::SourceMaterial> pool;
                for (const auto& c : newIdx->candidates) {
                    pool.push_back(prep->material(*newSrc->reader, *newIdx, c, s.macros,
                                                  cancel.get(), asmVer, shpVer, sesImp));
                }
                const double effVar = (varVer != rendering::VariationVersion::OffV0) ? s.variety : 0.0;
                auto surfProv = prep->makeTransferSurfaceProvider(*newSrc->reader, *newIdx, s.macros,
                                                                  cancel.get(), asmVer, shpVer, sesImp);
                newRs = std::make_shared<rendering::ResynthResult>(
                    rendering::renderResynth(*newTa, pool, fs, s.fidelity, s.macros, cancel.get(),
                                             effVar, s.kitSeed, surfProv));
                if (newRs->ok && newRs->status == core::ErrorCode::Ok)
                    newPeaks = buildWaveformPeaks(newRs->pcm);
            }

            std::shared_ptr<stable::DeviceStereoBuffer> devBuf;
            if (s.mode == core::Mode::Drumulize && newLoop && newLoop->ok) {
                devBuf = std::make_shared<stable::DeviceStereoBuffer>(
                    stable::resampleStereoForDevice(newLoop->loopPcm, newLoop->sampleRate, devHz,
                                                    device::LoopPlaybackEngine::kMaxLoopFrames));
            } else if (s.mode == core::Mode::Resynth && newRs && newRs->ok &&
                       newRs->status == core::ErrorCode::Ok && newSrc) {
                devBuf = std::make_shared<stable::DeviceStereoBuffer>(
                    stable::resampleStereoForDevice(newRs->pcm, newSrc->reader->info().engineHz, devHz,
                                                    device::LoopPlaybackEngine::kMaxLoopFrames));
            }

            // Atomic commit on message thread!
            juce::MessageManager::callAsync(
                [safe, serial, srcSerial, tgtSerial, token, path, s, newSrc, newTgt, newIdx, newTa,
                 newKit, newLoop, newRs, newPeaks, devBuf, fingerprintMismatch] {
                    if (!safe || safe->shuttingDown_.load())
                        return;
                    if (serial != safe->renderSerial_ || srcSerial != safe->sourceSerial_ ||
                        tgtSerial != safe->targetSerial_ ||
                        !stable::accepts(safe->currentToken(), token))
                        return;
                    ++safe->sessionEpoch_;
                    safe->mode_ = s.mode;
                    safe->bpmMilli_ = s.bpmMilli;
                    safe->bars_ = s.bars;
                    safe->rhythmSeed_ = s.rhythmSeed;
                    safe->kitSeed_ = s.kitSeed;
                    safe->rhythmRev_ = s.rhythmRevision;
                    safe->kitRev_ = s.kitRevision;
                    safe->rhythmId_ = s.rhythmId;
                    safe->rhythmLocked_ = s.rhythmLocked;
                    safe->kitLocked_ = s.kitLocked;
                    safe->slotLocks_ = s.slotLocks;
                    safe->bodyLocks_ = s.bodyLocks;
                    safe->attackLocks_ = s.attackLocks;
                    safe->macros_ = s.macros;
                    safe->fidelity_ = s.fidelity;
                    safe->sensitivity_ = s.sensitivity;
                    safe->sourceSelectionVersion_ = analysis::parseSelectionVersion(s.sourceSelectionVersion);
                    safe->assemblyVersion_ = rendering::parseAssemblyVersion(s.assemblyVersion);
                    safe->shapeVersion_ = rendering::parseShapeVersion(s.shapeVersion);
                    safe->variationVersion_ = rendering::parseVariationVersion(s.variationVersion);
                    safe->variety_ = s.variety;
                    safe->imprint_ = {rendering::parseImprintVersion(s.imprintVersion), s.imprint};
                    safe->sequenceVersion_ = rhythm::parseSequenceVersion(s.sequenceVersion);
                    if (newLoop) safe->lastResolvedSequence_ = newLoop->sequence;
                    else safe->lastResolvedSequence_ = s.resolvedSequence;
                    safe->exportFormat_ = (s.exportFormat == "pcm24") ? io::WavFormat::Pcm24 : io::WavFormat::Float32;
                    safe->lastSessionPath_ = path;
                    safe->dirty_ = false;
                    safe->undoStack_.clear();
                    safe->redoStack_.clear();
                    safe->recentResults_.clear();
                    safe->abSlots_ = {};

                    {
                        std::lock_guard<std::mutex> lock(safe->stateMutex_);
                        safe->sourceReader_ = newSrc ? newSrc->reader : nullptr;
                        safe->sourceIndex_ = newIdx;
                        safe->sourcePath_ = newSrc ? s.sourcePath : "";
                        safe->sourceDisplayName_ = newSrc ? newSrc->displayName : "";
                        safe->sourceTotalFrames_ = newSrc ? newSrc->totalFrames : 0;
                        safe->sourceFirst_ = newSrc ? newSrc->selectedFirstFrame : 0;
                        safe->sourceEnd_ = newSrc ? newSrc->selectedEndFrame : -1;

                        safe->targetReader_ = newTgt ? newTgt->reader : nullptr;
                        safe->targetAnalysis_ = newTa;
                        safe->targetPath_ = newTgt ? s.targetPath : "";
                        safe->targetDisplayName_ = newTgt ? newTgt->displayName : "";
                        safe->targetTotalFrames_ = newTgt ? newTgt->totalFrames : 0;
                        safe->targetFirst_ = newTgt ? newTgt->selectedFirstFrame : 0;
                        safe->targetEnd_ = newTgt ? newTgt->selectedEndFrame : -1;

                        safe->activeKit_ = newKit;
                        safe->lastLoop_ = newLoop;
                        safe->lastResynth_ = newRs;
                        safe->lastResynthHz_ = newSrc ? newSrc->reader->info().engineHz : 48000;
                        safe->lastPeaks_ = newPeaks;
                        safe->lastHitChoices_ = newLoop ? newLoop->hitChoices : std::vector<app::HitChoice>{};
                    }

                    safe->committedToken_ = safe->currentToken();
                    safe->syncControlsFromState();
                    if (devBuf && !devBuf->left.empty()) {
                        const auto ticket = ++safe->nextTicket_;
                        stable::Delivery d{safe->committedToken_, safe->deviceEpoch_.load(), ticket};
                        const bool ok = safe->player_.submitLoop(
                            devBuf->left.data(), devBuf->right.data(), devBuf->left.size(),
                            devBuf->deviceHz, ticket, false);
                        if (!safe->handoff_.submitted(d, ok)) {
                            safe->retryDelivery_ = ReadyDelivery{d, devBuf, false};
                        }
                        safe->waveformView_.setPeaks(newPeaks, s.mode == core::Mode::Resynth);
                        safe->recordCurrentResultInHistory();
                        safe->prepareDragCacheAsync();
                    } else {
                        safe->clearTransportForMissingModeInput();
                    }
                    if (fingerprintMismatch) {
                        safe->setMessage(v1::Key::SessionChangedFile, StatusBadge::Error);
                    } else if (newRs && newRs->status != core::ErrorCode::Ok) {
                        safe->setMessage(v1::errorText(newRs->status).value_or(v1::Key::Unknown),
                                         StatusBadge::Error, newRs->reason, newRs->status);
                    } else {
                        safe->setMessage(v1::Key::SessionRestored, StatusBadge::Ready);
                    }
                    safe->refreshLanguage();
                    safe->updateLayoutAndVisibility();
                });
        } catch (const std::exception& e) {
            const std::string err = e.what();
            juce::MessageManager::callAsync([safe, err, serial, srcSerial, tgtSerial] {
                if (!safe || serial != safe->renderSerial_ || srcSerial != safe->sourceSerial_ ||
                    tgtSerial != safe->targetSerial_)
                    return;
                // Keep previous working session untouched!
                safe->setMessage(v1::Key::SessionError, StatusBadge::Error, err,
                                 core::ErrorCode::InputInvalid);
            });
        }
    });
}

void MainComponent::audioDeviceAboutToStart(juce::AudioIODevice* device) {
    if (!device) return;
    const int newSr = static_cast<int>(device->getCurrentSampleRate());
    if (newSr > 0 && newSr != currentDeviceRate_.load(std::memory_order_acquire)) {
        currentDeviceRate_.store(newSr, std::memory_order_release);
        deviceEpoch_.fetch_add(1, std::memory_order_acq_rel);
        handoff_.resetForDeviceEpoch();
        // Reschedule device-only resampling of committed PCM on message thread!
        juce::Component::SafePointer<MainComponent> safe(this);
        juce::MessageManager::callAsync([safe] {
            if (!safe || safe->shuttingDown_.load()) return;
            safe->rescheduleDeviceResample();
        });
    }
}

void MainComponent::audioDeviceStopped() {}

void MainComponent::audioDeviceIOCallbackWithContext(const float* const*, int,
                                                     float* const* outputChannelData,
                                                     int numOutputChannels, int numSamples,
                                                     const juce::AudioIODeviceCallbackContext&) {
    if (numOutputChannels <= 0 || numSamples <= 0 || !outputChannelData[0]) return;
    if (numOutputChannels == 1) {
        // Explicit stereo->mono downmix in stack chunks (never pass same pointer for L & R!).
        float* mono = outputChannelData[0];
        float tmpL[256];
        float tmpR[256];
        int done = 0;
        while (done < numSamples) {
            const int take = std::min(256, numSamples - done);
            player_.processBlock(tmpL, tmpR, static_cast<std::size_t>(take));
            for (int i = 0; i < take; ++i) {
                mono[done + i] = 0.5f * (tmpL[i] + tmpR[i]);
            }
            done += take;
        }
        return;
    }
    float* outL = outputChannelData[0];
    float* outR = outputChannelData[1] ? outputChannelData[1] : outputChannelData[0];
    player_.processBlock(outL, outR, static_cast<std::size_t>(numSamples));
    for (int ch = 2; ch < numOutputChannels; ++ch) {
        if (outputChannelData[ch]) std::fill_n(outputChannelData[ch], numSamples, 0.0f);
    }
}

stable::Drop MainComponent::computeDropTargetAt(int x, int y) const {
    // Reject drops when a modal overlay is active!
    if (overlayKind_ != OverlayKind::None) return stable::Drop::Reject;

    const bool isResynth = (mode_ == core::Mode::Resynth);
    // 1. Explicit input row / drop surface hits take highest priority.
    if (sourceArea_.contains(x, y) && !targetArea_.contains(x, y)) return stable::Drop::Source;
    if (targetArea_.contains(x, y) && !sourceArea_.contains(x, y)) {
        return isResynth ? stable::Drop::Target : stable::Drop::Reject;
    }
    // 2. Result waveform drop (P0/P1 §5.2): Drumulize = whole waveform Source; Resynth = L/R split incl midpoint!
    if (waveformView_.isVisible() && waveformView_.getBounds().contains(x, y)) {
        const auto wb = waveformView_.getBounds();
        return stable::bodyDrop(isResynth, x - wb.getX(), wb.getWidth());
    }
    return stable::Drop::Reject;
}

void MainComponent::updateDropHoverVisuals(stable::Drop target, bool overWave) {
    sourceDrop_.setDragHover(!overWave && target == stable::Drop::Source);
    sourceRow_.setDragHover(!overWave && target == stable::Drop::Source);
    targetDrop_.setDragHover(!overWave && target == stable::Drop::Target);
    targetRow_.setDragHover(!overWave && target == stable::Drop::Target);

    if (overWave && target != stable::Drop::Reject) {
        waveformView_.setExternalDropHover(
            target, mode_ == core::Mode::Resynth,
            textFor(v1::Key::DropSourceReplace), u8(sourceDisplayName_),
            textFor(v1::Key::DropTargetReplace), u8(targetDisplayName_));
    } else {
        waveformView_.clearExternalDropHover();
    }
}

bool MainComponent::isInterestedInFileDrag(const juce::StringArray& files) {
    if (overlayKind_ != OverlayKind::None) return false;
    for (const auto& f : files) {
        const juce::File jf(f);
        // Ignore our own temporary drag WAV files!
        if (stable::isPathInsideDir(toFsPath(jf), tempDragDir_)) return false;
        if (jf.isDirectory()) return true;
        const auto ext = jf.getFileExtension().toStdString();
        if (stable::isSupportedAudioExtension(ext)) return true;
    }
    return false;
}

void MainComponent::fileDragMove(const juce::StringArray&, int x, int y) {
    const auto target = computeDropTargetAt(x, y);
    const bool overWave = waveformView_.isVisible() && waveformView_.getBounds().contains(x, y);
    updateDropHoverVisuals(target, overWave);
}

void MainComponent::fileDragExit(const juce::StringArray&) {
    updateDropHoverVisuals(stable::Drop::Reject, false);
}

void MainComponent::filesDropped(const juce::StringArray& files, int x, int y) {
    fileDragExit(files);
    if (overlayKind_ != OverlayKind::None) return;

    const auto drop = computeDropTargetAt(x, y);
    if (drop == stable::Drop::Reject) {
        setMessage(v1::Key::WrongDrop, StatusBadge::Error);
        return;
    }
    const core::Role role = (drop == stable::Drop::Target) ? core::Role::Target : core::Role::Source;

    // Collect supported audio files, ignore self-drag temp files & JSON!
    std::vector<std::filesystem::path> audioFiles;
    std::filesystem::path droppedDir;
    bool rejectedJson = false;
    for (const auto& s : files) {
        const juce::File jf(s);
        const auto fp = toFsPath(jf);
        if (stable::isPathInsideDir(fp, tempDragDir_)) continue;
        if (jf.isDirectory()) {
            droppedDir = fp;
            audioFiles = scanFolderAudio(fp, false);
            break;
        }
        const auto ext = jf.getFileExtension().toLowerCase().toStdString();
        if (ext == ".json") { rejectedJson = true; continue; }
        if (stable::isSupportedAudioExtension(ext)) audioFiles.push_back(fp);
    }

    if (rejectedJson && audioFiles.empty()) {
        setMessage(v1::Key::UnsupportedFormat, StatusBadge::Error);
        return;
    }
    if (audioFiles.empty()) {
        setMessage(v1::Key::FolderEmpty, StatusBadge::Error);
        return;
    }

    // Folder or multi-file drop opens explicit FolderPicker (never auto-replaces or batch-analyzes!).
    if (!droppedDir.empty() || audioFiles.size() > 1) {
        showFolderPicker(audioFiles, role, droppedDir);
        return;
    }

    if (role == core::Role::Source) requestLoadSource(audioFiles[0]);
    else requestLoadTarget(audioFiles[0]);
}

void MainComponent::timerCallback() {
    player_.reclaim();
    flushRetrySubmission();

    // Check delayed throttled preview render during active slider drag
    if (gestureActive_ && previewPending_) {
        const auto now = std::chrono::steady_clock::now();
        if (std::chrono::duration_cast<std::chrono::milliseconds>(now - lastPreviewTime_).count() >= 75) {
            lastPreviewTime_ = now;
            previewPending_ = false;
            requestRender(true, false, gestureParam_);
        }
    }

    // Acknowledge actual audible revision published by audio callback!
    const auto activeRev = player_.activeRevision();
    const auto epoch = deviceEpoch_.load(std::memory_order_acquire);
    handoff_.acknowledge(epoch, activeRev);

    // Update live elapsed status text while busy
    if (isBusy()) updateBusyStatusText();

    // Boundary wait countdown + Apply now button visibility
    const bool bWait = player_.hasPendingBoundarySwap();
    if (bWait) {
        const int sr = std::max(1, currentDeviceRate_.load(std::memory_order_acquire));
        const double remSec = static_cast<double>(player_.remainingBoundaryFrames()) / sr;
        const auto badgeTxt = textFor(v1::Key::WaitingLoopEnd).replace("{s}", juce::String(remSec, 1));
        waveformView_.setPendingBadge(badgeTxt);
        if (!applyNowBtn_.isVisible()) { applyNowBtn_.setVisible(true); resized(); }
    } else if (lastTimerBoundaryWait_) {
        waveformView_.setPendingBadge({});
        applyNowBtn_.setVisible(false);
        resized();
    }
    lastTimerBoundaryWait_ = bWait;

    // Only update time/playhead when state actually changes (zero idle repaints!)
    const std::size_t cur = player_.playheadFrame();
    std::size_t tot = player_.totalFrames();
    int dispRate = std::max(1, currentDeviceRate_.load(std::memory_order_acquire));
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

    // Real-window self-capture mode (QA screenshot verification)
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
    // 1. Live shortcut rebinding inside F1 modal
    if (overlayKind_ == OverlayKind::Shortcuts && rebindingCmd_) {
        if (key == juce::KeyPress::escapeKey) {
            rebindingCmd_.reset();
            rebuildShortcutsList();
            return true;
        }
        const auto kStr = keyPressToString(key);
        if (kStr.empty()) return false;
        const auto targetCmd = *rebindingCmd_;
        if (auto conflict = shortcuts_.findConflict(targetCmd, kStr)) {
            juce::PopupMenu m;
            m.setLookAndFeel(&look_);
            m.addItem(1, textFor(v1::Key::ShortcutConflict)
                             .replace("{a}", commandLabel(targetCmd))
                             .replace("{b}", commandLabel(*conflict)),
                      false);
            m.addSeparator();
            m.addItem(2, textFor(v1::Key::ShortcutSwap));
            m.addItem(3, textFor(v1::Key::ShortcutUnbind));
            m.addItem(4, textFor(v1::Key::Cancel));
            juce::Component::SafePointer<MainComponent> safe(this);
            m.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&shortcutsViewport_),
                            [safe, targetCmd, kStr](int res) {
                                if (!safe) return;
                                if (res == 2 || res == 3) {
                                    safe->shortcuts_.rebind(targetCmd, kStr, res == 2);
                                    safe->savePreferences();
                                }
                                safe->rebindingCmd_.reset();
                                safe->rebuildShortcutsList();
                            });
            return true;
        }
        shortcuts_.rebind(targetCmd, kStr, false);
        rebindingCmd_.reset();
        savePreferences();
        rebuildShortcutsList();
        return true;
    }

    // 2. Escape hierarchy always active (unless handled by IME/TextEditor below)
    if (key == juce::KeyPress::escapeKey) {
        return handleEscapeHierarchy();
    }

    // 3. Yield ALL typing/editing keys to TextEditor (including JUCE Slider internal editors!)
    if (dynamic_cast<juce::TextEditor*>(orig) != nullptr) return false;
    if (auto* focused = juce::Component::getCurrentlyFocusedComponent()) {
        if (dynamic_cast<juce::TextEditor*>(focused) != nullptr) return false;
    }

    // 4. While a modal overlay is open, block workspace shortcuts (allow Tab/Shift+Tab inside modal!)
    if (overlayKind_ != OverlayKind::None) return false;

    // 5. Match Ctrl+Y alias for Redo
    if ((key.getModifiers().isCtrlDown() || key.getModifiers().isCommandDown()) &&
        !key.getModifiers().isAltDown() && (key.getKeyCode() == 'Y' || key.getKeyCode() == 'y')) {
        executeCommand(stable::CommandId::Redo);
        return true;
    }

    // 6. Distinguish Space on focused Button (let Button handle it) vs workspace Play/Pause!
    if (key == juce::KeyPress::spaceKey && !key.getModifiers().isAnyModifierKeyDown()) {
        if (dynamic_cast<juce::Button*>(orig) != nullptr ||
            dynamic_cast<KitPad*>(orig) != nullptr ||
            dynamic_cast<DropSurface*>(orig) != nullptr) {
            return false;
        }
    }

    const auto kStr = keyPressToString(key);
    if (auto cmd = shortcuts_.match(kStr)) {
        if (isToggleOrActionCommand(*cmd) && canExecuteCommand(*cmd)) {
            executeCommand(*cmd);
            return true;
        }
    }
    return false;
}

} // namespace d2::ui
