#include "app_service.hpp"
#include "json.hpp"
#include "sha256.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <map>
#include <sstream>
#include <unordered_set>

namespace d2::app {
namespace {

using Clock = std::chrono::steady_clock;

double elapsedMs(Clock::time_point a, Clock::time_point b) noexcept {
    return std::chrono::duration<double, std::milli>(b - a).count();
}

std::uint64_t splitmix64(std::uint64_t x) noexcept {
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

double bufPeak(const drum::Channels& chs) noexcept {
    double p = 0.0;
    for (const auto& ch : chs) {
        for (double v : ch) p = std::max(p, std::abs(v));
    }
    return p;
}

// Compute role affinity score (lower is better match).
// Uses P1 multi-res SourceFeatures::affinity when available; preserves P0 ranking for legacy-v0!
double roleScore(rhythm::SlotRole role, const analysis::CandidateEntry& c) noexcept {
    if (c.sourceFeatures.hasDetailedFeatures) {
        const std::size_t rIdx = static_cast<std::size_t>(role);
        if (rIdx < c.sourceFeatures.affinity.size()) {
            return 1.0 - std::clamp(static_cast<double>(c.sourceFeatures.affinity[rIdx]), 0.0, 1.0);
        }
    }
    const double cent = c.timbre.spectralCentroidHz;
    const double atkBonus = c.attack ? 0.0 : 0.35;
    switch (role) {
    case rhythm::SlotRole::Kick:
        return std::abs(cent - 140.0) / 1000.0 + (1.0 - c.timbre.bandEnergy[0]) * 1.4 + atkBonus;
    case rhythm::SlotRole::Snare:
        return std::abs(cent - 1200.0) / 2000.0 + (1.0 - c.timbre.bandEnergy[1] - c.timbre.bandEnergy[2]) + atkBonus;
    case rhythm::SlotRole::Hat:
        return std::abs(cent - 5500.0) / 4000.0 + (1.0 - c.timbre.bandEnergy[3]) * 1.3 + atkBonus;
    case rhythm::SlotRole::Texture:
        return (c.attack ? 0.25 : 0.0) + std::abs(c.timbre.spectralFlatness - 0.15);
    }
    return 1.0;
}

// Strict-weak-ordering quantized comparison (SOUND-P1 §5.1).
bool betterRoleRank(rhythm::SlotRole role, const analysis::CandidateEntry& a,
                    const analysis::CandidateEntry& b) noexcept {
    const auto qa = static_cast<std::int64_t>(std::llround(roleScore(role, a) * 1e6));
    const auto qb = static_cast<std::int64_t>(std::llround(roleScore(role, b) * 1e6));
    if (qa != qb) return qa < qb;
    return a.id < b.id;
}

bool isNearDuplicateOfAny(const analysis::SourceIndex& idx, std::size_t candIdx,
                          const std::vector<std::size_t>& usedIndices) noexcept {
    const auto& sf = idx.candidates[candIdx].sourceFeatures;
    if (!sf.hasDetailedFeatures) return false;
    for (std::size_t u : usedIndices) {
        if (u < idx.candidates.size() && idx.candidates[u].sourceFeatures.hasDetailedFeatures) {
            if (analysis::sourceFeatureDistance(sf, idx.candidates[u].sourceFeatures) <= 0.08) {
                return true;
            }
        }
    }
    return false;
}

// Simple strict JSON helpers for session persistence.
struct SJson {
    enum Type { Null, Bool, Number, String, Array, Object };
    Type type = Null;
    bool b = false;
    double n = 0.0;
    std::string s;
    std::vector<SJson> a;
    std::map<std::string, SJson> o;
    const SJson* get(const std::string& k) const {
        if (type != Object) return nullptr;
        auto it = o.find(k);
        return (it == o.end()) ? nullptr : &it->second;
    }
};

class SJsonParser {
public:
    explicit SJsonParser(const std::string& src) : s_(src) {}
    SJson parse() {
        skip();
        auto v = val();
        skip();
        if (p_ != s_.size()) throw core::EngineError(core::ErrorCode::InputInvalid, "Trailing JSON");
        return v;
    }

private:
    void skip() {
        while (p_ < s_.size() && (s_[p_] == ' ' || s_[p_] == '\t' || s_[p_] == '\r' || s_[p_] == '\n'))
            ++p_;
    }
    char peek() const {
        if (p_ >= s_.size()) throw core::EngineError(core::ErrorCode::InputInvalid, "Unexpected JSON EOF");
        return s_[p_];
    }
    SJson val() {
        skip();
        char c = peek();
        if (c == '{') {
            ++p_;
            SJson v;
            v.type = SJson::Object;
            skip();
            if (peek() == '}') { ++p_; return v; }
            while (true) {
                skip();
                auto k = str();
                skip();
                if (peek() != ':') throw core::EngineError(core::ErrorCode::InputInvalid, "Expected ':'");
                ++p_;
                v.o[std::move(k)] = val();
                skip();
                if (peek() == '}') { ++p_; return v; }
                if (peek() != ',') throw core::EngineError(core::ErrorCode::InputInvalid, "Expected ','");
                ++p_;
            }
        }
        if (c == '[') {
            ++p_;
            SJson v;
            v.type = SJson::Array;
            skip();
            if (peek() == ']') { ++p_; return v; }
            while (true) {
                v.a.push_back(val());
                skip();
                if (peek() == ']') { ++p_; return v; }
                if (peek() != ',') throw core::EngineError(core::ErrorCode::InputInvalid, "Expected ','");
                ++p_;
            }
        }
        if (c == '"') {
            SJson v;
            v.type = SJson::String;
            v.s = str();
            return v;
        }
        if (s_.compare(p_, 4, "true") == 0) { p_ += 4; SJson v; v.type = SJson::Bool; v.b = true; return v; }
        if (s_.compare(p_, 5, "false") == 0) { p_ += 5; SJson v; v.type = SJson::Bool; v.b = false; return v; }
        if (s_.compare(p_, 4, "null") == 0) { p_ += 4; return {}; }
        return num();
    }
    std::string str() {
        if (peek() != '"') throw core::EngineError(core::ErrorCode::InputInvalid, "Expected '\"'");
        ++p_;
        std::string out;
        while (p_ < s_.size()) {
            char c = s_[p_++];
            if (c == '"') return out;
            if (c == '\\') {
                if (p_ >= s_.size()) throw core::EngineError(core::ErrorCode::InputInvalid, "Bad escape");
                char e = s_[p_++];
                if (e == '"' || e == '\\' || e == '/') out.push_back(e);
                else if (e == 'n') out.push_back('\n');
                else if (e == 'r') out.push_back('\r');
                else if (e == 't') out.push_back('\t');
                else if (e == 'b') out.push_back('\b');
                else if (e == 'f') out.push_back('\f');
                else if (e == 'u' && p_ + 4 <= s_.size()) {
                    unsigned cp = 0;
                    for (int i = 0; i < 4; ++i) {
                        char h = s_[p_++];
                        cp <<= 4;
                        if (h >= '0' && h <= '9') cp |= unsigned(h - '0');
                        else if (h >= 'a' && h <= 'f') cp |= unsigned(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') cp |= unsigned(h - 'A' + 10);
                    }
                    if (cp < 0x80) out.push_back(static_cast<char>(cp));
                    else if (cp < 0x800) {
                        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                    } else {
                        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                    }
                }
            } else {
                out.push_back(c);
            }
        }
        throw core::EngineError(core::ErrorCode::InputInvalid, "Unterminated string");
    }
    SJson num() {
        std::size_t st = p_;
        if (s_[p_] == '-') ++p_;
        while (p_ < s_.size() && ((s_[p_] >= '0' && s_[p_] <= '9') || s_[p_] == '.' ||
                                  s_[p_] == 'e' || s_[p_] == 'E' || s_[p_] == '+' || s_[p_] == '-'))
            ++p_;
        std::string tok = s_.substr(st, p_ - st);
        char* end = nullptr;
        double d = std::strtod(tok.c_str(), &end);
        if (end != tok.c_str() + tok.size() || !std::isfinite(d)) {
            throw core::EngineError(core::ErrorCode::InputInvalid, "Invalid JSON number");
        }
        SJson v;
        v.type = SJson::Number;
        v.n = d;
        return v;
    }
    const std::string& s_;
    std::size_t p_ = 0;
};

} // namespace

std::string sanitizeWindowsFileName(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (unsigned char ch : raw) {
        if (ch < 32 || ch == '<' || ch == '>' || ch == ':' || ch == '"' || ch == '/' ||
            ch == '\\' || ch == '|' || ch == '?' || ch == '*') {
            out.push_back('_');
        } else {
            out.push_back(static_cast<char>(ch));
        }
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == '.')) out.pop_back();
    if (out.empty()) return "drumulizer_out";
    std::string upper;
    for (char c : out) upper.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    static const std::unordered_set<std::string> reserved = {
        "CON", "PRN", "AUX", "NUL", "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7",
        "COM8", "COM9", "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"};
    const auto dotPos = upper.find('.');
    const std::string stem = (dotPos == std::string::npos) ? upper : upper.substr(0, dotPos);
    if (reserved.contains(stem)) out = "_" + out;
    return out;
}

std::string computeKitFingerprint(const ActiveKit& kit, const rendering::MacroSettings& macros) {
    std::ostringstream os;
    os << kit.sourceFingerprint << "|" << kit.sampleRate << "|" << kit.channels << "|"
       << macros.hash() << "|";
    for (const auto& s : kit.slots) {
        os << static_cast<int>(s.role) << ":" << s.candidateId << ":" << s.plan.planId << ":"
           << (s.shot ? s.shot->shapeVersion : std::string{}) << ":" << (s.filled ? 1 : 0) << ";";
    }
    return core::Sha256::hashString(os.str());
}

namespace {

bool planValidForIndex(const rendering::ShotPlan& plan, const analysis::SourceIndex& idx) {
    if (plan.bodyId.empty()) return false;
    auto hasId = [&](const std::string& cid) {
        for (const auto& c : idx.candidates) {
            if (c.id == cid) return true;
        }
        return false;
    };
    if (!hasId(plan.bodyId)) return false;
    for (int l = 0; l < 4; ++l) {
        const auto& opt = plan.layers[static_cast<std::size_t>(l)];
        if (!opt.has_value()) continue;
        if (!hasId(opt->candidateId)) return false;
        if (opt->first < 0 || opt->end < opt->first || opt->end > idx.engineFrames) return false;
    }
    return true;
}

void prepareSlotShot(const io::SourceReader& reader, const analysis::SourceIndex& idx,
                     const analysis::CandidateEntry& body, int slotIdx,
                     const rendering::MacroSettings& macros, std::uint64_t kitSeed,
                     rendering::AssemblyVersion assembly, rendering::ShapeVersion shape,
                     const rendering::ShotPlan* preservePlan, KitSlot& slot,
                     PreparationService& preparation, core::CancelToken* cancel) {
    slot.candidateId = body.id;
    if (assembly == rendering::AssemblyVersion::SingleV0 || !body.sourceFeatures.hasDetailedFeatures) {
        slot.plan = rendering::ShotPlan{};
        slot.plan.bodyId = body.id;
        slot.plan.assemblyVersion = std::string(rendering::kAssemblySingle);
        slot.plan.roleIndex = slotIdx;
        slot.plan.bodyLocked = slot.bodyLocked;
        slot.plan.planId = rendering::computePlanId(idx.contentFingerprint, idx.firstSourceFrame,
                                                    idx.endSourceFrame, idx.engineHz, slot.plan);
        if (shape == rendering::ShapeVersion::ShapeV1) {
            slot.shot = preparation.prepareAssembled(reader, idx, slot.plan, macros, cancel, 0, {}, shape);
        } else {
            slot.shot = preparation.prepare(reader, idx, body, macros, cancel);
        }
    } else if (preservePlan && preservePlan->bodyId == body.id && planValidForIndex(*preservePlan, idx)) {
        rendering::ShotPlan p = *preservePlan;
        p.bodyLocked = slot.bodyLocked;
        p.roleIndex = slotIdx;
        slot.shot = preparation.prepareAssembled(reader, idx, p, macros, cancel, 0, {}, shape);
        slot.plan = slot.shot->plan.planId.empty() ? p : slot.shot->plan;
        slot.plan.bodyLocked = slot.bodyLocked;
        slot.surfaceRevision = slot.plan.surfaceRevision;
    } else {
        auto planned = rendering::planShot(idx, body, slotIdx, kitSeed, slot.surfaceRevision, false, nullptr);
        planned.plan.bodyLocked = slot.bodyLocked;
        slot.shot = preparation.prepareAssembled(reader, idx, planned.plan, macros, cancel, 0,
                                                 planned.fallbacks, shape);
        slot.plan = slot.shot->plan.planId.empty() ? planned.plan : slot.shot->plan;
        slot.plan.bodyLocked = slot.bodyLocked;
        slot.surfaceRevision = slot.plan.surfaceRevision;
    }
    slot.filled = (slot.shot && slot.shot->peak > 1e-8);
}

} // namespace

ActiveKit buildActiveKit(const io::SourceReader &reader, const analysis::SourceIndex &idx,
                         const rendering::MacroSettings &macros, std::uint64_t kitSeed,
                         std::uint64_t kitRevision, const ActiveKit *previous, bool kitLocked,
                         const std::array<bool, kKitSlotCount> &slotLocks,
                         const std::vector<std::string> &forcedCandidateIds, core::CancelToken *cancel,
                         PreparationService *service, rendering::AssemblyVersion assembly,
                         const std::array<bool, kKitSlotCount> &bodyLocks,
                         const std::array<std::optional<rendering::ShotPlan>, kKitSlotCount> &forcedPlans,
                         rendering::ShapeVersion shape) {
    PreparationService local;
    auto &preparation = service ? *service : local;
    ActiveKit kit;
    kit.sourceFingerprint = reader.info().contentFingerprint;
    kit.sampleRate = reader.info().engineHz;
    kit.channels = reader.info().channels;

    static constexpr std::array<rhythm::SlotRole, kKitSlotCount> kRoles = {
        rhythm::SlotRole::Kick, rhythm::SlotRole::Snare, rhythm::SlotRole::Hat,
        rhythm::SlotRole::Texture};

    std::map<std::string, std::size_t> idToIdx;
    for (std::size_t i = 0; i < idx.candidates.size(); ++i) {
        idToIdx[idx.candidates[i].id] = i;
    }

    std::unordered_set<std::string> usedIds;
    std::vector<std::size_t> usedIndices;
    std::array<bool, kKitSlotCount> slotAssigned{};

    // Pass 1: reserve forced plans, forced IDs, full-locked slots, and body-locked slots FIRST.
    for (int s = 0; s < kKitSlotCount; ++s) {
        if (cancel) cancel->throwIfCancelled();
        auto& slot = kit.slots[static_cast<std::size_t>(s)];
        slot.role = kRoles[static_cast<std::size_t>(s)];
        slot.locked = slotLocks[static_cast<std::size_t>(s)];
        slot.bodyLocked = bodyLocks[static_cast<std::size_t>(s)] ||
                          (previous && previous->sourceFingerprint == kit.sourceFingerprint &&
                           previous->slots[static_cast<std::size_t>(s)].bodyLocked);

        const auto& forcedPlanOpt = forcedPlans[static_cast<std::size_t>(s)];
        const bool samePrevSource = (previous && previous->sourceFingerprint == kit.sourceFingerprint);
        const auto* prevSlot = samePrevSource ? &previous->slots[static_cast<std::size_t>(s)] : nullptr;

        if (forcedPlanOpt.has_value() && planValidForIndex(*forcedPlanOpt, idx) &&
            idToIdx.contains(forcedPlanOpt->bodyId)) {
            const std::size_t ci = idToIdx[forcedPlanOpt->bodyId];
            slot.surfaceRevision = forcedPlanOpt->surfaceRevision;
            slot.bodyLocked = forcedPlanOpt->bodyLocked || slot.bodyLocked;
            prepareSlotShot(reader, idx, idx.candidates[ci], s, macros, kitSeed, assembly, shape,
                            &(*forcedPlanOpt), slot, preparation, cancel);
            usedIds.insert(slot.candidateId);
            usedIndices.push_back(ci);
            slotAssigned[static_cast<std::size_t>(s)] = true;
            continue;
        }

        std::string keepId;
        const rendering::ShotPlan* preservePlan = nullptr;
        bool rerollSurfaceOnly = false;

        if (static_cast<std::size_t>(s) < forcedCandidateIds.size() &&
            !forcedCandidateIds[static_cast<std::size_t>(s)].empty()) {
            keepId = forcedCandidateIds[static_cast<std::size_t>(s)];
            if (prevSlot && prevSlot->candidateId == keepId && !prevSlot->plan.planId.empty()) {
                preservePlan = &prevSlot->plan;
                slot.surfaceRevision = prevSlot->surfaceRevision;
            }
        } else if (prevSlot && (kitLocked || slot.locked)) {
            keepId = prevSlot->candidateId;
            if (!prevSlot->plan.planId.empty()) preservePlan = &prevSlot->plan;
            slot.surfaceRevision = prevSlot->surfaceRevision;
        } else if (prevSlot && slot.bodyLocked && !prevSlot->candidateId.empty()) {
            keepId = prevSlot->candidateId;
            slot.surfaceRevision = prevSlot->surfaceRevision;
            if (kitRevision > 0 && assembly == rendering::AssemblyVersion::LayersV1) {
                rerollSurfaceOnly = true;
            } else if (!prevSlot->plan.planId.empty()) {
                preservePlan = &prevSlot->plan;
            }
        }

        if (!keepId.empty() && idToIdx.contains(keepId)) {
            const std::size_t ci = idToIdx[keepId];
            const auto& c = idx.candidates[ci];
            if (rerollSurfaceOnly && prevSlot) {
                const std::uint64_t nextSurfRev = prevSlot->surfaceRevision + 1;
                auto planned = rendering::planShot(idx, c, s, kitSeed, nextSurfRev, true, &prevSlot->plan);
                planned.plan.bodyLocked = true;
                slot.surfaceRevision =
                    (planned.plan.planId != prevSlot->plan.planId) ? nextSurfRev : prevSlot->surfaceRevision;
                slot.candidateId = c.id;
                slot.shot = preparation.prepareAssembled(reader, idx, planned.plan, macros, cancel, 0,
                                                         planned.fallbacks, shape);
                slot.plan = slot.shot->plan.planId.empty() ? planned.plan : slot.shot->plan;
                slot.plan.bodyLocked = true;
                slot.plan.surfaceRevision = slot.surfaceRevision;
                slot.filled = (slot.shot && slot.shot->peak > 1e-8);
            } else {
                prepareSlotShot(reader, idx, c, s, macros, kitSeed, assembly, shape, preservePlan, slot,
                                preparation, cancel);
            }
            usedIds.insert(c.id);
            usedIndices.push_back(ci);
            slotAssigned[static_cast<std::size_t>(s)] = true;
        }
    }

    // Pass 2: select remaining unlocked slots by role affinity + timbre-group diversity (within 0.15 affinity band).
    for (int s = 0; s < kKitSlotCount; ++s) {
        if (slotAssigned[static_cast<std::size_t>(s)]) continue;
        if (cancel) cancel->throwIfCancelled();
        auto& slot = kit.slots[static_cast<std::size_t>(s)];
        if (idx.candidates.empty()) continue;

        std::vector<std::size_t> order(idx.candidates.size());
        for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
        std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
            return betterRoleRank(slot.role, idx.candidates[a], idx.candidates[b]);
        });

