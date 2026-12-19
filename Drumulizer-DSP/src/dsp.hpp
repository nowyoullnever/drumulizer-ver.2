#pragma once
#include <array>
#include <span>
#include <vector>

namespace drum {
using Signal = std::vector<double>;
using View = std::span<const double>;
struct Parts { Signal s, t, n; };
using Channels = std::vector<Signal>;

// Offline only. 44.1 or 48 kHz normalized PCM. 1-2 channels, at most 2 seconds.
std::vector<Parts> split(const Channels& pcm, int fs);
struct Probe { int start; int bin; double rms, novelty, crest; };
// First pass. Input blocks are consecutive and independent. One descriptor per 10 ms.
// Caller retains file-relative locations. Does not retain audio.
class Scan {
    int fs_, pos_=0, count_=0;
    double sum_=0, peak_=0, previous_=0;
    void emit(std::vector<Probe>& out);
public:
    explicit Scan(int fs);
    void push(View left, View right, std::vector<Probe>& out);
    void finish(std::vector<Probe>& out);
};
struct Candidate { int start; bool attack; double score; };
// One attack plus one sustained candidate per time region, if available.
std::vector<Candidate> shortlist(std::span<const Probe> probes,int regions=12);
int refine(View left,View right,const Probe& bin);
struct Settings {
    double identity=.55, punch=.60, decay=.40;
};
// onset is the detected impact. Output includes 2 ms of lead-in (zero if missing).
// Extract the same range
// from each channel. Only final peak protection uses a common stereo gain.
Channels preview(const std::vector<Parts>& parts,int fs,int onset,int length,Settings p);
struct Match { int index; double error; };
// Offline diagnostic for a single reference event: temporal shape only.
std::array<double,24> describe(const Parts& parts,int fs,int onset);
Match closest(std::span<const std::array<double,24>> pool,
              const std::array<double,24>& query);
}
