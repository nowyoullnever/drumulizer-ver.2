#include "app_service.hpp"
#include "../ui/StabilityPolicy.hpp"
#include <chrono>
#include <future>
#include <iostream>
#include <numbers>

using namespace d2;
using Signal = drum::Signal;
using PCM = drum::Channels;
using Event = analysis::TargetEvent;
using Service = app::PreparationService;
using Macros = rendering::MacroSettings;
constexpr int fs = 48000;

static void check(bool ok, const char* message) {
    if (!ok)
        throw std::runtime_error(message);
}

static PCM fixture(int hz = fs) {
    PCM pcm(2, Signal(hz));
    for (int i = 0; i < hz; ++i) {
        int t = i % (hz / 4);
        double f = (i / (hz / 4)) % 2 ? 3000 : 160;
        pcm[0][i] =
            0.65 * std::exp(-double(t) / (hz * 0.03)) * std::cos(2 * std::numbers::pi * f * i / hz);
        pcm[1][i] = -pcm[0][i];
    }
    return pcm;
}

struct Fixture {
    io::MemorySourceReader r{fixture(), fs, core::Role::Source};
    Service svc;
    Service::Index idx = svc.scan(r);
    Fixture() { check(idx->candidates.size() >= 2, "fixture needs multiple candidates"); }
    Service::Shot shot(size_t i = 0, const Macros& m = {}) {
        return svc.prepare(r, *idx, idx->candidates[i], m);
    }
};

static rendering::ResynthResult render(const rendering::SourceMaterial& m, Event e, int hz = fs,
                                       int targetHz = fs, double fidelity = 1,
                                       const Macros& macros = {}) {
    analysis::TargetAnalysis target;
    target.durationFrames = targetHz / 2;
    target.channels = static_cast<int>(m.prepared->pcm.size());
    target.engineHz = targetHz;
    target.events.push_back(std::move(e));
    return rendering::renderResynth(target, std::span(&m, 1), hz, fidelity, macros);
}

static rendering::SourceMaterial direct(PCM pcm, int hz, int lead = 0) {
    auto s = std::make_shared<rendering::PreparedShot>();
    s->sampleRate = hz;
    s->leadFrames = lead;
    s->lengthFrames = static_cast<int>(pcm.front().size());
    s->pcm = std::move(pcm);
    s->channels = static_cast<int>(s->pcm.size());
    double sum = 0;
    int count = 0;
    for (auto& ch : s->pcm)
        for (size_t i = 0; i < ch.size(); ++i) {
            s->peak = std::max(s->peak, std::abs(ch[i]));
            if (int(i) >= lead && int(i) < lead + hz / 10) {
                sum += ch[i] * ch[i];
                ++count;
            }
        }
    s->activeRms = std::sqrt(sum / count);
    s->renderedFeatures = analysis::measureEvent(s->pcm, hz, lead, s->lengthFrames - lead);
    rendering::SourceMaterial m;
    m.candidateId = "fixed";
    m.prepared = s;
    return m;
}

static void repeat() {
    Fixture f;
    Service off(0);
    for (size_t i = 0; i < f.idx->candidates.size(); ++i) {
        auto a = f.shot(i), b = off.prepare(f.r, *f.idx, f.idx->candidates[i], {});
        check(a->candidateId == b->candidateId && a->impactFrame == b->impactFrame &&
                  a->lengthFrames == b->lengthFrames && a->pcm == b->pcm,
              "cache parity");
    }
    auto n = f.idx->candidates.size();
    for (size_t i = 0; i < n; ++i)
        f.shot(i);
    auto& s = f.svc.stats;
    check(s.reads == n && s.splits == n && s.renders == n && s.measurements == n && s.shotHits == n,
          "warm work");
}

