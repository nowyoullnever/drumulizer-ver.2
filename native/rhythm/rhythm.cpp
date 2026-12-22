#include "rhythm.hpp"
#include "sha256.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>
#include <unordered_set>

namespace d2::rhythm {
namespace {

// Self-contained minimal strict JSON DOM parser (no external dependencies).
struct JsonVal {
    enum Type { Null, Bool, Number, String, Array, Object };
    Type type = Null;
    bool b = false;
    double n = 0.0;
    std::string s;
    std::vector<JsonVal> a;
    std::map<std::string, JsonVal> o;

    const JsonVal* get(const std::string& k) const {
        if (type != Object) return nullptr;
        auto it = o.find(k);
        return (it == o.end()) ? nullptr : &it->second;
    }
};

class JsonParser {
public:
    explicit JsonParser(const std::string& src) : s_(src) {}

    JsonVal parse() {
        skipWs();
        JsonVal v = parseValue();
        skipWs();
        if (pos_ != s_.size()) throw core::EngineError(core::ErrorCode::CatalogInvalid, "Trailing JSON tokens");
        return v;
    }

private:
    void skipWs() {
        while (pos_ < s_.size()) {
            const char c = s_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') ++pos_;
            else break;
        }
    }

    char peek() const {
        if (pos_ >= s_.size()) throw core::EngineError(core::ErrorCode::CatalogInvalid, "Unexpected EOF in JSON");
        return s_[pos_];
    }

    JsonVal parseValue() {
        skipWs();
        const char c = peek();
        if (c == '{') return parseObject();
        if (c == '[') return parseArray();
        if (c == '"') {
            JsonVal v;
            v.type = JsonVal::String;
            v.s = parseString();
            return v;
        }
        if (c == 't') return parseLiteral("true", true);
        if (c == 'f') return parseLiteral("false", false);
        if (c == 'n') {
            if (s_.compare(pos_, 4, "null") != 0)
                throw core::EngineError(core::ErrorCode::CatalogInvalid, "Invalid JSON literal");
            pos_ += 4;
            return {};
        }
        if (c == '-' || (c >= '0' && c <= '9')) return parseNumber();
        throw core::EngineError(core::ErrorCode::CatalogInvalid, "Invalid JSON value");
    }

    JsonVal parseLiteral(const char* lit, bool val) {
        const std::size_t len = std::char_traits<char>::length(lit);
        if (s_.compare(pos_, len, lit) != 0)
            throw core::EngineError(core::ErrorCode::CatalogInvalid, "Invalid JSON bool");
        pos_ += len;
        JsonVal v;
        v.type = JsonVal::Bool;
        v.b = val;
        return v;
    }

    std::string parseString() {
        if (peek() != '"') throw core::EngineError(core::ErrorCode::CatalogInvalid, "Expected '\"'");
        ++pos_;
        std::string out;
        while (pos_ < s_.size()) {
            const char c = s_[pos_++];
            if (c == '"') return out;
            if (c == '\\') {
                if (pos_ >= s_.size()) throw core::EngineError(core::ErrorCode::CatalogInvalid, "Bad escape");
                const char e = s_[pos_++];
                switch (e) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    if (pos_ + 4 > s_.size()) throw core::EngineError(core::ErrorCode::CatalogInvalid, "Bad \\u");
                    unsigned int cp = 0;
                    for (int i = 0; i < 4; ++i) {
                        const char h = s_[pos_++];
                        cp <<= 4;
                        if (h >= '0' && h <= '9') cp |= static_cast<unsigned int>(h - '0');
                        else if (h >= 'a' && h <= 'f') cp |= static_cast<unsigned int>(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') cp |= static_cast<unsigned int>(h - 'A' + 10);
                        else throw core::EngineError(core::ErrorCode::CatalogInvalid, "Bad hex in \\u");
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
                    break;
                }
                default: throw core::EngineError(core::ErrorCode::CatalogInvalid, "Unsupported escape");
                }
            } else {
                out.push_back(c);
            }
        }
        throw core::EngineError(core::ErrorCode::CatalogInvalid, "Unterminated JSON string");
    }