        const std::string prevId =
            (previous && previous->sourceFingerprint == kit.sourceFingerprint)
                ? previous->slots[static_cast<std::size_t>(s)].candidateId
                : "";
        const double bestScore = roleScore(slot.role, idx.candidates[order.front()]);
        const bool useDiversityBand = idx.candidates[order.front()].sourceFeatures.hasDetailedFeatures;

        std::vector<std::size_t> pool;
        const std::size_t topK = std::min<std::size_t>(order.size(), 6);

        if (useDiversityBand) {
            for (std::size_t idxVal : order) {
                const auto& c = idx.candidates[idxVal];
                if (usedIds.contains(c.id)) continue;
                if (!prevId.empty() && c.id == prevId && order.size() > 1) continue;
                if (roleScore(slot.role, c) - bestScore > 0.15) break;
                if (isNearDuplicateOfAny(idx, idxVal, usedIndices)) continue;
                pool.push_back(idxVal);
                if (pool.size() >= topK) break;
            }
        }
        if (pool.empty()) {
            for (std::size_t idxVal : order) {
                const auto& c = idx.candidates[idxVal];
                if (usedIds.contains(c.id) && order.size() > static_cast<std::size_t>(kKitSlotCount)) continue;
                if (!prevId.empty() && c.id == prevId && order.size() > 1) continue;
                pool.push_back(idxVal);
                if (pool.size() >= topK) break;
            }
        }
        if (pool.empty()) {
            for (std::size_t idxVal : order) {
                if (!prevId.empty() && idx.candidates[idxVal].id == prevId && order.size() > 1) continue;
                pool.push_back(idxVal);
                break;
            }
        }
        if (pool.empty()) pool.push_back(order.front());

