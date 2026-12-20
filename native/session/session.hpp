#pragma once

#include "core.hpp"
#include "rendering.hpp"

#include <list>
#include <mutex>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace d2::session {

struct CachedComponent {
    std::vector<drum::Parts> parts;
    int hitFrame = 0;
    core::Frame base = 0;
    int head = 0, tail = 0, windowFrames = 0;
    std::size_t approxBytes = 0;
};

// RAM LRU ComponentCache keyed by content fingerprint + range + rate + version + candidateId (SS-05).
class ComponentCache {
public:
    explicit ComponentCache(std::size_t maxBytes = 128u * 1024u * 1024u) : maxBytes_(maxBytes) {}

    std::shared_ptr<const CachedComponent> get(const core::CacheKey& key);
    // Publishes only if cancel is null or not cancelled.
    bool put(const core::CacheKey& key, std::shared_ptr<const CachedComponent> value,
             const core::CancelToken* cancel = nullptr);
    void clear() noexcept;

    std::size_t entryCount() const noexcept {
        std::lock_guard lock(mutex_);
        return map_.size();
    }
    std::size_t currentBytes() const noexcept {
        std::lock_guard lock(mutex_);
        return usedBytes_;
    }
    std::uint64_t hits() const noexcept {
        std::lock_guard lock(mutex_);
        return hits_;
    }
    std::uint64_t misses() const noexcept {
        std::lock_guard lock(mutex_);
        return misses_;
    }
    std::uint64_t evictions() const noexcept {
        std::lock_guard lock(mutex_);
        return evictions_;
    }

private:
  mutable std::mutex mutex_;
  struct Node {
      std::string keyStr;
      std::shared_ptr<const CachedComponent> value;
      std::size_t bytes = 0;
    };

    std::size_t maxBytes_;
    std::size_t usedBytes_ = 0;
    std::uint64_t hits_ = 0;
    std::uint64_t misses_ = 0;
    std::uint64_t evictions_ = 0;
    std::list<Node> lru_;
    std::unordered_map<std::string, std::list<Node>::iterator> map_;
};

enum class SessionPhase { Empty, Inspecting, RangeRequired, Scanning, PreviewReady, Ready };

struct UndoSnapshot {
    rendering::MacroSettings macros;
    std::string selectedCandidateId;
    std::unordered_set<std::string> lockedCandidateIds;
};

struct PublishedResult {
    core::Stamp stamp;
    std::string candidateId;
    std::string label; // e.g., "A", "B", "C", "D" or "material"
    bool usesTarget = false;
};

// Single serialized state owner for revisions, locking, cancellation, and Undo/Redo (AR-05, SS-01..03, UI-04).
class SessionController {
public:
    core::Stamp stamp() const noexcept { return stamp_; }
    SessionPhase phase() const noexcept { return phase_; }
    const rendering::MacroSettings& macros() const noexcept { return macros_; }
    const std::string& sourceFingerprint() const noexcept { return sourceFingerprint_; }
    const std::string& targetFingerprint() const noexcept { return targetFingerprint_; }
    const std::string& selectedCandidateId() const noexcept { return selectedCandidateId_; }
    const std::unordered_set<std::string>& lockedCandidateIds() const noexcept {
        return lockedCandidateIds_;
    }

    // Source acceptance bumps sourceRevision only; preserves TARGET fingerprint (SS-01).
    core::Stamp acceptSource(std::string fingerprint);
    // Target acceptance bumps targetRevision only; preserves SOURCE and KIT (RS-01, SS-01).
    core::Stamp acceptTarget(std::string fingerprint);
    // Control update bumps controlRevision only; supports coalesced knob drag Undo (UI-04).
    core::Stamp updateMacros(const rendering::MacroSettings& next, bool beginGesture = true);
    // Candidate selection and lock updates bump selectionRevision only.
    core::Stamp selectCandidate(std::string candidateId);
    core::Stamp setCandidateLocked(const std::string& candidateId, bool locked);
    bool isCandidateLocked(const std::string& candidateId) const;

    void setPhase(SessionPhase phase) noexcept { phase_ = phase; }

    // Checks completion against current Stamp before publishing; drops stale results (SS-02, SS-03).
    bool tryPublish(const PublishedResult& result);
    const std::optional<PublishedResult>& lastPublished() const noexcept { return lastPublished_; }
    std::uint64_t acceptedPublications() const noexcept { return acceptedPublications_; }
    std::uint64_t droppedStalePublications() const noexcept { return droppedStalePublications_; }

    // Undo / Redo: restores settings/selection/locks, NEVER decrements revisions (UI-04).
    bool canUndo() const noexcept { return !undoStack_.empty(); }
    bool canRedo() const noexcept { return !redoStack_.empty(); }
    bool undo();
    bool redo();

    std::size_t undoDepth() const noexcept { return undoStack_.size(); }
    std::size_t redoDepth() const noexcept { return redoStack_.size(); }

private:
    UndoSnapshot capture() const;
    void applySnapshot(const UndoSnapshot& snap);
    void pushUndo(const UndoSnapshot& snap);

    core::Stamp stamp_{};
    SessionPhase phase_ = SessionPhase::Empty;
    std::string sourceFingerprint_;
    std::string targetFingerprint_;
    rendering::MacroSettings macros_;
    std::string selectedCandidateId_;
    std::unordered_set<std::string> lockedCandidateIds_;
    std::vector<UndoSnapshot> undoStack_;
    std::vector<UndoSnapshot> redoStack_;
    std::optional<PublishedResult> lastPublished_;
    std::uint64_t acceptedPublications_ = 0;
    std::uint64_t droppedStalePublications_ = 0;
};

} // namespace d2::session
