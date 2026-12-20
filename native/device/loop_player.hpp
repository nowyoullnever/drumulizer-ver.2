#pragma once

#include "device.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace d2::device {

// Real-time zero-alloc, lock-free stereo loop + one-shot preview engine (TIM-05, TIM-06, SES-06).
// - Single-producer (non-RT owner thread) / single-consumer (audio callback).
// - All queue capacities are strictly power-of-two > pool size so every pool slot fits simultaneously.
// - Supports up to 32s @ 96kHz (3,072,000+ frames) by growing FREE slots only on the non-RT producer side.
// - Device-only 10ms equal-sum crossfade on immediate live swaps (never baked into exported WAV/stems).
// - Exact EOF cutoff when looping is OFF (remaining block frames output 0; independent preview stays alive).
class LoopPlaybackEngine {
public:
    static constexpr std::size_t kPoolSize = 4;
    static constexpr std::size_t kQueueCap = 8; // > kPoolSize so SpscQueue never saturates artificially
    static constexpr std::size_t kPreviewPoolSize = 4;
    static constexpr std::size_t kPreviewQueueCap = 8;
    // Default idle allocation sized for 48kHz 33s; free slots grow on-demand up to 96kHz 185s non-RT (supports 3m Resynth).
    static constexpr std::size_t kDefaultLoopFrames = 48000u * 33u;
    static constexpr std::size_t kMaxLoopFrames = 96000u * 185u; // 17,760,000 frames (>= 180s @ 96kHz)
    static constexpr std::size_t kDefaultPreviewFrames = 48000u * 10u;
    static constexpr std::size_t kMaxPreviewFrames = 96000u * 185u; // supports up to 3m range preview @ 96kHz

    struct LoopSlot {
        std::vector<float> left;
        std::vector<float> right;
        std::size_t frames = 0;
        int sampleRate = 48000;
        std::uint64_t revision = 0;
        bool swapAtBoundary = false;
    };

    struct PreviewSlot {
        std::vector<float> left;
        std::vector<float> right;
        std::size_t frames = 0;
        std::uint64_t generation = 0;
    };

    enum class TransportOp : std::uint8_t { Play, Pause, Stop, PlayFromStart, ApplyNow };

    LoopPlaybackEngine() {
        for (std::size_t i = 0; i < kPoolSize; ++i) {
            loopSlots_[i] = std::make_unique<LoopSlot>();
            loopSlots_[i]->left.resize(kDefaultLoopFrames, 0.0f);
            loopSlots_[i]->right.resize(kDefaultLoopFrames, 0.0f);
            freeLoops_.push(i);
        }
        for (std::size_t i = 0; i < kPreviewPoolSize; ++i) {
            previewSlots_[i] = std::make_unique<PreviewSlot>();
            previewSlots_[i]->left.resize(kDefaultPreviewFrames, 0.0f);
            previewSlots_[i]->right.resize(kDefaultPreviewFrames, 0.0f);
            freePreviews_.push(i);
        }
    }

    // Non-RT single-producer thread only: reclaim retired buffer indices.
    void reclaim() noexcept {
        std::size_t idx = 0;
        while (retireLoops_.pop(idx)) {
            if (idx < kPoolSize) {
                loopSlots_[idx]->frames = 0;
                (void)freeLoops_.push(idx);
            }
        }
        while (retirePreviews_.pop(idx)) {
            if (idx < kPreviewPoolSize) {
                previewSlots_[idx]->frames = 0;
                (void)freePreviews_.push(idx);
            }
        }
    }

    // Non-RT single-producer thread only: shrink oversized slots back to default when idle if desired.
    void trimOversizedFreeSlots() {
        reclaim();
        std::array<std::size_t, kPoolSize> popped{};
        std::size_t count = 0;
        while (count < kPoolSize && freeLoops_.pop(popped[count])) {
            auto& s = *loopSlots_[popped[count]];
            if (s.left.capacity() > kDefaultLoopFrames) {
                std::vector<float>(kDefaultLoopFrames, 0.0f).swap(s.left);
                std::vector<float>(kDefaultLoopFrames, 0.0f).swap(s.right);
            }
            ++count;
        }
        for (std::size_t i = 0; i < count; ++i) (void)freeLoops_.push(popped[i]);
    }