        const std::uint64_t pickHash =
            splitmix64(kitSeed ^ splitmix64(kitRevision * 31ULL + static_cast<std::uint64_t>(s) * 17ULL));
        const std::size_t chosen =
            (kitRevision == 0) ? pool.front() : pool[static_cast<std::size_t>(pickHash % pool.size())];

        const auto& c = idx.candidates[chosen];
        slot.surfaceRevision = 0;
        prepareSlotShot(reader, idx, c, s, macros, kitSeed, assembly, shape, nullptr, slot, preparation,
                        cancel);
        usedIds.insert(c.id);
        usedIndices.push_back(chosen);
    }

    int filled = 0;
    for (const auto& s : kit.slots) {
        if (s.filled) ++filled;
    }
    kit.filledCount = filled;
    kit.kitFingerprint = computeKitFingerprint(kit, macros);
    return kit;
}

bool replaceSlotSurface(const io::SourceReader &reader, const analysis::SourceIndex &idx,
                        const rendering::MacroSettings &macros, std::uint64_t kitSeed,
                        rhythm::SlotRole role, ActiveKit &kit, core::ErrorCode &outCode,
                        std::string &outReason, PreparationService *service,
                        core::CancelToken *cancel, rendering::ShapeVersion shape) {
    PreparationService local;
    auto &preparation = service ? *service : local;
    const int sIdx = static_cast<int>(role);
    auto& slot = kit.slots[static_cast<std::size_t>(sIdx)];
    if (slot.locked) {
        outCode = core::ErrorCode::NoAlternative;
        outReason = "Slot is locked";
        return false;
    }
    if (slot.candidateId.empty() || idx.candidates.size() <= 1) {
        outCode = core::ErrorCode::NoAlternative;
        outReason = "No surface alternative available";
        return false;
    }
    const analysis::CandidateEntry* bodyCand = nullptr;
    for (const auto& c : idx.candidates) {
        if (c.id == slot.candidateId) {
            bodyCand = &c;
            break;
        }
    }
    if (!bodyCand || !bodyCand->sourceFeatures.hasDetailedFeatures) {
        outCode = core::ErrorCode::NoAlternative;
        outReason = "No surface alternative available";
        return false;
    }

    // Try up to 4 deterministic revisions to find an actually different audible surface combination!
    const std::string prevPlanId = slot.plan.planId;
    for (std::uint64_t step = 1; step <= 4; ++step) {
        if (cancel) cancel->throwIfCancelled();
        const std::uint64_t candRev = slot.surfaceRevision + step;
        auto planned = rendering::planShot(idx, *bodyCand, sIdx, kitSeed, candRev, true, &slot.plan);
        if (planned.plan.planId == prevPlanId || !planned.plan.hasAuxiliaryLayers()) {
            continue;
        }
        planned.plan.bodyLocked = slot.bodyLocked;
        auto assembled = preparation.prepareAssembled(reader, idx, planned.plan, macros, cancel, 0,
                                                      planned.fallbacks, shape);
        if (!assembled || assembled->peak <= 1e-8) continue;
        if (assembled->plan.planId == prevPlanId) continue;
        if (slot.shot && assembled->pcm == slot.shot->pcm) continue;

        slot.shot = std::move(assembled);
        slot.plan = slot.shot->plan;
        slot.plan.bodyLocked = slot.bodyLocked;
        slot.surfaceRevision = candRev;
        slot.plan.surfaceRevision = candRev;
        slot.filled = (slot.shot->peak > 1e-8);
        int filled = 0;
        for (const auto& s : kit.slots) if (s.filled) ++filled;
        kit.filledCount = filled;
        kit.kitFingerprint = computeKitFingerprint(kit, macros);
        outCode = core::ErrorCode::Ok;
        outReason.clear();
        return true;
    }

    outCode = core::ErrorCode::NoAlternative;
    outReason = "No surface alternative available";
    return false;
}