static void invalidate() {
    Fixture f;
    auto kit = app::buildActiveKit(f.r, *f.idx, {}, 42, 0, nullptr, true, {true, true, true, true}, {},
                                   nullptr, &f.svc);
    f.shot();
    io::MemorySourceReader t(fixture(), fs, core::Role::Target);
    auto ta = f.svc.target(t);
    auto reads = f.svc.stats.reads.load(), splits = f.svc.stats.splits.load();
    for (auto member : {&Macros::identity, &Macros::punch, &Macros::decay, &Macros::character,
                        &Macros::dirt, &Macros::materialX, &Macros::materialY}) {
        Macros m;
        m.*member += 0.01;
        f.shot(0, m);
    }
    auto mat = f.svc.material(f.r, *f.idx, f.idx->candidates.front(), {});
    auto renders = f.svc.stats.renders.load();
    for (double fid : {0., 0.7, 1.})
        check(rendering::renderResynth(*ta, std::span(&mat, 1), fs, fid, {}).ok, "fidelity render");
    check(f.svc.target(t) == ta && f.svc.stats.targets == 1 && f.svc.scan(f.r) == f.idx &&
              f.svc.stats.indexCalls == 1 && f.svc.stats.reads == reads &&
              f.svc.stats.splits == splits && f.svc.stats.renders == renders &&
              f.svc.stats.measurements == renders,
          "invalidation");
    io::MemorySourceReader other(fixture(44100), 44100, core::Role::Target);
    f.svc.target(other);
    auto same = app::buildActiveKit(f.r, *f.idx, {}, 42, 0, &kit, true, {true, true, true, true}, {},
                                    nullptr, &f.svc);
    check(kit.kitFingerprint == same.kitFingerprint, "kit changed");
    for (int i = 0; i < 4; ++i)
        check(same.slots[i].locked && kit.slots[i].shot == same.slots[i].shot, "slot changed");
}

static void keys() {
    Fixture f;
    Macros a, b;
    b.identity = std::nextafter(a.identity, 1.);
    check(a.hash() == b.hash() && f.shot(0, a) != f.shot(0, b), "rounded macro collision");
    const auto& c = f.idx->candidates.front();
    check(f.svc.prepare(f.r, *f.idx, c, a, nullptr, 4000)->lengthFrames == 4000, "explicit length");
    for (auto pos : {0, f.idx->engineHz / 100 * 99}) {
        auto idx = *f.idx;
        auto candidate = c;
        candidate.binIndex = 0;
        candidate.id = std::to_string(pos);
        idx.probes[0].start = pos;
        auto w = analysis::gatherWindow(f.r, idx.probes[0], candidate.attack);
        check(w.zeroPadHeadFrames || w.zeroPadTailFrames, "edge padding");
        f.svc.prepare(f.r, idx, candidate, a);
        auto warm = f.svc.prepare(f.r, idx, candidate, b);
        auto ref = rendering::prepareShot(candidate.id, idx.contentFingerprint, candidate.attack, w,
                                          core::ref::split(w.pcm, fs), fs, b, candidate.timbre);
        check(warm->impactFrame == w.base + w.hit && warm->pcm == ref.pcm, "cached coordinates");
    }
    auto checkNewInput = [&](io::MemorySourceReader& reader) {
        auto other = f.svc.scan(reader);
        auto misses = f.svc.stats.componentMisses.load();
        f.svc.prepare(reader, *other, other->candidates.front(), {});
        check(f.svc.stats.componentMisses == misses + 1, "different input reused split");
    };
    io::MemorySourceReader changed(fixture(), fs, core::Role::Source, "changed");
    io::MemorySourceReader ranged(fixture(), fs, core::Role::Source, "changed", {}, fs);
    io::MemorySourceReader rate(fixture(44100), 44100, core::Role::Source, "changed");
    io::MemorySourceReader mono({fixture().front()}, fs, core::Role::Source, "changed");
    checkNewInput(changed);
    checkNewInput(ranged);
    checkNewInput(rate);
    checkNewInput(mono);
    core::CacheKey version;
    auto original = version.toString();
    version.analysisVersion += "2";
    check(version.toString() != original, "analysis version collision");
    original = version.toString();
    version.resamplerVersion += "2";
    check(version.toString() != original, "resampler version collision");
    auto bad = *f.idx;
    bad.contentFingerprint += "changed";
    try {
        f.svc.prepare(f.r, bad, c, a);
        throw std::runtime_error("stale index accepted");
    } catch (const core::EngineError& e) {
        check(e.code() == core::ErrorCode::SourceChanged, "wrong failure");
    }
}