    // Non-RT single-producer thread only: submit a complete pre-rendered stereo loop buffer.
    // Returns false if pool is saturated or input is invalid (caller should retain latest & retry).
    bool submitLoop(const float* srcL, const float* srcR, std::size_t frames, int sampleRate,
                    std::uint64_t revision, bool swapAtBoundary = false) noexcept {
        reclaim();
        if (!srcL || frames == 0 || frames > kMaxLoopFrames || sampleRate <= 0) return false;
        std::size_t idx = 0;
        if (!freeLoops_.pop(idx)) return false;

        auto& s = *loopSlots_[idx];
        // Safe non-RT resize ONLY while slot is exclusively owned by producer (not in ready/audio/retire).
        if (s.left.size() < frames || s.right.size() < frames) {
            try {
                const std::size_t targetCap = std::min(kMaxLoopFrames, std::max(frames, kDefaultLoopFrames));
                s.left.resize(targetCap, 0.0f);
                s.right.resize(targetCap, 0.0f);
            } catch (...) {
                s.frames = 0;
                (void)freeLoops_.push(idx);
                return false;
            }
        }
        std::copy_n(srcL, frames, s.left.begin());
        if (srcR) std::copy_n(srcR, frames, s.right.begin());
        else std::copy_n(srcL, frames, s.right.begin());
        s.frames = frames;
        s.sampleRate = sampleRate;
        s.revision = revision;
        s.swapAtBoundary = swapAtBoundary;

        if (!readyLoops_.push(idx)) {
            s.frames = 0;
            (void)freeLoops_.push(idx);
            return false;
        }
        return true;
    }

    // Non-RT single-producer thread only: submit an independent one-shot / raw clip preview.
    bool triggerPreview(const float* srcL, const float* srcR, std::size_t frames,
                        std::uint64_t gen = 0) noexcept {
        reclaim();
        if (!srcL || frames == 0) return false;
        const std::size_t n = std::min(frames, kMaxPreviewFrames);
        std::size_t idx = 0;
        if (!freePreviews_.pop(idx)) return false;

        auto& p = *previewSlots_[idx];
        if (p.left.size() < n || p.right.size() < n) {
            try {
                const std::size_t targetCap = std::min(kMaxPreviewFrames, std::max(n, kDefaultPreviewFrames));
                p.left.resize(targetCap, 0.0f);
                p.right.resize(targetCap, 0.0f);
            } catch (...) {
                p.frames = 0;
                (void)freePreviews_.push(idx);
                return false;
            }
        }
        std::copy_n(srcL, n, p.left.begin());
        if (srcR) std::copy_n(srcR, n, p.right.begin());
        else std::copy_n(srcL, n, p.right.begin());
        p.frames = n;
        p.generation = gen;

        if (!readyPreviews_.push(idx)) {
            p.frames = 0;
            (void)freePreviews_.push(idx);
            return false;
        }
        return true;
    }

    // Atomic transport commands (preserves ordering across rapid Stop + Play calls).
    void setPlaying(bool play) noexcept {
        (void)cmdQueue_.push(play ? TransportOp::Play : TransportOp::Pause);
        playingUiHint_.store(play, std::memory_order_release);
    }
    void requestPause() noexcept { setPlaying(false); }
    void requestPlay() noexcept { setPlaying(true); }
    void playFromStart() noexcept {
        (void)cmdQueue_.push(TransportOp::PlayFromStart);
        playingUiHint_.store(true, std::memory_order_release);
    }
    void requestStop() noexcept {
        (void)cmdQueue_.push(TransportOp::Stop);
        playingUiHint_.store(false, std::memory_order_release);
    }
    void applyPendingNow() noexcept {
        (void)cmdQueue_.push(TransportOp::ApplyNow);
    }
    void stopPreview() noexcept {
        stopPreviewFlag_.store(true, std::memory_order_release);
    }
    void clearLoop() noexcept {
        clearLoopFlag_.store(true, std::memory_order_release);
        playingUiHint_.store(false, std::memory_order_release);
    }

    // UI/consumer helper: returns latest commanded/active playing state.
    bool isPlaying() const noexcept { return playingUiHint_.load(std::memory_order_acquire); }
    bool isPlayingAudible() const noexcept { return playingOut_.load(std::memory_order_acquire); }

    void setLooping(bool loop) noexcept { looping_.store(loop, std::memory_order_release); }
    bool isLooping() const noexcept { return looping_.load(std::memory_order_acquire); }