bool replaceSingleKitSlot(const io::SourceReader &reader, const analysis::SourceIndex &idx,
                          const rendering::MacroSettings &macros, std::uint64_t kitSeed,
                          std::uint64_t kitRevision, rhythm::SlotRole role, ActiveKit &kit,
                          core::ErrorCode &outCode, std::string &outReason, PreparationService *service,
                          core::CancelToken *cancel, rendering::AssemblyVersion assembly,
                          rendering::ShapeVersion shape) {
    PreparationService local;
    auto &preparation = service ? *service : local;
    const int sIdx = static_cast<int>(role);
    auto& slot = kit.slots[static_cast<std::size_t>(sIdx)];
    if (slot.locked) {
        outCode = core::ErrorCode::NoAlternative;
        outReason = "Slot is locked";
        return false;
    }
    if (slot.bodyLocked) {
        return replaceSlotSurface(reader, idx, macros, kitSeed, role, kit, outCode, outReason,
                                  &preparation, cancel, shape);
    }
    if (idx.candidates.size() <= 1) {
        outCode = core::ErrorCode::NoAlternative;
        outReason = "No alternative candidate available in SOURCE";
        return false;
    }
    // Collect other slots' locked IDs and currently used IDs/indices for role-aware diversity (SOUND-P1 §5.2).
    std::unordered_set<std::string> lockedOtherIds;
    std::unordered_set<std::string> otherUsedIds;
    std::vector<std::size_t> otherUsedIndices;
    for (int i = 0; i < kKitSlotCount; ++i) {
        if (i == sIdx) continue;
        const auto& os = kit.slots[static_cast<std::size_t>(i)];
        if (!os.candidateId.empty()) {
            otherUsedIds.insert(os.candidateId);
            if (os.locked) lockedOtherIds.insert(os.candidateId);
            for (std::size_t ci = 0; ci < idx.candidates.size(); ++ci) {
                if (idx.candidates[ci].id == os.candidateId) {
                    otherUsedIndices.push_back(ci);
                    break;
                }
            }
        }
    }

    // Rank all eligible candidates (excluding current slot ID and other locked slots' IDs) by role affinity!
    std::vector<std::size_t> ranked;
    for (std::size_t i = 0; i < idx.candidates.size(); ++i) {
        const auto& cid = idx.candidates[i].id;
        if (cid == slot.candidateId || lockedOtherIds.contains(cid)) continue;
        ranked.push_back(i);
    }
    if (ranked.empty()) {
        outCode = core::ErrorCode::NoAlternative;
        outReason = "No alternative candidate available";
        return false;
    }

    const bool useRolePool = idx.candidates[ranked.front()].sourceFeatures.hasDetailedFeatures;
    std::vector<std::size_t> alts;
    if (useRolePool) {
        std::sort(ranked.begin(), ranked.end(), [&](std::size_t a, std::size_t b) {
            return betterRoleRank(role, idx.candidates[a], idx.candidates[b]);
        });
        const double bestScore = roleScore(role, idx.candidates[ranked.front()]);
        const std::size_t topK = std::min<std::size_t>(ranked.size(), 6);
        // Prefer unused & non-duplicate timbre group within 0.15 affinity band
        for (std::size_t ci : ranked) {
            if (otherUsedIds.contains(idx.candidates[ci].id)) continue;
            if (roleScore(role, idx.candidates[ci]) - bestScore > 0.15) break;
            if (isNearDuplicateOfAny(idx, ci, otherUsedIndices)) continue;
            alts.push_back(ci);
            if (alts.size() >= topK) break;
        }
        if (alts.empty()) {
            for (std::size_t ci : ranked) {
                if (otherUsedIds.contains(idx.candidates[ci].id)) continue;
                alts.push_back(ci);
                if (alts.size() >= topK) break;
            }
        }
        if (alts.empty()) {
            for (std::size_t ci : ranked) {
                alts.push_back(ci);
                if (alts.size() >= topK) break;
            }
        }
    } else {
        alts = std::move(ranked);
        std::sort(alts.begin(), alts.end(), [&](std::size_t a, std::size_t b) {
            return idx.candidates[a].id < idx.candidates[b].id;
        });
    }

    const std::uint64_t h = splitmix64(kitSeed ^ splitmix64(kitRevision * 53ULL + static_cast<std::uint64_t>(sIdx) * 97ULL));
    const auto& chosen = idx.candidates[alts[static_cast<std::size_t>(h % alts.size())]];
    slot.surfaceRevision = 0;
    prepareSlotShot(reader, idx, chosen, sIdx, macros, kitSeed, assembly, shape, nullptr, slot,
                    preparation, cancel);
    int filled = 0;
    for (const auto& s : kit.slots) if (s.filled) ++filled;
    kit.filledCount = filled;
    kit.kitFingerprint = computeKitFingerprint(kit, macros);
    outCode = core::ErrorCode::Ok;
    outReason.clear();
    return true;
}