    JsonVal parseNumber() {
        const std::size_t start = pos_;
        if (s_[pos_] == '-') ++pos_;
        while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        if (pos_ < s_.size() && s_[pos_] == '.') {
            ++pos_;
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        const std::string tok = s_.substr(start, pos_ - start);
        char* endPtr = nullptr;
        const double val = std::strtod(tok.c_str(), &endPtr);
        if (endPtr != tok.c_str() + tok.size() || !std::isfinite(val)) {
            throw core::EngineError(core::ErrorCode::CatalogInvalid, "Invalid JSON number");
        }
        JsonVal v;
        v.type = JsonVal::Number;
        v.n = val;
        return v;
    }

    JsonVal parseArray() {
        ++pos_; // '['
        JsonVal v;
        v.type = JsonVal::Array;
        skipWs();
        if (peek() == ']') {
            ++pos_;
            return v;
        }
        while (true) {
            v.a.push_back(parseValue());
            skipWs();
            const char c = peek();
            if (c == ']') {
                ++pos_;
                return v;
            }
            if (c != ',') throw core::EngineError(core::ErrorCode::CatalogInvalid, "Expected ',' in array");
            ++pos_;
        }
    }

    JsonVal parseObject() {
        ++pos_; // '{'
        JsonVal v;
        v.type = JsonVal::Object;
        skipWs();
        if (peek() == '}') {
            ++pos_;
            return v;
        }
        while (true) {
            skipWs();
            std::string key = parseString();
            skipWs();
            if (peek() != ':') throw core::EngineError(core::ErrorCode::CatalogInvalid, "Expected ':' in object");
            ++pos_;
            v.o[std::move(key)] = parseValue();
            skipWs();
            const char c = peek();
            if (c == '}') {
                ++pos_;
                return v;
            }
            if (c != ',') throw core::EngineError(core::ErrorCode::CatalogInvalid, "Expected ',' in object");
            ++pos_;
        }
    }

    const std::string& s_;
    std::size_t pos_ = 0;
};

SlotRole parseRole(const std::string& r) {
    if (r == "kick") return SlotRole::Kick;
    if (r == "snare") return SlotRole::Snare;
    if (r == "hat") return SlotRole::Hat;
    if (r == "texture") return SlotRole::Texture;
    throw core::EngineError(core::ErrorCode::CatalogInvalid, "Unknown rhythm slot role: " + r);
}

RhythmPattern parsePatternObject(const JsonVal& obj) {
    if (obj.type != JsonVal::Object) {
        throw core::EngineError(core::ErrorCode::CatalogInvalid, "Pattern entry must be an object");
    }
    auto reqStr = [&](const char* k) -> std::string {
        const auto* v = obj.get(k);
        if (!v || v->type != JsonVal::String || v->s.empty())
            throw core::EngineError(core::ErrorCode::CatalogInvalid, std::string("Missing string field: ") + k);
        return v->s;
    };

    RhythmPattern p;
    p.id = reqStr("id");
    p.version = reqStr("version");
    p.name = obj.get("name") && obj.get("name")->type == JsonVal::String ? obj.get("name")->s : p.id;
    p.sourceTitle = obj.get("sourceTitle") && obj.get("sourceTitle")->type == JsonVal::String
                        ? obj.get("sourceTitle")->s
                        : "user-provided";
    p.sourceEdition = obj.get("sourceEdition") && obj.get("sourceEdition")->type == JsonVal::String
                          ? obj.get("sourceEdition")->s
                          : "";
    p.sourcePage = obj.get("sourcePage") && obj.get("sourcePage")->type == JsonVal::String
                       ? obj.get("sourcePage")->s
                       : "";
    p.conversionNote = obj.get("conversionNote") && obj.get("conversionNote")->type == JsonVal::String
                           ? obj.get("conversionNote")->s
                           : "";
    if (const auto* appr = obj.get("distributionApproved"); appr && appr->type == JsonVal::Bool) {
        p.distributionApproved = appr->b;
    }
    if (const auto* ts = obj.get("timeSigNum"); ts && ts->type == JsonVal::Number) {
        p.timeSigNum = static_cast<int>(std::llround(ts->n));
    }
    if (const auto* td = obj.get("timeSigDen"); td && td->type == JsonVal::Number) {
        p.timeSigDen = static_cast<int>(std::llround(td->n));
    }
    if (p.timeSigNum != 4 || p.timeSigDen != 4) {
        throw core::EngineError(core::ErrorCode::CatalogInvalid, "Only 4/4 time signature supported in v2.0");
    }

    const auto* sb = obj.get("supportedBars");
    if (!sb || sb->type != JsonVal::Array || sb->a.empty()) {
        throw core::EngineError(core::ErrorCode::CatalogInvalid, "Pattern missing supportedBars");
    }
    for (const auto& x : sb->a) {
        if (x.type != JsonVal::Number) continue;
        const int b = static_cast<int>(std::llround(x.n));
        if (b == 1 || b == 2 || b == 4 || b == 8 || b == 16) p.supportedBars.push_back(b);
    }
    if (p.supportedBars.empty()) {
        throw core::EngineError(core::ErrorCode::CatalogInvalid, "Pattern has no valid supportedBars");
    }

    const auto* evs = obj.get("events");
    if (!evs || evs->type != JsonVal::Array || evs->a.empty()) {
        throw core::EngineError(core::ErrorCode::CatalogInvalid, "Pattern has no events");
    }
    for (const auto& e : evs->a) {
        if (e.type != JsonVal::Object) {
            throw core::EngineError(core::ErrorCode::CatalogInvalid, "Event must be an object");
        }
        const auto* eb = e.get("bar");
        const auto* ebt = e.get("beat");
        const auto* er = e.get("role");
        const auto* ev = e.get("vel");
        if (!eb || eb->type != JsonVal::Number || !ebt || ebt->type != JsonVal::Number || !er ||
            er->type != JsonVal::String || !ev || ev->type != JsonVal::Number) {
            throw core::EngineError(core::ErrorCode::CatalogInvalid, "Malformed rhythm event");
        }
        RhythmEvent re;
        re.bar = static_cast<int>(std::llround(eb->n));
        re.beat = ebt->n;
        re.role = parseRole(er->s);
        re.velocity = std::clamp(ev->n, 0.0, 1.0);
        if (re.bar < 0 || re.bar >= 16 || !std::isfinite(re.beat) || re.beat < 0.0 ||
            re.beat >= static_cast<double>(p.timeSigNum)) {
            throw core::EngineError(core::ErrorCode::CatalogInvalid, "Rhythm event out of bar bounds");
        }
        p.events.push_back(re);
    }
    p.timingHash = computeTimingHash(p);
    return p;
}

std::uint64_t splitmix64(std::uint64_t x) noexcept {
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

void writeBe32(std::vector<std::uint8_t>& buf, std::uint32_t v) {
    buf.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFF));
    buf.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFF));
    buf.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
    buf.push_back(static_cast<std::uint8_t>(v & 0xFF));
}

void writeBe16(std::vector<std::uint8_t>& buf, std::uint16_t v) {
    buf.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
    buf.push_back(static_cast<std::uint8_t>(v & 0xFF));
}

void writeVlq(std::vector<std::uint8_t>& buf, std::uint32_t value) {
    std::uint8_t bytes[5];
    int n = 0;
    bytes[n++] = static_cast<std::uint8_t>(value & 0x7F);
    value >>= 7;
    while (value > 0) {
        bytes[n++] = static_cast<std::uint8_t>((value & 0x7F) | 0x80);
        value >>= 7;
    }
    for (int i = n - 1; i >= 0; --i) buf.push_back(bytes[i]);
}

} // namespace

core::Frame calculateLoopFrames(int sampleRate, int bpmMilli, int bars) {
    if ((sampleRate != 44100 && sampleRate != 48000) || bpmMilli < 60000 || bpmMilli > 240000 ||
        (bars != 1 && bars != 2 && bars != 4 && bars != 8 && bars != 16)) {
        throw core::EngineError(core::ErrorCode::TimingInvalid,
                                "Invalid timing: rate 44.1/48kHz, BPM 60..240, bars 1/2/4/8/16");
    }
    const core::Frame numerator = static_cast<core::Frame>(sampleRate) * 60000 * 4 * bars;
    return (numerator + bpmMilli / 2) / bpmMilli;
}

core::Frame scaledTargetDuration(core::Frame targetFrames, int inputHz, int outputHz) {
    auto supported = [](int r) { return r == 44100 || r == 48000; };
    if (!supported(inputHz) || !supported(outputHz) || targetFrames < inputHz / 10 ||
        targetFrames > static_cast<core::Frame>(inputHz) * 180) {
        throw core::EngineError(core::ErrorCode::TimingInvalid, "Target duration out of bounds");
    }
    return (targetFrames * outputHz + inputHz / 2) / inputHz;
}

core::Frame wrapDestinationFrame(core::Frame anchor, core::Frame offset, core::Frame lead,
                                 core::Frame loopFrames) {
    // SOUND-P5.5 D4: allow up to 64s @ 48 kHz (60 BPM, 16 bars = 3,072,000 frames).
    if (loopFrames < 1 || loopFrames > 48000LL * 64 || anchor < 0 || anchor >= loopFrames ||
        offset < 0 || offset > 96000 || lead < 0 || lead > 96000) {
        throw core::EngineError(core::ErrorCode::TimingInvalid, "Frame destination out of range");
    }
    const core::Frame r = (anchor + offset - lead) % loopFrames;
    return (r < 0) ? (r + loopFrames) : r;
}

core::Frame anchorForTick(std::int64_t tick, core::Frame frames, std::int64_t endTick) {
    if (frames <= 0 || endTick <= 0 || tick < 0 || tick >= endTick) {
        throw core::EngineError(core::ErrorCode::TimingInvalid, "Invalid tick or loop frame count");
    }
    return std::min<core::Frame>(frames - 1, (tick * frames + endTick / 2) / endTick);
}

double sectionStructureDistance(std::span<const SequenceEvent> a, std::int64_t aStartTick,
                                std::span<const SequenceEvent> b, std::int64_t bStartTick) {
    std::set<std::pair<std::int64_t, int>> sa, sb;
    for (const auto& e : a) {
        if (e.velocity <= 1e-6) continue;
        sa.insert({e.tick - aStartTick, static_cast<int>(e.role)});
    }
    for (const auto& e : b) {
        if (e.velocity <= 1e-6) continue;
        sb.insert({e.tick - bStartTick, static_cast<int>(e.role)});
    }
    if (sa.empty() && sb.empty()) return 0.0;
    std::size_t inter = 0;
    for (const auto& k : sa) {
        if (sb.contains(k)) ++inter;
    }
    const std::size_t uni = sa.size() + sb.size() - inter;
    return (uni > 0) ? (1.0 - static_cast<double>(inter) / static_cast<double>(uni)) : 0.0;
}

