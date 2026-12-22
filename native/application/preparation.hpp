#pragma once
#include "session.hpp"
#include "shot_imprint.hpp"
#include "shot_shape.hpp"
#include <list>
#include <mutex>
#include <semaphore>
#include <unordered_map>
#include <variant>

namespace d2::app {
class PreparationService {
public:
    using Shot = std::shared_ptr<const rendering::PreparedShot>;
    using Component = std::shared_ptr<const session::CachedComponent>;
    using Target = std::shared_ptr<const analysis::TargetAnalysis>;
    using BaseScan = std::shared_ptr<const analysis::BaseSourceScan>;
    using Index = std::shared_ptr<const analysis::SourceIndex>;

    struct Stats {
        std::atomic<size_t> reads{}, frames{}, splits{}, renders{}, measurements{}, targets{},
            componentHits{}, shotHits{}, targetHits{}, evictions{}, bytes{}, indexCalls{}, indexHits{},
            componentMisses{}, shotMisses{}, componentEvictions{}, shotEvictions{}, sourceIndexReads{},
            sourceIndexFrames{}, targetReads{}, targetFrames{}, cancellations{}, discarded{},
            published{}, componentBytes{}, shotBytes{},
            // SOUND-P1 separated scan/feature/select counters
            baseScans{}, baseScanHits{}, featureMeasures{}, featureHits{}, selectCalls{}, selectHits{};
    } stats;

    explicit PreparationService(size_t budget = 128u << 20) : budget_(budget) {}
    Shot prepare(const io::SourceReader&, const analysis::SourceIndex&, const analysis::CandidateEntry&,
                 const rendering::MacroSettings&, core::CancelToken* = nullptr, int length = 0,
                 const rendering::ImprintSettings& imprint = {});
    // SOUND-P2/P3/P5: assemble Body + auxiliary layers + common P3 shaping + P5 imprint in 128 MiB LRU.
    Shot prepareAssembled(const io::SourceReader&, const analysis::SourceIndex&,
                          const rendering::ShotPlan&, const rendering::MacroSettings&,
                          core::CancelToken* = nullptr, int length = 0,
                          const std::array<std::optional<rendering::LayerPick>, 4>& fallbacks = {},
                          rendering::ShapeVersion shape = rendering::ShapeVersion::ShapeV1,
                          const rendering::ImprintSettings& imprint = {},
                          const std::optional<rendering::ImprintRange>& preferredEnvelopeDonor = std::nullopt);
    // SOUND-P2/P3/P5: on-demand single-layer audition buffer (All = final P5 shaped; individual = pre-shape).
    drum::Channels auditionLayer(const io::SourceReader&, const analysis::SourceIndex&,
                                 const rendering::ShotPlan&, std::optional<rendering::Layer> onlyLayer,
                                 const rendering::MacroSettings&, core::CancelToken* = nullptr,
                                 rendering::ShapeVersion shape = rendering::ShapeVersion::ShapeV1,
                                 const rendering::ImprintSettings& imprint = {});
    BaseScan scanBase(const io::SourceReader&, core::CancelToken* = nullptr);
    Index scan(const io::SourceReader&, const analysis::IndexOptions& = {},
               core::CancelToken* = nullptr);
    Target target(const io::SourceReader&, core::CancelToken* = nullptr);
    rendering::SourceMaterial material(const io::SourceReader&, const analysis::SourceIndex&,
                                       const analysis::CandidateEntry&, const rendering::MacroSettings&,
                                       core::CancelToken* = nullptr,
                                       rendering::AssemblyVersion assembly = rendering::AssemblyVersion::LayersV1,
                                       rendering::ShapeVersion shape = rendering::ShapeVersion::ShapeV1,
                                       const rendering::ImprintSettings& imprint = {});
    // SOUND-P5.5 A4: shared lazy Transfer surface-variant provider (used by GUI, CLI & session restore).
    rendering::TransferSurfaceProviderFn makeTransferSurfaceProvider(
        const io::SourceReader&, const analysis::SourceIndex&, const rendering::MacroSettings&,
        core::CancelToken* = nullptr,
        rendering::AssemblyVersion assembly = rendering::AssemblyVersion::LayersV1,
        rendering::ShapeVersion shape = rendering::ShapeVersion::ShapeV1,
        const rendering::ImprintSettings& imprint = {});

private:
    using Value = std::variant<Component, Shot>;
    struct Entry {
        std::string key;
        Value value;
        size_t bytes;
    };
    // A session has one preparation lane. Only its owner accesses the LRU.
    // Internal *Locked helpers prevent re-entering lane_! (SOUND-P1 §6.1)
    struct Lane {
        void lock() { permit.acquire(); }
        void unlock() { permit.release(); }
        std::binary_semaphore permit{1};
    } lane_;
    size_t budget_;
    std::list<Entry> entries_;
    std::unordered_map<std::string, std::list<Entry>::iterator> index_;
    std::string targetKey_;
    Target target_;

    // Separated immutable base scan + per-input bounded pure feature cache + selection cache
    std::string baseScanKey_;
    BaseScan baseScan_;
    std::string featureInputKey_;
    std::unordered_map<std::string, analysis::MeasuredCandidate> featureCache_;
    std::string sourceIndexKey_;
    Index sourceIndex_;
    std::string unprotectedIndexKey_;
    Index unprotectedIndex_;

    // SOUND-P5 / P5.5 lightweight SOURCE-level caches (fixed unprotected base selection, independent of slot swaps & m!)
    std::string imprintEnvKey_;
    std::optional<rendering::CommonKitEnvelope> commonEnvCache_;
    std::array<std::optional<rendering::RoleGapGoal>, 4> roleGoalCache_{};
    std::unordered_map<std::string, rendering::ImprintPlan> imprintPlanCache_;

    Value* find(const std::string&);
    void insert(std::string, Value, size_t);
    BaseScan scanBaseLocked(const io::SourceReader&, core::CancelToken*);
    Index scanLocked(const io::SourceReader&, const analysis::IndexOptions&, core::CancelToken*);
    Component getComponentLocked(const io::SourceReader&, const analysis::SourceIndex&,
                                 const analysis::CandidateEntry&, core::CancelToken*);
    Shot prepareSingleLocked(const io::SourceReader&, const analysis::SourceIndex&,
                             const analysis::CandidateEntry&, const rendering::MacroSettings&,
                             core::CancelToken*, int length);
    Shot finalizeImprintLocked(const io::SourceReader&, const analysis::SourceIndex&,
                               const Shot& preP5Shot, const rendering::ShotPlan& plan,
                               const rendering::MacroSettings& m, int length,
                               rendering::ShapeVersion shape,
                               const rendering::ImprintSettings& imprint,
                               const std::optional<rendering::ImprintRange>& preferredEnvelopeDonor,
                               core::CancelToken* cancel);
};
} // namespace d2::app