LoopRenderResult renderDrumulizeLoop(const ActiveKit& kit, const rhythm::RhythmPattern& pattern,
                                     const std::string& catalogVersion, int bpmMilli, int bars,
                                     std::uint64_t seed, std::uint64_t rhythmRevision,
                                     std::uint64_t kitRevision,
                                     const rendering::MacroSettings& macros,
                                     core::CancelToken* cancel) {
    const auto t0 = Clock::now();
    LoopRenderResult res;
    res.kit = kit;
    res.pattern = pattern;
    res.catalogVersion = catalogVersion;
    res.sampleRate = kit.sampleRate;
    res.channels = std::clamp(kit.channels, 1, 2);
    res.bpmMilli = bpmMilli;
    res.bars = bars;
    res.seed = seed;
    res.rhythmRevision = rhythmRevision;
    res.kitRevision = kitRevision;

    if (kit.filledCount == 0) {
        res.ok = false;
        res.status = core::ErrorCode::NoCandidate;
        res.reason = "Active KIT has zero usable non-silent shots";
        return res;
    }

    const core::Frame totalFrames = rhythm::calculateLoopFrames(res.sampleRate, bpmMilli, bars);
    res.outputFrames = totalFrames;
    res.loopPcm.assign(static_cast<std::size_t>(res.channels),
                       drum::Signal(static_cast<std::size_t>(totalFrames), 0.0));
    for (int s = 0; s < kKitSlotCount; ++s) {
        res.stems[static_cast<std::size_t>(s)].assign(
            static_cast<std::size_t>(res.channels),
            drum::Signal(static_cast<std::size_t>(totalFrames), 0.0));
    }

    // Per-slot normalization to consistent nominal active RMS (-20 dBFS, peak-capped 0.85) so roles balance.
    std::array<double, kKitSlotCount> slotNormGain{1.0, 1.0, 1.0, 1.0};
    for (int s = 0; s < kKitSlotCount; ++s) {
        const auto& sl = kit.slots[static_cast<std::size_t>(s)];
        if (sl.shot && sl.shot->activeRms > 1e-6 && sl.shot->peak > 1e-6) {
            constexpr double kTargetRms = 0.11;
            slotNormGain[static_cast<std::size_t>(s)] =
                std::min(kTargetRms / sl.shot->activeRms, 0.85 / sl.shot->peak);
        }
    }

    const auto events = rhythm::expandPatternEvents(pattern, res.sampleRate, bpmMilli, bars);
    for (const auto& ev : events) {
        if (cancel) cancel->throwIfCancelled();
        const std::size_t sIdx = static_cast<std::size_t>(ev.role);
        const auto& sl = kit.slots[sIdx];
        if (!sl.filled || !sl.shot || sl.shot->pcm.empty()) continue;

        const auto& pcm = sl.shot->pcm;
        const int len = static_cast<int>(pcm[0].size());
        const double gain = ev.velocity * slotNormGain[sIdx];
        const core::Frame lead = static_cast<core::Frame>(sl.shot->leadFrames);

        // TIM-02: circular wrap so impact lands EXACTLY on ev.anchorFrame; pre-roll & tail wrap ONCE.
        for (int i = 0; i < len; ++i) {
            const core::Frame dst =
                rhythm::wrapDestinationFrame(ev.anchorFrame, static_cast<core::Frame>(i), lead, totalFrames);
            for (int c = 0; c < res.channels; ++c) {
                const std::size_t sc = std::min<std::size_t>(static_cast<std::size_t>(c), pcm.size() - 1);
                const double val = pcm[sc][static_cast<std::size_t>(i)] * gain;
                res.stems[sIdx][static_cast<std::size_t>(c)][static_cast<std::size_t>(dst)] += val;
                res.loopPcm[static_cast<std::size_t>(c)][static_cast<std::size_t>(dst)] += val;
            }
        }
    }

    // EXP-03: apply identical common gain cap (<= 0.95) across master LOOP and ALL 4 STEMS so sum(stems) == loop.
    const double rawPeak = bufPeak(res.loopPcm);
    double commonGain = 1.0;
    if (rawPeak > 0.95) {
        commonGain = 0.95 / rawPeak;
        for (auto& ch : res.loopPcm) for (double& v : ch) v *= commonGain;
        for (auto& stem : res.stems) {
            for (auto& ch : stem) for (double& v : ch) v *= commonGain;
        }
    }
    res.commonGain = commonGain;
    res.peak = bufPeak(res.loopPcm);
    res.kit.kitFingerprint = computeKitFingerprint(kit, macros);
    res.timings.loopRenderMs = elapsedMs(t0, Clock::now());
    res.timings.totalMs = res.timings.loopRenderMs;
    res.ok = true;
    res.status = (kit.filledCount < kKitSlotCount) ? core::ErrorCode::PartialResult : core::ErrorCode::Ok;
    if (res.status == core::ErrorCode::PartialResult) {
        res.reason = "Loop rendered with partial kit roles filled";
    }
    return res;
}

