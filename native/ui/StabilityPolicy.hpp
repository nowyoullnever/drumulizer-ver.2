#pragma once

#include "core.hpp"
#include "wav.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace stable {

// Message-thread immutable version tokens (aligned with checks/StatePolicy.hpp).
struct Token {
    d2::core::RequestStamp stamp{};
    std::uint64_t session = 0;
    bool operator==(const Token&) const = default;
};

struct Delivery {
    Token request;
    std::uint64_t deviceEpoch = 0;
    std::uint64_t ticket = 0; // strictly monotonic per submission, even on cached PCM replay
    bool operator==(const Delivery&) const = default;
};

struct DragKey {
    Token result;
    unsigned format = 0; // 0 = Float32, 1 = Pcm24
    int slot = -1;       // -1 = loop/resynth result, 0..3 = kit pad
    std::uint64_t generation = 0;
    bool valid() const noexcept { return generation > 0 && result.stamp.serial > 0; }
    bool operator==(const DragKey&) const = default;
};

inline bool accepts(const Token& current, const Token& done) noexcept {
    return current.session == done.session && d2::core::publishable(current.stamp, done.stamp);
}

// Tracks desired / pending / active delivery separation against LoopPlaybackEngine::activeRevision().
struct Handoff {
    std::optional<Delivery> pending;
    std::optional<Delivery> active;
    std::vector<Delivery> inFlight; // tracks queued tickets that may become audible briefly

    bool submitted(const Delivery& d, bool success) {
        if (!success) return false;
        pending = d;
        inFlight.push_back(d);
        if (inFlight.size() > 16) inFlight.erase(inFlight.begin());
        return true;
    }

    bool acknowledge(std::uint64_t epoch, std::uint64_t ticket) {
        if (ticket == 0) return false;
        if (pending && pending->deviceEpoch == epoch && pending->ticket == ticket) {
            active = pending;
            pending.reset();
            inFlight.erase(std::remove_if(inFlight.begin(), inFlight.end(),
                                          [epoch, ticket](const Delivery& d) {
                                              return d.deviceEpoch == epoch && d.ticket <= ticket;
                                          }),
                           inFlight.end());
            return true;
        }
        // Track an older queued ticket becoming audible without marking the newest request synced.
        for (const auto& d : inFlight) {
            if (d.deviceEpoch == epoch && d.ticket == ticket) {
                if (!active || active->deviceEpoch != epoch || active->ticket != ticket) {
                    active = d;
                    return true;
                }
                return false;
            }
        }
        return false;
    }

    void resetForDeviceEpoch() {
        pending.reset();
        active.reset();
        inFlight.clear();
    }

    bool synced(const Token& desired, std::uint64_t epoch) const noexcept {
        return active && active->deviceEpoch == epoch && accepts(desired, active->request);
    }
};

enum class SwapMode { Immediate, LoopEnd };

enum class Drop { Reject, Source, Target };

// Shared hover/drop routing for result waveform and empty body.
// Local coordinates relative to the waveform/body rectangle, NOT the OS window.
// Midpoint x >= width/2 in Transfer(Resynth) routes to Target.
constexpr Drop bodyDrop(bool transfer, int x, int width) noexcept {
    if (width <= 0 || x < 0 || x >= width) return Drop::Reject;
    return (transfer && x >= width / 2) ? Drop::Target : Drop::Source;
}

inline std::uint64_t mapPosition(std::uint64_t pos, std::uint64_t oldN, std::uint64_t newN) noexcept {
    if (!oldN || !newN) return 0;
    return std::min(newN - 1, (pos % oldN) * newN / oldN);
}

// Coalesced pending change tracker: 100 drags of Decay = 1 entry; Decay + Punch = 2 entries.
enum class EditParam {
    None,
    Identity,
    Fidelity,
    Variety,
    Imprint,
    Character,
    Punch,
    Decay,
    Dirt,
    Material,
    Bpm,
    Bars,
    Seed,
    Sensitivity,
    Rhythm,
    Kit,
    Slot0,
    Slot1,
    Slot2,
    Slot3,
    Restore
};

