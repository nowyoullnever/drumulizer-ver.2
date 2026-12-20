// Only compiled in the opt-in JUCE measurement build. Uses the normal slider callbacks.
#pragma once
#include "../ui/MainComponent.hpp"
#include <fstream>
#include <iomanip>

namespace d2::ui {
class SoundP0GuiProbe final : private juce::Timer {
public:
    SoundP0GuiProbe(MainComponent& component, const juce::String& output)
        : ui(component), log(std::filesystem::path(output.toWideCharPointer())) {
        sessionPath = std::filesystem::path(output.toWideCharPointer());
        sessionPath += ".session.json";
        ui.player_.setMasterGain(0);
        startTimer(2);
    }

private:
    using Clock = std::chrono::steady_clock;
    MainComponent& ui;
    std::ofstream log;
    Clock::time_point started = Clock::now();
    int submitted = 0, stage = 0;
    drum::Channels reference;
    std::filesystem::path sessionPath;
    uint64_t sessionBefore = 0;
    std::shared_ptr<std::atomic<bool>> monitorsDone = std::make_shared<std::atomic<bool>>(false);

    const drum::Channels& pcm() const {
        return ui.mode_ == core::Mode::Drumulize ? ui.lastLoop_->loopPcm : ui.lastResynth_->pcm;
    }
    bool dragMatches() const {
        auto f = ui.getPreparedDragFile(-1);
        if (!f.existsAsFile())
            return false;
        io::WavSourceReader r(std::filesystem::path(f.getFullPathName().toWideCharPointer()),
                              core::Role::Source);
        const auto& x = pcm();
        if (r.info().engineFrames != static_cast<core::Frame>(x.front().size()) ||
            r.info().channels != int(x.size()))
            return false;
        drum::Channels decoded(x.size(), drum::Signal(x.front().size()));
        r.read(0, r.info().engineFrames, decoded, 0);
        for (size_t c = 0; c < x.size(); ++c)
            for (size_t i = 0; i < x[c].size(); ++i)
                if (std::abs(x[c][i] - decoded[c][i]) > 2e-7)
                    return false;
        return true;
    }
    size_t before = 0;
    bool waiting = false, ready = false;
    void finish(const char* status) {
        log << status << "\n";
        log.flush();
        stopTimer();
        juce::JUCEApplication::getInstance()->quit();
    }
    void timerCallback() override {
        const auto now = Clock::now();
        const double elapsed = std::chrono::duration<double, std::milli>(now - started).count();
        auto& s = ui.preparation_->stats;
        if (elapsed > 60000) {
            finish("TIMEOUT");
            return;
        }
        if (!ready) {
            if (!ui.hasReadyResult() || ui.isInputBusy() || ui.isBusy())
                return;
            ready = true;
            ui.playFromStart();
            auto* device = ui.deviceManager_.getCurrentAudioDevice();
            log << "candidates " << ui.sourceIndex_->candidates.size() << " kit "
                << ui.activeKit_.filledCount << " device " << (device ? "open" : "none") << " Hz "
                << (device ? device->getCurrentSampleRate() : 0) << " block "
                << (device ? device->getCurrentBufferSizeSamples() : 0) << "\n";
            log << "request,observedMs,reads,splits,renders,measurements,index,target,bytes,published,"
                   "ticket,activeTicket\n";
        }
        if (waiting) {
            if (s.published == before)
                return;
            log << submitted << ',' << elapsed << ',' << s.reads << ',' << s.splits << ',' << s.renders
                << ',' << s.measurements << ',' << s.indexCalls << ',' << s.targets << ',' << s.bytes
                << ',' << s.published << ',' << ui.nextTicket_ << ',' << ui.player_.activeRevision()
                << "\n";
            log.flush();
            waiting = false;
        }
        if (submitted == 100) {
            if (stage == 7) {
                if (ui.sessionEpoch_ == sessionBefore || ui.isBusy()) return;
                if (!ui.lastResynth_ || ui.lastResynth_->status != core::ErrorCode::TargetSilent ||
                    ui.hasReadyResult() || ui.getPreparedDragFile(-1).existsAsFile()) {
                    finish("FAIL silent session produced a ready result");
                    return;
                }
                log << "silent session has no exportable or draggable result\n";
                finish("DONE");
                return;
            }
            if (!ui.getPreparedDragFile(-1).existsAsFile())
                return;
            if (ui.isBusy() || ui.player_.activeRevision() != ui.nextTicket_)
                return;
            if (!dragMatches()) {
                finish("FAIL drag PCM");
                return;
            }
            if (stage == 0) {
                std::unordered_set<const rendering::PreparedShot*> held;
                size_t heldPcmBytes = 0;
                for (const auto& slot : ui.activeKit_.slots) {
                    if (slot.shot && held.insert(slot.shot.get()).second)
                        for (auto& ch : slot.shot->pcm)
                            heldPcmBytes += ch.capacity() * sizeof(double);
                }
                log << "resident componentBytes " << s.componentBytes << " shotBytes " << s.shotBytes
                    << " componentHits " << s.componentHits << " shotHits " << s.shotHits
                    << " componentEvictions " << s.componentEvictions << " shotEvictions "
                    << s.shotEvictions << " activeKitUniqueRefs " << held.size() << " activeKitPcmBytes "
                    << heldPcmBytes << "\n";
                reference = pcm();
                ui.storeAB(0);
                before = s.published;
                ui.identityKnob_.setValue(71, juce::sendNotificationSync);
                ui.detailsContent_.punchSld.setValue(83, juce::sendNotificationSync);
                ui.identityKnob_.setValue(72, juce::sendNotificationSync);
            } else if (stage == 1) {
                if (s.published != before + 1 || ui.macros_.identity != 0.72 ||
                    ui.macros_.punch != 0.83 ||
                    !stable::accepts(ui.currentToken(), ui.committedToken_) || reference == pcm()) {
                    finish("FAIL race");
                    return;
                }
                log << "race latest audio, drag and device ticket verified\n";
                ui.storeAB(1);
                ui.recallAB(0);
            } else if (stage == 2) {
                if (reference != pcm()) {
                    finish("FAIL A");
                    return;
                }
                ui.performUndo();
            } else if (stage == 3) {
                if (reference == pcm()) {
                    finish("FAIL Undo");
                    return;
                }
                ui.performRedo();
            } else if (stage == 4) {
                if (reference != pcm()) {
                    finish("FAIL Redo");
                    return;
                }
                log << "A/B Undo Redo drag WAV verified\n";
                sessionBefore = ui.sessionEpoch_;
                ui.lastSessionPath_ = sessionPath;
                ui.saveSessionDialog(false);
                ui.performSessionLoad(sessionPath);
            } else if (stage == 5) {
                if (ui.sessionEpoch_ == sessionBefore)
                    return;
                if (reference != pcm()) {
                    finish("FAIL restored PCM");
                    return;
                }
                ui.previewRawAudio(true);
                ui.previewRawAudio(false);
                ui.auxWorker_->post([done = monitorsDone] {
                    juce::MessageManager::callAsync([done] { done->store(true); });
                });
            } else {
                if (!monitorsDone->load())
                    return;
                if (reference != pcm()) {
                    finish("FAIL monitor PCM");
                    return;
                }
                log << "saved session and SOURCE/TARGET monitor verified\n";
                if (ui.mode_ == core::Mode::Drumulize) {
                    finish("DONE");
                    return;
                }
                auto session = app::loadSessionJson(sessionPath);
                auto silent = juce::File(juce::String::fromUTF8(session.targetPath.c_str()))
                                  .getSiblingFile("silent.wav");
                session.targetPath = silent.getFullPathName().toStdString();
                session.targetFingerprint.clear();
                session.targetFirstFrame = 0;
                session.targetEndFrame = -1;
                app::saveSessionJson(sessionPath, session);
                sessionBefore = ui.sessionEpoch_;
                ui.performSessionLoad(sessionPath);
            }
            ++stage;
            return;
        }
        // Separate sequential latency from cancellation races. Alternate the edited control.
        started = Clock::now();
        before = s.published;
        waiting = true;
        auto& slider = submitted % 2 ? ui.detailsContent_.punchSld : ui.identityKnob_;
        slider.setValue(1 + submitted / 2, juce::sendNotificationSync);
        ++submitted;
    }
};
}