void saveSessionJson(const std::filesystem::path& path, const SessionFileState& st) {
    if (!path.parent_path().empty()) std::filesystem::create_directories(path.parent_path());
    std::ostringstream js;
    js << "{\n";
    js << "  \"schemaVersion\": " << st.schemaVersion << ",\n";
    js << "  \"engineRevision\": " << core::json::quote(core::kEngineRevision) << ",\n";
    js << "  \"mode\": " << core::json::quote(st.mode == core::Mode::Drumulize ? "DRUMULIZE" : "RESYNTH") << ",\n";
    js << "  \"sourcePath\": " << core::json::quote(st.sourcePath) << ",\n";
    js << "  \"sourceFingerprint\": " << core::json::quote(st.sourceFingerprint) << ",\n";
    js << "  \"sourceFirstFrame\": " << st.sourceFirstFrame << ",\n";
    js << "  \"sourceEndFrame\": " << st.sourceEndFrame << ",\n";
    js << "  \"targetPath\": " << core::json::quote(st.targetPath) << ",\n";
    js << "  \"targetFingerprint\": " << core::json::quote(st.targetFingerprint) << ",\n";
    js << "  \"targetFirstFrame\": " << st.targetFirstFrame << ",\n";
    js << "  \"targetEndFrame\": " << st.targetEndFrame << ",\n";
    js << "  \"sampleRate\": " << st.sampleRate << ",\n";
    js << "  \"bpmMilli\": " << st.bpmMilli << ",\n";
    js << "  \"bars\": " << st.bars << ",\n";
    // CLI-05: 64-bit seeds stored as decimal strings to avoid double precision loss.
    js << "  \"rhythmSeed\": " << core::json::quote(std::to_string(st.rhythmSeed)) << ",\n";
    js << "  \"kitSeed\": " << core::json::quote(std::to_string(st.kitSeed)) << ",\n";
    js << "  \"rhythmRevision\": " << st.rhythmRevision << ",\n";
    js << "  \"kitRevision\": " << st.kitRevision << ",\n";
    js << "  \"catalogVersion\": " << core::json::quote(st.catalogVersion) << ",\n";
    js << "  \"rhythmId\": " << core::json::quote(st.rhythmId) << ",\n";
    js << "  \"rhythmHash\": " << core::json::quote(st.rhythmHash) << ",\n";
    js << "  \"rhythmLocked\": " << (st.rhythmLocked ? "true" : "false") << ",\n";
    js << "  \"kitLocked\": " << (st.kitLocked ? "true" : "false") << ",\n";
    js << "  \"slotLocks\": [";
    for (int i = 0; i < kKitSlotCount; ++i) {
        js << (st.slotLocks[static_cast<std::size_t>(i)] ? "true" : "false")
           << (i + 1 < kKitSlotCount ? ", " : "");
    }
    js << "],\n";
    js << "  \"kitCandidateIds\": [";
    for (int i = 0; i < kKitSlotCount; ++i) {
        js << core::json::quote(st.kitCandidateIds[static_cast<std::size_t>(i)])
           << (i + 1 < kKitSlotCount ? ", " : "");
    }
    js << "],\n";
    js << "  \"macros\": {\n";
    js << "    \"identity\": "
       << core::json::number(st.macros.identity, std::numeric_limits<double>::max_digits10) << ",\n";
    js << "    \"punch\": "
       << core::json::number(st.macros.punch, std::numeric_limits<double>::max_digits10) << ",\n";
    js << "    \"decay\": "
       << core::json::number(st.macros.decay, std::numeric_limits<double>::max_digits10) << ",\n";
    js << "    \"character\": "
       << core::json::number(st.macros.character, std::numeric_limits<double>::max_digits10) << ",\n";
    js << "    \"dirt\": "
       << core::json::number(st.macros.dirt, std::numeric_limits<double>::max_digits10) << ",\n";
    js << "    \"materialX\": "
       << core::json::number(st.macros.materialX, std::numeric_limits<double>::max_digits10) << ",\n";
    js << "    \"materialY\": "
       << core::json::number(st.macros.materialY, std::numeric_limits<double>::max_digits10) << "\n";
    js << "  },\n";
    js << "  \"fidelity\": "
       << core::json::number(st.fidelity, std::numeric_limits<double>::max_digits10) << ",\n";
    js << "  \"sensitivity\": "
       << core::json::number(st.sensitivity, std::numeric_limits<double>::max_digits10) << ",\n";
    js << "  \"lastExportDir\": " << core::json::quote(st.lastExportDir) << ",\n";
    js << "  \"exportFormat\": " << core::json::quote(st.exportFormat) << ",\n";
    js << "  \"sourceSelectionVersion\": "
       << core::json::quote(st.sourceSelectionVersion.empty()
                                ? std::string(analysis::kSelectionMulti)
                                : st.sourceSelectionVersion)
       << ",\n";
    js << "  \"assemblyVersion\": "
       << core::json::quote(st.assemblyVersion.empty()
                                ? std::string(rendering::kAssemblyLayers)
                                : st.assemblyVersion)
       << ",\n";
    js << "  \"shapeVersion\": "
       << core::json::quote(st.shapeVersion.empty() ? std::string(rendering::kShapeV1) : st.shapeVersion)
       << ",\n";
    js << "  \"bodyLocks\": [";
    for (int i = 0; i < kKitSlotCount; ++i) {
        js << (st.bodyLocks[static_cast<std::size_t>(i)] ? "true" : "false")
           << (i + 1 < kKitSlotCount ? ", " : "");
    }
    js << "],\n";
    js << "  \"surfaceRevisions\": [";
    for (int i = 0; i < kKitSlotCount; ++i) {
        js << st.surfaceRevisions[static_cast<std::size_t>(i)]
           << (i + 1 < kKitSlotCount ? ", " : "");
    }
    js << "],\n";
    js << "  \"slotPlans\": [\n";
    for (int i = 0; i < kKitSlotCount; ++i) {
        const auto& optP = st.slotPlans[static_cast<std::size_t>(i)];
        if (!optP.has_value() || optP->bodyId.empty()) {
            js << "    null";
        } else {
            const auto& p = *optP;
            js << "    {\"bodyId\": " << core::json::quote(p.bodyId)
               << ", \"planId\": " << core::json::quote(p.planId)
               << ", \"assemblyVersion\": " << core::json::quote(p.assemblyVersion)
               << ", \"roleIndex\": " << p.roleIndex
               << ", \"surfaceRevision\": " << p.surfaceRevision
               << ", \"bodyLocked\": " << (p.bodyLocked ? "true" : "false")
               << ", \"layers\": [";
            bool firstL = true;
            for (const auto& optL : p.layers) {
                if (!optL.has_value()) continue;
                if (!firstL) js << ", ";
                firstL = false;
                js << "{\"layer\": " << static_cast<int>(optL->layer)
                   << ", \"candidateId\": " << core::json::quote(optL->candidateId)
                   << ", \"first\": " << optL->first << ", \"end\": " << optL->end
                   << ", \"sourceFirst\": " << optL->sourceFirst
                   << ", \"sourceEnd\": " << optL->sourceEnd
                   << ", \"offset\": " << optL->offset
                   << ", \"gainDb\": " << core::json::number(optL->gainDb)
                   << ", \"fadeIn\": " << optL->fadeIn
                   << ", \"fadeOut\": " << optL->fadeOut << "}";
            }
            js << "]}";
        }
        js << (i + 1 < kKitSlotCount ? ",\n" : "\n");
    }
    js << "  ]\n";
    js << "}\n";

    auto tmp = path;
    tmp += ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) throw core::EngineError(core::ErrorCode::ExportIo, "Cannot write session file");
        const auto s = js.str();
        out.write(s.data(), static_cast<std::streamsize>(s.size()));
        if (!out) throw core::EngineError(core::ErrorCode::ExportIo, "Failed writing session file");
    }
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        throw core::EngineError(core::ErrorCode::ExportIo, "Failed finalizing session file");
    }
}