std::string computeSequenceStructureHash(std::span<const SequenceEvent> events, int bars,
                                         std::int64_t endTick) {
    std::set<std::pair<std::int64_t, int>> uniq;
    for (const auto& e : events) {
        if (e.velocity <= 1e-6) continue;
        uniq.insert({e.tick, static_cast<int>(e.role)});
    }
    std::ostringstream os;
    os << "struct|" << bars << "|" << endTick;
    for (const auto& [t, r] : uniq) {
        os << "|" << t << ":" << r;
    }
    return "seq-" + core::Sha256::hashString(os.str()).substr(0, 16);
}

std::string computeSequenceContentHash(const ResolvedSequence& seq) {
    std::ostringstream os;
    os << "content|" << seq.sequenceVersion << "|" << seq.basePatternId << "|" << seq.bars << "|"
       << seq.endTick;
    for (const auto& e : seq.events) {
        os << "|" << e.tick << ":" << static_cast<int>(e.role) << ":"
           << static_cast<std::int64_t>(std::llround(e.velocity * 1000.0)) << ":" << e.ordinal;
    }
    return "seqc-" + core::Sha256::hashString(os.str()).substr(0, 16);
}

std::string computeTimingHash(const RhythmPattern& pattern) {
    std::vector<RhythmEvent> sorted = pattern.events;
    std::sort(sorted.begin(), sorted.end(), [](const RhythmEvent& a, const RhythmEvent& b) {
        if (a.bar != b.bar) return a.bar < b.bar;
        if (a.beat != b.beat) return a.beat < b.beat;
        if (a.role != b.role) return static_cast<int>(a.role) < static_cast<int>(b.role);
        return a.velocity < b.velocity;
    });
    std::ostringstream os;
    os << pattern.timeSigNum << "/" << pattern.timeSigDen << "|";
    for (const auto& e : sorted) {
        const long long beatMilli = std::llround(e.beat * 10000.0);
        const long long velMilli = std::llround(e.velocity * 1000.0);
        os << e.bar << ":" << beatMilli << ":" << static_cast<int>(e.role) << ":" << velMilli << ";";
    }
    return core::Sha256::hashString(os.str());
}

std::vector<PlacedBeatEvent> expandPatternEvents(const RhythmPattern& pattern, int sampleRate,
                                                 int bpmMilli, int bars) {
    const core::Frame totalFrames = calculateLoopFrames(sampleRate, bpmMilli, bars);
    int phraseBars = 1;
    for (const auto& e : pattern.events) phraseBars = std::max(phraseBars, e.bar + 1);
    const double totalBeats = static_cast<double>(bars * pattern.timeSigNum);

    std::vector<PlacedBeatEvent> out;
    for (int tileBar = 0; tileBar < bars; tileBar += phraseBars) {
        for (const auto& e : pattern.events) {
            const int absBar = tileBar + e.bar;
            if (absBar >= bars) continue;
            const double absBeat = static_cast<double>(absBar * pattern.timeSigNum) + e.beat;
            if (absBeat < 0.0 || absBeat >= totalBeats) continue;
            const long double frac = static_cast<long double>(absBeat) /
                                     static_cast<long double>(totalBeats);
            const core::Frame anchor =
                std::clamp<core::Frame>(static_cast<core::Frame>(std::llround(frac * totalFrames)),
                                        0, totalFrames - 1);
            out.push_back({anchor, e.role, e.velocity, absBar, e.beat});
        }
    }
    std::sort(out.begin(), out.end(), [](const PlacedBeatEvent& a, const PlacedBeatEvent& b) {
        if (a.anchorFrame != b.anchorFrame) return a.anchorFrame < b.anchorFrame;
        return static_cast<int>(a.role) < static_cast<int>(b.role);
    });
    return out;
}

RhythmCatalog RhythmCatalog::loadFromJson(const std::string& jsonText) {
    JsonParser parser(jsonText);
    const JsonVal root = parser.parse();
    if (root.type != JsonVal::Object) {
        throw core::EngineError(core::ErrorCode::CatalogInvalid, "Rhythm catalog root must be object");
    }
    const auto* ver = root.get("catalogVersion");
    if (!ver || ver->type != JsonVal::String || ver->s.empty()) {
        throw core::EngineError(core::ErrorCode::CatalogInvalid, "Rhythm catalog missing catalogVersion");
    }
    const auto* arr = root.get("patterns");
    if (!arr || arr->type != JsonVal::Array || arr->a.empty()) {
        throw core::EngineError(core::ErrorCode::CatalogInvalid, "Rhythm catalog has no patterns");
    }

    RhythmCatalog cat;
    cat.catalogVersion_ = ver->s;
    std::unordered_set<std::string> seenHashes;
    std::unordered_set<std::string> seenIds;
    for (const auto& item : arr->a) {
        auto p = parsePatternObject(item);
        // Deduplicate identical timing tables regardless of name/id (CAT-04).
        if (seenHashes.contains(p.timingHash)) continue;
        if (seenIds.contains(p.id)) continue;
        seenHashes.insert(p.timingHash);
        seenIds.insert(p.id);
        cat.patterns_.push_back(std::move(p));
    }
    if (cat.patterns_.empty()) {
        throw core::EngineError(core::ErrorCode::CatalogInvalid, "No unique valid patterns in catalog");
    }
    cat.recomputeFingerprint();
    return cat;
}

void RhythmCatalog::recomputeFingerprint() {
    std::vector<const RhythmPattern*> sorted;
    sorted.reserve(patterns_.size());
    for (const auto& p : patterns_) sorted.push_back(&p);
    std::sort(sorted.begin(), sorted.end(),
              [](const RhythmPattern* a, const RhythmPattern* b) { return a->id < b->id; });
    std::ostringstream os;
    os << catalogVersion_;
    for (const auto* p : sorted) {
        os << "|" << p->id << ":" << p->timingHash;
    }
    catalogFingerprint_ = "bank-" + core::Sha256::hashString(os.str()).substr(0, 16);
}

RhythmCatalog RhythmCatalog::loadFromFile(const std::filesystem::path& path) {
    if (path.empty() || !std::filesystem::exists(path)) {
        throw core::EngineError(core::ErrorCode::CatalogMissing, "Rhythm bank file not found");
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw core::EngineError(core::ErrorCode::CatalogMissing, "Cannot open rhythm bank file");
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    return loadFromJson(ss.str());
}

std::filesystem::path RhythmCatalog::findDefaultBankPath(const std::filesystem::path& exeDir) {
    std::vector<std::filesystem::path> probes;
    if (!exeDir.empty()) {
        probes.push_back(exeDir / "resources" / "rhythm_bank.json");
        probes.push_back(exeDir / ".." / "resources" / "rhythm_bank.json");
        probes.push_back(exeDir / ".." / ".." / "resources" / "rhythm_bank.json");
    }
    probes.push_back(std::filesystem::current_path() / "resources" / "rhythm_bank.json");
    for (const auto& p : probes) {
        std::error_code ec;
        if (std::filesystem::exists(p, ec) && !ec) return p;
    }
    return {};
}

void RhythmCatalog::addUserPatternFromFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw core::EngineError(core::ErrorCode::InputInvalid, "Cannot open custom rhythm file");
    std::ostringstream ss;
    ss << in.rdbuf();
    const std::string text = ss.str();
    JsonParser parser(text);
    const JsonVal root = parser.parse();
    auto pat = parsePatternObject(root);
    pat.isBuiltIn = false;
    for (const auto& existing : patterns_) {
        if (existing.timingHash == pat.timingHash) return; // dedup silently
        if (existing.id == pat.id) {
            throw core::EngineError(core::ErrorCode::InputInvalid, "Duplicate rhythm pattern id");
        }
    }
    patterns_.push_back(std::move(pat));
    recomputeFingerprint();
}

