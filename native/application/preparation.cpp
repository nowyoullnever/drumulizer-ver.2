#include "preparation.hpp"
#include <algorithm>
#include <bit>

namespace d2::app {
namespace {
void checkpoint(core::CancelToken* cancel) {
    if (cancel)
        cancel->throwIfCancelled();
}
std::string inputKey(const io::SourceInfo& i, std::string id) {
    core::CacheKey k;
    k.contentFingerprint = i.contentFingerprint;
    k.role = i.role;
    k.firstFrame = i.decodedOrigin + i.firstSourceFrame;
    k.endFrame = i.decodedOrigin + i.endSourceFrame;
    k.sourceHz = i.sourceHz;
    k.engineHz = i.engineHz;
    k.channels = i.channels;
    k.candidateId = std::move(id);
    return k.toString() + "/" + std::to_string(std::bit_cast<uint64_t>(i.commonAttenuation));
}
class CountReader final : public io::SourceReader {
public:
    CountReader(const io::SourceReader& r, std::atomic<size_t>& calls, std::atomic<size_t>& frames)
        : reader(r), calls_(calls), frames_(frames) {}
    const io::SourceInfo& info() const noexcept override { return reader.info(); }
    core::Frame read(core::Frame p, core::Frame n, drum::Channels& dest, int off) const override {
        ++calls_;
        auto got = reader.read(p, n, dest, off);
        frames_ += static_cast<size_t>(std::max<core::Frame>(0, got));
        return got;
    }

private:
    const io::SourceReader& reader;
    std::atomic<size_t>& calls_;
    std::atomic<size_t>& frames_;
};
} // namespace

PreparationService::Value* PreparationService::find(const std::string& key) {
    auto it = index_.find(key);
    if (it == index_.end())
        return nullptr;
    entries_.splice(entries_.begin(), entries_, it->second);
    return &it->second->value;
}

void PreparationService::insert(std::string key, Value value, size_t bytes) {
    bytes += sizeof(Entry) + key.capacity() * 2;
    if (bytes > budget_)
        return;
    while (stats.bytes > budget_ - bytes) {
        auto& old = entries_.back();
        if (std::holds_alternative<Shot>(old.value)) {
            ++stats.shotEvictions;
            stats.shotBytes -= old.bytes;
        } else {
            ++stats.componentEvictions;
            stats.componentBytes -= old.bytes;
        }
        index_.erase(old.key);
        stats.bytes -= old.bytes;
        entries_.pop_back();
        ++stats.evictions;
    }
    entries_.push_front({std::move(key), std::move(value), bytes});
    index_[entries_.front().key] = entries_.begin();
    (std::holds_alternative<Shot>(entries_.front().value) ? stats.shotBytes : stats.componentBytes) +=
        bytes;
    stats.bytes += bytes;
}

PreparationService::Component PreparationService::getComponentLocked(const io::SourceReader& reader,
                                                                     const analysis::SourceIndex& idx,
                                                                     const analysis::CandidateEntry& c,
                                                                     core::CancelToken* cancel) {
    checkpoint(cancel);
    const auto& i = reader.info();
    const auto key = inputKey(i, c.id);
    if (auto hit = find(key)) {
        ++stats.componentHits;
        return std::get<Component>(*hit);
    }
    ++stats.componentMisses;
    CountReader counted(reader, stats.reads, stats.frames);
    auto w = analysis::gatherWindow(counted, idx.probes.at(static_cast<size_t>(c.binIndex)), c.attack);
    checkpoint(cancel);
    auto v = std::make_shared<session::CachedComponent>();
    v->base = w.base;
    v->hitFrame = w.hit;
    v->head = w.zeroPadHeadFrames;
    v->tail = w.zeroPadTailFrames;
    v->windowFrames = static_cast<int>(w.pcm.front().size());
    ++stats.splits;
    v->parts = core::ref::split(w.pcm, i.engineHz);
    checkpoint(cancel);
    size_t componentBytes = sizeof(*v) + v->parts.capacity() * sizeof(drum::Parts);
    for (auto& p : v->parts)
        componentBytes += sizeof(double) * (p.s.capacity() + p.t.capacity() + p.n.capacity());
    Component comp = std::move(v);
    insert(key, comp, componentBytes);
    return comp;
}

PreparationService::Shot PreparationService::prepareSingleLocked(const io::SourceReader& reader,
                                                                 const analysis::SourceIndex& idx,
                                                                 const analysis::CandidateEntry& c,
                                                                 const rendering::MacroSettings& m,
                                                                 core::CancelToken* cancel, int length) {
    checkpoint(cancel);
    const auto& i = reader.info();
    if (idx.decodedOrigin != i.decodedOrigin || idx.contentFingerprint != i.contentFingerprint ||
        idx.firstSourceFrame != i.firstSourceFrame || idx.endSourceFrame != i.endSourceFrame ||
        idx.engineHz != i.engineHz || idx.channels != i.channels || idx.sourceHz != i.sourceHz ||
        i.role != core::Role::Source)
        throw core::EngineError(core::ErrorCode::SourceChanged, "Candidate index differs from SOURCE");
    const auto key = inputKey(i, c.id);
    auto renderKey = key + "/render2/measure1/" + std::to_string(length);
    for (double x : {m.identity, m.punch, m.decay, m.character, m.dirt, m.materialX, m.materialY})
        renderKey += "/" + std::to_string(std::bit_cast<uint64_t>(x));
    if (auto hit = find(renderKey)) {
        ++stats.shotHits;
        return std::get<Shot>(*hit);
    }
    ++stats.shotMisses;
    Component component = getComponentLocked(reader, idx, c, cancel);
    analysis::CandidateWindow w;
    w.base = component->base;
    w.hit = component->hitFrame;
    w.zeroPadHeadFrames = component->head;
    w.zeroPadTailFrames = component->tail;
    ++stats.renders;
    auto shot = std::make_shared<const rendering::PreparedShot>(
        rendering::prepareShot(c.id, i.contentFingerprint, c.attack, w, component->parts, i.engineHz, m,
                               c.timbre, length, &stats.measurements));

    size_t bytes = sizeof(*shot) + shot->pcm.capacity() * sizeof(drum::Signal);
    bytes +=
        (shot->renderedFeatures.bandEnvNorm.capacity() + shot->renderedFeatures.bandPower.capacity()) *
        sizeof(std::array<double, 4>);
    bytes += shot->candidateId.capacity() + shot->sourceFingerprint.capacity() +
             shot->settingsHash.capacity();
    for (auto& ch : shot->pcm)
        bytes += ch.capacity() * sizeof(double);
    checkpoint(cancel);
    insert(renderKey, shot, bytes);
    return shot;
}

PreparationService::Shot PreparationService::prepare(const io::SourceReader& reader,
                                                     const analysis::SourceIndex& idx,
                                                     const analysis::CandidateEntry& c,
                                                     const rendering::MacroSettings& m,
                                                     core::CancelToken* cancel, int length) {
    std::lock_guard owner(lane_);
    return prepareSingleLocked(reader, idx, c, m, cancel, length);
}

PreparationService::Shot PreparationService::prepareAssembled(
    const io::SourceReader& reader, const analysis::SourceIndex& idx,
    const rendering::ShotPlan& plan, const rendering::MacroSettings& m,
    core::CancelToken* cancel, int length,
    const std::array<std::optional<rendering::LayerPick>, 4>& fallbacks,
    rendering::ShapeVersion shape) {
    std::lock_guard owner(lane_);
    checkpoint(cancel);
    const auto& i = reader.info();
    if (idx.decodedOrigin != i.decodedOrigin || idx.contentFingerprint != i.contentFingerprint ||
        idx.firstSourceFrame != i.firstSourceFrame || idx.endSourceFrame != i.endSourceFrame ||
        idx.engineHz != i.engineHz || idx.channels != i.channels || idx.sourceHz != i.sourceHz ||
        i.role != core::Role::Source)
        throw core::EngineError(core::ErrorCode::SourceChanged, "Candidate index differs from SOURCE");

    auto findCand = [&](const std::string& cid) -> const analysis::CandidateEntry* {
        for (const auto& c : idx.candidates) {
            if (c.id == cid) return &c;
        }
        return nullptr;
    };

    const auto* bodyCand = findCand(plan.bodyId);
    if (!bodyCand) {
        throw core::EngineError(core::ErrorCode::NotFound, "Body candidate ID not found in SOURCE index");
    }

    const bool useAssembly =
        (plan.assemblyVersion != rendering::kAssemblySingle) && plan.hasAuxiliaryLayers();
    const bool useShape = (shape == rendering::ShapeVersion::ShapeV1) && !rendering::isNeutralShape(m);

    // Pure legacy single-shot bypass when neither P2 assembly nor active P3 shaping applies!
    if (!useAssembly && !useShape) {
        return prepareSingleLocked(reader, idx, *bodyCand, m, cancel, length);
    }

    const std::string pid =
        plan.planId.empty()
            ? rendering::computePlanId(i.contentFingerprint, i.firstSourceFrame, i.endSourceFrame,
                                       i.engineHz, plan)
            : plan.planId;
    // Distinct cache key for final shaped/assembled shot (SOUND-P3 §5).
    auto finalKey = inputKey(i, plan.bodyId) + "/final/" + pid + "/r" + std::to_string(plan.roleIndex) +
                    "/" + std::string(rendering::shapeVersionString(shape)) + "/render2/measure1/" +
                    std::to_string(length);
    for (double x : {m.identity, m.punch, m.decay, m.character, m.dirt, m.materialX, m.materialY})
        finalKey += "/" + std::to_string(std::bit_cast<uint64_t>(x));
    if (auto hit = find(finalKey)) {
        ++stats.shotHits;
        return std::get<Shot>(*hit);
    }
    ++stats.shotMisses;

    // When P3 shaping is active, prepare internal P2 Body with neutral XY/Character so legacy
    // Material/Character paths don't double-apply with P3 (SOUND-P3 §2.3)!
    const rendering::MacroSettings prepMacros =
        (shape == rendering::ShapeVersion::ShapeV1) ? rendering::neutralShapeMacros(m) : m;

    auto bodyShot = prepareSingleLocked(reader, idx, *bodyCand, prepMacros, cancel, length);
    rendering::PreparedShot preShaped = *bodyShot;
    preShaped.plan = plan;

    if (useAssembly) {
        std::vector<Component> heldComponents;
        std::vector<rendering::LayerContributor> contribs;
        auto addContrib = [&](const std::optional<rendering::LayerPick>& optPk) {
            if (!optPk.has_value()) return;
            for (const auto& existing : contribs) {
                if (existing.candidateId == optPk->candidateId) return;
            }
            const auto* cand = findCand(optPk->candidateId);
            if (!cand) return;
            checkpoint(cancel);
            auto comp = getComponentLocked(reader, idx, *cand, cancel);
            contribs.push_back({cand->id, comp->base, comp->hitFrame, comp->head, comp->tail, &comp->parts});
            heldComponents.push_back(std::move(comp));
        };

        for (int l = 1; l <= 3; ++l) {
            addContrib(plan.layers[static_cast<std::size_t>(l)]);
            addContrib(fallbacks[static_cast<std::size_t>(l)]);
        }

        checkpoint(cancel);
        // Only measure pre-shape if P3 won't immediately re-measure it!
        preShaped = rendering::assembleShot(*bodyShot, plan, contribs, fallbacks, {},
                                            useShape ? nullptr : &stats.measurements);
        preShaped.plan.planId = rendering::computePlanId(
            i.contentFingerprint, i.firstSourceFrame, i.endSourceFrame, i.engineHz, preShaped.plan);
    }

    // Common P3 shaping point (applied ONCE across single, fallback, and assembled paths!).
    rendering::PreparedShot finalShot = preShaped;
    if (shape == rendering::ShapeVersion::ShapeV1) {
        rendering::ShapeInputContext sctx;
        sctx.roleIndex = plan.roleIndex;
        sctx.version = shape;
        sctx.bodyFeatures = bodyCand->sourceFeatures.hasDetailedFeatures ? &bodyCand->sourceFeatures : nullptr;
        sctx.validObsFrames =
            (preShaped.renderedFeatures.observedMs > 0.0)
                ? static_cast<int>(std::llround(preShaped.renderedFeatures.observedMs * i.engineHz / 1000.0))
                : 0;
        finalShot = rendering::applyShotShape(preShaped, m, sctx, cancel, &stats.measurements);
    } else {
        finalShot.shapeVersion = std::string(rendering::kShapeOff);
        finalShot.settings = m;
        finalShot.settingsHash = m.hash();
    }

    auto outPtr = std::make_shared<rendering::PreparedShot>(std::move(finalShot));
    size_t bytes = sizeof(*outPtr) + outPtr->pcm.capacity() * sizeof(drum::Signal);
    bytes += (outPtr->renderedFeatures.bandEnvNorm.capacity() +
              outPtr->renderedFeatures.bandPower.capacity()) *
             sizeof(std::array<double, 4>);
    bytes += outPtr->candidateId.capacity() + outPtr->sourceFingerprint.capacity() +
             outPtr->settingsHash.capacity() + outPtr->plan.planId.capacity() +
             outPtr->shapeVersion.capacity();
    for (auto& ch : outPtr->pcm)
        bytes += ch.capacity() * sizeof(double);

    checkpoint(cancel);
    Shot out = std::move(outPtr);
    insert(finalKey, out, bytes);
    return out;
}

drum::Channels PreparationService::auditionLayer(const io::SourceReader& reader,
                                                 const analysis::SourceIndex& idx,
                                                 const rendering::ShotPlan& plan,
                                                 std::optional<rendering::Layer> onlyLayer,
                                                 const rendering::MacroSettings& m,
                                                 core::CancelToken* cancel,
                                                 rendering::ShapeVersion shape) {
    // Full audition reuses final shaped shot (SOUND-P3 §5)!
    if (!onlyLayer.has_value()) {
        auto full = prepareAssembled(reader, idx, plan, m, cancel, 0, {}, shape);
        return full ? full->pcm : drum::Channels{};
    }
    // Individual layer audition stays pre-shape to inspect actual P2 contributor (SOUND-P3 §5).
    std::lock_guard owner(lane_);
    checkpoint(cancel);
    auto findCand = [&](const std::string& cid) -> const analysis::CandidateEntry* {
        for (const auto& c : idx.candidates) {
            if (c.id == cid) return &c;
        }
        return nullptr;
    };
    const auto* bodyCand = findCand(plan.bodyId);
    if (!bodyCand) return {};
    const rendering::MacroSettings prepMacros =
        (shape == rendering::ShapeVersion::ShapeV1) ? rendering::neutralShapeMacros(m) : m;
    auto bodyShot = prepareSingleLocked(reader, idx, *bodyCand, prepMacros, cancel, 0);

    std::vector<Component> heldComponents;
    std::vector<rendering::LayerContributor> contribs;
    for (int l = 1; l <= 3; ++l) {
        const auto& optPk = plan.layers[static_cast<std::size_t>(l)];
        if (!optPk.has_value()) continue;
        const auto* cand = findCand(optPk->candidateId);
        if (!cand) continue;
        checkpoint(cancel);
        auto comp = getComponentLocked(reader, idx, *cand, cancel);
        contribs.push_back({cand->id, comp->base, comp->hitFrame, comp->head, comp->tail, &comp->parts});
        heldComponents.push_back(std::move(comp));
    }
    return rendering::renderLayerAudition(*bodyShot, plan, contribs, onlyLayer);
}

PreparationService::BaseScan PreparationService::scanBaseLocked(const io::SourceReader& reader,
                                                                core::CancelToken* cancel) {
    checkpoint(cancel);
    const auto bKey = inputKey(reader.info(), std::string(analysis::kBaseScanVersion));
    if (bKey == baseScanKey_ && baseScan_) {
        ++stats.baseScanHits;
        return baseScan_;
    }
    ++stats.baseScans;
    CountReader counted(reader, stats.sourceIndexReads, stats.sourceIndexFrames);
    auto base = std::make_shared<const analysis::BaseSourceScan>(
        analysis::scanBaseSource(counted, cancel));
    checkpoint(cancel);
    baseScanKey_ = bKey;
    baseScan_ = base;
    if (featureInputKey_ != bKey) {
        featureInputKey_ = bKey;
        featureCache_.clear();
    }
    return base;
}

PreparationService::BaseScan PreparationService::scanBase(const io::SourceReader& reader,
                                                          core::CancelToken* cancel) {
    std::lock_guard owner(lane_);
    return scanBaseLocked(reader, cancel);
}

PreparationService::Index PreparationService::scan(const io::SourceReader& reader,
                                                   const analysis::IndexOptions& opts,
                                                   core::CancelToken* cancel) {
    std::lock_guard owner(lane_);
    checkpoint(cancel);
    const auto bKey = inputKey(reader.info(), std::string(analysis::kBaseScanVersion));

    std::vector<std::string> sortedProtected = opts.protectedCandidateIds;
    std::sort(sortedProtected.begin(), sortedProtected.end());
    sortedProtected.erase(std::unique(sortedProtected.begin(), sortedProtected.end()),
                          sortedProtected.end());

    std::string selKey = bKey + "/" + std::string(analysis::selectionVersionString(opts.selection)) +
                         "/" + std::to_string(opts.regions) + "/" +
                         std::to_string(std::bit_cast<uint64_t>(opts.sensitivity)) + "/" +
                         (opts.collectDiagnostics ? "diag1" : "diag0");
    for (const auto& pid : sortedProtected) selKey += "/" + pid;

    if (selKey == sourceIndexKey_ && sourceIndex_) {
        ++stats.indexHits;
        ++stats.selectHits;
        return sourceIndex_;
    }

    auto base = scanBaseLocked(reader, cancel);
    checkpoint(cancel);

    ++stats.indexCalls;
    ++stats.selectCalls;
    CountReader counted(reader, stats.sourceIndexReads, stats.sourceIndexFrames);

    // Per-candidate feature cache bounded to <= 96 entries for the active SOURCE input (SP1-11!).
    analysis::FeatureProviderFn provider;
    if (opts.selection == analysis::SelectionVersion::MultiV1) {
        provider = [&](const drum::Probe& probe, const std::string& cid, bool attack,
                       const std::array<float, 5>& coarseEv, std::uint8_t evMask) -> analysis::MeasuredCandidate {
            const std::string fKey = cid + "/" + std::string(analysis::kFeatureVersion);
            if (auto it = featureCache_.find(fKey); it != featureCache_.end()) {
                ++stats.featureHits;
                auto cached = it->second;
                // Keep cached fine measurements; update coarse evidence mask if newly triggered.
                cached.sourceFeatures.evidenceMask |= evMask;
                return cached;
            }
            ++stats.featureMeasures;
            auto measured = analysis::measureSourceCandidate(counted, *base, probe, attack, coarseEv, evMask);
            if (featureCache_.size() < 96) {
                featureCache_.emplace(fKey, measured);
            }
            return measured;
        };
    }

    auto result = std::make_shared<const analysis::SourceIndex>(
        analysis::selectFromBaseScan(counted, base, opts, cancel, provider));
    checkpoint(cancel);
    sourceIndexKey_ = std::move(selKey);
    return sourceIndex_ = std::move(result);
}

PreparationService::Target PreparationService::target(const io::SourceReader& reader,
                                                      core::CancelToken* cancel) {
    std::lock_guard owner(lane_);
    checkpoint(cancel);
    const auto key = inputKey(reader.info(), "target-measure1");
    if (key == targetKey_ && target_) {
        ++stats.targetHits;
        return target_;
    }
    ++stats.targets;
    CountReader counted(reader, stats.targetReads, stats.targetFrames);
    auto result =
        std::make_shared<const analysis::TargetAnalysis>(analysis::analyzeTarget(counted, cancel));
    checkpoint(cancel);
    targetKey_ = key;
    return target_ = std::move(result);
}

rendering::SourceMaterial PreparationService::material(const io::SourceReader& reader,
                                                       const analysis::SourceIndex& idx,
                                                       const analysis::CandidateEntry& c,
                                                       const rendering::MacroSettings& macros,
                                                       core::CancelToken* cancel,
                                                       rendering::AssemblyVersion assembly,
                                                       rendering::ShapeVersion shape) {
    rendering::SourceMaterial m;
    int bestRole = 0;
    if (c.sourceFeatures.hasDetailedFeatures) {
        float bestAff = -1.0f;
        for (int r = 0; r < 4; ++r) {
            const float a = c.sourceFeatures.affinity[static_cast<std::size_t>(r)];
            if (a > bestAff) {
                bestAff = a;
                bestRole = r;
            }
        }
    }
    if (assembly == rendering::AssemblyVersion::LayersV1 && c.sourceFeatures.hasDetailedFeatures) {
        auto planned = rendering::planShot(idx, c, bestRole, 42, 0, false, nullptr);
        m.prepared = prepareAssembled(reader, idx, planned.plan, macros, cancel, 0, planned.fallbacks, shape);
        m.planId = m.prepared->plan.planId;
    } else if (shape == rendering::ShapeVersion::ShapeV1) {
        rendering::ShotPlan sp;
        sp.bodyId = c.id;
        sp.assemblyVersion = std::string(rendering::kAssemblySingle);
        sp.roleIndex = bestRole;
        sp.planId = rendering::computePlanId(idx.contentFingerprint, idx.firstSourceFrame,
                                             idx.endSourceFrame, idx.engineHz, sp);
        m.prepared = prepareAssembled(reader, idx, sp, macros, cancel, 0, {}, shape);
        m.planId = sp.planId;
    } else {
        m.prepared = prepare(reader, idx, c, macros, cancel);
    }
    m.candidateId = c.id;
    m.sourceFingerprint = idx.contentFingerprint;
    m.impactFrame = m.prepared->impactFrame;
    m.attack = c.attack;
    m.timbre = c.timbre;
    return m;
}
} // namespace d2::app