SessionFileState loadSessionJson(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw core::EngineError(core::ErrorCode::NotFound, "Cannot open session file");
    std::ostringstream ss;
    ss << in.rdbuf();
    std::string text = ss.str();
    SJsonParser parser(text);
    const SJson root = parser.parse();
    if (root.type != SJson::Object) {
        throw core::EngineError(core::ErrorCode::InputInvalid, "Session root must be object");
    }
    const auto* sv = root.get("schemaVersion");
    if (!sv || sv->type != SJson::Number || static_cast<int>(std::llround(sv->n)) != 2) {
        throw core::EngineError(core::ErrorCode::InputInvalid, "Unsupported session schemaVersion (expected 2)");
    }

    SessionFileState st;
    auto gs = [&](const char* k, std::string& dst) {
        if (const auto* v = root.get(k); v && v->type == SJson::String) dst = v->s;
    };
    auto gn = [&](const char* k, double& dst) {
        if (const auto* v = root.get(k); v && v->type == SJson::Number) dst = v->n;
    };
    auto gi = [&](const char* k, auto& dst) {
        if (const auto* v = root.get(k); v && v->type == SJson::Number)
            dst = static_cast<std::decay_t<decltype(dst)>>(std::llround(v->n));
    };
    auto gu64 = [&](const char* k, std::uint64_t& dst) {
        if (const auto* v = root.get(k)) {
            if (v->type == SJson::String) dst = std::stoull(v->s);
            else if (v->type == SJson::Number) dst = static_cast<std::uint64_t>(std::llround(v->n));
        }
    };
    auto gb = [&](const char* k, bool& dst) {
        if (const auto* v = root.get(k); v && v->type == SJson::Bool) dst = v->b;
    };

    std::string modeStr = "DRUMULIZE";
    gs("mode", modeStr);
    st.mode = (modeStr == "RESYNTH") ? core::Mode::Resynth : core::Mode::Drumulize;
    gs("sourcePath", st.sourcePath);
    gs("sourceFingerprint", st.sourceFingerprint);
    gi("sourceFirstFrame", st.sourceFirstFrame);
    gi("sourceEndFrame", st.sourceEndFrame);
    gs("targetPath", st.targetPath);
    gs("targetFingerprint", st.targetFingerprint);
    gi("targetFirstFrame", st.targetFirstFrame);
    gi("targetEndFrame", st.targetEndFrame);
    gi("sampleRate", st.sampleRate);
    gi("bpmMilli", st.bpmMilli);
    gi("bars", st.bars);
    gu64("rhythmSeed", st.rhythmSeed);
    gu64("kitSeed", st.kitSeed);
    gu64("rhythmRevision", st.rhythmRevision);
    gu64("kitRevision", st.kitRevision);
    gs("catalogVersion", st.catalogVersion);
    gs("rhythmId", st.rhythmId);
    gs("rhythmHash", st.rhythmHash);
    gb("rhythmLocked", st.rhythmLocked);
    gb("kitLocked", st.kitLocked);
    if (const auto* sl = root.get("slotLocks"); sl && sl->type == SJson::Array) {
        for (std::size_t i = 0; i < std::min<std::size_t>(kKitSlotCount, sl->a.size()); ++i) {
            if (sl->a[i].type == SJson::Bool) st.slotLocks[i] = sl->a[i].b;
        }
    }
    if (const auto* ki = root.get("kitCandidateIds"); ki && ki->type == SJson::Array) {
        for (std::size_t i = 0; i < std::min<std::size_t>(kKitSlotCount, ki->a.size()); ++i) {
            if (ki->a[i].type == SJson::String) st.kitCandidateIds[i] = ki->a[i].s;
        }
    }
    if (const auto* m = root.get("macros"); m && m->type == SJson::Object) {
        auto gm = [&](const char* k, double& dst) {
            if (const auto* v = m->get(k); v && v->type == SJson::Number) dst = v->n;
        };
        gm("identity", st.macros.identity);
        gm("punch", st.macros.punch);
        gm("decay", st.macros.decay);
        gm("character", st.macros.character);
        gm("dirt", st.macros.dirt);
        gm("materialX", st.macros.materialX);
        gm("materialY", st.macros.materialY);
    }
    gn("fidelity", st.fidelity);
    st.fidelity = rendering::validateFidelity(st.fidelity);
    gn("sensitivity", st.sensitivity);
    gs("lastExportDir", st.lastExportDir);
    gs("exportFormat", st.exportFormat);
    // Optional schemaVersion=2 field: missing means legacy-v0; unknown throws InputInvalid (SP1-12)!
    if (const auto* ssv = root.get("sourceSelectionVersion")) {
        if (ssv->type != SJson::String) {
            throw core::EngineError(core::ErrorCode::InputInvalid,
                                    "sourceSelectionVersion must be string");
        }
        (void)analysis::parseSelectionVersion(ssv->s);
        st.sourceSelectionVersion = ssv->s;
    } else {
        st.sourceSelectionVersion = std::string(analysis::kSelectionLegacy);
    }
    // Optional SOUND-P2 field: missing means single-v0; unknown throws InputInvalid (SOUND-P2 §5)!
    if (const auto* av = root.get("assemblyVersion")) {
        if (av->type != SJson::String) {
            throw core::EngineError(core::ErrorCode::InputInvalid, "assemblyVersion must be string");
        }
        (void)rendering::parseAssemblyVersion(av->s);
        st.assemblyVersion = av->s;
    } else {
        st.assemblyVersion = std::string(rendering::kAssemblySingle);
    }
    if (const auto* bl = root.get("bodyLocks"); bl && bl->type == SJson::Array) {
        for (std::size_t i = 0; i < std::min<std::size_t>(kKitSlotCount, bl->a.size()); ++i) {
            if (bl->a[i].type == SJson::Bool) st.bodyLocks[i] = bl->a[i].b;
        }
    }
    if (const auto* sr = root.get("surfaceRevisions"); sr && sr->type == SJson::Array) {
        for (std::size_t i = 0; i < std::min<std::size_t>(kKitSlotCount, sr->a.size()); ++i) {
            if (sr->a[i].type == SJson::Number) {
                st.surfaceRevisions[i] = static_cast<std::uint64_t>(std::max<long long>(0LL, std::llround(sr->a[i].n)));
            }
        }
    }
    if (const auto* sp = root.get("slotPlans"); sp && sp->type == SJson::Array) {
        for (std::size_t i = 0; i < std::min<std::size_t>(kKitSlotCount, sp->a.size()); ++i) {
            const auto& pj = sp->a[i];
            if (pj.type != SJson::Object) continue;
            rendering::ShotPlan plan;
            if (const auto* v = pj.get("bodyId"); v && v->type == SJson::String) plan.bodyId = v->s;
            if (const auto* v = pj.get("planId"); v && v->type == SJson::String) plan.planId = v->s;
            if (const auto* v = pj.get("assemblyVersion"); v && v->type == SJson::String) {
                (void)rendering::parseAssemblyVersion(v->s);
                plan.assemblyVersion = v->s;
            } else {
                plan.assemblyVersion = st.assemblyVersion;
            }
            if (const auto* v = pj.get("roleIndex"); v && v->type == SJson::Number)
                plan.roleIndex = static_cast<int>(std::llround(v->n));
            if (const auto* v = pj.get("surfaceRevision"); v && v->type == SJson::Number)
                plan.surfaceRevision = static_cast<std::uint64_t>(std::max<long long>(0LL, std::llround(v->n)));
            if (const auto* v = pj.get("bodyLocked"); v && v->type == SJson::Bool)
                plan.bodyLocked = v->b;
            if (const auto* la = pj.get("layers"); la && la->type == SJson::Array) {
                for (const auto& lj : la->a) {
                    if (lj.type != SJson::Object) continue;
                    rendering::LayerPick pk;
                    int lNum = 0;
                    if (const auto* v = lj.get("layer"); v && v->type == SJson::Number)
                        lNum = static_cast<int>(std::llround(v->n));
                    if (lNum < 0 || lNum > 3) continue;
                    pk.layer = static_cast<rendering::Layer>(lNum);
                    if (const auto* v = lj.get("candidateId"); v && v->type == SJson::String) pk.candidateId = v->s;
                    if (const auto* v = lj.get("first"); v && v->type == SJson::Number)
                        pk.first = static_cast<core::Frame>(std::llround(v->n));
                    if (const auto* v = lj.get("end"); v && v->type == SJson::Number)
                        pk.end = static_cast<core::Frame>(std::llround(v->n));
                    if (const auto* v = lj.get("sourceFirst"); v && v->type == SJson::Number)
                        pk.sourceFirst = static_cast<core::Frame>(std::llround(v->n));
                    if (const auto* v = lj.get("sourceEnd"); v && v->type == SJson::Number)
                        pk.sourceEnd = static_cast<core::Frame>(std::llround(v->n));
                    if (const auto* v = lj.get("offset"); v && v->type == SJson::Number)
                        pk.offset = static_cast<int>(std::llround(v->n));
                    if (const auto* v = lj.get("gainDb"); v && v->type == SJson::Number) pk.gainDb = v->n;
                    if (const auto* v = lj.get("fadeIn"); v && v->type == SJson::Number)
                        pk.fadeIn = static_cast<int>(std::llround(v->n));
                    if (const auto* v = lj.get("fadeOut"); v && v->type == SJson::Number)
                        pk.fadeOut = static_cast<int>(std::llround(v->n));
                    plan.layers[static_cast<std::size_t>(lNum)] = std::move(pk);
                }
            }
            if (!plan.bodyId.empty()) st.slotPlans[i] = std::move(plan);
        }
    }
    // Optional SOUND-P3 field: missing means off-v0; unknown throws InputInvalid (SOUND-P3 §5)!
    if (const auto* shv = root.get("shapeVersion")) {
        if (shv->type != SJson::String) {
            throw core::EngineError(core::ErrorCode::InputInvalid, "shapeVersion must be string");
        }
        (void)rendering::parseShapeVersion(shv->s);
        st.shapeVersion = shv->s;
    } else {
        st.shapeVersion = std::string(rendering::kShapeOff);
    }
    return st;
}