std::vector<const RhythmPattern*> RhythmCatalog::candidatesForBars(int bars) const {
    std::vector<const RhythmPattern*> out;
    for (const auto& p : patterns_) {
        if (std::find(p.supportedBars.begin(), p.supportedBars.end(), bars) !=
            p.supportedBars.end()) {
            out.push_back(&p);
        }
    }
    // Canonical order independent of file enumeration / insertion order.
    std::sort(out.begin(), out.end(),
              [](const RhythmPattern* a, const RhythmPattern* b) { return a->id < b->id; });
    return out;
}

const RhythmPattern* RhythmCatalog::findById(const std::string& id) const {
    for (const auto& p : patterns_) {
        if (p.id == id) return &p;
    }
    return nullptr;
}

const RhythmPattern& RhythmCatalog::selectDeterministic(std::uint64_t seed, std::uint64_t revision,
                                                        int bars,
                                                        const std::string& excludeTimingHash) const {
    auto pool = candidatesForBars(bars);
    if (pool.empty()) {
        throw core::EngineError(core::ErrorCode::CatalogInvalid, "No rhythm patterns for requested bar count");
    }
    std::vector<const RhythmPattern*> eligible;
    eligible.reserve(pool.size());
    for (const auto* p : pool) {
        if (excludeTimingHash.empty() || p->timingHash != excludeTimingHash) {
            eligible.push_back(p);
        }
    }
    if (eligible.empty()) {
        // Only 1 unique timing pattern exists; caller decides whether to report NO_ALTERNATIVE.
        return *pool.front();
    }
    const std::uint64_t h = splitmix64(seed ^ splitmix64(revision + static_cast<std::uint64_t>(bars) * 131ULL));
    return *eligible[static_cast<std::size_t>(h % eligible.size())];
}

namespace {

std::int64_t minGapForRole(SlotRole r) noexcept {
    switch (r) {
    case SlotRole::Kick: return 120;
    case SlotRole::Snare: return 60;
    case SlotRole::Hat: return 40;
    case SlotRole::Texture: return 40;
    }
    return 40;
}

std::uint64_t fnvHashString(std::string_view s) noexcept {
    std::uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    return h;
}

// Convert pattern events into tiled ticks in [0, bars * kTicksPerBar).
std::vector<SequenceEvent> tilePatternToTicks(const RhythmPattern& pat, int bars) {
    const std::int64_t endTick = static_cast<std::int64_t>(bars) * kTicksPerBar;
    int phraseBars = 1;
    for (const auto& e : pat.events) phraseBars = std::max(phraseBars, e.bar + 1);

    std::map<std::pair<std::int64_t, int>, double> merged;
    for (int tileBar = 0; tileBar < bars; tileBar += phraseBars) {
        for (const auto& e : pat.events) {
            const int absBar = tileBar + e.bar;
            if (absBar >= bars) continue;
            const std::int64_t tick = static_cast<std::int64_t>(
                std::llround((static_cast<double>(absBar * pat.timeSigNum) + e.beat) *
                             static_cast<double>(kTicksPerQuarter)));
            if (tick < 0 || tick >= endTick || e.velocity <= 1e-6) continue;
            auto key = std::make_pair(tick, static_cast<int>(e.role));
            auto it = merged.find(key);
            if (it == merged.end() || e.velocity > it->second) {
                merged[key] = e.velocity;
            }
        }
    }
    std::vector<SequenceEvent> out;
    out.reserve(merged.size());
    for (const auto& [kr, vel] : merged) {
        out.push_back({kr.first, static_cast<SlotRole>(kr.second), vel, 0});
    }
    return out;
}

void finalizeOrdinals(std::vector<SequenceEvent>& evs, std::int64_t endTick) {
    // Merge identical (tick, role) keeping max velocity, drop muted/out-of-range
    std::map<std::pair<std::int64_t, int>, double> merged;
    for (const auto& e : evs) {
        if (e.tick < 0 || e.tick >= endTick || e.velocity <= 1e-6) continue;
        auto key = std::make_pair(e.tick, static_cast<int>(e.role));
        auto it = merged.find(key);
        if (it == merged.end() || e.velocity > it->second) merged[key] = std::clamp(e.velocity, 0.05, 1.0);
    }
    evs.clear();
    evs.reserve(merged.size());
    std::array<std::uint32_t, 4> ord{};
    for (const auto& [kr, vel] : merged) {
        const auto r = static_cast<SlotRole>(kr.second);
        evs.push_back({kr.first, r, vel, ord[static_cast<std::size_t>(kr.second)]++});
    }
}

using HitKey = std::pair<std::int64_t, int>; // (relTick, role)

// Identify protected main hits in 4-bar Section A: bar-1st Kick + strongest Snare per bar
// (or strongest original hit if neither exists in that bar).
std::set<HitKey> findProtectedHitsA(const std::vector<SequenceEvent>& secA) {
    std::set<HitKey> prot;
    for (int bar = 0; bar < 4; ++bar) {
        const std::int64_t b0 = bar * kTicksPerBar;
        const std::int64_t b1 = b0 + kTicksPerBar;
        const SequenceEvent* firstKick = nullptr;
        const SequenceEvent* bestSnare = nullptr;
        const SequenceEvent* strongestAny = nullptr;
        for (const auto& e : secA) {
            if (e.tick < b0 || e.tick >= b1) continue;
            if (!strongestAny || e.velocity > strongestAny->velocity) strongestAny = &e;
            if (e.role == SlotRole::Kick && (!firstKick || e.tick < firstKick->tick)) firstKick = &e;
            if (e.role == SlotRole::Snare && (!bestSnare || e.velocity > bestSnare->velocity)) bestSnare = &e;
        }
        if (firstKick) prot.insert({firstKick->tick, static_cast<int>(firstKick->role)});
        if (bestSnare) prot.insert({bestSnare->tick, static_cast<int>(bestSnare->role)});
        if (!firstKick && !bestSnare && strongestAny) {
            prot.insert({strongestAny->tick, static_cast<int>(strongestAny->role)});
        }
    }
    return prot;
}

std::int64_t circularDist(std::int64_t a, std::int64_t b, std::int64_t period) noexcept {
    const std::int64_t d = std::llabs(a - b);
    return std::min(d, period - d);
}

// Enforce dedup, circular min-gap per role, and hit-count [75%, 135%] of A on a 4-bar section.
std::vector<SequenceEvent> cleanSection(std::vector<SequenceEvent> evs,
                                        const std::set<HitKey>& protectedKeys,
                                        const std::vector<SequenceEvent>& secA,
                                        std::int64_t periodTicks) {
    // 1. Merge same (tick, role) keeping max velocity
    std::map<HitKey, double> merged;
    for (const auto& e : evs) {
        if (e.velocity <= 1e-6) continue;
        std::int64_t t = e.tick % periodTicks;
        if (t < 0) t += periodTicks;
        HitKey k{t, static_cast<int>(e.role)};
        auto it = merged.find(k);
        if (it == merged.end() || e.velocity > it->second) merged[k] = std::clamp(e.velocity, 0.05, 1.0);
    }

    // 2. Enforce circular min-gap per role (protected hits win, then stronger velocity, then earlier tick)
    struct Cand {
        std::int64_t tick;
        SlotRole role;
        double vel;
        bool prot;
    };
    std::vector<Cand> cands;
    cands.reserve(merged.size());
    for (const auto& [k, v] : merged) {
        cands.push_back({k.first, static_cast<SlotRole>(k.second), v, protectedKeys.contains(k)});
    }
    std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) {
        if (a.prot != b.prot) return a.prot > b.prot;
        if (std::abs(a.vel - b.vel) > 1e-6) return a.vel > b.vel;
        return a.tick < b.tick;
    });

    std::vector<Cand> kept;
    kept.reserve(cands.size());
    for (const auto& c : cands) {
        const std::int64_t gap = minGapForRole(c.role);
        bool conflict = false;
        for (const auto& k : kept) {
            if (k.role == c.role && circularDist(k.tick, c.tick, periodTicks) < gap) {
                conflict = true;
                break;
            }
        }
        if (!conflict) kept.push_back(c);
    }

    // 3. Bound total hit count within [75%, 135%] of A
    const std::size_t baseCnt = std::max<std::size_t>(1, secA.size());
    const std::size_t minCnt = std::max<std::size_t>(1, (baseCnt * 75 + 99) / 100);
    const std::size_t maxCnt = std::max<std::size_t>(minCnt + 1, (baseCnt * 135) / 100);

    if (kept.size() > maxCnt) {
        // Drop weakest unprotected hits first
        std::sort(kept.begin(), kept.end(), [](const Cand& a, const Cand& b) {
            if (a.prot != b.prot) return a.prot > b.prot;
            if (std::abs(a.vel - b.vel) > 1e-6) return a.vel > b.vel;
            return a.tick < b.tick;
        });
        kept.resize(maxCnt);
    }
    if (kept.size() < minCnt) {
        for (const auto& aEv : secA) {
            if (kept.size() >= minCnt) break;
            bool exists = false;
            const std::int64_t gap = minGapForRole(aEv.role);
            for (const auto& k : kept) {
                if (k.role == aEv.role && circularDist(k.tick, aEv.tick, periodTicks) < gap) {
                    exists = true;
                    break;
                }
            }
            if (!exists) {
                kept.push_back({aEv.tick, aEv.role, aEv.velocity,
                                protectedKeys.contains({aEv.tick, static_cast<int>(aEv.role)})});
            }
        }
    }

    std::vector<SequenceEvent> out;
    out.reserve(kept.size());
    for (const auto& k : kept) out.push_back({k.tick, k.role, k.vel, 0});
    std::sort(out.begin(), out.end(), [](const SequenceEvent& a, const SequenceEvent& b) {
        if (a.tick != b.tick) return a.tick < b.tick;
        return static_cast<int>(a.role) < static_cast<int>(b.role);
    });
    return out;
}

