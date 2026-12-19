#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace d2::device {

// Lock-free fixed-capacity single-producer single-consumer queue (SS-04, AR-06).
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4324)
#endif
template <typename T, std::size_t Capacity>
class SpscQueue {
    static_assert(Capacity >= 2 && (Capacity & (Capacity - 1)) == 0,
                  "Capacity must be a power of two >= 2");

public:
    bool push(const T& item) noexcept {
        const std::size_t head = head_.load(std::memory_order_relaxed);
        const std::size_t next = (head + 1u) & (Capacity - 1u);
        if (next == tail_.load(std::memory_order_acquire)) return false;
        ring_[head] = item;
        head_.store(next, std::memory_order_release);
        return true;
    }

    bool pop(T& out) noexcept {
        const std::size_t tail = tail_.load(std::memory_order_relaxed);
        if (tail == head_.load(std::memory_order_acquire)) return false;
        out = ring_[tail];
        tail_.store((tail + 1u) & (Capacity - 1u), std::memory_order_release);
        return true;
    }

    bool empty() const noexcept {
        return head_.load(std::memory_order_acquire) == tail_.load(std::memory_order_acquire);
    }

private:
    std::array<T, Capacity> ring_{};
    alignas(64) std::atomic<std::size_t> head_{0};
    alignas(64) std::atomic<std::size_t> tail_{0};
};
#ifdef _MSC_VER
#pragma warning(pop)
#endif

// Pre-allocated immutable buffer slot for zero-allocation audio callbacks (AR-06, SS-04).
struct AudioSlot {
    static constexpr std::size_t kMaxFrames = 96000; // 2 s @ 48 kHz
    std::array<float, kMaxFrames> left{};
    std::array<float, kMaxFrames> right{};
    std::size_t frames = 0;
    int channels = 1;
    std::uint64_t generation = 0;
    bool active = false;
};

// Worker/Audio-thread buffer handoff pool with safe retirement queue (SS-04).
template <std::size_t PoolSize = 8>
class PlaybackBridge {
    static_assert(PoolSize >= 4 && (PoolSize & (PoolSize - 1)) == 0,
                  "PoolSize must be a power of two >= 4");

public:
    PlaybackBridge() : slots_(std::make_unique<std::array<AudioSlot, PoolSize>>()) {
        for (std::size_t i = 0; i < PoolSize; ++i) freeSlots_.push(i);
    }

    // Worker-only: reclaim any retired slots pushed by the audio callback.
    std::size_t reclaimRetired() noexcept {
        std::size_t reclaimed = 0;
        std::size_t idx = 0;
        while (retireQueue_.pop(idx)) {
            (*slots_)[idx].active = false;
            (*slots_)[idx].frames = 0;
            freeSlots_.push(idx);
            ++reclaimed;
        }
        return reclaimed;
    }

    // Worker-only: prepare a free slot and submit it to the audio thread.
    // Returns false if pool is saturated (never overwrites an active/reading slot!).
    bool submitBuffer(const float* srcL, const float* srcR, std::size_t frames, int channels,
                      std::uint64_t generation) noexcept {
        reclaimRetired();
        if (frames == 0 || frames > AudioSlot::kMaxFrames || (channels != 1 && channels != 2)) {
            return false;
        }
        std::size_t slotIdx = 0;
        if (!freeSlots_.pop(slotIdx)) return false;

        auto& slot = (*slots_)[slotIdx];
        std::copy_n(srcL, frames, slot.left.begin());
        if (channels == 2 && srcR) {
            std::copy_n(srcR, frames, slot.right.begin());
        } else {
            std::copy_n(srcL, frames, slot.right.begin());
        }
        slot.frames = frames;
        slot.channels = channels;
        slot.generation = generation;
        slot.active = true;

        if (!readyQueue_.push(slotIdx)) {
            slot.active = false;
            freeSlots_.push(slotIdx);
            return false;
        }
        return true;
    }

    // Audio-thread-only: strictly NO alloc, NO lock, NO IO, NO FFT, NO log, NO throw!
    void processBlock(float* outL, float* outR, std::size_t blockFrames) noexcept {
        std::size_t incoming = 0;
        while (readyQueue_.pop(incoming)) {
            if (hasCurrent_) {
                retireQueue_.push(currentSlot_);
            }
            currentSlot_ = incoming;
            hasCurrent_ = true;
            playhead_ = 0;
        }

        if (!hasCurrent_) {
            std::fill_n(outL, blockFrames, 0.0f);
            std::fill_n(outR, blockFrames, 0.0f);
            return;
        }

        const auto& slot = (*slots_)[currentSlot_];
        for (std::size_t i = 0; i < blockFrames; ++i) {
            if (playhead_ < slot.frames) {
                outL[i] = slot.left[playhead_];
                outR[i] = slot.right[playhead_];
                ++playhead_;
            } else {
                outL[i] = 0.0f;
                outR[i] = 0.0f;
            }
        }
        if (playhead_ >= slot.frames) {
            retireQueue_.push(currentSlot_);
            hasCurrent_ = false;
            currentSlot_ = 0;
            playhead_ = 0;
        }
    }

    std::size_t poolSize() const noexcept { return PoolSize; }

private:
    std::unique_ptr<std::array<AudioSlot, PoolSize>> slots_;
    SpscQueue<std::size_t, PoolSize> freeSlots_;
    SpscQueue<std::size_t, PoolSize> readyQueue_;
    SpscQueue<std::size_t, PoolSize> retireQueue_;
    std::size_t currentSlot_ = 0;
    bool hasCurrent_ = false;
    std::size_t playhead_ = 0;
};

} // namespace d2::device