BundleExportResult exportLoopBundle(const std::filesystem::path& baseDir,
                                    const LoopRenderResult& loop,
                                    const rendering::MacroSettings& macros,
                                    const BundleExportOptions& opts) {
    BundleExportResult out;
    if (!loop.ok || loop.loopPcm.empty() || loop.loopPcm[0].empty()) {
        out.errorMessage = "No valid rendered loop available to export";
        return out;
    }

    std::filesystem::path finalDir = baseDir;
    if (opts.avoidDirCollision && std::filesystem::exists(finalDir / "loop.wav")) {
        int n = 1;
        while (std::filesystem::exists(baseDir.string() + "_" + std::to_string(n))) ++n;
        finalDir = baseDir.string() + "_" + std::to_string(n);
    }

    std::filesystem::create_directories(finalDir);
    out.outputDir = finalDir;
    std::string loopSha;

    if (opts.exportLoop) {
        const auto w = io::writeWavAtomic(finalDir / "loop.wav", loop.loopPcm, loop.sampleRate,
                                          opts.format, false);
        io::verifyWavFile(w.finalPath, loop.sampleRate, loop.channels, loop.outputFrames);
        out.loopWavPath = w.finalPath;
        loopSha = w.contentSha256;
    }

    if (opts.exportStems) {
        const auto stemDir = finalDir / "stems";
        std::filesystem::create_directories(stemDir);
        for (int s = 0; s < kKitSlotCount; ++s) {
            const auto& sl = loop.kit.slots[static_cast<std::size_t>(s)];
            if (!sl.filled) {
                out.omittedReasons.push_back(std::string("stem_") + rhythm::slotRoleName(sl.role) +
                                             ": slot empty");
                continue;
            }
            const std::string fname =
                sanitizeWindowsFileName(std::to_string(s + 1) + "_" + rhythm::slotRoleName(sl.role)) +
                ".wav";
            const auto w = io::writeWavAtomic(stemDir / fname, loop.stems[static_cast<std::size_t>(s)],
                                              loop.sampleRate, opts.format, false);
            io::verifyWavFile(w.finalPath, loop.sampleRate, loop.channels, loop.outputFrames);
            out.stemPaths.push_back(w.finalPath);
        }
    }

    if (opts.exportKit) {
        std::vector<rendering::KitExportItem> items;
        for (const auto& sl : loop.kit.slots) {
            if (!sl.filled || !sl.shot) continue;
            items.push_back({sl.candidateId, sl.shot->attack, sl.shot->impactFrame,
                             sl.shot->leadFrames, sl.shot->pcm, sl.shot->sampleRate, sl.plan});
        }
        if (!items.empty()) {
            const auto kRes = rendering::exportKit(finalDir / "kit", items, opts.format,
                                                   loop.kit.sourceFingerprint, macros, false);
            for (const auto& f : kRes.files) out.kitWavPaths.push_back(f.finalPath);
        } else {
            out.omittedReasons.push_back("kit: no filled active slots");
        }
    }

    if (opts.exportMidi) {
        const auto midiPath = finalDir / "pattern.mid";
        rhythm::exportMidiFile(midiPath, loop.pattern, loop.bpmMilli, loop.bars);
        out.midiPath = midiPath;
    }

    if (opts.exportManifest) {
        // EXP-07: distribution-safe manifest with ZERO absolute local paths.
        out.manifestPath = finalDir / "loop.json";
        std::ostringstream js;
        js << "{\n";
        js << "  \"schemaVersion\": 2,\n";
        js << "  \"engineRevision\": " << core::json::quote(core::kEngineRevision) << ",\n";
        js << "  \"mode\": \"DRUMULIZE\",\n";
        js << "  \"status\": " << core::json::quote(core::errorCodeString(loop.status)) << ",\n";
        js << "  \"sourceFingerprint\": " << core::json::quote(loop.kit.sourceFingerprint) << ",\n";
        js << "  \"targetFingerprint\": null,\n";
        js << "  \"outputFrames\": " << loop.outputFrames << ",\n";
        js << "  \"sampleRate\": " << loop.sampleRate << ",\n";
        js << "  \"channels\": " << loop.channels << ",\n";
        js << "  \"bpmMilli\": " << loop.bpmMilli << ",\n";
        js << "  \"bars\": " << loop.bars << ",\n";
        js << "  \"seed\": " << core::json::quote(std::to_string(loop.seed)) << ",\n";
        js << "  \"rhythmId\": " << core::json::quote(loop.pattern.id) << ",\n";
        js << "  \"rhythmHash\": " << core::json::quote(loop.pattern.timingHash) << ",\n";
        js << "  \"catalogVersion\": " << core::json::quote(loop.catalogVersion) << ",\n";
        js << "  \"kitFingerprint\": " << core::json::quote(loop.kit.kitFingerprint) << ",\n";
        js << "  \"revision\": {\"rhythm\": " << loop.rhythmRevision << ", \"kit\": " << loop.kitRevision << "},\n";
        js << "  \"peak\": " << core::json::number(loop.peak) << ",\n";
        js << "  \"commonGain\": " << core::json::number(loop.commonGain) << ",\n";
        js << "  \"loopSha256\": " << core::json::quote(loopSha) << ",\n";
        js << "  \"timingsMs\": {\"load\": " << core::json::number(loop.timings.loadMs)
           << ", \"scan\": " << core::json::number(loop.timings.scanMs)
           << ", \"shortlist\": " << core::json::number(loop.timings.shortlistMs)
           << ", \"kitPrep\": " << core::json::number(loop.timings.kitPrepMs)
           << ", \"loopRender\": " << core::json::number(loop.timings.loopRenderMs)
           << ", \"total\": " << core::json::number(loop.timings.totalMs) << "},\n";
        js << "  \"kitSlots\": [\n";
        for (int s = 0; s < kKitSlotCount; ++s) {
            const auto& sl = loop.kit.slots[static_cast<std::size_t>(s)];
            js << "    {\"role\": " << core::json::quote(rhythm::slotRoleName(sl.role))
               << ", \"filled\": " << (sl.filled ? "true" : "false")
               << ", \"candidateId\": " << core::json::quote(sl.candidateId)
               << ", \"bodyId\": " << core::json::quote(sl.plan.bodyId.empty() ? sl.candidateId : sl.plan.bodyId)
               << ", \"assemblyVersion\": "
               << core::json::quote(sl.plan.assemblyVersion.empty()
                                        ? std::string(rendering::kAssemblySingle)
                                        : sl.plan.assemblyVersion)
               << ", \"planId\": " << core::json::quote(sl.plan.planId)
               << ", \"shapeVersion\": "
               << core::json::quote(sl.shot && !sl.shot->shapeVersion.empty()
                                        ? sl.shot->shapeVersion
                                        : std::string(rendering::kShapeOff))
               << ", \"bodyLocked\": " << (sl.bodyLocked ? "true" : "false")
               << ", \"surfaceRevision\": " << sl.surfaceRevision
               << ", \"layers\": [";
            bool firstL = true;
            for (const auto& optL : sl.plan.layers) {
                if (!optL.has_value()) continue;
                if (!firstL) js << ", ";
                firstL = false;
                js << "{\"layer\": " << core::json::quote(std::string(rendering::layerName(optL->layer)))
                   << ", \"candidateId\": " << core::json::quote(optL->candidateId)
                   << ", \"first\": " << optL->first << ", \"end\": " << optL->end
                   << ", \"sourceFirst\": " << optL->sourceFirst
                   << ", \"sourceEnd\": " << optL->sourceEnd
                   << ", \"offset\": " << optL->offset
                   << ", \"gainDb\": " << core::json::number(optL->gainDb)
                   << ", \"fadeIn\": " << optL->fadeIn
                   << ", \"fadeOut\": " << optL->fadeOut << "}";
            }
            js << "]}" << (s + 1 < kKitSlotCount ? "," : "") << "\n";
        }
        js << "  ]\n}\n";
        std::ofstream mf(out.manifestPath, std::ios::binary | std::ios::trunc);
        const auto s = js.str();
        mf.write(s.data(), static_cast<std::streamsize>(s.size()));
    }

    out.ok = true;
    return out;
}

} // namespace d2::app