class GateReader final : public io::SourceReader {
public:
    explicit GateReader(const io::SourceReader& reader) : r(reader) {}
    const io::SourceInfo& info() const noexcept override { return r.info(); }
    core::Frame read(core::Frame p, core::Frame n, PCM& dest, int off) const override {
        entered.set_value();
        release.get_future().wait();
        return fail ? 0 : r.read(p, n, dest, off);
    }
    const io::SourceReader& r;
    mutable std::promise<void> entered, release;
    bool fail = false;
};

static void eviction() {
    Fixture f;
    Service small(2000000);
    auto first = small.prepare(f.r, *f.idx, f.idx->candidates.front(), {});
    auto pcm = first->pcm;
    for (auto& c : f.idx->candidates)
        small.prepare(f.r, *f.idx, c, {});
    check(small.stats.evictions > 0 && small.stats.bytes <= 2000000 && first->pcm == pcm,
          "LRU lifetime");
    Service tiny(10);
    tiny.prepare(f.r, *f.idx, f.idx->candidates.front(), {});
    check(tiny.stats.bytes == 0, "oversize");
    session::ComponentCache legacy(500);
    core::CacheKey key;
    auto old = std::make_shared<session::CachedComponent>(),
         replacement = std::make_shared<session::CachedComponent>();
    old->approxBytes = 300;
    replacement->approxBytes = 400;
    check(legacy.put(key, old) && legacy.put(key, replacement) && legacy.entryCount() == 1 &&
              legacy.currentBytes() == 400 && legacy.get(key) == replacement,
          "duplicate replacement");
    GateReader failed(f.r);
    failed.fail = true;
    failed.release.set_value();
    try {
        f.svc.prepare(failed, *f.idx, f.idx->candidates.front(), {});
        throw std::runtime_error("short read accepted");
    } catch (const core::EngineError& e) {
        check(e.code() == core::ErrorCode::ReadShort, "short read error");
    }
    check(f.svc.stats.bytes == 0 && f.shot()->peak > 0, "short read poisoned cache");
}

static void race() {
    Fixture f;
    GateReader gated(f.r);
    core::CancelToken a, b;
    auto job = std::async(std::launch::async, [&] {
        try {
            f.svc.prepare(gated, *f.idx, f.idx->candidates.front(), {}, &a);
            return false;
        } catch (const core::EngineError& e) {
            return e.code() == core::ErrorCode::Cancelled;
        }
    });
    gated.entered.get_future().wait();
    a.cancel();
    b.cancel();
    gated.release.set_value();
    check(job.get() && f.svc.stats.bytes == 0, "cancelled read published");
    try {
        f.svc.prepare(f.r, *f.idx, f.idx->candidates.front(), {}, &b);
        throw std::runtime_error("B accepted");
    } catch (const core::EngineError& e) {
        check(e.code() == core::ErrorCode::Cancelled, "B failure");
    }
    check(f.shot()->peak > 0, "C cancelled");
    // Hold a completed A off the publication thread while B and C are submitted.
    std::promise<void> readyA, releaseA;
    std::atomic<unsigned> desired{1};
    std::array<unsigned, 4> outputs{}; // audio, progress, export, drag
    auto publish = [&](unsigned serial) {
        stable::Token current, done;
        current.stamp.serial = desired.load();
        done.stamp.serial = serial;
        if (stable::accepts(current, done))
            outputs.fill(serial);
    };
    auto late = std::async(std::launch::async, [&] {
        f.shot();
        readyA.set_value();
        releaseA.get_future().wait();
        publish(1);
    });
    readyA.get_future().wait();
    desired = 2;
    Macros m;
    m.punch = 0.8;
    f.shot(0, m);
    desired = 3;
    m.identity = 0.2;
    f.shot(0, m);
    publish(2);
    publish(3);
    releaseA.set_value();
    late.get();
    check(outputs == std::array<unsigned, 4>{3, 3, 3, 3}, "late A overwrote C");
}