int countDifferingBars(const std::vector<SequenceEvent>& a, const std::vector<SequenceEvent>& b) {
    int diffBars = 0;
    for (int bar = 0; bar < 4; ++bar) {
        const std::int64_t b0 = bar * kTicksPerBar;
        const std::int64_t b1 = b0 + kTicksPerBar;
        std::set<HitKey> sa, sb;
        for (const auto& e : a) if (e.tick >= b0 && e.tick < b1) sa.insert({e.tick, static_cast<int>(e.role)});
        for (const auto& e : b) if (e.tick >= b0 && e.tick < b1) sb.insert({e.tick, static_cast<int>(e.role)});
        if (sa != sb) ++diffBars;
    }
    return diffBars;
}

// Transplant 1 bar of `role` from `donor` (tiled to 4 bars) into `targetBar` of `sec`.
void transplantRoleBar(std::vector<SequenceEvent>& sec, const std::vector<SequenceEvent>& donor4,
                       int targetBar, int donorBar, SlotRole role,
                       const std::set<HitKey>& protectedKeys) {
    const std::int64_t t0 = targetBar * kTicksPerBar;
    const std::int64_t t1 = t0 + kTicksPerBar;
    const std::int64_t d0 = donorBar * kTicksPerBar;
    const std::int64_t d1 = d0 + kTicksPerBar;

    // Remove unprotected hits of `role` in targetBar
    sec.erase(std::remove_if(sec.begin(), sec.end(), [&](const SequenceEvent& e) {
        return e.role == role && e.tick >= t0 && e.tick < t1 &&
               !protectedKeys.contains({e.tick, static_cast<int>(e.role)});
    }), sec.end());

    for (const auto& de : donor4) {
        if (de.role == role && de.tick >= d0 && de.tick < d1) {
            sec.push_back({t0 + (de.tick - d0), role, de.velocity, 0});
        }
    }
}

} // namespace

