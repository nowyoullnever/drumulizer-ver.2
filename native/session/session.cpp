#include "session.hpp"

namespace d2::session {
namespace {

std::size_t estimateBytes(const CachedComponent& comp) noexcept {
    std::size_t samples = 0;
    for (const auto& p : comp.parts) {
        samples += p.s.size() + p.t.size() + p.n.size();
    }
    return samples * sizeof(double);
}

} // namespace

std::shared_ptr<const CachedComponent> ComponentCache::get(const core::CacheKey& key) {
    std::lock_guard lock(mutex_);
    const std::string keyStr = key.toString();
    auto it = map_.find(keyStr);
    if (it == map_.end()) {
        ++misses_;
        return nullptr;
    }
    ++hits_;
    lru_.splice(lru_.begin(), lru_, it->second);
    return it->second->value;
}

bool ComponentCache::put(const core::CacheKey& key, std::shared_ptr<const CachedComponent> value,
                         const core::CancelToken* cancel) {
    if (!value) return false;
    if (cancel && cancel->isCancelled()) return false;

    std::lock_guard lock(mutex_);
    const std::string keyStr = key.toString();
    const std::size_t bytes =
        (value->approxBytes > 0) ? value->approxBytes : estimateBytes(*value);
    if (bytes > maxBytes_) return false;

    auto existing = map_.find(keyStr);
    if (existing != map_.end()) {
        usedBytes_ -= existing->second->bytes;
        lru_.erase(existing->second);
        map_.erase(existing);
    }

    while (usedBytes_ + bytes > maxBytes_ && !lru_.empty()) {
        const auto last = std::prev(lru_.end());
        usedBytes_ -= last->bytes;
        map_.erase(last->keyStr);
        lru_.pop_back();
        ++evictions_;
    }

    lru_.push_front({keyStr, std::move(value), bytes});
    map_.emplace(keyStr, lru_.begin());
    usedBytes_ += bytes;
    return true;
}

void ComponentCache::clear() noexcept {
    std::lock_guard lock(mutex_);
    lru_.clear();
    map_.clear();
    usedBytes_ = 0;
}

UndoSnapshot SessionController::capture() const {
    return {macros_, selectedCandidateId_, lockedCandidateIds_};
}

void SessionController::applySnapshot(const UndoSnapshot& snap) {
    macros_ = snap.macros;
    selectedCandidateId_ = snap.selectedCandidateId;
    lockedCandidateIds_ = snap.lockedCandidateIds;
    // Always issue new monotonic revisions when restoring state (SS-01, UI-04).
    ++stamp_.controls;
    ++stamp_.selection;
}

void SessionController::pushUndo(const UndoSnapshot& snap) {
    undoStack_.push_back(snap);
    redoStack_.clear();
}

core::Stamp SessionController::acceptSource(std::string fingerprint) {
    sourceFingerprint_ = std::move(fingerprint);
    ++stamp_.source;
    // New source clears locks from previous source (PR-05: locks protect within a source).
    lockedCandidateIds_.clear();
    selectedCandidateId_.clear();
    phase_ = SessionPhase::Scanning;
    return stamp_;
}

core::Stamp SessionController::acceptTarget(std::string fingerprint) {
    targetFingerprint_ = std::move(fingerprint);
    ++stamp_.target;
    return stamp_;
}

core::Stamp SessionController::updateMacros(const rendering::MacroSettings& next,
                                            bool beginGesture) {
    if (beginGesture) pushUndo(capture());
    macros_ = next;
    ++stamp_.controls;
    return stamp_;
}

core::Stamp SessionController::selectCandidate(std::string candidateId) {
    if (selectedCandidateId_ != candidateId) {
        pushUndo(capture());
        selectedCandidateId_ = std::move(candidateId);
        ++stamp_.selection;
    }
    return stamp_;
}

core::Stamp SessionController::setCandidateLocked(const std::string& candidateId, bool locked) {
    const bool currentlyLocked = lockedCandidateIds_.contains(candidateId);
    if (currentlyLocked == locked) return stamp_;
    pushUndo(capture());
    if (locked) lockedCandidateIds_.insert(candidateId);
    else lockedCandidateIds_.erase(candidateId);
    ++stamp_.selection;
    return stamp_;
}

bool SessionController::isCandidateLocked(const std::string& candidateId) const {
    return lockedCandidateIds_.contains(candidateId);
}

bool SessionController::tryPublish(const PublishedResult& result) {
    if (!core::acceptResult(stamp_, result.stamp, result.usesTarget, false)) {
        ++droppedStalePublications_;
        return false;
    }
    lastPublished_ = result;
    ++acceptedPublications_;
    return true;
}

bool SessionController::undo() {
    if (undoStack_.empty()) return false;
    redoStack_.push_back(capture());
    const auto prev = undoStack_.back();
    undoStack_.pop_back();
    applySnapshot(prev);
    return true;
}

bool SessionController::redo() {
    if (redoStack_.empty()) return false;
    undoStack_.push_back(capture());
    const auto next = redoStack_.back();
    redoStack_.pop_back();
    applySnapshot(next);
    return true;
}

} // namespace d2::session