static void selection() {
    Fixture f;
    std::vector<rendering::SourceMaterial> pool;
    for (auto& c : f.idx->candidates)
        pool.push_back(f.svc.material(f.r, *f.idx, c, {}));
    std::erase_if(pool, [](const auto& m) { return m.prepared->activeRms < 0.005; });
    check(pool.size() >= 2, "needs two audible shots");
    auto best = std::max_element(pool.begin() + 1, pool.end(), [&](auto& a, auto& b) {
        return rendering::compareEvents(pool.front().prepared->renderedFeatures,
                                        a.prepared->renderedFeatures)
                   .score < rendering::compareEvents(pool.front().prepared->renderedFeatures,
                                                     b.prepared->renderedFeatures)
                                .score;
    });
    std::swap(pool.back(), *best);
    auto e = pool.back().prepared->renderedFeatures;
    e.strength = 1;
    pool.back().timbre.bandEnergy = pool.front().prepared->renderedFeatures.bandEnergy;
    pool.front().timbre.bandEnergy = e.bandEnergy;
    analysis::TargetAnalysis target;
    target.durationFrames = fs;
    target.events = {e};
    auto ready = rendering::renderResynth(target, pool, fs, 1, {});
    check(ready.ok && ready.placements[0].chosenCandidateId != pool.front().candidateId &&
              ready.placements[0].matchError < 1e-12,
          "rendered selection");
    for (size_t i = 0; i < pool.size(); ++i) {
        auto& c = *std::find_if(f.idx->candidates.begin(), f.idx->candidates.end(),
                                [&](auto& c) { return c.id == pool[i].candidateId; });
        auto w = analysis::gatherWindow(f.r, f.idx->probes[c.binIndex], c.attack);
        pool[i].localHit = w.hit;
        pool[i].zeroPadTailFrames = w.zeroPadTailFrames;
        pool[i].parts = core::ref::split(w.pcm, fs);
        pool[i].prepared.reset();
    }
    auto parts = rendering::renderResynth(target, pool, fs, 1, {});
    check(parts.ok && parts.pcm == ready.pcm &&
              parts.placements[0].chosenCandidateId == ready.placements[0].chosenCandidateId &&
              parts.placements[0].matchError == ready.placements[0].matchError,
          "parts parity");
    auto duplicate = pool.back();
    duplicate.candidateId = "later-tie";
    auto tiePool = std::array{pool.back(), duplicate};
    check(rendering::renderResynth(target, tiePool, fs, 1, {}).placements.at(0).chosenCandidateId ==
              tiePool.front().candidateId,
          "tie order");
    auto stale = f.svc.material(f.r, *f.idx, f.idx->candidates.front(), {});
    Macros changed;
    changed.decay = 0.15;
    auto staleResult = rendering::renderResynth(target, std::span(&stale, 1), fs, 1, changed);
    check(!staleResult.ok && !staleResult.reason.empty(), "stale prepared shot");
    std::cout << "chosen " << ready.placements[0].chosenCandidateId << " score "
              << ready.placements[0].matchError << "\n";
}

static void temporal() {
    Event target;
    target.bandEnergy[0] = 1;
    target.observedMs = 100;
    target.totalEnergy = 1;
    target.bandEnvNorm = {{{1}}, {{0.5}}, {{0.1}}, {{0.01}}};
    auto wrong = target;
    wrong.bandEnvNorm[1][0] = 1;
    wrong.attackRatio = 0.9;
    check(rendering::compareEvents(target, target).score == 0 &&
              rendering::compareEvents(wrong, target).score > 0,
          "temporal score");
    auto shortOne = target;
    shortOne.bandEnvNorm.resize(1);
    shortOne.observedMs = 5;
    check(rendering::compareEvents(shortOne, target).score > 0, "short shot favored");
    Event legacy;
    legacy.bandEnergy[3] = 1;
    check(rendering::compareEvents(legacy, target).score == 1, "energy only");
    check(!std::isfinite(rendering::compareEvents(Event{}, target).score), "empty evidence");
}