    void setMasterGain(float gain) noexcept {
        masterGain_.store(std::clamp(gain, 0.0f, 1.5f), std::memory_order_release);
    }
    float masterGain() const noexcept { return masterGain_.load(std::memory_order_acquire); }

    std::size_t playheadFrame() const noexcept { return playheadOut_.load(std::memory_order_acquire); }
    std::size_t totalFrames() const noexcept { return totalFramesOut_.load(std::memory_order_acquire); }
    std::uint64_t activeRevision() const noexcept { return activeRevOut_.load(std::memory_order_acquire); }
    bool hasPendingBoundarySwap() const noexcept { return pendingBoundaryOut_.load(std::memory_order_acquire); }
    std::uint64_t pendingRevision() const noexcept { return pendingRevOut_.load(std::memory_order_acquire); }
    std::size_t remainingBoundaryFrames() const noexcept {
        return remainingBoundaryOut_.load(std::memory_order_acquire);
    }

    // Audio-thread-only: strictly NO alloc, NO lock, NO IO, NO log, NO UI, NO throw!
    void processBlock(float* outL, float* outR, std::size_t blockFrames) noexcept {
        // 1. Drain clear/stop preview flags.
        if (stopPreviewFlag_.exchange(false, std::memory_order_acq_rel)) {
            if (hasPreview_) {
                (void)retirePreviews_.push(currentPreview_);
                hasPreview_ = false;
                previewPos_ = 0;
            }
        }
        if (clearLoopFlag_.exchange(false, std::memory_order_acq_rel)) {
            endFadeIfActive();
            if (hasCurrent_) {
                (void)retireLoops_.push(currentSlot_);
                hasCurrent_ = false;
            }
            if (hasPending_) {
                (void)retireLoops_.push(pendingSlot_);
                hasPending_ = false;
            }
            playing_ = false;
            playhead_ = 0;
            totalFramesOut_.store(0, std::memory_order_release);
            activeRevOut_.store(0, std::memory_order_release);
            playingOut_.store(false, std::memory_order_release);
            playingUiHint_.store(false, std::memory_order_release);
            pendingBoundaryOut_.store(false, std::memory_order_release);
            pendingRevOut_.store(0, std::memory_order_release);
            remainingBoundaryOut_.store(0, std::memory_order_release);
        }

        // 2. Drain ordered transport commands (eliminates Stop/Play race).
        bool forceApplyNow = false;
        TransportOp op{};
        while (cmdQueue_.pop(op)) {
            switch (op) {
            case TransportOp::Play:
                playing_ = true;
                break;
            case TransportOp::Pause:
                playing_ = false;
                break;
            case TransportOp::Stop:
                playing_ = false;
                playhead_ = 0;
                endFadeIfActive();
                break;
            case TransportOp::PlayFromStart:
                playhead_ = 0;
                playing_ = true;
                endFadeIfActive();
                break;
            case TransportOp::ApplyNow:
                forceApplyNow = true;
                break;
            }
        }

        // 3. Collect newly arrived loop buffers (keep latest, retire superseded pending ones).
        std::size_t incoming = 0;
        while (readyLoops_.pop(incoming)) {
            if (hasPending_) (void)retireLoops_.push(pendingSlot_);
            pendingSlot_ = incoming;
            hasPending_ = true;
        }

        const bool isLoop = looping_.load(std::memory_order_acquire);
        const float gain = masterGain_.load(std::memory_order_acquire);

        // 4. Promote pending loop immediately when:
        //    - no current buffer, OR stopped, OR at frame 0, OR looping disabled,
        //    - OR explicit ApplyNow, OR swapAtBoundary == false (default Immediate mode).
        if (hasPending_) {
            const auto& pend = *loopSlots_[pendingSlot_];
            const bool immediate = !hasCurrent_ || !playing_ || playhead_ == 0 ||
                                   !isLoop || forceApplyNow || !pend.swapAtBoundary;
            if (immediate) {
                promotePendingImmediate(playing_ && hasCurrent_ && playhead_ > 0);
            }
        }

        // 5. Collect latest preview trigger.
        std::size_t pIn = 0;
        while (readyPreviews_.pop(pIn)) {
            if (hasPreview_) (void)retirePreviews_.push(currentPreview_);
            currentPreview_ = pIn;
            hasPreview_ = true;
            previewPos_ = 0;
        }

        // 6. Render audio block.
        for (std::size_t i = 0; i < blockFrames; ++i) {
            float l = 0.0f;
            float r = 0.0f;

            if (playing_ && hasCurrent_) {
                const auto& cur = *loopSlots_[currentSlot_];
                if (playhead_ < cur.frames) {
                    const float curL = cur.left[playhead_];
                    const float curR = cur.right[playhead_];
                    if (fading_ && hasFadeFrom_) {
                        const auto& prev = *loopSlots_[fadeFromSlot_];
                        const float fadeIn = static_cast<float>(fadePos_ + 1) / static_cast<float>(fadeLen_);
                        const float fadeOut = 1.0f - fadeIn; // exact sum = 1.0 (no level bump on identical signal!)
                        const float pL = (fadeFromPos_ < prev.frames) ? prev.left[fadeFromPos_] : 0.0f;
                        const float pR = (fadeFromPos_ < prev.frames) ? prev.right[fadeFromPos_] : 0.0f;
                        l += pL * fadeOut + curL * fadeIn;
                        r += pR * fadeOut + curR * fadeIn;
                        ++fadeFromPos_;
                        if (fadeFromPos_ >= prev.frames) fadeFromPos_ = isLoop ? 0 : prev.frames;
                        ++fadePos_;
                        if (fadePos_ >= fadeLen_) {
                            endFadeIfActive();
                        }
                    } else {
                        l += curL;
                        r += curR;
                    }
                    ++playhead_;
                }
                if (playhead_ >= cur.frames) {
                    if (isLoop) {
                        playhead_ = 0;
                        // Seamless boundary swap when swapAtBoundary == true (TIM-06)!
                        if (hasPending_) {
                            endFadeIfActive();
                            (void)retireLoops_.push(currentSlot_);
                            currentSlot_ = pendingSlot_;
                            hasPending_ = false;
                            totalFramesOut_.store(loopSlots_[currentSlot_]->frames,
                                                  std::memory_order_release);
                            activeRevOut_.store(loopSlots_[currentSlot_]->revision,
                                                std::memory_order_release);
                        }
                    } else {
                        // EOF with looping OFF: stop cleanly and emit 0 for remaining block frames!
                        playhead_ = 0;
                        playing_ = false;
                        endFadeIfActive();
                        playingUiHint_.store(false, std::memory_order_release);
                    }
                }
            }

            // Independent preview mixes through to completion even after main loop EOF.
            if (hasPreview_) {
                const auto& pv = *previewSlots_[currentPreview_];
                if (previewPos_ < pv.frames) {
                    l += pv.left[previewPos_];
                    r += pv.right[previewPos_];
                    ++previewPos_;
                }
                if (previewPos_ >= pv.frames) {
                    (void)retirePreviews_.push(currentPreview_);
                    hasPreview_ = false;
                    previewPos_ = 0;
                }
            }

            outL[i] = std::clamp(l * gain, -0.99f, 0.99f);
            outR[i] = std::clamp(r * gain, -0.99f, 0.99f);
        }

        // 7. Publish telemetry atomics for UI thread.
        playheadOut_.store(playhead_, std::memory_order_release);
        playingOut_.store(playing_, std::memory_order_release);
        const bool pendingWait = hasPending_ && hasCurrent_ && playing_ && isLoop &&
                                 loopSlots_[pendingSlot_]->swapAtBoundary;
        pendingBoundaryOut_.store(pendingWait, std::memory_order_release);
        if (pendingWait) {
            const auto& cur = *loopSlots_[currentSlot_];
            pendingRevOut_.store(loopSlots_[pendingSlot_]->revision, std::memory_order_release);
            remainingBoundaryOut_.store(playhead_ < cur.frames ? (cur.frames - playhead_) : 0,
                                          std::memory_order_release);
        } else {
            pendingRevOut_.store(0, std::memory_order_release);
            remainingBoundaryOut_.store(0, std::memory_order_release);
        }
    }

private:
    static std::size_t mapPosition(std::size_t pos, std::size_t oldN, std::size_t newN) noexcept {
        if (oldN == 0 || newN == 0) return 0;
        if (oldN == newN) return pos % oldN;
        const std::uint64_t mapped =
            (static_cast<std::uint64_t>(pos % oldN) * static_cast<std::uint64_t>(newN)) /
            static_cast<std::uint64_t>(oldN);
        return static_cast<std::size_t>(std::min<std::uint64_t>(newN - 1, mapped));
    }