class PendingChanges {
public:
    void add(EditParam p) {
        if (p == EditParam::None) return;
        if (std::find(params_.begin(), params_.end(), p) == params_.end()) {
            params_.push_back(p);
        }
    }
    void clear() { params_.clear(); }
    bool empty() const noexcept { return params_.empty(); }
    std::size_t size() const noexcept { return params_.size(); }
    const std::vector<EditParam>& items() const noexcept { return params_; }

private:
    std::vector<EditParam> params_;
};

// All 25 command entries matching SHORTCUTS.csv.
enum class CommandId {
    PlayPause,
    PlayFromStart,
    CloseOrCancel,
    OpenSource,
    OpenTarget,
    OpenSession,
    SaveSession,
    SaveSessionAs,
    Export,
    Undo,
    Redo,
    Vary,
    NewRhythm,
    NewKit,
    PreviewPad1,
    PreviewPad2,
    PreviewPad3,
    PreviewPad4,
    ReplacePad1,
    ReplacePad2,
    ReplacePad3,
    ReplacePad4,
    ToggleLockPad1,
    ToggleLockPad2,
    ToggleLockPad3,
    ToggleLockPad4,
    ToggleLoop,
    ToggleDetails,
    RecallA,
    RecallB,
    StoreA,
    StoreB,
    ShortcutsHelp,
    Count
};

struct KeySpec {
    // Portable string representation e.g. "Space", "Shift+Space", "Ctrl+O", "Alt+1", "F1".
    std::string text;
    bool operator==(const KeySpec& o) const noexcept { return text == o.text; }
};

struct ShortcutBinding {
    CommandId id = CommandId::PlayPause;
    std::string keyText;
    std::string defaultKeyText;
    bool allowRepeat = false;
    bool globalWhilePlaying = false;
};

inline std::vector<ShortcutBinding> defaultShortcuts() {
    return {
        {CommandId::PlayPause, "Space", "Space", false, true},
        {CommandId::PlayFromStart, "Shift+Space", "Shift+Space", false, true},
        {CommandId::CloseOrCancel, "Esc", "Esc", false, true},
        {CommandId::OpenSource, "Ctrl+O", "Ctrl+O", false, true},
        {CommandId::OpenTarget, "Ctrl+Shift+O", "Ctrl+Shift+O", false, true},
        {CommandId::OpenSession, "Ctrl+Alt+O", "Ctrl+Alt+O", false, true},
        {CommandId::SaveSession, "Ctrl+S", "Ctrl+S", false, true},
        {CommandId::SaveSessionAs, "Ctrl+Shift+S", "Ctrl+Shift+S", false, true},
        {CommandId::Export, "Ctrl+E", "Ctrl+E", false, true},
        {CommandId::Undo, "Ctrl+Z", "Ctrl+Z", false, false},
        {CommandId::Redo, "Ctrl+Shift+Z", "Ctrl+Shift+Z", false, false},
        {CommandId::Vary, "R", "R", false, false},
        {CommandId::NewRhythm, "Shift+R", "Shift+R", false, false},
        {CommandId::NewKit, "K", "K", false, false},
        {CommandId::PreviewPad1, "1", "1", false, false},
        {CommandId::PreviewPad2, "2", "2", false, false},
        {CommandId::PreviewPad3, "3", "3", false, false},
        {CommandId::PreviewPad4, "4", "4", false, false},
        {CommandId::ReplacePad1, "Shift+1", "Shift+1", false, false},
        {CommandId::ReplacePad2, "Shift+2", "Shift+2", false, false},
        {CommandId::ReplacePad3, "Shift+3", "Shift+3", false, false},
        {CommandId::ReplacePad4, "Shift+4", "Shift+4", false, false},
        {CommandId::ToggleLockPad1, "Alt+1", "Alt+1", false, false},
        {CommandId::ToggleLockPad2, "Alt+2", "Alt+2", false, false},
        {CommandId::ToggleLockPad3, "Alt+3", "Alt+3", false, false},
        {CommandId::ToggleLockPad4, "Alt+4", "Alt+4", false, false},
        {CommandId::ToggleLoop, "L", "L", false, false},
        {CommandId::ToggleDetails, "D", "D", false, false},
        {CommandId::RecallA, "A", "A", false, false},
        {CommandId::RecallB, "B", "B", false, false},
        {CommandId::StoreA, "Shift+A", "Shift+A", false, false},
        {CommandId::StoreB, "Shift+B", "Shift+B", false, false},
        {CommandId::ShortcutsHelp, "F1", "F1", false, true},
    };
}