ResolvedSequence resolveSequence(const RhythmCatalog& catalog, const RhythmPattern& basePattern,
                                 int bars, std::uint64_t rhythmSeed, std::uint64_t rhythmRevision,
                                 SequenceVersion version, const std::string& excludeStructureHash) {
    if (bars != 1 && bars != 2 && bars != 4 && bars != 8 && bars != 16) {
        throw core::EngineError(core::ErrorCode::TimingInvalid, "Unsupported bar count for sequence");
    }

    const std::int64_t endTick = static_cast<std::int64_t>(bars) * kTicksPerBar;
    auto buildLegacy = [&]() -> ResolvedSequence {
        ResolvedSequence seq;
        seq.bars = bars;
        seq.endTick = endTick;
        seq.sequenceVersion = std::string(sequenceVersionString(version));
        seq.basePatternId = basePattern.id;
        seq.catalogFingerprint = catalog.fingerprint();
        seq.events = tilePatternToTicks(basePattern, bars);
        finalizeOrdinals(seq.events, endTick);
        const int secBars = (bars >= 4) ? 4 : bars;
        for (int b = 0; b < bars; b += secBars) {
            const std::int64_t s0 = b * kTicksPerBar;
            const std::int64_t s1 = (b + secBars) * kTicksPerBar;
            std::vector<SequenceEvent> sub;
            for (const auto& e : seq.events) {
                if (e.tick >= s0 && e.tick < s1) {
                    SequenceEvent rel = e;
                    rel.tick -= s0;
                    sub.push_back(rel);
                }
            }
            SequenceSectionInfo si;
            si.label = "A";
            si.startBar = b;
            si.bars = secBars;
            si.structureHash = computeSequenceStructureHash(sub, secBars, secBars * kTicksPerBar);
            si.distanceFromA = 0.0;
            si.note = (version == SequenceVersion::LegacyV0) ? "legacy_repeat" : "short_repeat";
            seq.sections.push_back(std::move(si));
        }
        seq.structureHash = computeSequenceStructureHash(seq.events, bars, endTick);
        seq.contentHash = computeSequenceContentHash(seq);
        return seq;
    };

    // D1: 1/2/4 bars, legacy-v0, or user-owned non-built-in patterns preserve exact tiling!
    if (version == SequenceVersion::LegacyV0 || bars < 8 || !basePattern.isBuiltIn) {
        return buildLegacy();
    }

    // Collect other built-in patterns as deterministic transplant donors
    std::vector<const RhythmPattern*> donorBank;
    for (const auto& p : catalog.patterns()) {
        if (p.isBuiltIn && p.id != basePattern.id) donorBank.push_back(&p);
    }
    std::sort(donorBank.begin(), donorBank.end(),
              [](const RhythmPattern* a, const RhythmPattern* b) { return a->id < b->id; });

    auto buildPhraseWithSalt = [&](std::uint64_t salt) -> ResolvedSequence {
        const std::uint64_t baseHash =
            splitmix64(rhythmSeed ^ splitmix64(rhythmRevision + salt * 997ULL) ^
                       fnvHashString(basePattern.id) ^ fnvHashString(catalog.fingerprint()) ^
                       static_cast<std::uint64_t>(bars) * 1315423911ULL);

        // Section A (bars 0..3)
        std::vector<SequenceEvent> secA = tilePatternToTicks(basePattern, 4);
        finalizeOrdinals(secA, kTicksPerSection);
        const auto protA = findProtectedHitsA(secA);

        auto pickDonor4 = [&](std::uint64_t h, std::string& outId) -> std::vector<SequenceEvent> {
            if (donorBank.empty()) {
                outId.clear();
                return {};
            }
            const auto* dp = donorBank[static_cast<std::size_t>(h % donorBank.size())];
            outId = dp->id;
            return tilePatternToTicks(*dp, 4);
        };

        auto rangePenalty = [](double d, double lo, double hi) {
            if (d >= lo && d <= hi) return 0.0;
            return (d < lo) ? (lo - d) : (d - hi);
        };

        // --- Build Section B (bars 4..7): goal d(A,B) in [0.12, 0.40], >=2 bars differ, preserves protA ---
        std::vector<SequenceEvent> secB = secA;
        std::string bDonorId;
        std::string bNote = "arranged";
        {
            double bestPen = 1e9;
            double bestD = 0.0;
            bool foundValid = false;
            for (int attempt = 0; attempt < 8; ++attempt) {
                std::uint64_t h = splitmix64(baseHash ^ (0xB001ULL + static_cast<std::uint64_t>(attempt) * 73ULL));
                auto cand = secA;
                std::string dId;
                const auto donor4 = pickDonor4(h, dId);

                // Op 1 (structural): transplant Hat or Texture bar from another built-in pattern
                const SlotRole transRole = ((h & 1ULL) == 0) ? SlotRole::Hat : SlotRole::Texture;
                const int bar1 = static_cast<int>((h >> 4) % 4);
                const int bar2 = (bar1 + 1 + static_cast<int>((h >> 8) % 3)) % 4;
                if (!donor4.empty()) {
                    transplantRoleBar(cand, donor4, bar1, bar1, transRole, protA);
                    if (((h >> 12) & 1ULL) != 0) {
                        const SlotRole r2 = (transRole == SlotRole::Hat) ? SlotRole::Texture : SlotRole::Hat;
                        transplantRoleBar(cand, donor4, bar2, bar2, r2, protA);
                    }
                }
                // Op 2: shift or drop an unprotected aux hit in bar2 so >=2 bars differ
                bool shiftedInBar2 = false;
                const std::int64_t b2Start = bar2 * kTicksPerBar;
                const std::int64_t b2End = b2Start + kTicksPerBar;
                const std::array<std::int64_t, 4> shifts{-120, -60, 60, 120};
                const std::int64_t delta = shifts[static_cast<std::size_t>((h >> 16) % 4)];
                for (auto& e : cand) {
                    if (e.tick >= b2Start && e.tick < b2End &&
                        !protA.contains({e.tick, static_cast<int>(e.role)})) {
                        e.tick = std::clamp<std::int64_t>(e.tick + delta, b2Start, b2End - 60);
                        shiftedInBar2 = true;
                        break;
                    }
                }
                if (!shiftedInBar2) {
                    // Add a short auxiliary response hit in bar2
                    cand.push_back({b2Start + 3 * kTicksPerQuarter + 240, SlotRole::Texture, 0.52, 0});
                }
                cand = cleanSection(std::move(cand), protA, secA, kTicksPerSection);
                const double d = sectionStructureDistance(secA, 0, cand, 0);
                const int diffB = countDifferingBars(secA, cand);
                const double pen = rangePenalty(d, 0.12, 0.40) + (diffB < 2 ? 0.5 : 0.0);
                if (d > 1e-6 && (!foundValid || pen < bestPen)) {
                    foundValid = true;
                    bestPen = pen;
                    bestD = d;
                    secB = std::move(cand);
                    bDonorId = dId;
                    if (pen == 0.0) break;
                }
            }
            if (!foundValid || bestD <= 1e-6) {
                // Forced bank transplant fallback across bars 1 & 3
                if (!donorBank.empty()) {
                    const auto donor4 = tilePatternToTicks(*donorBank.front(), 4);
                    bDonorId = donorBank.front()->id;
                    auto cand = secA;
                    transplantRoleBar(cand, donor4, 1, 1, SlotRole::Hat, protA);
                    transplantRoleBar(cand, donor4, 3, 3, SlotRole::Texture, protA);
                    secB = cleanSection(std::move(cand), protA, secA, kTicksPerSection);
                    bNote = "bank_transplant_fallback";
                } else {
                    bNote = "no_donor_kept_original";
                }
            }
        }

        // --- Build Section C (bars 8..11, 16-bar only): goal d(A,C) in [0.20, 0.55], >=75% protA, distinct from A & B ---
        std::vector<SequenceEvent> secC = secA;
        std::string cDonorId;
        std::string cNote = "arranged";
        if (bars == 16) {
            double bestPen = 1e9;
            bool foundValid = false;
            for (int attempt = 0; attempt < 8; ++attempt) {
                std::uint64_t h = splitmix64(baseHash ^ (0xC002ULL + static_cast<std::uint64_t>(attempt) * 89ULL));
                auto cand = secA;
                std::string dId;
                const auto donor4 = pickDonor4(h ^ 0x55AAULL, dId);

                // Keep >= 75% of protected hits (allow dropping at most 1 protected bar-hit or 1-beat rest)
                std::set<HitKey> protC = protA;
                const int restBar = static_cast<int>((h >> 4) % 4);
                const std::int64_t r0 = restBar * kTicksPerBar + 3 * kTicksPerQuarter; // beat 4 rest
                const std::int64_t r1 = (restBar + 1) * kTicksPerBar;
                if (protC.size() >= 4 && ((h >> 8) & 1ULL) != 0) {
                    // Remove at most 1 protected hit in beat 4 of restBar (keeps >= 75% of protA!)
                    for (auto it = protC.begin(); it != protC.end(); ) {
                        if (it->first >= r0 && it->first < r1 && protC.size() * 4 > protA.size() * 3) {
                            it = protC.erase(it);
                            break;
                        } else {
                            ++it;
                        }
                    }
                    cand.erase(std::remove_if(cand.begin(), cand.end(), [&](const SequenceEvent& e) {
                        return e.tick >= r0 && e.tick < r1 &&
                               !protC.contains({e.tick, static_cast<int>(e.role)});
                    }), cand.end());
                }

                // Transplant upper rhythm across 2 bars from donor
                if (!donor4.empty()) {
                    transplantRoleBar(cand, donor4, 0, 0, SlotRole::Hat, protC);
                    transplantRoleBar(cand, donor4, 2, 2, SlotRole::Hat, protC);
                    transplantRoleBar(cand, donor4, 1, 1, SlotRole::Texture, protC);
                    transplantRoleBar(cand, donor4, 3, 3, SlotRole::Texture, protC);
                }
                // Short split (2-3 hits spaced 60 or 80 ticks, vel 0.45..0.80x parent) on an unprotected aux hit
                const std::int64_t splitStep = (((h >> 14) & 1ULL) == 0) ? 60 : 80;
                const int splitCount = 2 + static_cast<int>((h >> 16) % 2); // 2 or 3
                for (std::size_t i = 0; i < cand.size(); ++i) {
                    const auto e = cand[i];
                    if ((e.role == SlotRole::Snare || e.role == SlotRole::Texture) &&
                        !protC.contains({e.tick, static_cast<int>(e.role)})) {
                        for (int k = 1; k < splitCount; ++k) {
                            const std::int64_t nt = e.tick + k * splitStep;
                            if (nt < kTicksPerSection) {
                                const double vScale = std::clamp(0.75 - 0.12 * k, 0.45, 0.80);
                                cand.push_back({nt, e.role, e.velocity * vScale, 0});
                            }
                        }
                        break;
                    }
                }
                // Shift auxiliary Kick/Snare hits by +-120 ticks
                for (auto& e : cand) {
                    if ((e.role == SlotRole::Kick || e.role == SlotRole::Snare) &&
                        !protC.contains({e.tick, static_cast<int>(e.role)})) {
                        const std::int64_t barBase = (e.tick / kTicksPerBar) * kTicksPerBar;
                        const std::int64_t shift = (((h >> 20) & 1ULL) == 0) ? 120 : -120;
                        e.tick = std::clamp<std::int64_t>(e.tick + shift, barBase, barBase + kTicksPerBar - 60);
                    }
                }

                cand = cleanSection(std::move(cand), protC, secA, kTicksPerSection);
                const double dA = sectionStructureDistance(secA, 0, cand, 0);
                const double dB = sectionStructureDistance(secB, 0, cand, 0);
                const double pen = rangePenalty(dA, 0.20, 0.55) + (dB <= 0.04 ? 1.0 : 0.0);
                if (dA > 1e-6 && dB > 1e-6 && (!foundValid || pen < bestPen)) {
                    foundValid = true;
                    bestPen = pen;
                    secC = std::move(cand);
                    cDonorId = dId;
                    if (pen == 0.0) break;
                }
            }
            if (!foundValid) {
                // Forced distinct fallback
                auto cand = secA;
                if (!donorBank.empty()) {
                    const auto* dp = donorBank.back();
                    cDonorId = dp->id;
                    const auto donor4 = tilePatternToTicks(*dp, 4);
                    for (int b = 0; b < 4; ++b) {
                        transplantRoleBar(cand, donor4, b, b, SlotRole::Hat, protA);
                        transplantRoleBar(cand, donor4, b, b, SlotRole::Texture, protA);
                    }
                }
                cand.push_back({3 * kTicksPerBar + 1560, SlotRole::Snare, 0.58, 0});
                cand.push_back({3 * kTicksPerBar + 1680, SlotRole::Snare, 0.64, 0});
                secC = cleanSection(std::move(cand), protA, secA, kTicksPerSection);
                cNote = "bank_transplant_fallback";
            }
        }

        // --- Build Section A' (bars 12..15, 16-bar only): goal d(A,A') in [0.03, 0.25], distinct from C ---
        std::vector<SequenceEvent> secAp = secA;
        std::string apNote = "arranged";
        if (bars == 16) {
            double bestPen = 1e9;
            bool foundValid = false;
            const std::int64_t fillStart = 3 * kTicksPerBar + 2 * kTicksPerQuarter; // last 2 beats of bar 4
            for (int attempt = 0; attempt < 8; ++attempt) {
                std::uint64_t h = splitmix64(baseHash ^ (0xA903ULL + static_cast<std::uint64_t>(attempt) * 101ULL));
                auto cand = secA;
                // Thin unprotected auxiliary hits in last 1-2 beats & add short turnaround fill (60/80 ticks)
                const std::int64_t cutFrom = (((h & 1ULL) == 0) ? fillStart : (fillStart + kTicksPerQuarter));
                cand.erase(std::remove_if(cand.begin(), cand.end(), [&](const SequenceEvent& e) {
                    return e.tick >= cutFrom && !protA.contains({e.tick, static_cast<int>(e.role)});
                }), cand.end());
                const std::int64_t step = (((h >> 4) & 1ULL) == 0) ? 60 : 80;
                const std::int64_t anchor = 3 * kTicksPerBar + 3 * kTicksPerQuarter + static_cast<std::int64_t>((h >> 8) % 3) * 60;
                const SlotRole fillRole = (((h >> 12) & 1ULL) == 0) ? SlotRole::Snare : SlotRole::Texture;
                const int hits = 2 + static_cast<int>((h >> 16) % 2);
                for (int k = 0; k < hits; ++k) {
                    const std::int64_t t = anchor + k * step;
                    if (t < kTicksPerSection - minGapForRole(fillRole)) {
                        const double vel = std::clamp(0.50 + 0.10 * k, 0.45, 0.78);
                        cand.push_back({t, fillRole, vel, 0});
                    }
                }
                cand = cleanSection(std::move(cand), protA, secA, kTicksPerSection);
                const double dA = sectionStructureDistance(secA, 0, cand, 0);
                const double dC = sectionStructureDistance(secC, 0, cand, 0);
                const double pen = rangePenalty(dA, 0.03, 0.25) + (dC <= 0.04 ? 1.0 : 0.0);
                if (dA > 1e-6 && dC > 1e-6 && (!foundValid || pen < bestPen)) {
                    foundValid = true;
                    bestPen = pen;
                    secAp = std::move(cand);
                    if (pen == 0.0) break;
                }
            }
            if (!foundValid) {
                auto cand = secA;
                cand.push_back({3 * kTicksPerBar + 3 * kTicksPerQuarter + 240, SlotRole::Texture, 0.55, 0});
                cand.push_back({3 * kTicksPerBar + 3 * kTicksPerQuarter + 360, SlotRole::Snare, 0.62, 0});
                secAp = cleanSection(std::move(cand), protA, secA, kTicksPerSection);
                apNote = "fill_fallback";
            }
        }

        // Assemble full timeline & verify circular boundary between last section and section A tick 0!
        ResolvedSequence seq;
        seq.bars = bars;
        seq.endTick = endTick;
        seq.sequenceVersion = std::string(kSequencePhrase);
        seq.basePatternId = basePattern.id;
        seq.catalogFingerprint = catalog.fingerprint();

        auto appendSection = [&](const std::vector<SequenceEvent>& sec, const std::string& label,
                                 int startBar, const std::string& donorId, const std::string& note) {
            const std::int64_t offset = static_cast<std::int64_t>(startBar) * kTicksPerBar;
            SequenceSectionInfo si;
            si.label = label;
            si.startBar = startBar;
            si.bars = 4;
            si.structureHash = computeSequenceStructureHash(sec, 4, kTicksPerSection);
            si.distanceFromA = (label == "A") ? 0.0 : sectionStructureDistance(secA, 0, sec, 0);
            si.donorPatternId = donorId;
            si.note = note;
            seq.sections.push_back(std::move(si));
            for (const auto& e : sec) {
                seq.events.push_back({e.tick + offset, e.role, e.velocity, 0});
            }
        };

        appendSection(secA, "A", 0, {}, "base");
        appendSection(secB, "B", 4, bDonorId, bNote);
        if (bars == 16) {
            appendSection(secC, "C", 8, cDonorId, cNote);
            appendSection(secAp, "A'", 12, {}, apNote);
        }

        // Circular boundary guard: drop weak tail hits at end of loop colliding with tick 0 of A!
        std::vector<SequenceEvent> firstHits;
        for (const auto& e : seq.events) {
            if (e.tick < 240) firstHits.push_back(e);
        }
        seq.events.erase(std::remove_if(seq.events.begin(), seq.events.end(), [&](const SequenceEvent& e) {
            if (e.tick < endTick - 240) return false;
            const std::int64_t gap = minGapForRole(e.role);
            for (const auto& fh : firstHits) {
                if (fh.role == e.role && (endTick - e.tick + fh.tick) < gap && e.velocity <= fh.velocity) {
                    return true;
                }
            }
            return false;
        }), seq.events.end());

        finalizeOrdinals(seq.events, endTick);
        seq.structureHash = computeSequenceStructureHash(seq.events, bars, endTick);
        seq.contentHash = computeSequenceContentHash(seq);
        return seq;
    };

    ResolvedSequence best = buildPhraseWithSalt(0);
    if (!excludeStructureHash.empty() && best.structureHash == excludeStructureHash) {
        for (std::uint64_t salt = 1; salt <= 4; ++salt) {
            auto alt = buildPhraseWithSalt(salt);
            if (alt.structureHash != excludeStructureHash) {
                return alt;
            }
        }
    }
    return best;
}