    void endFadeIfActive() noexcept {
        if (hasFadeFrom_) {
            (void)retireLoops_.push(fadeFromSlot_);
            hasFadeFrom_ = false;
        }
        fading_ = false;
        fadePos_ = 0;
        fadeLen_ = 0;
        fadeFromPos_ = 0;
    }

    void promotePendingImmediate(bool withCrossfade) noexcept {
        const auto& next = *loopSlots_[pendingSlot_];
        if (!hasCurrent_) {
            currentSlot_ = pendingSlot_;
            hasCurrent_ = true;
            hasPending_ = false;
            playhead_ = 0;
            endFadeIfActive();
        } else {
            const std::size_t oldSlot = currentSlot_;
            const std::size_t oldFrames = loopSlots_[oldSlot]->frames;
            const std::size_t oldPos = playhead_;
            const std::size_t newPos = mapPosition(oldPos, oldFrames, next.frames);

            if (withCrossfade && oldFrames > 0 && next.frames > 0) {
                // If already fading (3rd rapid swap), retire the oldest slot and fade from the
                // previously active slot — bounds mixing to max 2 slots, never leaks a slot.
                if (hasFadeFrom_) {
                    (void)retireLoops_.push(fadeFromSlot_);
                }
                fadeFromSlot_ = oldSlot;
                fadeFromPos_ = oldPos < oldFrames ? oldPos : 0;
                hasFadeFrom_ = true;
                // 10ms device-only crossfade bounded by buffer length.
                const std::size_t targetFade = static_cast<std::size_t>(std::max(1, next.sampleRate / 100));
                fadeLen_ = std::max<std::size_t>(1, std::min({targetFade, oldFrames, next.frames}));
                fadePos_ = 0;
                fading_ = true;
            } else {
                endFadeIfActive();
                (void)retireLoops_.push(oldSlot);
            }
            currentSlot_ = pendingSlot_;
            hasPending_ = false;
            playhead_ = withCrossfade ? newPos : std::min(newPos, next.frames > 0 ? next.frames - 1 : 0);
            if (!playing_) playhead_ = (oldFrames > 0 && next.frames > 0) ? mapPosition(oldPos, oldFrames, next.frames) : 0;
        }
        totalFramesOut_.store(loopSlots_[currentSlot_]->frames, std::memory_order_release);
        activeRevOut_.store(loopSlots_[currentSlot_]->revision, std::memory_order_release);
    }

