#include "app_service.hpp"
#include "json.hpp"
#include "sha256.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <deque>
#include <fstream>
#include <iomanip>
#include <map>
#include <sstream>
#include <unordered_map>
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
double roleScore(rhythm::SlotRole role, const analysis::CandidateEntry& c,
                 const rendering::MacroSettings* xyBias = nullptr) noexcept {
    const double bias = xyBias ? rendering::materialXySelectionBonus(c, xyBias->materialX, xyBias->materialY) : 0.0;
    if (c.sourceFeatures.hasDetailedFeatures) {
        const std::size_t rIdx = static_cast<std::size_t>(role);
        if (rIdx < c.sourceFeatures.affinity.size()) {
            const double aff = std::clamp(static_cast<double>(c.sourceFeatures.affinity[rIdx]) + bias, 0.0, 1.0);
            return 1.0 - aff;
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

// Strict-weak-ordering quantized comparison (SOUND-P1 §5.1, P5.5 C2 XY selection bias).
bool betterRoleRank(rhythm::SlotRole role, const analysis::CandidateEntry& a,
                    const analysis::CandidateEntry& b,
                    const rendering::MacroSettings* xyBias = nullptr) noexcept {
    const auto qa = static_cast<std::int64_t>(std::llround(roleScore(role, a, xyBias) * 1e6));
    const auto qb = static_cast<std::int64_t>(std::llround(roleScore(role, b, xyBias) * 1e6));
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
    os << kit.sourceFingerprint << "|" << kit.firstSourceFrame << ":" << kit.endSourceFrame << "|"
       << kit.sampleRate << "|" << kit.channels << "|" << macros.hash() << "|";
    for (const auto& s : kit.slots) {
        os << static_cast<int>(s.role) << ":" << s.candidateId << ":" << s.plan.planId << ":"
           << s.slotRevision << ":" << (s.shot ? s.shot->shapeVersion : std::string{}) << ":"
           << (s.shot ? s.shot->imprintReport.imprintVersion : std::string{}) << ":"
           << (s.shot ? std::to_string(std::llround(s.shot->imprintReport.amount * 1e6)) : std::string{})
           << ":" << (s.shot ? s.shot->imprintReport.imprintFingerprint : std::string{}) << ":"
           << (s.filled ? 1 : 0) << "[";
        for (const auto& t : s.takes) {
            os << t.id << "=" << static_cast<int>(t.kind) << ":" << t.plan.planId << ",";
        }
        os << "];";
    }
    return core::Sha256::hashString(os.str());
}

namespace {

std::string makeTakeId(rhythm::SlotRole role, int oneBasedIdx) {
    std::ostringstream os;
    os << rhythm::slotRoleName(role) << "_" << std::setw(2) << std::setfill('0') << oneBasedIdx;
    return os.str();
}

std::uint64_t hashToU64(const std::string& key) {
    const std::string hex = core::Sha256::hashString(key);
    if (hex.size() < 16) return splitmix64(0x9e3779b97f4a7c15ULL);
    return std::stoull(hex.substr(0, 16), nullptr, 16);
}

double u64ToUnit(std::uint64_t x) noexcept {
    return static_cast<double>(x >> 11) * (1.0 / 9007199254740992.0);
}

bool intervalsOverlap(core::Frame a0, core::Frame a1, core::Frame b0, core::Frame b1) noexcept {
    return a0 < b1 && b0 < a1;
}

double sameInstrumentDistance(rhythm::SlotRole role, const analysis::CandidateEntry& primary,
                              const analysis::CandidateEntry& cand,
                              const VariationConfig& cfg) noexcept {
    const auto& pa = primary.sourceFeatures;
    const auto& ca = cand.sourceFeatures;
    if (!pa.hasDetailedFeatures || !ca.hasDetailedFeatures) {
        double bandL1 = 0.0;
        double sumA = 0.0, sumB = 0.0;
        for (std::size_t b = 0; b < 4; ++b) {
            bandL1 += std::abs(primary.timbre.bandEnergy[b] - cand.timbre.bandEnergy[b]);
            sumA += primary.timbre.bandEnergy[b];
            sumB += cand.timbre.bandEnergy[b];
        }
        if (sumA <= 1e-6 || sumB <= 1e-6) return 1.0;
        const double dBand = std::clamp(0.5 * bandL1, 0.0, 1.0);
        const double dFlat = std::clamp(std::abs(primary.timbre.spectralFlatness - cand.timbre.spectralFlatness), 0.0, 1.0);
        return 0.80 * dBand + 0.20 * dFlat;
    }

    double weighted = 0.0;
    double wSum = 0.0;

    // 1. Band share L1/2 (40%), with mild role-focused sub-detail
    {
        double l1 = 0.0;
        for (std::size_t b = 0; b < 6; ++b) {
            l1 += std::abs(static_cast<double>(pa.bandShare[b]) - static_cast<double>(ca.bandShare[b]));
        }
        double dBand = std::clamp(0.5 * l1, 0.0, 1.0);
        if (role == rhythm::SlotRole::Kick) {
            const double pLowSum = static_cast<double>(pa.low40to90) + static_cast<double>(pa.low90to180);
            const double cLowSum = static_cast<double>(ca.low40to90) + static_cast<double>(ca.low90to180);
            if (pLowSum > 1e-4 && cLowSum > 1e-4) {
                const double pBal = static_cast<double>(pa.low40to90) / pLowSum;
                const double cBal = static_cast<double>(ca.low40to90) / cLowSum;
                dBand = std::clamp(0.70 * dBand + 0.30 * std::abs(pBal - cBal), 0.0, 1.0);
            }
        } else if (role == rhythm::SlotRole::Snare) {
            const double pMid = static_cast<double>(pa.bandShare[1] + pa.bandShare[2]);
            const double cMid = static_cast<double>(ca.bandShare[1] + ca.bandShare[2]);
            dBand = std::clamp(0.75 * dBand + 0.25 * std::abs(pMid - cMid), 0.0, 1.0);
        } else if (role == rhythm::SlotRole::Hat) {
            const double pHi = static_cast<double>(pa.bandShare[4] + pa.bandShare[5]);
            const double cHi = static_cast<double>(ca.bandShare[4] + ca.bandShare[5]);
            dBand = std::clamp(0.75 * dBand + 0.25 * std::abs(pHi - cHi), 0.0, 1.0);
        } else if (role == rhythm::SlotRole::Texture) {
            const double dFric = std::abs(static_cast<double>(pa.evidence[2]) - static_cast<double>(ca.evidence[2]));
            const double dTran = std::abs(static_cast<double>(pa.evidence[4]) - static_cast<double>(ca.evidence[4]));
            dBand = std::clamp(0.75 * dBand + 0.25 * std::clamp(0.5 * (dFric + dTran), 0.0, 1.0), 0.0, 1.0);
        }
        weighted += cfg.wBand * dBand;
        wSum += cfg.wBand;
    }

    // 2. Early energy ratio diff (20%)
    {
        const double dEarly = std::clamp(std::abs(static_cast<double>(pa.earlyRatio) - static_cast<double>(ca.earlyRatio)), 0.0, 1.0);
        weighted += cfg.wEarly * dEarly;
        wSum += cfg.wEarly;
    }

    // 3. Observed decay relative diff (20%, drop if unmeasured)
    {
        double decAcc = 0.0;
        int decCount = 0;
        for (std::size_t b = 0; b < 4; ++b) {
            if (pa.decayValid[b] && ca.decayValid[b] && pa.decayMs[b] > 1e-3f && ca.decayMs[b] > 1e-3f) {
                const double da = static_cast<double>(pa.decayMs[b]);
                const double db = static_cast<double>(ca.decayMs[b]);
                decAcc += std::abs(da - db) / std::max(da, db);
                ++decCount;
            }
        }
        if (decCount > 0) {
            weighted += cfg.wDecay * std::clamp(decAcc / static_cast<double>(decCount), 0.0, 1.0);
            wSum += cfg.wDecay;
        }
    }

    // 4. Flatness diff (10%)
    {
        const double dFlat = std::clamp(std::abs(static_cast<double>(pa.flatness) - static_cast<double>(ca.flatness)), 0.0, 1.0);
        weighted += cfg.wFlatness * dFlat;
        wSum += cfg.wFlatness;
    }

    // 5. Periodicity diff (10%, drop if unmeasured)
    if (pa.periodicityValid && ca.periodicityValid) {
        const double dPer = std::clamp(std::abs(static_cast<double>(pa.periodicity) - static_cast<double>(ca.periodicity)), 0.0, 1.0);
        weighted += cfg.wPeriodicity * dPer;
        wSum += cfg.wPeriodicity;
    }

    if (wSum < 0.35) return 1.0; // Conservative: missing essential timbral cues
    return std::clamp(weighted / wSum, 0.0, 1.0);
}

bool passesRoleSourceGuard(rhythm::SlotRole role, const analysis::CandidateEntry& primary,
                           const analysis::CandidateEntry& cand) noexcept {
    const auto& pa = primary.sourceFeatures;
    const auto& ca = cand.sourceFeatures;
    if (!pa.hasDetailedFeatures || !ca.hasDetailedFeatures) return true;

    if (role == rhythm::SlotRole::Kick) {
        const double pLow = static_cast<double>(pa.bandShare[0]);
        const double cLow = static_cast<double>(ca.bandShare[0]);
        const double pSub = static_cast<double>(pa.low40to90) + static_cast<double>(pa.low90to180);
        const double cSub = static_cast<double>(ca.low40to90) + static_cast<double>(ca.low90to180);
        // Reject losing low end when primary has meaningful low end.
        if (pLow >= 0.18 && cLow < std::min(0.10, pLow * 0.45)) return false;
        if (pSub >= 0.12 && cSub < pSub * 0.35 && cLow < 0.12) return false;
    } else if (role == rhythm::SlotRole::Hat) {
        const double pHi = static_cast<double>(pa.bandShare[4] + pa.bandShare[5]);
        const double cHi = static_cast<double>(ca.bandShare[4] + ca.bandShare[5]);
        if (pHi >= 0.30 && cHi < 0.12) return false;
        // Short hat must not abruptly turn into long tail.
        const int hiBand = (pa.decayValid[3] && ca.decayValid[3]) ? 3 : ((pa.decayValid[2] && ca.decayValid[2]) ? 2 : -1);
        if (hiBand >= 0) {
            const double pDec = static_cast<double>(pa.decayMs[static_cast<std::size_t>(hiBand)]);
            const double cDec = static_cast<double>(ca.decayMs[static_cast<std::size_t>(hiBand)]);
            if (pDec > 1.0 && pDec < 80.0 && cDec > std::max(180.0, pDec * 2.8)) return false;
        }
    } else if (role == rhythm::SlotRole::Snare) {
        const double pMid = static_cast<double>(pa.bandShare[1] + pa.bandShare[2]);
        const double cMid = static_cast<double>(ca.bandShare[1] + ca.bandShare[2]);
        if (pMid >= 0.20 && cMid < 0.08) return false;
    }
    return true;
}

bool passesRenderedGuard(rhythm::SlotRole role, const rendering::PreparedShot& primary,
                         const rendering::PreparedShot& cand, double maxDist) noexcept {
    if (cand.peak <= 1e-8 || cand.activeRms <= 1e-6 || cand.pcm.empty() || cand.pcm[0].empty()) {
        return false;
    }
    const auto& pf = primary.renderedFeatures;
    const auto& cf = cand.renderedFeatures;
    double bandL1 = 0.0;
    for (std::size_t b = 0; b < 4; ++b) {
        bandL1 += std::abs(pf.bandEnergy[b] - cf.bandEnergy[b]);
    }
    if (0.5 * bandL1 > std::min(0.68, maxDist + 0.35)) return false;
    if (role == rhythm::SlotRole::Kick) {
        if (pf.bandEnergy[0] >= 0.18 && cf.bandEnergy[0] < pf.bandEnergy[0] * 0.40) return false;
    } else if (role == rhythm::SlotRole::Hat) {
        if (pf.bandDecayMeasured[3] && cf.bandDecayMeasured[3] && pf.bandDecayMs[3] > 1.0 &&
            pf.bandDecayMs[3] < 80.0 && cf.bandDecayMs[3] > std::max(180.0, pf.bandDecayMs[3] * 3.0)) {
            return false;
        }
    }
    return true;
}

bool isNearIdenticalShotPcm(const rendering::PreparedShot& a,
                            const rendering::PreparedShot& b) noexcept {
    if (a.pcm.empty() || b.pcm.empty() || a.pcm[0].empty() || b.pcm[0].empty()) return false;
    if (a.peak <= 1e-8 || b.peak <= 1e-8) return false;
    const int nA = static_cast<int>(a.pcm[0].size());
    const int nB = static_cast<int>(b.pcm[0].size());
    const int postA = nA - a.leadFrames;
    const int postB = nB - b.leadFrames;
    if (std::abs(postA - postB) > 16) return false;
    const int preOverlap = std::min(a.leadFrames, b.leadFrames);
    const int postOverlap = std::min(postA, postB);
    if (postOverlap <= 0) return false;
    const int chs = static_cast<int>(std::min(a.pcm.size(), b.pcm.size()));
    const double invA = 1.0 / a.peak;
    const double invB = 1.0 / b.peak;
    double maxDiff = 0.0;
    for (int c = 0; c < chs; ++c) {
        const auto& sa = a.pcm[static_cast<std::size_t>(c)];
        const auto& sb = b.pcm[static_cast<std::size_t>(c)];
        for (int rel = -preOverlap; rel < postOverlap; ++rel) {
            const double va = sa[static_cast<std::size_t>(a.leadFrames + rel)] * invA;
            const double vb = sb[static_cast<std::size_t>(b.leadFrames + rel)] * invB;
            const double d = std::abs(va - vb);
            if (d > maxDiff) maxDiff = d;
            if (maxDiff > 1e-4) return false;
        }
    }
    return true;
}

double takeNormGain(const rendering::PreparedShot& shot) noexcept {
    if (shot.activeRms > 1e-6 && shot.peak > 1e-6) {
        constexpr double kTargetRms = 0.11;
        return std::min(kTargetRms / shot.activeRms, 0.85 / shot.peak);
    }
    return 1.0;
}

void ensurePrimaryTake(KitSlot& slot) {
    const std::string primaryId = makeTakeId(slot.role, 1);
    if (slot.takes.empty()) {
        Take p;
        p.id = primaryId;
        p.kind = TakeKind::Primary;
        p.plan = slot.plan;
        p.shot = slot.shot;
        p.distance = 0.0;
        slot.takes.push_back(std::move(p));
    } else {
        slot.takes[0].id = primaryId;
        slot.takes[0].kind = TakeKind::Primary;
        slot.takes[0].plan = slot.plan;
        slot.takes[0].shot = slot.shot;
        slot.takes[0].distance = 0.0;
    }
}

double rankTake(double role, double quality, double minDist, double novelty) noexcept {
    return 0.40 * std::clamp(role, 0.0, 1.0) +
           0.20 * std::clamp(quality, 0.0, 1.0) +
           0.30 * std::clamp(minDist, 0.0, 1.0) +
           0.10 * std::clamp(novelty, 0.0, 1.0);
}

double candidateTakeQuality(const analysis::CandidateEntry& c) noexcept {
    const double obsNorm = std::clamp(static_cast<double>(c.sourceFeatures.observedMs) / 160.0, 0.0, 1.0);
    const double sigNorm = std::clamp(c.score, 0.0, 1.0);
    const double cleanAtk = (c.sourceFeatures.truncationReason == "next_attack") ? 0.50 : 1.0;
    return std::clamp((obsNorm + sigNorm + cleanAtk) / 3.0, 0.0, 1.0);
}

int candidateRegionOf(const analysis::SourceIndex& idx, const analysis::CandidateEntry& c) noexcept {
    const int nProbes = static_cast<int>(idx.probes.size());
    const int effR = std::max(1, idx.effectiveRegions);
    if (nProbes <= 0) return 0;
    return std::clamp(c.binIndex * effR / nProbes, 0, effR - 1);
}

double surfaceLayerDiff(const analysis::SourceIndex& idx, const rendering::ShotPlan& a,
                        const rendering::ShotPlan& b) noexcept {
    auto findEntry = [&](const std::string& cid) -> const analysis::CandidateEntry* {
        for (const auto& c : idx.candidates) {
            if (c.id == cid) return &c;
        }
        return nullptr;
    };
    double maxDiff = 0.0;
    for (int l = 1; l <= 3; ++l) {
        const auto& la = a.layers[static_cast<std::size_t>(l)];
        const auto& lb = b.layers[static_cast<std::size_t>(l)];
        if (la == lb) continue;
        if (la.has_value() != lb.has_value()) {
            maxDiff = std::max(maxDiff, 0.45);
            continue;
        }
        if (la->candidateId != lb->candidateId) {
            const auto* ca = findEntry(la->candidateId);
            const auto* cb = findEntry(lb->candidateId);
            if (ca && cb && ca->sourceFeatures.hasDetailedFeatures && cb->sourceFeatures.hasDetailedFeatures) {
                maxDiff = std::max(maxDiff, analysis::sourceFeatureDistance(ca->sourceFeatures, cb->sourceFeatures));
            } else {
                maxDiff = std::max(maxDiff, 0.35);
            }
        }
    }
    return maxDiff;
}

rhythm::ResolvedSequence buildLegacySequence(const rhythm::RhythmPattern& pattern, int bars) {
    rhythm::ResolvedSequence seq;
    seq.bars = bars;
    seq.endTick = static_cast<std::int64_t>(bars) * rhythm::kTicksPerBar;
    seq.sequenceVersion = std::string(rhythm::kSequenceLegacy);
    seq.basePatternId = pattern.id;
    int phraseBars = 1;
    for (const auto& e : pattern.events) phraseBars = std::max(phraseBars, e.bar + 1);
    std::map<std::pair<std::int64_t, int>, double> merged;
    for (int tileBar = 0; tileBar < bars; tileBar += phraseBars) {
        for (const auto& e : pattern.events) {
            const int absBar = tileBar + e.bar;
            if (absBar >= bars || e.velocity <= 1e-6) continue;
            const std::int64_t tick = static_cast<std::int64_t>(
                std::llround((static_cast<double>(absBar * pattern.timeSigNum) + e.beat) *
                             static_cast<double>(rhythm::kTicksPerQuarter)));
            if (tick < 0 || tick >= seq.endTick) continue;
            auto k = std::make_pair(tick, static_cast<int>(e.role));
            auto it = merged.find(k);
            if (it == merged.end() || e.velocity > it->second) merged[k] = e.velocity;
        }
    }
    std::array<std::uint32_t, 4> ord{};
    for (const auto& [kr, vel] : merged) {
        seq.events.push_back({kr.first, static_cast<rhythm::SlotRole>(kr.second), vel,
                              ord[static_cast<std::size_t>(kr.second)]++});
    }
    seq.structureHash = rhythm::computeSequenceStructureHash(seq.events, bars, seq.endTick);
    seq.contentHash = rhythm::computeSequenceContentHash(seq);
    return seq;
}

void planSlotTakes(const analysis::SourceIndex& idx, const ActiveKit& kit, int sIdx,
                   std::uint64_t kitSeed, rendering::AssemblyVersion assembly,
                   rendering::VariationVersion variation, const VariationConfig& cfg,
                   KitSlot& slot,
                   const std::unordered_set<std::string>* rejectedPlanIds = nullptr,
                   bool preserveExistingValidTakes = false) {
    ensurePrimaryTake(slot);
    if (!slot.filled || !slot.shot || idx.candidates.empty()) return;

    const bool isV2 = (variation == rendering::VariationVersion::TakesV2);
    const int maxTakes = std::max(1, isV2 ? cfg.maxTakesV2[static_cast<std::size_t>(sIdx)]
                                          : cfg.maxTakes[static_cast<std::size_t>(sIdx)]);
    const int maxEvals = maxTakes * std::max(1, cfg.maxPlanMultiplier);
    int evalCount = 0;

    // Locate primary candidate entry
    const analysis::CandidateEntry* primaryCand = nullptr;
    for (const auto& c : idx.candidates) {
        if (c.id == slot.candidateId) {
            primaryCand = &c;
            break;
        }
    }
    if (!primaryCand) return;

    slot.takes[0].affinity = primaryCand->sourceFeatures.hasDetailedFeatures
                                 ? static_cast<double>(primaryCand->sourceFeatures.affinity[static_cast<std::size_t>(sIdx)])
                                 : 1.0;

    // Collect other roles' locked primary IDs (excluded from RelatedBody!)
    std::unordered_set<std::string> otherLockedPrimaryIds;
    for (int i = 0; i < kKitSlotCount; ++i) {
        if (i == sIdx) continue;
        const auto& os = kit.slots[static_cast<std::size_t>(i)];
        if ((os.locked || os.bodyLocked || os.attackLocked) && !os.candidateId.empty()) {
            otherLockedPrimaryIds.insert(os.candidateId);
        }
    }

    std::unordered_set<std::string> seenPlanIds;
    if (!slot.plan.planId.empty()) seenPlanIds.insert(slot.plan.planId);
    if (rejectedPlanIds) {
        for (const auto& rpid : *rejectedPlanIds) seenPlanIds.insert(rpid);
    }

    std::vector<Take> keptExisting;
    if (preserveExistingValidTakes && slot.takes.size() > 1) {
        for (std::size_t i = 1; i < slot.takes.size(); ++i) {
            const auto& t = slot.takes[i];
            if (!t.plan.planId.empty() && !seenPlanIds.contains(t.plan.planId)) {
                seenPlanIds.insert(t.plan.planId);
                keptExisting.push_back(t);
            }
        }
    }

    const bool bodyIsLocked = slot.bodyLocked || slot.attackLocked;

    // 1. Plan Surface candidates (same Body ID & interval, respecting attackLocked!).
    std::vector<Take> surfaceCands;
    if (assembly == rendering::AssemblyVersion::LayersV1 &&
        primaryCand->sourceFeatures.hasDetailedFeatures) {
        const int surfEvalLimit = std::max(4, maxEvals / 2);
        rendering::ShotPlan prevSurf = slot.plan;
        prevSurf.bodyLocked = bodyIsLocked;
        prevSurf.attackLocked = slot.attackLocked;
        const int firstEditableLayer = slot.attackLocked ? 2 : 1; // C2: attackLocked -> only Texture(2)/Tail(3)

        for (int step = 1; step <= surfEvalLimit && evalCount < maxEvals; ++step) {
            const std::uint64_t rev = slot.surfaceRevision + static_cast<std::uint64_t>(step);
            auto planned = rendering::planShot(idx, *primaryCand, sIdx, kitSeed, rev, true, &prevSurf);
            ++evalCount;
            planned.plan.bodyLocked = bodyIsLocked;
            planned.plan.attackLocked = slot.attackLocked;

            bool addedSingle = false;
            if (slot.plan.layers[0].has_value()) {
                for (int l = firstEditableLayer; l <= 3 && evalCount < maxEvals; ++l) {
                    const auto li = static_cast<std::size_t>(l);
                    if (planned.plan.layers[li] == slot.plan.layers[li]) continue;
                    rendering::ShotPlan single = slot.plan;
                    single.layers[li] = planned.plan.layers[li];
                    single.surfaceRevision = rev;
                    single.bodyLocked = bodyIsLocked;
                    single.attackLocked = slot.attackLocked;
                    single.planId = rendering::computePlanId(idx.contentFingerprint, idx.firstSourceFrame,
                                                             idx.endSourceFrame, idx.engineHz, single);
                    if (single.planId.empty() || seenPlanIds.contains(single.planId)) continue;
                    // B3: compare Surface takes by the changed layer's actual material difference!
                    const double diffFromPrimary = surfaceLayerDiff(idx, slot.plan, single);
                    if (isV2 && diffFromPrimary <= 0.08) continue;
                    bool dupSurf = false;
                    if (isV2) {
                        for (const auto& ex : surfaceCands) {
                            if (surfaceLayerDiff(idx, ex.plan, single) <= 0.08) { dupSurf = true; break; }
                        }
                    }
                    if (dupSurf) continue;
                    seenPlanIds.insert(single.planId);
                    Take t;
                    t.kind = TakeKind::Surface;
                    t.plan = std::move(single);
                    t.fallbacks = planned.fallbacks;
                    t.distance = isV2 ? std::clamp(diffFromPrimary, 0.05, 0.40)
                                      : (0.06 + 0.02 * static_cast<double>(l - 1));
                    t.affinity = slot.takes[0].affinity;
                    surfaceCands.push_back(std::move(t));
                    addedSingle = true;
                    if (static_cast<int>(surfaceCands.size()) >= maxTakes) break;
                }
            }
            if (static_cast<int>(surfaceCands.size()) >= maxTakes) break;

            if (!addedSingle && !planned.plan.planId.empty() && !seenPlanIds.contains(planned.plan.planId) &&
                planned.plan.hasAuxiliaryLayers()) {
                const double diffFromPrimary = surfaceLayerDiff(idx, slot.plan, planned.plan);
                if (!isV2 || diffFromPrimary > 0.08) {
                    seenPlanIds.insert(planned.plan.planId);
                    prevSurf = planned.plan;
                    Take t;
                    t.kind = TakeKind::Surface;
                    t.plan = std::move(planned.plan);
                    t.fallbacks = planned.fallbacks;
                    t.distance = isV2 ? std::clamp(diffFromPrimary, 0.05, 0.40) : 0.10;
                    t.affinity = slot.takes[0].affinity;
                    surfaceCands.push_back(std::move(t));
                    if (static_cast<int>(surfaceCands.size()) >= maxTakes) break;
                }
            }
        }
    }

    // 2. Plan RelatedBody candidates (different source region suitable for same role).
    std::vector<Take> relatedCands;
    if (!bodyIsLocked && idx.candidates.size() > 1) {
        const double distScale = isV2 ? cfg.roleDistScale[static_cast<std::size_t>(sIdx)] : 1.0;
        const double maxAllowedDist = (cfg.bodyDistBase + cfg.bodyDistSlope) * distScale;
        const core::Frame minIntervalGap = static_cast<core::Frame>(std::llround(0.015 * idx.engineHz));
        const double primaryAff = primaryCand->sourceFeatures.hasDetailedFeatures
                                      ? static_cast<double>(primaryCand->sourceFeatures.affinity[static_cast<std::size_t>(sIdx)])
                                      : 0.0;

        struct ScoredCand {
            std::size_t idx = 0;
            double dist = 1.0;
            double rScore = 1.0;
            double aff = 0.0;
            double quality = 0.5;
            int region = 0;
        };
        std::vector<ScoredCand> eligible;
        for (std::size_t ci = 0; ci < idx.candidates.size(); ++ci) {
            const auto& c = idx.candidates[ci];
            if (c.id == slot.candidateId) continue;
            // B2: Residual from same region is NEVER counted as a new Body!
            if (c.componentKind == analysis::ComponentKind::Residual) continue;
            if (otherLockedPrimaryIds.contains(c.id)) continue;
            if (std::abs(c.impactFrame - primaryCand->impactFrame) <= minIntervalGap) continue;
            const double cAff = c.sourceFeatures.hasDetailedFeatures
                                    ? static_cast<double>(c.sourceFeatures.affinity[static_cast<std::size_t>(sIdx)])
                                    : std::clamp(1.0 - roleScore(slot.role, c), 0.0, 1.0);
            if (primaryCand->sourceFeatures.hasDetailedFeatures && c.sourceFeatures.hasDetailedFeatures) {
                if (primaryAff - cAff > cfg.maxAffinityDrop) continue;
            }
            if (!passesRoleSourceGuard(slot.role, *primaryCand, c)) continue;
            const double d = sameInstrumentDistance(slot.role, *primaryCand, c, cfg);
            if (d > maxAllowedDist) continue;
            eligible.push_back({ci, d, roleScore(slot.role, c), cAff,
                                candidateTakeQuality(c), candidateRegionOf(idx, c)});
        }

        if (isV2 && !eligible.empty()) {
            // SOUND-P5.5 B3: Cluster near-duplicates (<= 0.08) keeping the highest-affinity representative!
            std::sort(eligible.begin(), eligible.end(), [&](const ScoredCand& a, const ScoredCand& b) {
                const auto aa = static_cast<std::int64_t>(std::llround(a.aff * 1e6));
                const auto ab = static_cast<std::int64_t>(std::llround(b.aff * 1e6));
                if (aa != ab) return aa > ab;
                if (idx.candidates[a.idx].impactFrame != idx.candidates[b.idx].impactFrame)
                    return idx.candidates[a.idx].impactFrame < idx.candidates[b.idx].impactFrame;
                return idx.candidates[a.idx].id < idx.candidates[b.idx].id;
            });
            std::vector<ScoredCand> deduped;
            for (const auto& sc : eligible) {
                const auto& c = idx.candidates[sc.idx];
                // Never treat a near-duplicate of Primary as a separate Body!
                if (primaryCand->sourceFeatures.hasDetailedFeatures && c.sourceFeatures.hasDetailedFeatures &&
                    analysis::sourceFeatureDistance(primaryCand->sourceFeatures, c.sourceFeatures) <= 0.08) {
                    continue;
                }
                bool inCluster = false;
                for (const auto& rep : deduped) {
                    const auto& rc = idx.candidates[rep.idx];
                    if (c.sourceFeatures.hasDetailedFeatures && rc.sourceFeatures.hasDetailedFeatures &&
                        analysis::sourceFeatureDistance(c.sourceFeatures, rc.sourceFeatures) <= 0.08) {
                        inCluster = true;
                        break;
                    }
                }
                if (!inCluster) deduped.push_back(sc);
            }

            // Greedy diversity ranking using exact spec B3 rankTake(role, quality, minDist, novelty)!
            std::vector<const analysis::CandidateEntry*> selectedEntries{primaryCand};
            std::vector<core::Frame> usedImpacts{primaryCand->impactFrame};
            std::unordered_set<int> usedRegions{candidateRegionOf(idx, *primaryCand)};
            std::vector<bool> picked(deduped.size(), false);
            const core::Frame eventGap = static_cast<core::Frame>(std::llround(0.050 * idx.engineHz));

            while (evalCount < maxEvals && static_cast<int>(relatedCands.size()) < maxTakes) {
                int bestPos = -1;
                double bestRank = -1.0;
                for (std::size_t k = 0; k < deduped.size(); ++k) {
                    if (picked[k]) continue;
                    const auto& sc = deduped[k];
                    const auto& c = idx.candidates[sc.idx];
                    bool dupInt = false;
                    for (core::Frame imp : usedImpacts) {
                        if (std::abs(c.impactFrame - imp) <= minIntervalGap) { dupInt = true; break; }
                    }
                    if (dupInt) { picked[k] = true; continue; }

                    double minFeatD = 1.0;
                    for (const auto* sel : selectedEntries) {
                        if (sel->sourceFeatures.hasDetailedFeatures && c.sourceFeatures.hasDetailedFeatures) {
                            minFeatD = std::min(minFeatD,
                                                analysis::sourceFeatureDistance(sel->sourceFeatures, c.sourceFeatures));
                        } else {
                            minFeatD = std::min(minFeatD, sc.dist);
                        }
                    }
                    const double minDistNorm = std::min(1.0, minFeatD / 0.30);
                    double novelty = 1.0;
                    if (usedRegions.contains(sc.region)) {
                        bool sameEvent = false;
                        for (core::Frame imp : usedImpacts) {
                            if (std::abs(c.impactFrame - imp) <= eventGap) { sameEvent = true; break; }
                        }
                        novelty = sameEvent ? 0.0 : 0.5;
                    }
                    const double rk = rankTake(sc.aff, sc.quality, minDistNorm, novelty);
                    const auto qk = static_cast<std::int64_t>(std::llround(rk * 1e6));
                    const auto qb = static_cast<std::int64_t>(std::llround(bestRank * 1e6));
                    if (bestPos < 0 || qk > qb ||
                        (qk == qb && (c.impactFrame < idx.candidates[deduped[static_cast<std::size_t>(bestPos)].idx].impactFrame ||
                                      (c.impactFrame == idx.candidates[deduped[static_cast<std::size_t>(bestPos)].idx].impactFrame &&
                                       c.id < idx.candidates[deduped[static_cast<std::size_t>(bestPos)].idx].id)))) {
                        bestPos = static_cast<int>(k);
                        bestRank = rk;
                    }
                }
                if (bestPos < 0) break;
                picked[static_cast<std::size_t>(bestPos)] = true;
                const auto& sc = deduped[static_cast<std::size_t>(bestPos)];
                const auto& c = idx.candidates[sc.idx];

                rendering::ShotPlanCandidates planned;
                if (assembly == rendering::AssemblyVersion::SingleV0 || !c.sourceFeatures.hasDetailedFeatures) {
                    planned.plan.bodyId = c.id;
                    planned.plan.assemblyVersion = std::string(rendering::kAssemblySingle);
                    planned.plan.roleIndex = sIdx;
                    planned.plan.bodyLocked = false;
                    planned.plan.planId = rendering::computePlanId(idx.contentFingerprint, idx.firstSourceFrame,
                                                                   idx.endSourceFrame, idx.engineHz, planned.plan);
                    ++evalCount;
                } else {
                    planned = rendering::planShot(idx, c, sIdx, kitSeed, 0, false, nullptr);
                    ++evalCount;
                    if (planned.plan.layers[0].has_value()) {
                        const auto& newBody = *planned.plan.layers[0];
                        for (int l = 1; l <= 3; ++l) {
                            const auto li = static_cast<std::size_t>(l);
                            const auto& primLayer = slot.plan.layers[li];
                            if (!primLayer.has_value() || primLayer->candidateId == c.id) continue;
                            if (intervalsOverlap(primLayer->first, primLayer->end, newBody.first, newBody.end)) continue;
                            planned.plan.layers[li] = primLayer;
                            planned.plan.planId = rendering::computePlanId(
                                idx.contentFingerprint, idx.firstSourceFrame, idx.endSourceFrame,
                                idx.engineHz, planned.plan);
                            break;
                        }
                    }
                }
                if (planned.plan.planId.empty() || seenPlanIds.contains(planned.plan.planId)) continue;
                seenPlanIds.insert(planned.plan.planId);
                selectedEntries.push_back(&c);
                usedImpacts.push_back(c.impactFrame);
                usedRegions.insert(sc.region);
                Take t;
                t.kind = TakeKind::RelatedBody;
                t.plan = std::move(planned.plan);
                t.fallbacks = planned.fallbacks;
                t.distance = sc.dist;
                t.affinity = sc.aff;
                relatedCands.push_back(std::move(t));
            }
        } else {
            // Legacy takes-v1 nearest-distance sort preserved for old sessions.
            std::sort(eligible.begin(), eligible.end(), [&](const ScoredCand& a, const ScoredCand& b) {
                const auto da = static_cast<std::int64_t>(std::llround(a.dist * 1e6));
                const auto db = static_cast<std::int64_t>(std::llround(b.dist * 1e6));
                if (da != db) return da < db;
                const auto ra = static_cast<std::int64_t>(std::llround(a.rScore * 1e6));
                const auto rb = static_cast<std::int64_t>(std::llround(b.rScore * 1e6));
                if (ra != rb) return ra < rb;
                return idx.candidates[a.idx].id < idx.candidates[b.idx].id;
            });

            std::vector<core::Frame> usedImpacts{primaryCand->impactFrame};
            for (const auto& sc : eligible) {
                if (evalCount >= maxEvals || static_cast<int>(relatedCands.size()) >= maxTakes) break;
                const auto& c = idx.candidates[sc.idx];
                bool dupInterval = false;
                for (core::Frame imp : usedImpacts) {
                    if (std::abs(c.impactFrame - imp) <= minIntervalGap) { dupInterval = true; break; }
                }
                if (dupInterval) continue;

                rendering::ShotPlanCandidates planned;
                if (assembly == rendering::AssemblyVersion::SingleV0 || !c.sourceFeatures.hasDetailedFeatures) {
                    planned.plan.bodyId = c.id;
                    planned.plan.assemblyVersion = std::string(rendering::kAssemblySingle);
                    planned.plan.roleIndex = sIdx;
                    planned.plan.bodyLocked = false;
                    planned.plan.planId = rendering::computePlanId(idx.contentFingerprint, idx.firstSourceFrame,
                                                                   idx.endSourceFrame, idx.engineHz, planned.plan);
                    ++evalCount;
                } else {
                    planned = rendering::planShot(idx, c, sIdx, kitSeed, 0, false, nullptr);
                    ++evalCount;
                    if (planned.plan.layers[0].has_value()) {
                        const auto& newBody = *planned.plan.layers[0];
                        for (int l = 1; l <= 3; ++l) {
                            const auto li = static_cast<std::size_t>(l);
                            const auto& primLayer = slot.plan.layers[li];
                            if (!primLayer.has_value() || primLayer->candidateId == c.id) continue;
                            if (intervalsOverlap(primLayer->first, primLayer->end, newBody.first, newBody.end)) continue;
                            planned.plan.layers[li] = primLayer;
                            planned.plan.planId = rendering::computePlanId(
                                idx.contentFingerprint, idx.firstSourceFrame, idx.endSourceFrame,
                                idx.engineHz, planned.plan);
                            break;
                        }
                    }
                }
                if (planned.plan.planId.empty() || seenPlanIds.contains(planned.plan.planId)) continue;
                seenPlanIds.insert(planned.plan.planId);
                usedImpacts.push_back(c.impactFrame);
                Take t;
                t.kind = TakeKind::RelatedBody;
                t.plan = std::move(planned.plan);
                t.fallbacks = planned.fallbacks;
                t.distance = sc.dist;
                t.affinity = sc.aff;
                relatedCands.push_back(std::move(t));
            }
        }
    }

    // 3. Reconstruct takes: keep Primary at [0], keep any already-validated takes (for A3 refill),
    //    then interleave Surface & RelatedBody up to maxTakes guaranteeing >=1 of each when both exist!
    slot.takes.resize(1);
    for (auto& kt : keptExisting) {
        if (static_cast<int>(slot.takes.size()) < maxTakes) {
            slot.takes.push_back(std::move(kt));
        }
    }
    std::size_t si = 0, ri = 0;
    bool takeRelatedNext = false;
    while (static_cast<int>(slot.takes.size()) < maxTakes &&
           (si < surfaceCands.size() || ri < relatedCands.size())) {
        if (takeRelatedNext && ri < relatedCands.size()) {
            slot.takes.push_back(std::move(relatedCands[ri++]));
        } else if (si < surfaceCands.size()) {
            slot.takes.push_back(std::move(surfaceCands[si++]));
        } else if (ri < relatedCands.size()) {
            slot.takes.push_back(std::move(relatedCands[ri++]));
        }
        takeRelatedNext = !takeRelatedNext;
    }

    for (std::size_t i = 0; i < slot.takes.size(); ++i) {
        slot.takes[i].id = makeTakeId(slot.role, static_cast<int>(i + 1));
    }
}

struct SelectedHit {
    std::size_t eventIndex = 0;
    std::int64_t tick = 0;
    core::Frame anchorFrame = 0;
    int slotIndex = 0;
    std::uint32_t roleOrdinal = 0;
    std::size_t takeIndex = 0;
    double uAlt = 1.0;
    std::uint64_t uPick = 0;
    double velocity = 0.0;
    double toneAmount = 0.0;
};

double targetBodyShareV2(int sIdx, double v, const VariationConfig& cfg) noexcept {
    if (v <= 0.25) return 0.0;
    const double s50 = cfg.bodyShareV50[static_cast<std::size_t>(sIdx)];
    const double s100 = cfg.bodyShareV100[static_cast<std::size_t>(sIdx)];
    if (v <= 0.50) {
        return s50 * ((v - 0.25) / 0.25);
    }
    return s50 + (s100 - s50) * ((v - 0.50) / 0.50);
}

// Deterministic hit selection shared between lazy take preparation and final loop rendering (SOUND-P4/P5.5 C1).
std::vector<SelectedHit> selectLoopHits(
    const ActiveKit& kit, const rhythm::ResolvedSequence& seq, core::Frame totalFrames,
    double variety, rendering::VariationVersion variation,
    const std::vector<HitChoice>* preserveChoices, const VariationConfig& cfg) {
    const bool isV2 = (variation == rendering::VariationVersion::TakesV2);
    const bool activeVar = (variation == rendering::VariationVersion::TakesV1 || isV2);
    const double v = activeVar ? std::clamp(variety, 0.0, 1.0) : 0.0;

    // Confirmed choice lookup by (slotIdx, roleOrdinal) -> (planId, takeId) (P5.5 §5)
    std::map<std::pair<int, std::uint32_t>, std::pair<std::string, std::string>> preservedMap;
    if (preserveChoices) {
        for (const auto& hc : *preserveChoices) {
            preservedMap[{static_cast<int>(hc.role), hc.roleOrdinal}] = {hc.planId, hc.takeId};
        }
    }

    // Per-slot eligible pools at current `v`
    std::array<std::vector<std::size_t>, kKitSlotCount> surfacePools{};
    std::array<std::vector<std::size_t>, kKitSlotCount> relatedPools{};
    for (int s = 0; s < kKitSlotCount; ++s) {
        const auto& sl = kit.slots[static_cast<std::size_t>(s)];
        if (!sl.filled || sl.takes.size() <= 1 || v <= 0.0) continue;
        const bool bLocked = sl.bodyLocked || sl.attackLocked;
        const double distScale = isV2 ? cfg.roleDistScale[static_cast<std::size_t>(s)] : 1.0;
        const double maxBodyDist = (cfg.bodyDistBase + cfg.bodyDistSlope * v) * distScale;
        for (std::size_t ti = 1; ti < sl.takes.size(); ++ti) {
            const auto& t = sl.takes[ti];
            if (t.kind == TakeKind::Surface) {
                if (sl.attackLocked && t.plan.layers[1] != sl.plan.layers[1]) continue;
                surfacePools[static_cast<std::size_t>(s)].push_back(ti);
            } else if (t.kind == TakeKind::RelatedBody && !bLocked &&
                       v > cfg.bodyUnlockVariety && t.distance <= maxBodyDist) {
                relatedPools[static_cast<std::size_t>(s)].push_back(ti);
            }
        }
    }

    // Build audible hit list with deterministic hashes (independent of `variety`!)
    std::vector<SelectedHit> hits;
    hits.reserve(seq.events.size());
    std::array<std::uint32_t, kKitSlotCount> ordinals{};
    std::array<std::vector<std::size_t>, kKitSlotCount> roleHitIndices{};

    const std::string seqIdForHash =
        isV2 ? (!seq.contentHash.empty() ? seq.contentHash : seq.basePatternId) : seq.basePatternId;

    for (std::size_t ei = 0; ei < seq.events.size(); ++ei) {
        const auto& ev = seq.events[ei];
        const int sIdx = static_cast<int>(ev.role);
        const auto& sl = kit.slots[static_cast<std::size_t>(sIdx)];
        if (!sl.filled || !sl.shot || sl.shot->pcm.empty()) continue;
        if (ev.velocity <= 0.0) continue;

        const std::uint32_t ord = ordinals[static_cast<std::size_t>(sIdx)]++;
        const std::string key = (isV2 ? "takes-v2|" : "takes-v1|") + kit.sourceFingerprint + "|" +
                                std::to_string(kit.firstSourceFrame) + ":" +
                                std::to_string(kit.endSourceFrame) + "|" + sl.plan.planId + "|" +
                                std::to_string(sl.slotRevision) + "|" + std::to_string(sIdx) +
                                "|" + seqIdForHash + "|" + std::to_string(ord);
        const std::uint64_t h0 = splitmix64(hashToU64(key));
        const std::uint64_t h1 = splitmix64(h0);
        const std::uint64_t h2 = splitmix64(h1);

        SelectedHit sh;
        sh.eventIndex = ei;
        sh.tick = ev.tick;
        sh.anchorFrame = rhythm::anchorForTick(ev.tick, totalFrames, seq.endTick);
        sh.slotIndex = sIdx;
        sh.roleOrdinal = ord;
        sh.takeIndex = 0; // Primary default
        sh.uAlt = u64ToUnit(h0);
        sh.uPick = h2;
        sh.velocity = ev.velocity;
        sh.toneAmount = (v > 0.0) ? rendering::hitTone(ev.velocity, v) : 0.0;
        roleHitIndices[static_cast<std::size_t>(sIdx)].push_back(hits.size());
        hits.push_back(sh);
        (void)h1;
    }

    // Apply preserved choices first when valid (P5.5 §5: bind by planId when present, honoring locks!).
    std::vector<bool> hitPreserved(hits.size(), false);
    if (v > 0.0 && !preservedMap.empty()) {
        for (std::size_t hi = 0; hi < hits.size(); ++hi) {
            auto& sh = hits[hi];
            const int sIdx = sh.slotIndex;
            const auto& sl = kit.slots[static_cast<std::size_t>(sIdx)];
            const bool bLocked = sl.bodyLocked || sl.attackLocked;
            const double distScale = isV2 ? cfg.roleDistScale[static_cast<std::size_t>(sIdx)] : 1.0;
            const double maxBodyDist = (cfg.bodyDistBase + cfg.bodyDistSlope * v) * distScale;

            auto it = preservedMap.find({sIdx, sh.roleOrdinal});
            if (it == preservedMap.end()) continue;
            const auto& [wantPlanId, wantTakeId] = it->second;
            for (std::size_t ti = 0; ti < sl.takes.size(); ++ti) {
                const bool match = !wantPlanId.empty() ? (sl.takes[ti].plan.planId == wantPlanId)
                                                       : (sl.takes[ti].id == wantTakeId);
                if (!match) continue;
                const auto kind = sl.takes[ti].kind;
                const bool allowed =
                    (kind == TakeKind::Primary) ||
                    (kind == TakeKind::Surface && (!sl.attackLocked || sl.takes[ti].plan.layers[1] == sl.plan.layers[1])) ||
                    (kind == TakeKind::RelatedBody && !bLocked && v > cfg.bodyUnlockVariety &&
                     sl.takes[ti].distance <= maxBodyDist);
                if (allowed) {
                    sh.takeIndex = ti;
                    hitPreserved[hi] = true;
                } else if (kind == TakeKind::RelatedBody && bLocked &&
                           !surfacePools[static_cast<std::size_t>(sIdx)].empty()) {
                    const auto& sp = surfacePools[static_cast<std::size_t>(sIdx)];
                    sh.takeIndex = sp[static_cast<std::size_t>(sh.uPick % sp.size())];
                    hitPreserved[hi] = true;
                }
                break;
            }
        }
    }

    if (v <= 0.0) {
        return hits; // V=0: Primary only, toneAmount=0!
    }

    if (!isV2) {
        // Legacy SOUND-P4 takes-v1 selection preserved for backward compatibility!
        std::array<std::size_t, kKitSlotCount> lastTakeIdx{};
        std::array<bool, kKitSlotCount> hasLast{};
        for (std::size_t hi = 0; hi < hits.size(); ++hi) {
            auto& sh = hits[hi];
            const int sIdx = sh.slotIndex;
            const auto& sPool = surfacePools[static_cast<std::size_t>(sIdx)];
            const auto& rPool = relatedPools[static_cast<std::size_t>(sIdx)];
            if (!hitPreserved[hi] && sh.roleOrdinal > 0 && (!sPool.empty() || !rPool.empty())) {
                if (sh.uAlt < cfg.altProbScale * v) {
                    const std::vector<std::size_t>* pool = nullptr;
                    if (!sPool.empty() && !rPool.empty()) {
                        const double pRelated =
                            std::clamp((v - cfg.bodyUnlockVariety) / (1.0 - cfg.bodyUnlockVariety), 0.0, 1.0) *
                            cfg.relatedCondWeight;
                        const double uKind = u64ToUnit(splitmix64(sh.uPick ^ 0x517cc1b727220a95ULL));
                        pool = (uKind < pRelated) ? &rPool : &sPool;
                    } else {
                        pool = !rPool.empty() ? &rPool : &sPool;
                    }
                    if (pool && !pool->empty()) {
                        std::size_t pick = (*pool)[static_cast<std::size_t>(sh.uPick % pool->size())];
                        if (hasLast[static_cast<std::size_t>(sIdx)] &&
                            pick == lastTakeIdx[static_cast<std::size_t>(sIdx)] && pool->size() > 1) {
                            pick = (*pool)[static_cast<std::size_t>((sh.uPick + 1ULL) % pool->size())];
                        }
                        sh.takeIndex = pick;
                    }
                }
            }
            lastTakeIdx[static_cast<std::size_t>(sIdx)] = sh.takeIndex;
            hasLast[static_cast<std::size_t>(sIdx)] = true;
        }
        if (v >= cfg.minVarVarietyThreshold && preservedMap.empty()) {
            for (int s = 0; s < kKitSlotCount; ++s) {
                const auto& sl = kit.slots[static_cast<std::size_t>(s)];
                const auto& rHits = roleHitIndices[static_cast<std::size_t>(s)];
                const auto& sPool = surfacePools[static_cast<std::size_t>(s)];
                const auto& rPool = relatedPools[static_cast<std::size_t>(s)];
                if (static_cast<int>(rHits.size()) < cfg.minVarHitThreshold) continue;
                if (sPool.empty() && rPool.empty()) continue;
                bool hasAnyAlt = false, hasRelated = false;
                for (std::size_t hi : rHits) {
                    const std::size_t ti = hits[hi].takeIndex;
                    if (ti > 0 && ti < sl.takes.size()) {
                        hasAnyAlt = true;
                        if (sl.takes[ti].kind == TakeKind::RelatedBody) hasRelated = true;
                    }
                }
                if (!sl.bodyLocked && !rPool.empty() && !hasRelated) {
                    std::size_t bestHi = rHits[1];
                    for (std::size_t k = 2; k < rHits.size(); ++k)
                        if (hits[rHits[k]].uAlt < hits[bestHi].uAlt) bestHi = rHits[k];
                    hits[bestHi].takeIndex = rPool[static_cast<std::size_t>(hits[bestHi].uPick % rPool.size())];
                } else if (!hasAnyAlt) {
                    const auto& pool = (!sl.bodyLocked && !rPool.empty()) ? rPool : sPool;
                    std::size_t bestHi = rHits[1];
                    for (std::size_t k = 2; k < rHits.size(); ++k)
                        if (hits[rHits[k]].uAlt < hits[bestHi].uAlt) bestHi = rHits[k];
                    hits[bestHi].takeIndex = pool[static_cast<std::size_t>(hits[bestHi].uPick % pool.size())];
                }
            }
        }
        return hits;
    }

    // ---------------- SOUND-P5.5 C1: takes-v2 Direct Target Share & History Allocator ----------------
    const int numSections = std::max(1, (seq.bars + 3) / 4);

    for (int s = 0; s < kKitSlotCount; ++s) {
        const auto& sl = kit.slots[static_cast<std::size_t>(s)];
        const auto& rHits = roleHitIndices[static_cast<std::size_t>(s)];
        const auto& sPool = surfacePools[static_cast<std::size_t>(s)];
        const auto& rPool = relatedPools[static_cast<std::size_t>(s)];
        const int N = static_cast<int>(rHits.size());
        if (N <= 1 || (sPool.empty() && rPool.empty())) continue;

        const bool bLocked = sl.bodyLocked || sl.attackLocked;
        const int minPrimary = (N >= 4) ? std::max(1, static_cast<int>(std::ceil(static_cast<double>(N) * 0.15))) : 1;

        // Count already-preserved hits
        int preservedRelated = 0;
        int preservedSurface = 0;
        for (std::size_t hi : rHits) {
            if (!hitPreserved[hi]) continue;
            const std::size_t ti = hits[hi].takeIndex;
            if (ti > 0 && ti < sl.takes.size()) {
                if (sl.takes[ti].kind == TakeKind::RelatedBody) ++preservedRelated;
                else if (sl.takes[ti].kind == TakeKind::Surface) ++preservedSurface;
            }
        }

        // 1. Target total RelatedBody hits = round(N * share(s, v)), NO extra alt-prob multiplication!
        const double desiredBodyShare = targetBodyShareV2(s, v, cfg);
        int targetRelated = 0;
        if (!bLocked && !rPool.empty()) {
            targetRelated = static_cast<int>(std::llround(static_cast<double>(N) * desiredBodyShare));
            if (v >= 0.50 && N >= 4 && targetRelated < 1) targetRelated = 1;
            targetRelated = std::min(targetRelated, std::max(0, N - minPrimary));
        }
        const int relatedShortfall =
            (!bLocked && rPool.empty() && desiredBodyShare > 0.0)
                ? std::min(std::max(0, N - minPrimary),
                           static_cast<int>(std::llround(static_cast<double>(N) * desiredBodyShare)))
                : 0;

        // 2. Target total Surface hits = round((remaining - minPrimary) * 0.60 * v) + any RelatedBody shortfall
        int targetSurface = 0;
        if (!sPool.empty()) {
            const int remForSurf = std::max(0, N - minPrimary - targetRelated);
            targetSurface = static_cast<int>(std::llround(static_cast<double>(remForSurf) * 0.60 * v)) +
                            relatedShortfall;
            if (v >= 0.50 && N >= 4 && targetRelated == 0 && targetSurface < 1) targetSurface = 1;
            targetSurface = std::min(targetSurface, remForSurf);
        }

        // Priority score for being assigned an alternative (higher = better alt slot; lower = keep Primary).
        auto altPriority = [&](std::size_t hi) -> double {
            const auto& sh = hits[hi];
            if (sh.roleOrdinal == 0) return -1e9; // Hit 0 is ALWAYS Primary!
            const std::int64_t barTick = sh.tick % rhythm::kTicksPerBar;
            const std::int64_t secTick = sh.tick % rhythm::kTicksPerSection;
            double score = 1.0 - std::clamp(sh.velocity, 0.0, 1.0); // weaker hits prefer alts!
            // Keep Primary on strong Kick downbeats & main Snare backbeats (beats 2 & 4)
            if (s == 0 && (barTick == 0 || sh.velocity >= 0.92)) score -= 0.45;
            if (s == 1 && ((barTick == rhythm::kTicksPerQuarter || barTick == 3 * rhythm::kTicksPerQuarter) &&
                           sh.velocity >= 0.88)) {
                score -= 0.45;
            }
            // Prefer section transitions (last 2 beats of a 4-bar section or first beat of a new section)
            if (secTick >= 3 * rhythm::kTicksPerBar + 2 * rhythm::kTicksPerQuarter) score += 0.30;
            else if (sh.tick >= rhythm::kTicksPerSection && secTick < rhythm::kTicksPerQuarter) score += 0.20;
            // Offbeat / ghost syncopation bonus
            if (barTick % rhythm::kTicksPerQuarter != 0) score += 0.25;
            // Deterministic tie-breaker (independent of variety)
            score += (1.0 - sh.uAlt) * 0.15;
            return score;
        };

        // 3. Distribute remaining RelatedBody quota proportionally across 4-bar sections (largest-remainder)!
        std::vector<int> secTotal(static_cast<std::size_t>(numSections), 0);
        std::vector<std::vector<std::size_t>> secAvail(static_cast<std::size_t>(numSections));
        for (std::size_t hi : rHits) {
            const int secIdx = std::clamp(static_cast<int>(hits[hi].tick / rhythm::kTicksPerSection),
                                          0, numSections - 1);
            ++secTotal[static_cast<std::size_t>(secIdx)];
            if (!hitPreserved[hi] && hits[hi].roleOrdinal > 0) {
                secAvail[static_cast<std::size_t>(secIdx)].push_back(hi);
            }
        }

        const int needRelated = std::max(0, targetRelated - preservedRelated);
        std::vector<int> secRelQuota(static_cast<std::size_t>(numSections), 0);
        if (needRelated > 0) {
            std::vector<std::pair<double, int>> rems;
            int assigned = 0;
            for (int sec = 0; sec < numSections; ++sec) {
                const double exact = static_cast<double>(needRelated) *
                                     static_cast<double>(secTotal[static_cast<std::size_t>(sec)]) /
                                     static_cast<double>(N);
                const int base = std::min(static_cast<int>(std::floor(exact)),
                                          static_cast<int>(secAvail[static_cast<std::size_t>(sec)].size()));
                secRelQuota[static_cast<std::size_t>(sec)] = base;
                assigned += base;
                rems.push_back({exact - std::floor(exact), sec});
            }
            std::sort(rems.begin(), rems.end(), [](const auto& a, const auto& b) {
                if (std::abs(a.first - b.first) > 1e-9) return a.first > b.first;
                return a.second < b.second;
            });
            for (const auto& [remVal, sec] : rems) {
                if (assigned >= needRelated) break;
                if (secRelQuota[static_cast<std::size_t>(sec)] <
                    static_cast<int>(secAvail[static_cast<std::size_t>(sec)].size())) {
                    ++secRelQuota[static_cast<std::size_t>(sec)];
                    ++assigned;
                }
            }
            // If any section capped out, spill remaining quota to sections with free hits
            for (int sec = 0; sec < numSections && assigned < needRelated; ++sec) {
                while (assigned < needRelated &&
                       secRelQuota[static_cast<std::size_t>(sec)] <
                           static_cast<int>(secAvail[static_cast<std::size_t>(sec)].size())) {
                    ++secRelQuota[static_cast<std::size_t>(sec)];
                    ++assigned;
                }
            }
        }

        // Tag which hits are assigned RelatedBody vs Surface vs Primary
        // 0 = Primary, 1 = Surface, 2 = RelatedBody
        std::vector<int> hitKindPlan(rHits.size(), 0);
        std::unordered_map<std::size_t, std::size_t> hiToLocal;
        for (std::size_t li = 0; li < rHits.size(); ++li) hiToLocal[rHits[li]] = li;

        for (int sec = 0; sec < numSections; ++sec) {
            auto cands = secAvail[static_cast<std::size_t>(sec)];
            std::sort(cands.begin(), cands.end(), [&](std::size_t a, std::size_t b) {
                const double pa = altPriority(a), pb = altPriority(b);
                if (std::abs(pa - pb) > 1e-9) return pa > pb;
                return hits[a].roleOrdinal < hits[b].roleOrdinal;
            });
            const int q = secRelQuota[static_cast<std::size_t>(sec)];
            for (int k = 0; k < q && k < static_cast<int>(cands.size()); ++k) {
                hitKindPlan[hiToLocal[cands[static_cast<std::size_t>(k)]]] = 2;
            }
        }

        const int needSurface = std::max(0, targetSurface - preservedSurface);
        if (needSurface > 0) {
            std::vector<std::size_t> remCands;
            for (std::size_t li = 0; li < rHits.size(); ++li) {
                const std::size_t hi = rHits[li];
                if (hitPreserved[hi] || hits[hi].roleOrdinal == 0 || hitKindPlan[li] != 0) continue;
                remCands.push_back(hi);
            }
            std::sort(remCands.begin(), remCands.end(), [&](std::size_t a, std::size_t b) {
                const double pa = altPriority(a), pb = altPriority(b);
                if (std::abs(pa - pb) > 1e-9) return pa > pb;
                return hits[a].roleOrdinal < hits[b].roleOrdinal;
            });
            for (int k = 0; k < needSurface && k < static_cast<int>(remCands.size()); ++k) {
                hitKindPlan[hiToLocal[remCands[static_cast<std::size_t>(k)]]] = 1;
            }
        }

        // 4. Assign concrete takes chronologically with history (4/4/8/8), unused-Body preference on new section,
        //    no consecutive identical alt when another exists, and affinity*(unused?1.5:1)/(1+recentCount)!
        const std::size_t histCap = static_cast<std::size_t>(std::max(1, cfg.recentHistory[static_cast<std::size_t>(s)]));
        std::deque<std::string> recentBodies;
        std::deque<std::string> recentPlans;
        std::unordered_set<std::string> usedBodyIds{sl.plan.bodyId};
        std::unordered_set<std::string> usedPlanIds{sl.plan.planId};
        std::string lastAltPlan;
        int prevSec = -1;
        bool newSectionFreshBodyUsed = true;

        auto pickWeightedFromPool = [&](const std::vector<std::size_t>& pool, bool isRelated,
                                        bool preferUnusedBody, std::uint64_t uPick) -> std::size_t {
            if (pool.size() == 1) return pool[0];
            std::vector<std::size_t> filtered;
            for (std::size_t ti : pool) {
                if (sl.takes[ti].plan.planId != lastAltPlan) filtered.push_back(ti);
            }
            if (filtered.empty()) filtered = pool;

            if (isRelated && preferUnusedBody) {
                std::vector<std::size_t> unusedPool;
                for (std::size_t ti : filtered) {
                    if (!usedBodyIds.contains(sl.takes[ti].plan.bodyId)) unusedPool.push_back(ti);
                }
                if (!unusedPool.empty()) filtered = std::move(unusedPool);
            }

            std::vector<double> weights;
            weights.reserve(filtered.size());
            double wSum = 0.0;
            for (std::size_t ti : filtered) {
                const auto& tk = sl.takes[ti];
                const bool unused = isRelated ? !usedBodyIds.contains(tk.plan.bodyId)
                                              : !usedPlanIds.contains(tk.plan.planId);
                int recCnt = 0;
                if (isRelated) {
                    for (const auto& b : recentBodies) if (b == tk.plan.bodyId) ++recCnt;
                } else {
                    for (const auto& p : recentPlans) if (p == tk.plan.planId) ++recCnt;
                }
                const double aff = std::max(0.05, tk.affinity > 0.0 ? tk.affinity : (1.0 - tk.distance));
                const double w = aff * (unused ? 1.5 : 1.0) / (1.0 + static_cast<double>(recCnt));
                weights.push_back(w);
                wSum += w;
            }
            if (wSum <= 1e-12) {
                return filtered[static_cast<std::size_t>(uPick % filtered.size())];
            }
            const double r = u64ToUnit(uPick) * wSum;
            double acc = 0.0;
            for (std::size_t i = 0; i < filtered.size(); ++i) {
                acc += weights[i];
                if (r <= acc || i + 1 == filtered.size()) return filtered[i];
            }
            return filtered.back();
        };

        for (std::size_t li = 0; li < rHits.size(); ++li) {
            const std::size_t hi = rHits[li];
            auto& sh = hits[hi];
            const int curSec = std::clamp(static_cast<int>(sh.tick / rhythm::kTicksPerSection),
                                          0, numSections - 1);
            if (curSec != prevSec) {
                prevSec = curSec;
                newSectionFreshBodyUsed = (curSec == 0);
            }

            if (!hitPreserved[hi]) {
                if (hitKindPlan[li] == 2 && !rPool.empty()) {
                    sh.takeIndex = pickWeightedFromPool(rPool, true, !newSectionFreshBodyUsed, sh.uPick);
                    if (!usedBodyIds.contains(sl.takes[sh.takeIndex].plan.bodyId)) {
                        newSectionFreshBodyUsed = true;
                    }
                } else if (hitKindPlan[li] == 1 && !sPool.empty()) {
                    sh.takeIndex = pickWeightedFromPool(sPool, false, false, sh.uPick);
                } else {
                    sh.takeIndex = 0;
                }
            }

            const auto& chosenTk = sl.takes[sh.takeIndex];
            if (sh.takeIndex > 0) {
                lastAltPlan = chosenTk.plan.planId;
                usedBodyIds.insert(chosenTk.plan.bodyId);
                usedPlanIds.insert(chosenTk.plan.planId);
                recentBodies.push_back(chosenTk.plan.bodyId);
                if (recentBodies.size() > histCap) recentBodies.pop_front();
                recentPlans.push_back(chosenTk.plan.planId);
                if (recentPlans.size() > histCap) recentPlans.pop_front();
            } else {
                lastAltPlan.clear();
            }
        }
    }

    return hits;
}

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
                     PreparationService& preparation, core::CancelToken* cancel,
                     const rendering::ImprintSettings& imprint = {},
                     const rendering::MacroSettings* xyBias = nullptr) {
    slot.candidateId = body.id;
    const bool bLocked = slot.bodyLocked || slot.attackLocked;
    if (assembly == rendering::AssemblyVersion::SingleV0 || !body.sourceFeatures.hasDetailedFeatures) {
        slot.plan = rendering::ShotPlan{};
        slot.plan.bodyId = body.id;
        slot.plan.assemblyVersion = std::string(rendering::kAssemblySingle);
        slot.plan.roleIndex = slotIdx;
        slot.plan.bodyLocked = bLocked;
        slot.plan.attackLocked = slot.attackLocked;
        slot.plan.planId = rendering::computePlanId(idx.contentFingerprint, idx.firstSourceFrame,
                                                    idx.endSourceFrame, idx.engineHz, slot.plan);
        if (shape == rendering::ShapeVersion::ShapeV1 || imprint.active()) {
            slot.shot = preparation.prepareAssembled(reader, idx, slot.plan, macros, cancel, 0, {},
                                                     shape, imprint);
        } else {
            slot.shot = preparation.prepare(reader, idx, body, macros, cancel, 0, imprint);
        }
    } else if (preservePlan && preservePlan->bodyId == body.id && planValidForIndex(*preservePlan, idx)) {
        rendering::ShotPlan p = *preservePlan;
        p.bodyLocked = bLocked;
        p.attackLocked = slot.attackLocked;
        p.roleIndex = slotIdx;
        slot.shot = preparation.prepareAssembled(reader, idx, p, macros, cancel, 0, {}, shape, imprint);
        slot.plan = slot.shot->plan.planId.empty() ? p : slot.shot->plan;
        slot.plan.bodyLocked = bLocked;
        slot.plan.attackLocked = slot.attackLocked;
        slot.surfaceRevision = slot.plan.surfaceRevision;
    } else {
        auto planned = rendering::planShot(idx, body, slotIdx, kitSeed, slot.surfaceRevision, false,
                                           nullptr, {}, xyBias);
        planned.plan.bodyLocked = bLocked;
        planned.plan.attackLocked = slot.attackLocked;
        slot.shot = preparation.prepareAssembled(reader, idx, planned.plan, macros, cancel, 0,
                                                 planned.fallbacks, shape, imprint);
        slot.plan = slot.shot->plan.planId.empty() ? planned.plan : slot.shot->plan;
        slot.plan.bodyLocked = bLocked;
        slot.plan.attackLocked = slot.attackLocked;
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
                         rendering::ShapeVersion shape, bool preserveExisting,
                         const rendering::ImprintSettings& imprint,
                         const std::array<bool, kKitSlotCount>& attackLocks,
                         bool applyMaterialXyBias) {
    PreparationService local;
    auto &preparation = service ? *service : local;
    const rendering::MacroSettings* xyBiasPtr = (applyMaterialXyBias && !preserveExisting) ? &macros : nullptr;
    ActiveKit kit;
    kit.sourceFingerprint = reader.info().contentFingerprint;
    kit.firstSourceFrame = idx.firstSourceFrame;
    kit.endSourceFrame = idx.endSourceFrame;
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

    auto preserveSlotTakes = [](KitSlot& dst, const KitSlot* prev) {
        if (!prev || prev->takes.empty()) {
            dst.takes.clear();
            ensurePrimaryTake(dst);
            return;
        }
        dst.takes.clear();
        const bool bLocked = dst.bodyLocked || dst.attackLocked;
        for (const auto& t : prev->takes) {
            if (t.kind == TakeKind::RelatedBody && bLocked) continue;
            if (t.kind == TakeKind::Surface && dst.attackLocked && t.plan.layers[1] != dst.plan.layers[1]) continue;
            Take cp = t;
            cp.shot.reset(); // lazily hydrated with current macros in prepareLoopTakes
            dst.takes.push_back(std::move(cp));
        }
        ensurePrimaryTake(dst);
    };

    // Pass 1: reserve forced plans, forced IDs, full-locked/preserved slots, and body/attack-locked slots FIRST.
    for (int s = 0; s < kKitSlotCount; ++s) {
        if (cancel) cancel->throwIfCancelled();
        auto& slot = kit.slots[static_cast<std::size_t>(s)];
        slot.role = kRoles[static_cast<std::size_t>(s)];
        slot.locked = slotLocks[static_cast<std::size_t>(s)];
        const bool samePrevSource = (previous && previous->sourceFingerprint == kit.sourceFingerprint);
        const auto* prevSlot = samePrevSource ? &previous->slots[static_cast<std::size_t>(s)] : nullptr;
        slot.attackLocked = attackLocks[static_cast<std::size_t>(s)] || (prevSlot && prevSlot->attackLocked);
        slot.bodyLocked = bodyLocks[static_cast<std::size_t>(s)] || slot.attackLocked ||
                          (prevSlot && prevSlot->bodyLocked);

        const auto& forcedPlanOpt = forcedPlans[static_cast<std::size_t>(s)];

        if (forcedPlanOpt.has_value() && planValidForIndex(*forcedPlanOpt, idx) &&
            idToIdx.contains(forcedPlanOpt->bodyId)) {
            const std::size_t ci = idToIdx[forcedPlanOpt->bodyId];
            slot.surfaceRevision = forcedPlanOpt->surfaceRevision;
            slot.slotRevision = prevSlot ? prevSlot->slotRevision : 0;
            slot.attackLocked = forcedPlanOpt->attackLocked || slot.attackLocked;
            slot.bodyLocked = forcedPlanOpt->bodyLocked || slot.bodyLocked || slot.attackLocked;
            prepareSlotShot(reader, idx, idx.candidates[ci], s, macros, kitSeed, assembly, shape,
                            &(*forcedPlanOpt), slot, preparation, cancel, imprint, nullptr);
            if (prevSlot && prevSlot->candidateId == slot.candidateId && prevSlot->plan.planId == slot.plan.planId) {
                preserveSlotTakes(slot, prevSlot);
            } else {
                ensurePrimaryTake(slot);
            }
            usedIds.insert(slot.candidateId);
            usedIndices.push_back(ci);
            slotAssigned[static_cast<std::size_t>(s)] = true;
            continue;
        }

        std::string keepId;
        const rendering::ShotPlan* preservePlan = nullptr;
        bool rerollSurfaceOnly = false;
        bool keepTakesFromPrev = false;

        if (static_cast<std::size_t>(s) < forcedCandidateIds.size() &&
            !forcedCandidateIds[static_cast<std::size_t>(s)].empty()) {
            keepId = forcedCandidateIds[static_cast<std::size_t>(s)];
            if (prevSlot && prevSlot->candidateId == keepId && !prevSlot->plan.planId.empty()) {
                preservePlan = &prevSlot->plan;
                slot.surfaceRevision = prevSlot->surfaceRevision;
                slot.slotRevision = prevSlot->slotRevision;
                keepTakesFromPrev = true;
            }
        } else if (prevSlot && (preserveExisting || kitLocked || slot.locked)) {
            keepId = prevSlot->candidateId;
            if (!prevSlot->plan.planId.empty()) preservePlan = &prevSlot->plan;
            slot.surfaceRevision = prevSlot->surfaceRevision;
            slot.slotRevision = prevSlot->slotRevision;
            keepTakesFromPrev = true;
        } else if (prevSlot && (slot.bodyLocked || slot.attackLocked) && !prevSlot->candidateId.empty()) {
            keepId = prevSlot->candidateId;
            slot.surfaceRevision = prevSlot->surfaceRevision;
            slot.slotRevision = prevSlot->slotRevision;
            if (kitRevision > 0 && assembly == rendering::AssemblyVersion::LayersV1) {
                rerollSurfaceOnly = true;
            } else if (!prevSlot->plan.planId.empty()) {
                preservePlan = &prevSlot->plan;
                keepTakesFromPrev = true;
            }
        }

        if (!keepId.empty() && idToIdx.contains(keepId)) {
            const std::size_t ci = idToIdx[keepId];
            const auto& c = idx.candidates[ci];
            if (rerollSurfaceOnly && prevSlot) {
                const std::uint64_t nextSurfRev = prevSlot->surfaceRevision + 1;
                rendering::ShotPlan prevLockedPlan = prevSlot->plan;
                prevLockedPlan.bodyLocked = true;
                prevLockedPlan.attackLocked = slot.attackLocked;
                auto planned = rendering::planShot(idx, c, s, kitSeed, nextSurfRev, true, &prevLockedPlan,
                                                   {}, xyBiasPtr);
                planned.plan.bodyLocked = true;
                planned.plan.attackLocked = slot.attackLocked;
                const bool changed = (planned.plan.planId != prevSlot->plan.planId);
                slot.surfaceRevision = changed ? nextSurfRev : prevSlot->surfaceRevision;
                slot.slotRevision = changed ? (prevSlot->slotRevision + 1) : prevSlot->slotRevision;
                slot.candidateId = c.id;
                slot.shot = preparation.prepareAssembled(reader, idx, planned.plan, macros, cancel, 0,
                                                         planned.fallbacks, shape, imprint);
                slot.plan = slot.shot->plan.planId.empty() ? planned.plan : slot.shot->plan;
                slot.plan.bodyLocked = true;
                slot.plan.attackLocked = slot.attackLocked;
                slot.plan.surfaceRevision = slot.surfaceRevision;
                slot.filled = (slot.shot && slot.shot->peak > 1e-8);
                if (changed) {
                    slot.takes.clear();
                    ensurePrimaryTake(slot);
                } else {
                    preserveSlotTakes(slot, prevSlot);
                }
            } else {
                prepareSlotShot(reader, idx, c, s, macros, kitSeed, assembly, shape, preservePlan, slot,
                                preparation, cancel, imprint, preservePlan ? nullptr : xyBiasPtr);
                if (keepTakesFromPrev) {
                    preserveSlotTakes(slot, prevSlot);
                } else {
                    slot.takes.clear();
                    ensurePrimaryTake(slot);
                }
            }
            usedIds.insert(c.id);
            usedIndices.push_back(ci);
            slotAssigned[static_cast<std::size_t>(s)] = true;
        }
    }

    // Pass 2: select remaining unlocked slots by role affinity (+ optional XY bias on explicit New Kit!) + diversity.
    for (int s = 0; s < kKitSlotCount; ++s) {
        if (slotAssigned[static_cast<std::size_t>(s)]) continue;
        if (cancel) cancel->throwIfCancelled();
        auto& slot = kit.slots[static_cast<std::size_t>(s)];
        if (idx.candidates.empty()) continue;

        const bool samePrevSource = (previous && previous->sourceFingerprint == kit.sourceFingerprint);
        const auto* prevSlot = samePrevSource ? &previous->slots[static_cast<std::size_t>(s)] : nullptr;

        std::vector<std::size_t> order;
        order.reserve(idx.candidates.size());
        for (std::size_t i = 0; i < idx.candidates.size(); ++i) {
            // B2: prefer raw bodies over same-region residuals for primary slots
            if (idx.candidates[i].componentKind == analysis::ComponentKind::Raw) order.push_back(i);
        }
        if (order.empty()) {
            for (std::size_t i = 0; i < idx.candidates.size(); ++i) order.push_back(i);
        }
        std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
            return betterRoleRank(slot.role, idx.candidates[a], idx.candidates[b], xyBiasPtr);
        });

        const std::string prevId = prevSlot ? prevSlot->candidateId : "";
        const double bestScore = roleScore(slot.role, idx.candidates[order.front()], xyBiasPtr);
        const bool useDiversityBand = idx.candidates[order.front()].sourceFeatures.hasDetailedFeatures;

        std::vector<std::size_t> pool;
        const std::size_t topK = std::min<std::size_t>(order.size(), 6);

        if (useDiversityBand) {
            for (std::size_t idxVal : order) {
                const auto& c = idx.candidates[idxVal];
                if (usedIds.contains(c.id)) continue;
                if (!prevId.empty() && c.id == prevId && order.size() > 1) continue;
                if (roleScore(slot.role, c, xyBiasPtr) - bestScore > 0.15) break;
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
        slot.slotRevision = (prevSlot && prevSlot->candidateId != c.id) ? (prevSlot->slotRevision + 1)
                                                                        : (prevSlot ? prevSlot->slotRevision : 0);
        prepareSlotShot(reader, idx, c, s, macros, kitSeed, assembly, shape, nullptr, slot, preparation,
                        cancel, imprint, xyBiasPtr);
        slot.takes.clear();
        ensurePrimaryTake(slot);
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

void prepareLoopTakes(const io::SourceReader& reader, const analysis::SourceIndex& idx,
                      ActiveKit& kit, const rhythm::RhythmPattern& pattern, int bpmMilli, int bars,
                      const rendering::MacroSettings& macros, std::uint64_t kitSeed, double variety,
                      rendering::VariationVersion variation, rendering::AssemblyVersion assembly,
                      rendering::ShapeVersion shape, PreparationService* service,
                      core::CancelToken* cancel, const std::vector<HitChoice>* preserveChoices,
                      bool keepExistingTakePlans, const VariationConfig& cfg,
                      const rendering::ImprintSettings& imprint,
                      const rhythm::ResolvedSequence* resolvedSequence) {
    PreparationService local;
    auto& preparation = service ? *service : local;

    kit.firstSourceFrame = idx.firstSourceFrame;
    kit.endSourceFrame = idx.endSourceFrame;

    const bool activeVar = (variation == rendering::VariationVersion::TakesV1 ||
                            variation == rendering::VariationVersion::TakesV2);
    const double v = activeVar ? rendering::validateVariety(variety) : 0.0;

    std::array<std::unordered_set<std::string>, kKitSlotCount> rejectedPlanIds{};

    // Ensure Primary take is always synced, and if v == 0 perform ZERO extra preparations!
    for (int s = 0; s < kKitSlotCount; ++s) {
        auto& sl = kit.slots[static_cast<std::size_t>(s)];
        ensurePrimaryTake(sl);
        if (v <= 0.0) continue;
        if (sl.bodyLocked || sl.attackLocked) {
            std::erase_if(sl.takes, [&](const Take& t) {
                if (t.kind == TakeKind::RelatedBody) return true;
                if (sl.attackLocked && t.kind == TakeKind::Surface && t.plan.layers[1] != sl.plan.layers[1])
                    return true;
                return false;
            });
            ensurePrimaryTake(sl);
        }
        // Plan candidate takes once per slot unless caller explicitly keeps existing/locked take plans.
        if (!keepExistingTakePlans && !sl.locked && sl.takes.size() <= 1 && sl.filled) {
            planSlotTakes(idx, kit, s, kitSeed, assembly, variation, cfg, sl, &rejectedPlanIds[static_cast<std::size_t>(s)]);
        }
    }

    if (v <= 0.0) {
        kit.kitFingerprint = computeKitFingerprint(kit, macros);
        return;
    }

    const rhythm::ResolvedSequence ownedSeq =
        resolvedSequence ? *resolvedSequence : buildLegacySequence(pattern, bars);
    const core::Frame totalFrames = rhythm::calculateLoopFrames(kit.sampleRate, bpmMilli, bars);

    // SOUND-P5.5 A3: Maintain pre-P5 shots per slot so dedup runs at the EXACT pre-P5 stage
    // EVEN WHEN imprint.active()! Level-only duplicates are rejected and refilled with next valid candidate.
    std::array<std::unordered_map<std::string, std::shared_ptr<const rendering::PreparedShot>>, kKitSlotCount>
        preP5Cache{};

    auto getPreP5Shot = [&](int s, const rendering::ShotPlan& plan,
                            const std::array<std::optional<rendering::LayerPick>, 4>& fb,
                            const std::shared_ptr<const rendering::PreparedShot>& existingShot)
        -> std::shared_ptr<const rendering::PreparedShot> {
        const std::string key = !plan.planId.empty() ? plan.planId : plan.bodyId;
        auto& mp = preP5Cache[static_cast<std::size_t>(s)];
        if (auto it = mp.find(key); it != mp.end()) return it->second;
        if (!imprint.active() && existingShot && existingShot->settings == macros &&
            existingShot->shapeVersion == rendering::shapeVersionString(shape)) {
            mp.emplace(key, existingShot);
            return existingShot;
        }
        auto sh = preparation.prepareAssembled(reader, idx, plan, macros, cancel, 0, fb, shape,
                                               rendering::ImprintSettings{});
        if (sh) mp.emplace(key, sh);
        return sh;
    };

    for (int pass = 0; pass < 12; ++pass) {
        if (cancel) cancel->throwIfCancelled();
        const auto selected = selectLoopHits(kit, ownedSeq, totalFrames, v, variation, preserveChoices, cfg);

        std::array<std::unordered_set<std::size_t>, kKitSlotCount> neededIndices{};
        for (const auto& sh : selected) {
            if (sh.takeIndex > 0 && sh.takeIndex < kit.slots[static_cast<std::size_t>(sh.slotIndex)].takes.size()) {
                neededIndices[static_cast<std::size_t>(sh.slotIndex)].insert(sh.takeIndex);
            }
        }

        bool removedAny = false;
        for (int s = 0; s < kKitSlotCount; ++s) {
            auto& sl = kit.slots[static_cast<std::size_t>(s)];
            if (!sl.filled || !sl.shot) continue;

            // Ensure Primary pre-P5 shot is cached for A3 comparison!
            const auto primaryPreP5 = getPreP5Shot(s, sl.plan, {}, sl.shot);

            std::vector<std::size_t> toDrop;
            for (std::size_t ti : neededIndices[static_cast<std::size_t>(s)]) {
                if (cancel) cancel->throwIfCancelled();
                auto& t = sl.takes[ti];
                const std::string origPid = t.plan.planId;
                const std::string wantImpVer = std::string(rendering::imprintVersionString(imprint.version));
                const double wantImpAmt = imprint.active() ? imprint.amount : 0.0;
                const bool shotMatchesP5 =
                    t.shot && t.shot->settings == macros &&
                    t.shot->shapeVersion == rendering::shapeVersionString(shape) &&
                    ((!imprint.active() && t.shot->imprintReport.amount <= 1e-9) ||
                     (imprint.active() && t.shot->imprintReport.imprintVersion == wantImpVer &&
                      std::abs(t.shot->imprintReport.amount - wantImpAmt) <= 1e-9));
                if (shotMatchesP5) continue;

                if (!planValidForIndex(t.plan, idx)) {
                    if (!origPid.empty()) rejectedPlanIds[static_cast<std::size_t>(s)].insert(origPid);
                    toDrop.push_back(ti);
                    continue;
                }

                // Always prepare & compare at PRE-P5 stage (even when imprint.active() — SOUND-P5.5 A3)!
                const auto preP5Shot = getPreP5Shot(s, t.plan, t.fallbacks, nullptr);
                if (!preP5Shot || preP5Shot->peak <= 1e-8 || preP5Shot->activeRms <= 1e-6) {
                    if (!origPid.empty()) rejectedPlanIds[static_cast<std::size_t>(s)].insert(origPid);
                    toDrop.push_back(ti);
                    continue;
                }
                const rendering::ShotPlan resolvedPlan =
                    preP5Shot->plan.planId.empty() ? t.plan : preP5Shot->plan;

                // Compare against Primary & every validated take at PRE-P5 stage (planId + interval + level-matched PCM!)
                bool duplicate = false;
                for (std::size_t oi = 0; oi < sl.takes.size(); ++oi) {
                    if (oi == ti) continue;
                    const auto& other = sl.takes[oi];
                    if (oi > 0 && !other.shot) continue;
                    if (!resolvedPlan.planId.empty() && resolvedPlan.planId == other.plan.planId) {
                        duplicate = true;
                        break;
                    }
                    // Same Body interval + identical auxiliary layers => duplicate
                    if (resolvedPlan.layers[0].has_value() && other.plan.layers[0].has_value() &&
                        resolvedPlan.layers[0]->first == other.plan.layers[0]->first &&
                        resolvedPlan.layers[0]->end == other.plan.layers[0]->end &&
                        resolvedPlan.layers[0]->componentKind == other.plan.layers[0]->componentKind &&
                        resolvedPlan.layers[1] == other.plan.layers[1] &&
                        resolvedPlan.layers[2] == other.plan.layers[2] &&
                        resolvedPlan.layers[3] == other.plan.layers[3]) {
                        duplicate = true;
                        break;
                    }
                    const auto otherPre = (oi == 0) ? primaryPreP5 : getPreP5Shot(s, other.plan, other.fallbacks, other.shot);
                    if (otherPre && isNearIdenticalShotPcm(*preP5Shot, *otherPre)) {
                        duplicate = true;
                        break;
                    }
                }
                if (duplicate) {
                    if (!origPid.empty()) rejectedPlanIds[static_cast<std::size_t>(s)].insert(origPid);
                    if (!resolvedPlan.planId.empty()) rejectedPlanIds[static_cast<std::size_t>(s)].insert(resolvedPlan.planId);
                    toDrop.push_back(ti);
                    continue;
                }
                if (t.kind == TakeKind::RelatedBody) {
                    const double distScale = (variation == rendering::VariationVersion::TakesV2)
                                                 ? cfg.roleDistScale[static_cast<std::size_t>(s)]
                                                 : 1.0;
                    const double maxBodyDist = (cfg.bodyDistBase + cfg.bodyDistSlope * v) * distScale;
                    if (primaryPreP5 && !passesRenderedGuard(sl.role, *primaryPreP5, *preP5Shot, maxBodyDist)) {
                        if (!origPid.empty()) rejectedPlanIds[static_cast<std::size_t>(s)].insert(origPid);
                        if (!resolvedPlan.planId.empty()) rejectedPlanIds[static_cast<std::size_t>(s)].insert(resolvedPlan.planId);
                        toDrop.push_back(ti);
                        continue;
                    }
                }
                // Apply P5 imprint (sharing Primary's envelope donor for same-Body Surface variants!).
                std::optional<rendering::ImprintRange> prefEnv;
                if (imprint.active() && t.kind == TakeKind::Surface && sl.shot &&
                    sl.shot->imprintReport.envelopeDonor.has_value()) {
                    prefEnv = sl.shot->imprintReport.envelopeDonor;
                }
                const auto candShot =
                    imprint.active()
                        ? preparation.prepareAssembled(reader, idx, resolvedPlan, macros, cancel, 0,
                                                       t.fallbacks, shape, imprint, prefEnv)
                        : preP5Shot;
                if (!candShot || candShot->peak <= 1e-8 || candShot->activeRms <= 1e-6) {
                    if (!origPid.empty()) rejectedPlanIds[static_cast<std::size_t>(s)].insert(origPid);
                    toDrop.push_back(ti);
                    continue;
                }
                t.plan = resolvedPlan;
                t.shot = candShot;
            }

            if (!toDrop.empty()) {
                std::sort(toDrop.rbegin(), toDrop.rend());
                for (std::size_t idxDrop : toDrop) {
                    sl.takes.erase(sl.takes.begin() + static_cast<std::ptrdiff_t>(idxDrop));
                }
                // A3: Refill rejected take slots with next valid candidates (never re-picking rejectedPlanIds)!
                if (!keepExistingTakePlans && !sl.locked) {
                    planSlotTakes(idx, kit, s, kitSeed, assembly, variation, cfg, sl,
                                  &rejectedPlanIds[static_cast<std::size_t>(s)], true);
                }
                removedAny = true;
            }
        }
        if (!removedAny) break;
    }

    kit.kitFingerprint = computeKitFingerprint(kit, macros);
}

bool replaceSlotSurface(const io::SourceReader &reader, const analysis::SourceIndex &idx,
                        const rendering::MacroSettings &macros, std::uint64_t kitSeed,
                        rhythm::SlotRole role, ActiveKit &kit, core::ErrorCode &outCode,
                        std::string &outReason, PreparationService *service,
                        core::CancelToken *cancel, rendering::ShapeVersion shape,
                        const rendering::ImprintSettings& imprint,
                        bool applyMaterialXyBias) {
    PreparationService local;
    auto &preparation = service ? *service : local;
    const rendering::MacroSettings* xyBiasPtr = applyMaterialXyBias ? &macros : nullptr;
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
    // Honors slot.attackLocked (preserving Body & Attack verbatim — C2).
    const std::string prevPlanId = slot.plan.planId;
    rendering::ShotPlan prevPlan = slot.plan;
    prevPlan.bodyLocked = slot.bodyLocked || slot.attackLocked;
    prevPlan.attackLocked = slot.attackLocked;
    for (std::uint64_t step = 1; step <= 4; ++step) {
        if (cancel) cancel->throwIfCancelled();
        const std::uint64_t candRev = slot.surfaceRevision + step;
        auto planned = rendering::planShot(idx, *bodyCand, sIdx, kitSeed, candRev, true, &prevPlan,
                                           {}, xyBiasPtr);
        if (planned.plan.planId == prevPlanId || !planned.plan.hasAuxiliaryLayers()) {
            continue;
        }
        planned.plan.bodyLocked = slot.bodyLocked || slot.attackLocked;
        planned.plan.attackLocked = slot.attackLocked;
        auto assembled = preparation.prepareAssembled(reader, idx, planned.plan, macros, cancel, 0,
                                                      planned.fallbacks, shape, imprint);
        if (!assembled || assembled->peak <= 1e-8) continue;
        if (assembled->plan.planId == prevPlanId) continue;
        if (slot.shot && assembled->pcm == slot.shot->pcm) continue;

        slot.shot = std::move(assembled);
        slot.plan = slot.shot->plan;
        slot.plan.bodyLocked = slot.bodyLocked || slot.attackLocked;
        slot.plan.attackLocked = slot.attackLocked;
        slot.surfaceRevision = candRev;
        slot.slotRevision += 1;
        slot.plan.surfaceRevision = candRev;
        slot.filled = (slot.shot->peak > 1e-8);
        slot.takes.clear();
        ensurePrimaryTake(slot);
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
                          rendering::ShapeVersion shape,
                          const rendering::ImprintSettings& imprint,
                          bool applyMaterialXyBias) {
    PreparationService local;
    auto &preparation = service ? *service : local;
    const rendering::MacroSettings* xyBiasPtr = applyMaterialXyBias ? &macros : nullptr;
    const int sIdx = static_cast<int>(role);
    auto& slot = kit.slots[static_cast<std::size_t>(sIdx)];
    if (slot.locked) {
        outCode = core::ErrorCode::NoAlternative;
        outReason = "Slot is locked";
        return false;
    }
    if (slot.bodyLocked || slot.attackLocked) {
        return replaceSlotSurface(reader, idx, macros, kitSeed, role, kit, outCode, outReason,
                                  &preparation, cancel, shape, imprint, applyMaterialXyBias);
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

    // Rank all eligible raw candidates (excluding current slot ID and other locked slots' IDs) by role affinity!
    std::vector<std::size_t> ranked;
    for (std::size_t i = 0; i < idx.candidates.size(); ++i) {
        const auto& cid = idx.candidates[i].id;
        if (cid == slot.candidateId || lockedOtherIds.contains(cid)) continue;
        if (idx.candidates[i].componentKind == analysis::ComponentKind::Residual) continue;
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
            return betterRoleRank(role, idx.candidates[a], idx.candidates[b], xyBiasPtr);
        });
        const double bestScore = roleScore(role, idx.candidates[ranked.front()], xyBiasPtr);
        const std::size_t topK = std::min<std::size_t>(ranked.size(), 6);
        for (std::size_t ci : ranked) {
            if (otherUsedIds.contains(idx.candidates[ci].id)) continue;
            if (roleScore(role, idx.candidates[ci], xyBiasPtr) - bestScore > 0.15) break;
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
    slot.slotRevision += 1;
    prepareSlotShot(reader, idx, chosen, sIdx, macros, kitSeed, assembly, shape, nullptr, slot,
                    preparation, cancel, imprint, xyBiasPtr);
    slot.takes.clear();
    ensurePrimaryTake(slot);
    int filled = 0;
    for (const auto& s : kit.slots) if (s.filled) ++filled;
    kit.filledCount = filled;
    kit.kitFingerprint = computeKitFingerprint(kit, macros);
    outCode = core::ErrorCode::Ok;
    outReason.clear();
    return true;
}

drum::Channels renderSingleStemFromLoop(const LoopRenderResult& loop, int slotIndex) {
    const int chs = std::clamp(loop.channels, 1, 2);
    const core::Frame totalFrames = std::max<core::Frame>(1, loop.outputFrames);
    drum::Channels stem(static_cast<std::size_t>(chs),
                        drum::Signal(static_cast<std::size_t>(totalFrames), 0.0));
    if (slotIndex < 0 || slotIndex >= kKitSlotCount) return stem;
    const auto& sl = loop.kit.slots[static_cast<std::size_t>(slotIndex)];
    if (!sl.filled || !sl.shot || sl.shot->pcm.empty()) return stem;

    std::map<std::pair<std::string, int>, drum::Channels> shapedCache;
    const double v = (loop.variationVersion == rendering::kVariationTakes ||
                      loop.variationVersion == rendering::kVariationTakesV2)
                         ? std::clamp(loop.variety, 0.0, 1.0)
                         : 0.0;

    for (const auto& hc : loop.hitChoices) {
        if (static_cast<int>(hc.role) != slotIndex || hc.velocity <= 0.0) continue;
        const Take* foundTake = nullptr;
        for (const auto& t : sl.takes) {
            if (!hc.planId.empty() && t.plan.planId == hc.planId) { foundTake = &t; break; }
            if (t.id == hc.takeId) { foundTake = &t; break; }
        }
        const auto& shot = (foundTake && foundTake->shot && !foundTake->shot->pcm.empty())
                               ? *foundTake->shot
                               : *sl.shot;
        const std::string tkKey = foundTake ? foundTake->id : sl.candidateId;
        const double normGain = takeNormGain(shot);

        const drum::Channels* pcmPtr = &shot.pcm;
        if (v > 0.0 && std::abs(hc.velocity - 0.65) > 1e-6) {
            const int qVel = static_cast<int>(std::llround(std::clamp(hc.velocity, 0.0, 1.0) * 1000.0));
            const auto ck = std::make_pair(tkKey, qVel);
            auto it = shapedCache.find(ck);
            if (it == shapedCache.end()) {
                it = shapedCache
                         .emplace(ck, rendering::shapeHitByVelocity(shot.pcm, loop.sampleRate,
                                                                    shot.leadFrames, slotIndex,
                                                                    hc.velocity, v))
                         .first;
            }
            pcmPtr = &it->second;
        }
        const auto& pcm = *pcmPtr;
        const int len = static_cast<int>(pcm[0].size());
        const double gain = hc.velocity * normGain * loop.commonGain;
        const core::Frame lead = static_cast<core::Frame>(shot.leadFrames);
        for (int i = 0; i < len; ++i) {
            const core::Frame dst =
                rhythm::wrapDestinationFrame(hc.anchorFrame, static_cast<core::Frame>(i), lead, totalFrames);
            for (int c = 0; c < chs; ++c) {
                const std::size_t sc = std::min<std::size_t>(static_cast<std::size_t>(c), pcm.size() - 1);
                stem[static_cast<std::size_t>(c)][static_cast<std::size_t>(dst)] +=
                    pcm[sc][static_cast<std::size_t>(i)] * gain;
            }
        }
    }
    return stem;
}

LoopRenderResult renderDrumulizeLoop(const ActiveKit& kit, const rhythm::RhythmPattern& pattern,
                                     const std::string& catalogVersion, int bpmMilli, int bars,
                                     std::uint64_t seed, std::uint64_t rhythmRevision,
                                     std::uint64_t kitRevision,
                                     const rendering::MacroSettings& macros,
                                     core::CancelToken* cancel, double variety,
                                     rendering::VariationVersion variation,
                                     const std::vector<HitChoice>* preserveChoices,
                                     const VariationConfig& cfg,
                                     const rhythm::ResolvedSequence* resolvedSequence,
                                     bool renderStems) {
    const auto t0 = Clock::now();
    const bool activeVar = (variation == rendering::VariationVersion::TakesV1 ||
                            variation == rendering::VariationVersion::TakesV2);
    const double v = activeVar ? rendering::validateVariety(variety) : 0.0;

    LoopRenderResult res;
    res.kit = kit;
    for (auto& sl : res.kit.slots) ensurePrimaryTake(sl);
    res.pattern = pattern;
    res.sequence = resolvedSequence ? *resolvedSequence : buildLegacySequence(pattern, bars);
    res.stemsRendered = renderStems;
    res.catalogVersion = catalogVersion;
    res.sampleRate = kit.sampleRate;
    res.channels = std::clamp(kit.channels, 1, 2);
    res.bpmMilli = bpmMilli;
    res.bars = bars;
    res.seed = seed;
    res.rhythmRevision = rhythmRevision;
    res.kitRevision = kitRevision;
    res.variationVersion = std::string(rendering::variationVersionString(variation));
    res.variety = v;
    for (const auto& sl : res.kit.slots) {
        if (sl.filled && sl.shot) {
            res.imprintVersion = sl.shot->imprintReport.imprintVersion;
            res.imprint = sl.shot->imprintReport.amount;
            break;
        }
    }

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
    if (renderStems) {
        for (int s = 0; s < kKitSlotCount; ++s) {
            res.stems[static_cast<std::size_t>(s)].assign(
                static_cast<std::size_t>(res.channels),
                drum::Signal(static_cast<std::size_t>(totalFrames), 0.0));
        }
    }

    const auto selectedHits = selectLoopHits(res.kit, res.sequence, totalFrames, v, variation,
                                             preserveChoices, cfg);
    res.hitChoices.reserve(selectedHits.size());

    // Tiny render-local cache for velocity-shaped PCM keyed by (takeId, quantized velocity).
    std::map<std::pair<std::string, int>, drum::Channels> shapedCache;

    for (const auto& sh : selectedHits) {
        if (cancel) cancel->throwIfCancelled();
        const std::size_t sIdx = static_cast<std::size_t>(sh.slotIndex);
        const auto& sl = res.kit.slots[sIdx];
        if (!sl.filled || !sl.shot || sl.shot->pcm.empty()) continue;

        std::size_t ti = sh.takeIndex;
        if (ti >= sl.takes.size() || !sl.takes[ti].shot || sl.takes[ti].shot->pcm.empty() ||
            sl.takes[ti].shot->peak <= 1e-8) {
            ti = 0; // Fallback to Primary if variant became silent/unprepared
        }
        const auto& take = sl.takes[ti];
        const auto& shot = *(take.shot ? take.shot : sl.shot);
        const double normGain = takeNormGain(shot);

        const drum::Channels* pcmPtr = &shot.pcm;
        if (v > 0.0 && sh.velocity > 0.0 && std::abs(sh.velocity - 0.65) > 1e-6) {
            const int qVel = static_cast<int>(std::llround(std::clamp(sh.velocity, 0.0, 1.0) * 1000.0));
            const auto cacheKey = std::make_pair(take.id, qVel);
            auto it = shapedCache.find(cacheKey);
            if (it == shapedCache.end()) {
                it = shapedCache
                         .emplace(cacheKey,
                                  rendering::shapeHitByVelocity(shot.pcm, res.sampleRate,
                                                                shot.leadFrames, sh.slotIndex,
                                                                sh.velocity, v))
                         .first;
            }
            pcmPtr = &it->second;
        }

        const auto& pcm = *pcmPtr;
        const int len = static_cast<int>(pcm[0].size());
        const double gain = sh.velocity * normGain; // velocity multiplied ONCE!
        const core::Frame lead = static_cast<core::Frame>(shot.leadFrames);

        // TIM-02: circular wrap so impact lands EXACTLY on sh.anchorFrame; pre-roll & tail wrap ONCE.
        for (int i = 0; i < len; ++i) {
            const core::Frame dst =
                rhythm::wrapDestinationFrame(sh.anchorFrame, static_cast<core::Frame>(i), lead, totalFrames);
            for (int c = 0; c < res.channels; ++c) {
                const std::size_t sc = std::min<std::size_t>(static_cast<std::size_t>(c), pcm.size() - 1);
                const double val = pcm[sc][static_cast<std::size_t>(i)] * gain;
                if (renderStems) {
                    res.stems[sIdx][static_cast<std::size_t>(c)][static_cast<std::size_t>(dst)] += val;
                }
                res.loopPcm[static_cast<std::size_t>(c)][static_cast<std::size_t>(dst)] += val;
            }
        }

        HitChoice hc;
        hc.anchorFrame = sh.anchorFrame;
        hc.tick = sh.tick;
        hc.role = static_cast<rhythm::SlotRole>(sh.slotIndex);
        hc.roleOrdinal = sh.roleOrdinal;
        hc.takeId = take.id;
        hc.planId = take.plan.planId;
        hc.velocity = sh.velocity;
        hc.toneAmount = (v > 0.0) ? rendering::hitTone(sh.velocity, v) : 0.0;
        res.hitChoices.push_back(std::move(hc));
    }

    // EXP-03: apply identical common gain cap (<= 0.95) across master LOOP and stems so sum(stems) == loop.
    const double rawPeak = bufPeak(res.loopPcm);
    double commonGain = 1.0;
    if (rawPeak > 0.95) {
        commonGain = 0.95 / rawPeak;
        for (auto& ch : res.loopPcm) for (double& vSamp : ch) vSamp *= commonGain;
        if (renderStems) {
            for (auto& stem : res.stems) {
                for (auto& ch : stem) for (double& vSamp : ch) vSamp *= commonGain;
            }
        }
    }
    res.commonGain = commonGain;
    res.peak = bufPeak(res.loopPcm);
    res.kit.kitFingerprint = computeKitFingerprint(res.kit, macros);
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
                                ? std::string(analysis::kSelectionMultiV2)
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
    js << "  \"variationVersion\": "
       << core::json::quote(st.variationVersion.empty() ? std::string(rendering::kVariationTakesV2)
                                                        : st.variationVersion)
       << ",\n";
    js << "  \"variety\": "
       << core::json::number(st.variety, std::numeric_limits<double>::max_digits10) << ",\n";
    js << "  \"imprintVersion\": "
       << core::json::quote(st.imprintVersion.empty() ? std::string(rendering::kImprintV2)
                                                      : st.imprintVersion)
       << ",\n";
    js << "  \"imprint\": "
       << core::json::number(st.imprint, std::numeric_limits<double>::max_digits10) << ",\n";
    js << "  \"sequenceVersion\": "
       << core::json::quote(st.sequenceVersion.empty() ? std::string(rhythm::kSequencePhrase)
                                                       : st.sequenceVersion)
       << ",\n";
    js << "  \"bodyLocks\": [";
    for (int i = 0; i < kKitSlotCount; ++i) {
        js << (st.bodyLocks[static_cast<std::size_t>(i)] ? "true" : "false")
           << (i + 1 < kKitSlotCount ? ", " : "");
    }
    js << "],\n";
    js << "  \"attackLocks\": [";
    for (int i = 0; i < kKitSlotCount; ++i) {
        js << (st.attackLocks[static_cast<std::size_t>(i)] ? "true" : "false")
           << (i + 1 < kKitSlotCount ? ", " : "");
    }
    js << "],\n";
    js << "  \"surfaceRevisions\": [";
    for (int i = 0; i < kKitSlotCount; ++i) {
        js << st.surfaceRevisions[static_cast<std::size_t>(i)]
           << (i + 1 < kKitSlotCount ? ", " : "");
    }
    js << "],\n";
    js << "  \"slotRevisions\": [";
    for (int i = 0; i < kKitSlotCount; ++i) {
        js << st.slotRevisions[static_cast<std::size_t>(i)]
           << (i + 1 < kKitSlotCount ? ", " : "");
    }
    js << "],\n";

    auto writePlan = [&](const rendering::ShotPlan& p) {
        js << "{\"bodyId\": " << core::json::quote(p.bodyId)
           << ", \"planId\": " << core::json::quote(p.planId)
           << ", \"assemblyVersion\": " << core::json::quote(p.assemblyVersion)
           << ", \"roleIndex\": " << p.roleIndex
           << ", \"surfaceRevision\": " << p.surfaceRevision
           << ", \"bodyLocked\": " << (p.bodyLocked ? "true" : "false")
           << ", \"attackLocked\": " << (p.attackLocked ? "true" : "false")
           << ", \"layers\": [";
        bool firstL = true;
        for (const auto& optL : p.layers) {
            if (!optL.has_value()) continue;
            if (!firstL) js << ", ";
            firstL = false;
            js << "{\"layer\": " << static_cast<int>(optL->layer)
               << ", \"candidateId\": " << core::json::quote(optL->candidateId)
               << ", \"componentKind\": "
               << core::json::quote(std::string(analysis::componentKindString(optL->componentKind)))
               << ", \"processingVersion\": " << core::json::quote(optL->processingVersion)
               << ", \"first\": " << optL->first << ", \"end\": " << optL->end
               << ", \"sourceFirst\": " << optL->sourceFirst
               << ", \"sourceEnd\": " << optL->sourceEnd
               << ", \"offset\": " << optL->offset
               << ", \"gainDb\": " << core::json::number(optL->gainDb)
               << ", \"fadeIn\": " << optL->fadeIn
               << ", \"fadeOut\": " << optL->fadeOut << "}";
        }
        js << "]}";
    };

    js << "  \"slotPlans\": [\n";
    for (int i = 0; i < kKitSlotCount; ++i) {
        const auto& optP = st.slotPlans[static_cast<std::size_t>(i)];
        if (!optP.has_value() || optP->bodyId.empty()) {
            js << "    null";
        } else {
            js << "    ";
            writePlan(*optP);
        }
        js << (i + 1 < kKitSlotCount ? ",\n" : "\n");
    }
    js << "  ],\n";
    js << "  \"slotTakes\": [\n";
    for (int i = 0; i < kKitSlotCount; ++i) {
        js << "    [";
        const auto& takes = st.slotTakes[static_cast<std::size_t>(i)];
        for (std::size_t ti = 0; ti < takes.size(); ++ti) {
            const auto& t = takes[ti];
            if (ti > 0) js << ", ";
            js << "{\"id\": " << core::json::quote(t.id)
               << ", \"kind\": " << core::json::quote(std::string(takeKindName(t.kind)))
               << ", \"distance\": "
               << core::json::number(t.distance, std::numeric_limits<double>::max_digits10)
               << ", \"affinity\": "
               << core::json::number(t.affinity, std::numeric_limits<double>::max_digits10)
               << ", \"plan\": ";
            writePlan(t.plan);
            js << "}";
        }
        js << "]" << (i + 1 < kKitSlotCount ? ",\n" : "\n");
    }
    js << "  ],\n";
    if (st.resolvedSequence.has_value()) {
        const auto& seq = *st.resolvedSequence;
        js << "  \"resolvedSequence\": {\"bars\": " << seq.bars
           << ", \"endTick\": " << seq.endTick
           << ", \"sequenceVersion\": " << core::json::quote(seq.sequenceVersion)
           << ", \"basePatternId\": " << core::json::quote(seq.basePatternId)
           << ", \"structureHash\": " << core::json::quote(seq.structureHash)
           << ", \"contentHash\": " << core::json::quote(seq.contentHash)
           << ", \"events\": [";
        for (std::size_t i = 0; i < seq.events.size(); ++i) {
            const auto& e = seq.events[i];
            if (i > 0) js << ", ";
            js << "{\"tick\": " << e.tick << ", \"role\": " << static_cast<int>(e.role)
               << ", \"velocity\": " << core::json::number(e.velocity, std::numeric_limits<double>::max_digits10)
               << ", \"ordinal\": " << e.ordinal << "}";
        }
        js << "]},\n";
    }
    js << "  \"hitChoices\": [\n";
    for (std::size_t i = 0; i < st.hitChoices.size(); ++i) {
        const auto& hc = st.hitChoices[i];
        js << "    {\"anchorFrame\": " << hc.anchorFrame
           << ", \"tick\": " << hc.tick
           << ", \"role\": " << static_cast<int>(hc.role)
           << ", \"roleOrdinal\": " << hc.roleOrdinal
           << ", \"takeId\": " << core::json::quote(hc.takeId)
           << ", \"planId\": " << core::json::quote(hc.planId)
           << ", \"velocity\": "
           << core::json::number(hc.velocity, std::numeric_limits<double>::max_digits10)
           << ", \"toneAmount\": "
           << core::json::number(hc.toneAmount, std::numeric_limits<double>::max_digits10) << "}"
           << (i + 1 < st.hitChoices.size() ? ",\n" : "\n");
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
    if (const auto* al = root.get("attackLocks"); al && al->type == SJson::Array) {
        for (std::size_t i = 0; i < std::min<std::size_t>(kKitSlotCount, al->a.size()); ++i) {
            if (al->a[i].type == SJson::Bool) st.attackLocks[i] = al->a[i].b;
        }
    }
    if (const auto* sr = root.get("surfaceRevisions"); sr && sr->type == SJson::Array) {
        for (std::size_t i = 0; i < std::min<std::size_t>(kKitSlotCount, sr->a.size()); ++i) {
            if (sr->a[i].type == SJson::Number) {
                st.surfaceRevisions[i] = static_cast<std::uint64_t>(std::max<long long>(0LL, std::llround(sr->a[i].n)));
            }
        }
    }
    if (const auto* slr = root.get("slotRevisions"); slr && slr->type == SJson::Array) {
        for (std::size_t i = 0; i < std::min<std::size_t>(kKitSlotCount, slr->a.size()); ++i) {
            if (slr->a[i].type == SJson::Number) {
                st.slotRevisions[i] = static_cast<std::uint64_t>(std::max<long long>(0LL, std::llround(slr->a[i].n)));
            }
        }
    }

    auto parsePlan = [&](const SJson& pj) -> rendering::ShotPlan {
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
        if (const auto* v = pj.get("attackLocked"); v && v->type == SJson::Bool)
            plan.attackLocked = v->b;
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
                if (const auto* v = lj.get("componentKind"); v && v->type == SJson::String)
                    pk.componentKind = analysis::parseComponentKind(v->s);
                if (const auto* v = lj.get("processingVersion"); v && v->type == SJson::String)
                    pk.processingVersion = v->s;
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
        return plan;
    };

    if (const auto* sp = root.get("slotPlans"); sp && sp->type == SJson::Array) {
        for (std::size_t i = 0; i < std::min<std::size_t>(kKitSlotCount, sp->a.size()); ++i) {
            const auto& pj = sp->a[i];
            if (pj.type != SJson::Object) continue;
            auto plan = parsePlan(pj);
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
    // Optional SOUND-P4 field: missing means off-v0 & variety 0.0; unknown throws InputInvalid (SOUND-P4 §5)!
    if (const auto* vv = root.get("variationVersion")) {
        if (vv->type != SJson::String) {
            throw core::EngineError(core::ErrorCode::InputInvalid, "variationVersion must be string");
        }
        (void)rendering::parseVariationVersion(vv->s);
        st.variationVersion = vv->s;
        if (const auto* varV = root.get("variety")) {
            if (varV->type != SJson::Number) {
                throw core::EngineError(core::ErrorCode::InputInvalid, "variety must be number");
            }
            st.variety = rendering::validateVariety(varV->n);
        } else {
            st.variety = (st.variationVersion == rendering::kVariationTakes ||
                          st.variationVersion == rendering::kVariationTakesV2)
                             ? 0.5
                             : 0.0;
        }
    } else {
        st.variationVersion = std::string(rendering::kVariationOff);
        st.variety = 0.0;
    }
    // Optional SOUND-P5 / P5.5 field: missing means off-v0 & imprint 0.0; unknown throws InputInvalid!
    if (const auto* iv = root.get("imprintVersion")) {
        if (iv->type != SJson::String) {
            throw core::EngineError(core::ErrorCode::InputInvalid, "imprintVersion must be string");
        }
        (void)rendering::parseImprintVersion(iv->s);
        st.imprintVersion = iv->s;
        if (const auto* impV = root.get("imprint")) {
            if (impV->type != SJson::Number) {
                throw core::EngineError(core::ErrorCode::InputInvalid, "imprint must be number");
            }
            st.imprint = rendering::validateImprint(impV->n);
        } else {
            st.imprint = (st.imprintVersion == rendering::kImprintV1 ||
                          st.imprintVersion == rendering::kImprintV2)
                             ? 0.35
                             : 0.0;
        }
    } else {
        st.imprintVersion = std::string(rendering::kImprintOff);
        st.imprint = 0.0;
    }
    // Optional SOUND-P5.5 D field: missing means legacy-v0 (preserves existing 8-bar repetition!); unknown throws!
    if (const auto* seqv = root.get("sequenceVersion")) {
        if (seqv->type != SJson::String) {
            throw core::EngineError(core::ErrorCode::InputInvalid, "sequenceVersion must be string");
        }
        (void)rhythm::parseSequenceVersion(seqv->s);
        st.sequenceVersion = seqv->s;
    } else {
        st.sequenceVersion = std::string(rhythm::kSequenceLegacy);
    }
    if (const auto* rsj = root.get("resolvedSequence"); rsj && rsj->type == SJson::Object) {
        rhythm::ResolvedSequence seq;
        if (const auto* v = rsj->get("bars"); v && v->type == SJson::Number)
            seq.bars = static_cast<int>(std::llround(v->n));
        if (const auto* v = rsj->get("endTick"); v && v->type == SJson::Number)
            seq.endTick = static_cast<std::int64_t>(std::llround(v->n));
        if (const auto* v = rsj->get("sequenceVersion"); v && v->type == SJson::String)
            seq.sequenceVersion = v->s;
        if (const auto* v = rsj->get("basePatternId"); v && v->type == SJson::String)
            seq.basePatternId = v->s;
        if (const auto* v = rsj->get("structureHash"); v && v->type == SJson::String)
            seq.structureHash = v->s;
        if (const auto* v = rsj->get("contentHash"); v && v->type == SJson::String)
            seq.contentHash = v->s;
        if (const auto* evs = rsj->get("events"); evs && evs->type == SJson::Array) {
            for (const auto& ej : evs->a) {
                if (ej.type != SJson::Object) continue;
                rhythm::SequenceEvent se;
                if (const auto* v = ej.get("tick"); v && v->type == SJson::Number)
                    se.tick = static_cast<std::int64_t>(std::llround(v->n));
                if (const auto* v = ej.get("role"); v && v->type == SJson::Number)
                    se.role = static_cast<rhythm::SlotRole>(std::clamp(static_cast<int>(std::llround(v->n)), 0, 3));
                if (const auto* v = ej.get("velocity"); v && v->type == SJson::Number)
                    se.velocity = v->n;
                if (const auto* v = ej.get("ordinal"); v && v->type == SJson::Number)
                    se.ordinal = static_cast<std::uint32_t>(std::max<long long>(0LL, std::llround(v->n)));
                seq.events.push_back(se);
            }
        }
        if (seq.endTick > 0 && !seq.events.empty()) {
            st.resolvedSequence = std::move(seq);
        }
    }
    if (const auto* stk = root.get("slotTakes"); stk && stk->type == SJson::Array) {
        for (std::size_t i = 0; i < std::min<std::size_t>(kKitSlotCount, stk->a.size()); ++i) {
            if (stk->a[i].type != SJson::Array) continue;
            for (const auto& tj : stk->a[i].a) {
                if (tj.type != SJson::Object) continue;
                Take t;
                if (const auto* v = tj.get("id"); v && v->type == SJson::String) t.id = v->s;
                if (const auto* v = tj.get("kind"); v && v->type == SJson::String)
                    t.kind = parseTakeKind(v->s);
                if (const auto* v = tj.get("distance"); v && v->type == SJson::Number)
                    t.distance = v->n;
                if (const auto* v = tj.get("affinity"); v && v->type == SJson::Number)
                    t.affinity = v->n;
                if (const auto* pj = tj.get("plan"); pj && pj->type == SJson::Object)
                    t.plan = parsePlan(*pj);
                if (!t.id.empty() && !t.plan.bodyId.empty()) {
                    st.slotTakes[i].push_back(std::move(t));
                }
            }
        }
    }
    if (const auto* hca = root.get("hitChoices"); hca && hca->type == SJson::Array) {
        for (const auto& hj : hca->a) {
            if (hj.type != SJson::Object) continue;
            HitChoice hc;
            if (const auto* v = hj.get("anchorFrame"); v && v->type == SJson::Number)
                hc.anchorFrame = static_cast<core::Frame>(std::llround(v->n));
            if (const auto* v = hj.get("tick"); v && v->type == SJson::Number)
                hc.tick = static_cast<std::int64_t>(std::llround(v->n));
            if (const auto* v = hj.get("role"); v && v->type == SJson::Number) {
                const int r = static_cast<int>(std::llround(v->n));
                if (r >= 0 && r < kKitSlotCount) hc.role = static_cast<rhythm::SlotRole>(r);
            }
            if (const auto* v = hj.get("roleOrdinal"); v && v->type == SJson::Number)
                hc.roleOrdinal = static_cast<std::uint32_t>(std::max<long long>(0LL, std::llround(v->n)));
            if (const auto* v = hj.get("takeId"); v && v->type == SJson::String) hc.takeId = v->s;
            if (const auto* v = hj.get("planId"); v && v->type == SJson::String) hc.planId = v->s;
            if (const auto* v = hj.get("velocity"); v && v->type == SJson::Number) hc.velocity = v->n;
            if (const auto* v = hj.get("toneAmount"); v && v->type == SJson::Number) hc.toneAmount = v->n;
            if (!hc.takeId.empty()) st.hitChoices.push_back(std::move(hc));
        }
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
            drum::Channels onDemandStem;
            const drum::Channels& stemRef =
                (loop.stemsRendered && !loop.stems[static_cast<std::size_t>(s)].empty() &&
                 !loop.stems[static_cast<std::size_t>(s)][0].empty())
                    ? loop.stems[static_cast<std::size_t>(s)]
                    : (onDemandStem = renderSingleStemFromLoop(loop, s));
            const auto w = io::writeWavAtomic(stemDir / fname, stemRef,
                                              loop.sampleRate, opts.format, false);
            io::verifyWavFile(w.finalPath, loop.sampleRate, loop.channels, loop.outputFrames);
            out.stemPaths.push_back(w.finalPath);
        }
    }

    // Track which takeIds were actually used in this loop.
    std::unordered_set<std::string> usedTakeIds;
    for (const auto& hc : loop.hitChoices) {
        usedTakeIds.insert(hc.takeId);
    }
    std::map<std::string, std::string> takeRelPaths;

    if (opts.exportKit) {
        std::vector<rendering::KitExportItem> items;
        for (const auto& sl : loop.kit.slots) {
            if (!sl.filled || !sl.shot) continue;
            items.push_back({sl.candidateId, sl.shot->attack, sl.shot->impactFrame,
                             sl.shot->leadFrames, sl.shot->pcm, sl.shot->sampleRate, sl.plan,
                             sl.shot->imprintReport});
        }
        if (!items.empty()) {
            const auto kRes = rendering::exportKit(finalDir / "kit", items, opts.format,
                                                   loop.kit.sourceFingerprint, macros, false);
            for (const auto& f : kRes.files) out.kitWavPaths.push_back(f.finalPath);
        } else {
            out.omittedReasons.push_back("kit: no filled active slots");
        }

        // SOUND-P4 §5: Export used non-primary variant shots to variants/<role>_02.wav (pre-velocity P3 PCM), deduplicated.
        bool wroteAnyVariant = false;
        const auto varDir = finalDir / "variants";
        std::unordered_set<std::string> exportedIds;
        for (const auto& sl : loop.kit.slots) {
            for (std::size_t ti = 1; ti < sl.takes.size(); ++ti) {
                const auto& t = sl.takes[ti];
                if (!usedTakeIds.contains(t.id) || exportedIds.contains(t.id)) continue;
                if (!t.shot || t.shot->pcm.empty() || t.shot->pcm[0].empty()) continue;
                if (!wroteAnyVariant) {
                    std::filesystem::create_directories(varDir);
                    wroteAnyVariant = true;
                }
                const std::string fname = sanitizeWindowsFileName(t.id) + ".wav";
                const auto w = io::writeWavAtomic(varDir / fname, t.shot->pcm, t.shot->sampleRate,
                                                  opts.format, false);
                io::verifyWavFile(w.finalPath, t.shot->sampleRate, static_cast<int>(t.shot->pcm.size()),
                                  static_cast<core::Frame>(t.shot->pcm[0].size()));
                out.variantWavPaths.push_back(w.finalPath);
                takeRelPaths[t.id] = "variants/" + fname;
                exportedIds.insert(t.id);
            }
        }
    }

    if (opts.exportMidi) {
        const auto midiPath = finalDir / "pattern.mid";
        if (loop.sequence.endTick > 0 && !loop.sequence.events.empty()) {
            rhythm::exportMidiFile(midiPath, loop.sequence, loop.bpmMilli);
        } else {
            rhythm::exportMidiFile(midiPath, loop.pattern, loop.bpmMilli, loop.bars);
        }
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
        js << "  \"sequenceVersion\": " << core::json::quote(loop.sequence.sequenceVersion) << ",\n";
        js << "  \"sequenceStructureHash\": " << core::json::quote(loop.sequence.structureHash) << ",\n";
        js << "  \"sequenceContentHash\": " << core::json::quote(loop.sequence.contentHash) << ",\n";
        js << "  \"sequenceEndTick\": " << loop.sequence.endTick << ",\n";
        js << "  \"sections\": [";
        for (std::size_t si = 0; si < loop.sequence.sections.size(); ++si) {
            const auto& sec = loop.sequence.sections[si];
            if (si > 0) js << ", ";
            js << "{\"label\": " << core::json::quote(sec.label)
               << ", \"startBar\": " << sec.startBar
               << ", \"bars\": " << sec.bars
               << ", \"structureHash\": " << core::json::quote(sec.structureHash)
               << ", \"distanceFromA\": " << core::json::number(sec.distanceFromA)
               << ", \"donorPatternId\": " << core::json::quote(sec.donorPatternId)
               << ", \"note\": " << core::json::quote(sec.note) << "}";
        }
        js << "],\n";
        js << "  \"catalogVersion\": " << core::json::quote(loop.catalogVersion) << ",\n";
        js << "  \"kitFingerprint\": " << core::json::quote(loop.kit.kitFingerprint) << ",\n";
        js << "  \"variationVersion\": " << core::json::quote(loop.variationVersion) << ",\n";
        js << "  \"variety\": " << core::json::number(loop.variety) << ",\n";
        js << "  \"imprintVersion\": " << core::json::quote(loop.imprintVersion) << ",\n";
        js << "  \"imprint\": " << core::json::number(loop.imprint) << ",\n";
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
               << ", \"slotRevision\": " << sl.slotRevision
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
            js << "], \"takes\": [";
            for (std::size_t ti = 0; ti < sl.takes.size(); ++ti) {
                const auto& t = sl.takes[ti];
                if (ti > 0) js << ", ";
                const auto rpIt = takeRelPaths.find(t.id);
                const std::string relPath = (rpIt != takeRelPaths.end()) ? rpIt->second : "";
                js << "{\"takeId\": " << core::json::quote(t.id)
                   << ", \"kind\": " << core::json::quote(std::string(takeKindName(t.kind)))
                   << ", \"used\": " << (usedTakeIds.contains(t.id) ? "true" : "false")
                   << ", \"relativePath\": " << core::json::quote(relPath)
                   << ", \"bodyId\": " << core::json::quote(t.plan.bodyId)
                   << ", \"planId\": " << core::json::quote(t.plan.planId)
                   << ", \"distance\": " << core::json::number(t.distance)
                   << ", \"layers\": [";
                bool fl = true;
                for (const auto& optL : t.plan.layers) {
                    if (!optL.has_value()) continue;
                    if (!fl) js << ", ";
                    fl = false;
                    js << "{\"layer\": " << core::json::quote(std::string(rendering::layerName(optL->layer)))
                       << ", \"candidateId\": " << core::json::quote(optL->candidateId)
                       << ", \"first\": " << optL->first << ", \"end\": " << optL->end << "}";
                }
                js << "], \"imprint\": ";
                if (t.shot) {
                    const auto& ir = t.shot->imprintReport;
                    js << "{\"version\": " << core::json::quote(ir.imprintVersion)
                       << ", \"amount\": " << core::json::number(ir.amount)
                       << ", \"fingerprint\": " << core::json::quote(ir.imprintFingerprint)
                       << ", \"envelopeDonor\": ";
                    if (ir.envelopeDonor.has_value()) {
                        js << "{\"candidateId\": " << core::json::quote(ir.envelopeDonor->candidateId)
                           << ", \"first\": " << ir.envelopeDonor->first
                           << ", \"end\": " << ir.envelopeDonor->end << "}";
                    } else {
                        js << "null";
                    }
                    js << ", \"fillDonor\": ";
                    if (ir.fillDonor.has_value()) {
                        js << "{\"candidateId\": " << core::json::quote(ir.fillDonor->candidateId)
                           << ", \"first\": " << ir.fillDonor->first
                           << ", \"end\": " << ir.fillDonor->end << "}";
                    } else {
                        js << "null";
                    }
                    js << ", \"lowDonor\": ";
                    if (ir.lowDonor.has_value()) {
                        js << "{\"candidateId\": " << core::json::quote(ir.lowDonor->candidateId)
                           << ", \"first\": " << ir.lowDonor->first
                           << ", \"end\": " << ir.lowDonor->end << "}";
                    } else {
                        js << "null";
                    }
                    js << ", \"lowBefore\": " << core::json::number(ir.lowBefore)
                       << ", \"lowAfter\": " << core::json::number(ir.lowAfter)
                       << ", \"lowFillApplied\": " << (ir.lowFillApplied ? "true" : "false")
                       << ", \"lowOmittedReason\": " << core::json::quote(ir.lowOmittedReason)
                       << ", \"commonCandidateIds\": [";
                    for (std::size_t ci = 0; ci < ir.commonCandidateIds.size(); ++ci) {
                        js << (ci ? ", " : "") << core::json::quote(ir.commonCandidateIds[ci]);
                    }
                    js << "], \"filledErbBands\": [";
                    for (std::size_t bi = 0; bi < ir.filledErbBands.size(); ++bi) {
                        js << (bi ? ", " : "") << ir.filledErbBands[bi];
                    }
                    js << "], \"deficitBefore\": " << core::json::number(ir.deficitBefore)
                       << ", \"deficitAfter\": " << core::json::number(ir.deficitAfter)
                       << ", \"omittedReason\": " << core::json::quote(ir.omittedReason) << "}";
                } else {
                    js << "null";
                }
                js << "}";
            }
            js << "]}" << (s + 1 < kKitSlotCount ? "," : "") << "\n";
        }
        js << "  ],\n";
        js << "  \"hitChoices\": [\n";
        for (std::size_t i = 0; i < loop.hitChoices.size(); ++i) {
            const auto& hc = loop.hitChoices[i];
            js << "    {\"anchorFrame\": " << hc.anchorFrame
               << ", \"tick\": " << hc.tick
               << ", \"role\": " << core::json::quote(rhythm::slotRoleName(hc.role))
               << ", \"roleOrdinal\": " << hc.roleOrdinal
               << ", \"takeId\": " << core::json::quote(hc.takeId)
               << ", \"planId\": " << core::json::quote(hc.planId)
               << ", \"velocity\": " << core::json::number(hc.velocity)
               << ", \"toneAmount\": " << core::json::number(hc.toneAmount) << "}"
               << (i + 1 < loop.hitChoices.size() ? "," : "") << "\n";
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
