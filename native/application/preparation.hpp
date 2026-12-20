#pragma once
#include "session.hpp"
#include <mutex>
#include <semaphore>
#include <variant>

namespace d2::app {
class PreparationService {
public:
    using Shot = std::shared_ptr<const rendering::PreparedShot>;
    using Component = std::shared_ptr<const session::CachedComponent>;
    using Target = std::shared_ptr<const analysis::TargetAnalysis>;
    struct Stats {
        std::atomic<size_t> reads{}, frames{}, splits{}, renders{}, measurements{}, targets{},
            componentHits{}, shotHits{}, targetHits{}, evictions{}, bytes{}, indexCalls{}, indexHits{},
            componentMisses{}, shotMisses{}, componentEvictions{}, shotEvictions{}, sourceIndexReads{},
            sourceIndexFrames{}, targetReads{}, targetFrames{}, cancellations{}, discarded{},
            published{}, componentBytes{}, shotBytes{};
    } stats;

    explicit PreparationService(size_t budget = 128u << 20) : budget_(budget) {}
    Shot prepare(const io::SourceReader&, const analysis::SourceIndex&, const analysis::CandidateEntry&,
                 const rendering::MacroSettings&, core::CancelToken* = nullptr, int length = 0);
    using Index = std::shared_ptr<const analysis::SourceIndex>;
    Index scan(const io::SourceReader&, const analysis::IndexOptions& = {},
               core::CancelToken* = nullptr);
    Target target(const io::SourceReader&, core::CancelToken* = nullptr);
    rendering::SourceMaterial material(const io::SourceReader&, const analysis::SourceIndex&,
                                       const analysis::CandidateEntry&, const rendering::MacroSettings&,
                                       core::CancelToken* = nullptr);

private:
    using Value = std::variant<Component, Shot>;
    struct Entry {
        std::string key;
        Value value;
        size_t bytes;
    };
    // A session has one preparation lane. Only its owner accesses the LRU.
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
    Index sourceIndex_;
    std::string sourceIndexKey_;
    Value* find(const std::string&);
    void insert(std::string, Value, size_t);
};
}