    std::array<std::unique_ptr<LoopSlot>, kPoolSize> loopSlots_;
    SpscQueue<std::size_t, kQueueCap> freeLoops_;
    SpscQueue<std::size_t, kQueueCap> readyLoops_;
    SpscQueue<std::size_t, kQueueCap> retireLoops_;
    std::size_t currentSlot_ = 0;
    std::size_t pendingSlot_ = 0;
    std::size_t fadeFromSlot_ = 0;
    bool hasCurrent_ = false;
    bool hasPending_ = false;
    bool hasFadeFrom_ = false;
    bool fading_ = false;
    std::size_t fadePos_ = 0;
    std::size_t fadeLen_ = 0;
    std::size_t fadeFromPos_ = 0;
    std::size_t playhead_ = 0;
    bool playing_ = false;

    std::array<std::unique_ptr<PreviewSlot>, kPreviewPoolSize> previewSlots_;
    SpscQueue<std::size_t, kPreviewQueueCap> freePreviews_;
    SpscQueue<std::size_t, kPreviewQueueCap> readyPreviews_;
    SpscQueue<std::size_t, kPreviewQueueCap> retirePreviews_;
    std::size_t currentPreview_ = 0;
    bool hasPreview_ = false;
    std::size_t previewPos_ = 0;

    SpscQueue<TransportOp, 16> cmdQueue_;

    std::atomic<bool> playingUiHint_{false};
    std::atomic<bool> playingOut_{false};
    std::atomic<bool> looping_{true};
    std::atomic<bool> stopPreviewFlag_{false};
    std::atomic<bool> clearLoopFlag_{false};
    std::atomic<float> masterGain_{0.85f};
    std::atomic<std::size_t> playheadOut_{0};
    std::atomic<std::size_t> totalFramesOut_{0};
    std::atomic<std::uint64_t> activeRevOut_{0};
    std::atomic<bool> pendingBoundaryOut_{false};
    std::atomic<std::uint64_t> pendingRevOut_{0};
    std::atomic<std::size_t> remainingBoundaryOut_{0};
};

} // namespace d2::device
