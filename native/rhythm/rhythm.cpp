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
        if (b == 1 || b == 2 || b == 4 || b == 8) p.supportedBars.push_back(b);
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
        if (re.bar < 0 || re.bar >= 8 || !std::isfinite(re.beat) || re.beat < 0.0 ||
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
        (bars != 1 && bars != 2 && bars != 4 && bars != 8)) {
        throw core::EngineError(core::ErrorCode::TimingInvalid,
                                "Invalid timing: rate 44.1/48kHz, BPM 60..240, bars 1/2/4/8");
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
    if (loopFrames < 1 || loopFrames > 48000LL * 32 || anchor < 0 || anchor >= loopFrames ||
        offset < 0 || offset > 96000 || lead < 0 || lead > 96000) {
        throw core::EngineError(core::ErrorCode::TimingInvalid, "Frame destination out of range");
    }
    const core::Frame r = (anchor + offset - lead) % loopFrames;
    return (r < 0) ? (r + loopFrames) : r;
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
    return cat;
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
    for (const auto& existing : patterns_) {
        if (existing.timingHash == pat.timingHash) return; // dedup silently
        if (existing.id == pat.id) {
            throw core::EngineError(core::ErrorCode::InputInvalid, "Duplicate rhythm pattern id");
        }
    }
    patterns_.push_back(std::move(pat));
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

void exportMidiFile(const std::filesystem::path& path, const RhythmPattern& pattern, int bpmMilli,
                    int bars) {
    if (bpmMilli < 60000 || bpmMilli > 240000 || (bars != 1 && bars != 2 && bars != 4 && bars != 8)) {
        throw core::EngineError(core::ErrorCode::TimingInvalid, "Invalid MIDI export timing");
    }
    constexpr std::uint32_t kPpqn = 480;
    const std::uint32_t usPerQuarter =
        static_cast<std::uint32_t>(std::llround(60000000000.0 / static_cast<double>(bpmMilli)));

    int phraseBars = 1;
    for (const auto& e : pattern.events) phraseBars = std::max(phraseBars, e.bar + 1);

    struct MidiMsg {
        std::uint32_t tick;
        bool noteOn;
        std::uint8_t note;
        std::uint8_t vel;
    };
    std::vector<MidiMsg> msgs;
    for (int tileBar = 0; tileBar < bars; tileBar += phraseBars) {
        for (const auto& e : pattern.events) {
            const int absBar = tileBar + e.bar;
            if (absBar >= bars) continue;
            const double absBeat = static_cast<double>(absBar * pattern.timeSigNum) + e.beat;
            const std::uint32_t onTick = static_cast<std::uint32_t>(std::llround(absBeat * kPpqn));
            const std::uint32_t offTick = onTick + 60;
            const std::uint8_t note = static_cast<std::uint8_t>(slotRoleMidiNote(e.role));
            const std::uint8_t vel =
                static_cast<std::uint8_t>(std::clamp(static_cast<int>(std::llround(e.velocity * 127.0)), 1, 127));
            msgs.push_back({onTick, true, note, vel});
            msgs.push_back({offTick, false, note, 0});
        }
    }
    std::sort(msgs.begin(), msgs.end(), [](const MidiMsg& a, const MidiMsg& b) {
        if (a.tick != b.tick) return a.tick < b.tick;
        if (a.noteOn != b.noteOn) return !a.noteOn; // note-off before note-on at same tick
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
    // End of track
    writeVlq(track, 0);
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

} // namespace d2::rhythm