class ShortcutTable {
public:
    ShortcutTable() : bindings_(defaultShortcuts()) {}

    void resetDefaults() { bindings_ = defaultShortcuts(); }

    const std::vector<ShortcutBinding>& all() const noexcept { return bindings_; }

    std::string keyFor(CommandId id) const {
        for (const auto& b : bindings_) {
            if (b.id == id) return b.keyText;
        }
        return {};
    }

    std::optional<CommandId> findConflict(CommandId self, const std::string& keyText) const {
        if (keyText.empty()) return std::nullopt;
        for (const auto& b : bindings_) {
            if (b.id != self && b.keyText == keyText) return b.id;
        }
        return std::nullopt;
    }

    // Rebind mode: "swap" exchanges keys with conflicting command; "unbind" clears conflicting command.
    void rebind(CommandId id, const std::string& newKey, bool swapConflict) {
        std::string oldKey;
        for (auto& b : bindings_) {
            if (b.id == id) oldKey = b.keyText;
        }
        for (auto& b : bindings_) {
            if (b.id != id && !newKey.empty() && b.keyText == newKey) {
                b.keyText = swapConflict ? oldKey : "";
            }
        }
        for (auto& b : bindings_) {
            if (b.id == id) b.keyText = newKey;
        }
    }

    std::optional<CommandId> match(const std::string& keyText) const {
        if (keyText.empty()) return std::nullopt;
        for (const auto& b : bindings_) {
            if (b.keyText == keyText) return b.id;
        }
        return std::nullopt;
    }

    void setRaw(CommandId id, const std::string& keyText) {
        for (auto& b : bindings_) {
            if (b.id == id) {
                b.keyText = keyText;
                return;
            }
        }
    }

private:
    std::vector<ShortcutBinding> bindings_;
};

// Recent files list (max 10, role + selected integer range preserved).
struct RecentFileEntry {
    std::string pathUtf8;
    d2::core::Role role = d2::core::Role::Source;
    d2::core::Frame firstFrame = 0;
    d2::core::Frame endFrame = -1;
};

class RecentFilesList {
public:
    static constexpr std::size_t kMaxEntries = 10;

    void push(const RecentFileEntry& entry) {
        if (entry.pathUtf8.empty()) return;
        items_.erase(std::remove_if(items_.begin(), items_.end(),
                                    [&](const RecentFileEntry& e) {
                                        return e.pathUtf8 == entry.pathUtf8 && e.role == entry.role;
                                    }),
                     items_.end());
        items_.push_front(entry);
        while (items_.size() > kMaxEntries) items_.pop_back();
    }

    void remove(std::size_t index) {
        if (index < items_.size()) items_.erase(items_.begin() + static_cast<std::ptrdiff_t>(index));
    }

    void clear() { items_.clear(); }
    const std::deque<RecentFileEntry>& items() const noexcept { return items_; }

private:
    std::deque<RecentFileEntry> items_;
};

// Recent committed results ring (max 10 metadata entries, LRU shared-PCM budget).
template <typename Meta, typename Payload>
class RecentResultsCache {
public:
    static constexpr std::size_t kMaxEntries = 10;
    static constexpr std::size_t kDefaultMaxBytes = 128u * 1024u * 1024u; // 128 MiB LRU PCM budget

    struct Entry {
        std::uint64_t id = 0;
        Meta meta;
        std::shared_ptr<const Payload> pcm; // may be evicted if over byte budget
        std::size_t approxBytes = 0;
        std::uint64_t touchSeq = 0;
    };

    explicit RecentResultsCache(std::size_t maxBytes = kDefaultMaxBytes) : maxBytes_(maxBytes) {}

    void record(std::uint64_t id, Meta meta, std::shared_ptr<const Payload> pcm, std::size_t approxBytes) {
        // Deduplicate by id if already present.
        for (auto& e : entries_) {
            if (e.id == id) {
                e.meta = std::move(meta);
                e.pcm = std::move(pcm);
                e.approxBytes = approxBytes;
                e.touchSeq = ++touch_;
                evictOverBudget();
                return;
            }
        }
        Entry e;
        e.id = id;
        e.meta = std::move(meta);
        e.pcm = std::move(pcm);
        e.approxBytes = approxBytes;
        e.touchSeq = ++touch_;
        entries_.push_front(std::move(e));
        while (entries_.size() > kMaxEntries) entries_.pop_back();
        evictOverBudget();
    }