static void correction() {
    check(rendering::envelopeDeltaDb(0.1,0.1)==0 && rendering::envelopeDeltaDb(0,1)==0 &&
          std::abs(rendering::envelopeDeltaDb(0.2,0.1)+6.020599913279624)<1e-12,"relative dB");
    PCM x(1, Signal(fs / 4));
    for (int i = 0; i < fs / 4; ++i)
        x[0][i] = 0.2 * std::pow(10., -double(i) / (fs * 0.1)) *
                  std::cos(2 * std::numbers::pi * 3000 * i / fs);
    auto m = direct(x, fs);
    Event e = m.prepared->renderedFeatures;
    e.strength = 1;
    auto corrected = render(m, e), bypass = render(m, e, fs, fs, 0);
    check(corrected.ok && bypass.ok, "isolation failed");
    auto pl = corrected.placements.front();
    check(std::abs(pl.minDb) + std::abs(pl.maxDb) < 1e-10, "double attenuation");
    auto measured = analysis::measureEvent(corrected.pcm, fs, 0, fs / 4);
    check(measured.bandDecayMeasured[2] && std::abs(measured.bandDecayMs[2] - 100) <= 5, "T20");
    std::cout << "T20 input/output " << e.bandDecayMs[2] << "/" << measured.bandDecayMs[2] << " ms\n";
    e.bandPower.clear();
    auto longer = e, shorter = e;
    for (auto& row : longer.bandEnvNorm)
        for (auto& v : row)
            v = std::sqrt(v);
    for (auto& row : shorter.bandEnvNorm)
        for (auto& v : row)
            v *= v;
    auto p = render(m, longer).placements.front(), q = render(m, shorter).placements.front();
    check(p.maxDb > 0 && p.maxDb <= 6 && q.minDb < 0 && q.minDb >= -12, "gain direction or bounds");
}

static void strength() {
    auto m = direct(fixture(), fs);
    auto e = m.prepared->renderedFeatures;
    e.strength = 1;
    auto full = render(m, e, fs, fs, 0);
    e.strength = 0.5;
    auto half = render(m, e, fs, fs, 0);
    check(full.ok && half.ok, "strength render");
    double gain = std::min(0.1 / m.prepared->activeRms, 0.85 / m.prepared->peak);
    for (size_t i = 0; i < full.pcm[0].size(); ++i)
        check(full.pcm[0][i] == 2 * half.pcm[0][i] &&
                  std::abs(full.pcm[0][i] - gain * m.prepared->pcm[0][i]) < 1e-12,
              "strength applied twice");
    for (double f : {0., 0.7, 1.})
        check(rendering::validateFidelity(f) == f, "valid fidelity");
    for (double f :
         {70., std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()}) {
        try {
            render(m, e, fs, fs, f);
            throw std::runtime_error("invalid fidelity");
        } catch (const core::EngineError& err) {
            check(err.code() == core::ErrorCode::FidelityInvalid, "wrong error");
        }
    }
}

static void rates() {
    for (int hz : {44100, 48000})
        for (int th : {44100, 48000})
            for (int channels : {1, 2}) {
                int lead = hz / 500;
                PCM x(channels, Signal(hz / 4));
                x[0][lead] = 0.7;
                if (channels == 2)
                    x[1][lead] = -0.7;
                auto m = direct(x, hz, lead);
                auto e = m.prepared->renderedFeatures;
                e.strength = 1;
                e.onsetFrame = th / 7;
                auto out = render(m, e, hz, th, 0);
                auto expected = std::llround(double(e.onsetFrame) * hz / th);
                check(out.ok && int(out.pcm[0].size()) == std::llround(double(th / 2) * hz / th) &&
                          out.placements[0].outputOnsetFrame == expected,
                      "rate placement");
                auto& y = out.pcm[0];
                check(std::max_element(y.begin(), y.end()) - y.begin() == expected, "impulse shifted");
                io::MemorySourceReader reader(out.pcm, hz, core::Role::Target);
                auto ta = analysis::analyzeTarget(reader);
                check(ta.events.size() == 1 &&
                          std::abs(ta.events.front().onsetFrame - expected) <= hz / 200,
                      "redetection");
            }
    PCM pair(1, Signal(fs / 2));
    pair[0][0] = 0.75;
    pair[0][fs / 20] = 0.8;
    io::MemorySourceReader reader(pair, fs, core::Role::Target);
    auto measured = analysis::analyzeTarget(reader);
    check(measured.events.size() == 2, "boundary double hit");
    const auto& first = measured.events.front();
    check(first.onsetFrame == 0 && measured.events.back().onsetFrame == fs / 20 &&
              first.observedMs == 50 && first.bandEnvNorm.back()[2] == 0,
          "next onset contaminated tail");
    auto m = direct(pair, fs);
    auto edge = first;
    edge.onsetFrame = fs / 2 - 1;
    auto last = render(m, edge, fs, fs, 0);
    check(last.placements.size() == 1 && last.pcm[0].back() > 0 &&
              std::count_if(last.pcm[0].begin(), last.pcm[0].end(), [](double x) { return x != 0; }) ==
                  1,
          "last-frame wrap");
}