void exportMidiFile(const std::filesystem::path& path, const ResolvedSequence& seq, int bpmMilli) {
    if (bpmMilli < 60000 || bpmMilli > 240000 ||
        (seq.bars != 1 && seq.bars != 2 && seq.bars != 4 && seq.bars != 8 && seq.bars != 16) ||
        seq.endTick <= 0) {
        throw core::EngineError(core::ErrorCode::TimingInvalid, "Invalid MIDI export timing");
    }
    constexpr std::uint32_t kPpqn = 480;
    const std::uint32_t usPerQuarter =
        static_cast<std::uint32_t>(std::llround(60000000000.0 / static_cast<double>(bpmMilli)));

    struct MidiMsg {
        std::uint32_t tick;
        bool noteOn;
        std::uint8_t note;
        std::uint8_t vel;
    };
    // Sort input events by (tick, role) and compute exact Note Off = min(on+60, nextSameOn, endTick) (D4).
    std::vector<SequenceEvent> evs = seq.events;
    std::sort(evs.begin(), evs.end(), [](const SequenceEvent& a, const SequenceEvent& b) {
        if (a.tick != b.tick) return a.tick < b.tick;
        return static_cast<int>(a.role) < static_cast<int>(b.role);
    });

    std::vector<MidiMsg> msgs;
    msgs.reserve(evs.size() * 2);
    const std::uint32_t endTickU = static_cast<std::uint32_t>(seq.endTick);

    for (std::size_t i = 0; i < evs.size(); ++i) {
        const auto& e = evs[i];
        if (e.tick < 0 || e.tick >= seq.endTick || e.velocity <= 1e-6) continue;
        const std::uint32_t onTick = static_cast<std::uint32_t>(e.tick);
        std::uint32_t nextSameOn = endTickU;
        for (std::size_t j = i + 1; j < evs.size(); ++j) {
            if (evs[j].role == e.role && evs[j].tick > e.tick) {
                nextSameOn = static_cast<std::uint32_t>(evs[j].tick);
                break;
            }
        }
        std::uint32_t offTick = std::min({onTick + 60u, nextSameOn, endTickU});
        if (offTick <= onTick) offTick = std::min(endTickU, onTick + 1u);
        const std::uint8_t note = static_cast<std::uint8_t>(slotRoleMidiNote(e.role));
        const std::uint8_t vel =
            static_cast<std::uint8_t>(std::clamp(static_cast<int>(std::llround(e.velocity * 127.0)), 1, 127));
        msgs.push_back({onTick, true, note, vel});
        msgs.push_back({offTick, false, note, 0});
    }

    std::sort(msgs.begin(), msgs.end(), [](const MidiMsg& a, const MidiMsg& b) {
        if (a.tick != b.tick) return a.tick < b.tick;
        if (a.noteOn != b.noteOn) return !a.noteOn; // Note Off strictly before Note On at same tick!
        return a.note < b.note;
    });

    std::vector<std::uint8_t> track;
    // Tempo meta event
    writeVlq(track, 0);
    track.push_back(0xFF);
    track.push_back(0x51);
    track.push_back(0x03);
    track.push_back(static_cast<std::uint8_t>((usPerQuarter >> 16) & 0xFF));
    track.push_back(static_cast<std::uint8_t>((usPerQuarter >> 8) & 0xFF));
    track.push_back(static_cast<std::uint8_t>(usPerQuarter & 0xFF));
    // Time signature 4/4
    writeVlq(track, 0);
    track.push_back(0xFF);
    track.push_back(0x58);
    track.push_back(0x04);
    track.push_back(4);
    track.push_back(2); // 2^2 = 4
    track.push_back(24);
    track.push_back(8);

    std::uint32_t prevTick = 0;
    for (const auto& m : msgs) {
        writeVlq(track, m.tick - prevTick);
        prevTick = m.tick;
        track.push_back(static_cast<std::uint8_t>((m.noteOn ? 0x90 : 0x80) | 9)); // MIDI ch 10 (drums)
        track.push_back(m.note);
        track.push_back(m.vel);
    }
    // End of track at exact endTick (delta = endTick - prevTick; 8 bars = 15,360, 16 bars = 30,720!)
    writeVlq(track, (endTickU >= prevTick) ? (endTickU - prevTick) : 0u);
    track.push_back(0xFF);
    track.push_back(0x2F);
    track.push_back(0x00);

    std::vector<std::uint8_t> smf;
    smf.insert(smf.end(), {'M', 'T', 'h', 'd'});
    writeBe32(smf, 6);
    writeBe16(smf, 0); // Format 0
    writeBe16(smf, 1); // 1 track
    writeBe16(smf, static_cast<std::uint16_t>(kPpqn));
    smf.insert(smf.end(), {'M', 'T', 'r', 'k'});
    writeBe32(smf, static_cast<std::uint32_t>(track.size()));
    smf.insert(smf.end(), track.begin(), track.end());

    if (!path.parent_path().empty()) std::filesystem::create_directories(path.parent_path());
    auto tmp = path;
    tmp += ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) throw core::EngineError(core::ErrorCode::ExportIo, "Cannot write MIDI temp file");
        out.write(reinterpret_cast<const char*>(smf.data()), static_cast<std::streamsize>(smf.size()));
        if (!out) throw core::EngineError(core::ErrorCode::ExportIo, "Failed writing MIDI temp file");
    }
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        throw core::EngineError(core::ErrorCode::ExportIo, "Failed finalizing MIDI file");
    }
}

void exportMidiFile(const std::filesystem::path& path, const RhythmPattern& pattern, int bpmMilli,
                    int bars) {
    ResolvedSequence seq;
    seq.bars = bars;
    seq.endTick = static_cast<std::int64_t>(bars) * kTicksPerBar;
    seq.sequenceVersion = std::string(kSequenceLegacy);
    seq.basePatternId = pattern.id;
    seq.events = tilePatternToTicks(pattern, bars);
    finalizeOrdinals(seq.events, seq.endTick);
    exportMidiFile(path, seq, bpmMilli);
}

} // namespace d2::rhythm