    std::optional<Entry> get(std::uint64_t id) {
        for (auto& e : entries_) {
            if (e.id == id) {
                e.touchSeq = ++touch_;
                return e;
            }
        }
        return std::nullopt;
    }

    std::size_t liveBytes() const noexcept {
        std::size_t sum = 0;
        for (const auto& e : entries_) {
            if (e.pcm) sum += e.approxBytes;
        }
        return sum;
    }

    std::size_t cachedPcmCount() const noexcept {
        std::size_t cnt = 0;
        for (const auto& e : entries_) {
            if (e.pcm) ++cnt;
        }
        return cnt;
    }

    void clear() { entries_.clear(); }
    const std::deque<Entry>& items() const noexcept { return entries_; }

private:
    void evictOverBudget() {
        while (liveBytes() > maxBytes_) {
            std::size_t oldestIdx = entries_.size();
            std::uint64_t oldestTouch = ~std::uint64_t{0};
            for (std::size_t i = 0; i < entries_.size(); ++i) {
                if (entries_[i].pcm && entries_[i].touchSeq < oldestTouch) {
                    oldestTouch = entries_[i].touchSeq;
                    oldestIdx = i;
                }
            }
            if (oldestIdx >= entries_.size()) break;
            entries_[oldestIdx].pcm.reset();
        }
    }

    std::size_t maxBytes_;
    std::uint64_t touch_ = 0;
    std::deque<Entry> entries_;
};

// Shared audio file extension filter (case-insensitive). JSON is intentionally NOT audio!
inline bool isSupportedAudioExtension(std::string_view ext) noexcept {
    std::string low;
    low.reserve(ext.size());
    for (char c : ext) low.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    return low == ".wav" || low == ".wave" || low == ".mp3" || low == ".flac";
}

// Guard against dropping the app's own temporary drag-export WAV back onto itself.
inline bool isPathInsideDir(const std::filesystem::path& file, const std::filesystem::path& dir) noexcept {
    if (file.empty() || dir.empty()) return false;
    std::error_code ec;
    const auto cf = std::filesystem::weakly_canonical(file, ec);
    const auto cd = std::filesystem::weakly_canonical(dir, ec);
    if (ec) return false;
    auto itF = cf.begin();
    auto itD = cd.begin();
    for (; itD != cd.end(); ++itD, ++itF) {
        if (itF == cf.end() || *itF != *itD) return false;
    }
    return true;
}

// Non-RT device-only stereo conversion using existing windowed-sinc resampler.
// Duplicates mono to stereo; never modifies the source PCM or exported WAVs!
struct DeviceStereoBuffer {
    std::vector<float> left;
    std::vector<float> right;
    int deviceHz = 48000;
};

inline DeviceStereoBuffer resampleStereoForDevice(const drum::Channels& pcm, int renderHz,
                                                  int deviceHz, std::size_t maxFrames) {
    DeviceStereoBuffer out;
    out.deviceHz = deviceHz > 0 ? deviceHz : renderHz;
    if (pcm.empty() || pcm[0].empty() || renderHz <= 0 || out.deviceHz <= 0) return out;

    drum::Channels resampled;
    const drum::Channels* src = &pcm;
    if (renderHz != out.deviceHz) {
        resampled = d2::io::resampleWindowedSinc(pcm, renderHz, out.deviceHz);
        src = &resampled;
    }
    if (src->empty() || (*src)[0].empty()) return out;

    std::size_t n = (*src)[0].size();
    for (const auto& ch : *src) n = std::min(n, ch.size());
    if (maxFrames > 0) n = std::min(n, maxFrames);
    if (n == 0) return out;

    out.left.resize(n, 0.0f);
    out.right.resize(n, 0.0f);
    const bool stereo = src->size() >= 2;
    for (std::size_t i = 0; i < n; ++i) {
        const double lv = (*src)[0][i];
        const double rv = stereo ? (*src)[1][i] : lv;
        out.left[i] = std::isfinite(lv) ? static_cast<float>(lv) : 0.0f;
        out.right[i] = std::isfinite(rv) ? static_cast<float>(rv) : 0.0f;
    }
    return out;
}

} // namespace stable