static void silence() {
    auto m = direct(PCM(1, Signal(fs / 4)), fs);
    Event e;
    e.bandEnergy[0] = 1;
    e.strength = 1;
    auto out = render(m, e);
    check(!out.ok && out.status == core::ErrorCode::Silent, "silent source");
    for (auto& ch : out.pcm)
        for (double x : ch)
            check(x == 0, "PURE");
    auto valid = direct(fixture(), fs);
    auto ta = analysis::TargetAnalysis{};
    ta.durationFrames = fs;
    ta.silent = true;
    check(rendering::renderResynth(ta, {}, fs, 1, {}).status == core::ErrorCode::TargetSilent,
          "silent target");
    ta.silent = false;
    check(rendering::renderResynth(ta, {}, fs, 1, {}).status == core::ErrorCode::TargetNoEvents,
          "no events");
    ta.events = {e};
    check(rendering::renderResynth(ta, {}, fs, 1, {}).status == core::ErrorCode::Silent, "empty pool");
    check(render(valid, e).peak <= 0.95 + 1e-12, "peak cap");
}

static void normal() {
    Fixture f;
    auto kit = app::buildActiveKit(f.r, *f.idx, {}, 42, 0, nullptr, false, {}, {}, nullptr, &f.svc);
    for (auto& slot : kit.slots) {
        auto c = std::find_if(f.idx->candidates.begin(), f.idx->candidates.end(),
                              [&](auto& v) { return v.id == slot.candidateId; });
        check(c != f.idx->candidates.end(), "slot ID");
        auto w = analysis::gatherWindow(f.r, f.idx->probes[c->binIndex], c->attack);
        auto parts = core::ref::split(w.pcm, fs);
        check(rendering::renderMaterial(w, parts, fs, {}, slot.shot->lengthFrames) == slot.shot->pcm,
              "Normal PCM");
    }
}

static int bench(const char* path) {
    using Clock = std::chrono::steady_clock;
    for (int run = 0; run < 3; ++run) {
        Service service;
        io::WavSourceReader reader(path, core::Role::Source);
        for (int warm = 0; warm < 2; ++warm) {
            const auto start = Clock::now();
            auto idx = service.scan(reader);
            for (auto& c : idx->candidates)
                service.prepare(reader, *idx, c, {});
            double ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
            auto& s = service.stats;
            std::cout << "run " << run << " warm " << warm << " candidates " << idx->candidates.size()
                      << " ms " << ms << " indexReads " << s.sourceIndexReads << " windowReads "
                      << s.reads << " windowFrames " << s.frames << " splits " << s.splits << " renders "
                      << s.renders << " measures " << s.measurements << " shotHits " << s.shotHits
                      << " bytes " << s.bytes << " evictions " << s.evictions << "\n";
        }
    }
    return 0;
}

int main(int argc, char** argv) {
    if (argc == 3 && std::string_view(argv[1]) == "--bench")
        return bench(argv[2]);

    void (*tests[])() = {repeat,   invalidate, keys,     eviction, race,    selection,
                         temporal, correction, strength, rates,    silence, normal};
    int failed = 0;
    for (int i = 0; i < 12; ++i) {
        try {
            tests[i]();
            std::cout << "SP0-" << (i < 9 ? "0" : "") << i + 1 << " assertions passed\n";
        } catch (const std::exception& e) {
            ++failed;
            std::cerr << "SP0-" << i + 1 << " FAIL " << e.what() << "\n";
        }
    }
    return failed ? 1 : 0;
}
