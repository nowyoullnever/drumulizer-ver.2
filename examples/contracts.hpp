#pragma once
#include "dsp.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <utility>
#include <vector>

// Offline examples. Run on a worker. No device I/O and no implicit codec.
namespace lab {
using Frame = std::int64_t;
enum class Role { Source, Target };
enum class Decision { Ready, SelectRange, TooShort, Invalid };

inline Decision decide(Role role, Frame fs, Frame total, Frame first, Frame end) {
    if (fs < 1 || fs > 768000 || first < 0 || first >= end || end > total)
        return Decision::Invalid;
    const auto n = end - first;
    const int ms = role == Role::Source ? 50 : 100;
    if (n < (fs * ms + 999) / 1000) return Decision::TooShort;
    if (n > fs * (role == Role::Source ? 600 : 30)) return Decision::SelectRange;
    return Decision::Ready;
}

// Nonnegative area coordinates: x right, y down. Order: auto, mech, digital, degraded, alien.
inline std::array<double,5> weights(double x, double y) {
    if (!std::isfinite(x) || !std::isfinite(y)) throw std::invalid_argument("xy");
    x = std::clamp(x,-1.,1.); y = std::clamp(y,-1.,1.);
    const double r = std::max(std::abs(x),std::abs(y));
    if (r == 0) return {1,0,0,0,0};
    const double u = (1 + x/r)*.5, v = (1 + y/r)*.5;
    return {1-r, r*(1-u)*(1-v), r*u*(1-v), r*(1-u)*v, r*u*v};
}

struct Stamp {
    std::uint64_t source, target, controls;
    bool operator==(const Stamp&) const = default;
};
// Must be checked by the sole owner of publication state, not by the worker.
inline bool accept(Stamp current, Stamp done, bool usesTarget) {
    return current.source == done.source && current.controls == done.controls
        && (!usesTarget || current.target == done.target);
}

struct Window {
    drum::Channels pcm;
    Frame base; // Signed, relative to selected SOURCE; may be negative.
    int hit;    // Local index. A preview places this at floor(fs/500).
};

// read(pos,n,dest,offset) must return exactly n valid frames in each channel.
template<class Read>
Window gather(int fs, int channels, Frame length, drum::Probe bin,
              bool attack, Read read) {
    if ((fs != 44100 && fs != 48000) || (channels != 1 && channels != 2)
        || length <= 0 || length > Frame(fs)*600 || bin.start < 0
        || bin.bin <= 0 || bin.bin > fs/100 || Frame(bin.start)+bin.bin > length)
        throw std::invalid_argument("window");
    const int pre=fs/5, count=fs/2;
    const Frame base=Frame(bin.start)-pre;
    const Frame lo=std::max<Frame>(base,0), hi=std::min(length,base+count);
    drum::Channels pcm(channels,drum::Signal(count,0.));
    if (read(lo, int(hi-lo), pcm, int(lo-base)) != hi-lo)
        throw std::runtime_error("short_read");
    if (int(pcm.size())!=channels) throw std::runtime_error("channels");
    for (const auto& ch:pcm) if (int(ch.size())!=count)
        throw std::runtime_error("frames");
    bin.start=pre;
    const int hit=attack ? drum::refine(pcm[0],
        channels==2 ? drum::View(pcm[1]) : drum::View{},bin) : pre;
    return {std::move(pcm),base,hit};
}

using Set = std::array<drum::Channels,4>;
// A: cut, B: common envelope, C: reference, D: C with T on body envelope.
// C is obtained from the unmodified reference. A/B/D use its timing and fades.
inline Set variants(const Window& w,int fs,drum::Settings p) {
    auto parts=drum::split(w.pcm,fs);
    const int count=fs/5, lead=fs/500;
    auto c=drum::preview(parts,fs,w.hit,count,p);
    Set all{c,c,c,c};
    for (size_t ch=0;ch<parts.size();++ch) {
        const auto& q=parts[ch];
        for (int i=0;i<count;++i) {
            const int j=w.hit+i-lead;
            if (j<0) continue;
            const double t=double(std::max(0,i-lead))/fs;
            const double f=std::clamp(std::min(i/(.0004*fs),
                (count-1-i)/(.002*fs)),0.,1.);
            const double a=std::exp(-t/(.020+.160*p.decay));
            const double b=std::exp(-t/(.010+.120*p.decay));
            all[0][ch][i]=f*w.pcm[ch][j];
            all[1][ch][i]=a*all[0][ch][i];
            all[3][ch][i]=f*(a*((1+.75*p.punch)*q.t[j]
                +(.15+.85*p.identity)*q.s[j])+(.65+.35*p.identity)*b*q.n[j]);
        }
    }
    return all;
}

// Same time range for every variant, every channel. Attenuation only.
// Do not overwrite the production buffers with audition-only gain.
inline std::array<double,4> matchAudition(Set& all,int fs) {
    const int from=fs/500,to=from+fs/10;
    if ((fs!=44100 && fs!=48000) || all[0].empty())
        throw std::invalid_argument("format");
    std::array<double,4> rms{}, gains{};
    for (size_t k=0;k<4;++k) {
        if (all[k].size()!=all[0].size()) throw std::invalid_argument("channels");
        for (const auto& ch:all[k]) {
            if (int(ch.size())!=fs/5) throw std::invalid_argument("length");
            for (int i=from;i<to;++i) rms[k]+=ch[i]*ch[i];
            for (double v:ch) if (!std::isfinite(v)) throw std::invalid_argument("pcm");
        }
        rms[k]=std::sqrt(rms[k]/double(all[k].size())/(to-from));
        if (rms[k]<1e-8 || !std::isfinite(rms[k])) throw std::domain_error("silent");
    }
    const double base=*std::min_element(rms.begin(),rms.end());
    double peak=0;
    for (size_t k=0;k<4;++k) {
        gains[k]=base/rms[k];
        for (const auto& ch:all[k]) for (double v:ch)
            peak=std::max(peak,std::abs(v*gains[k]));
    }
    for (size_t k=0;k<4;++k) {
        gains[k]*=peak>.95 ? .95/peak : 1.;
        for (auto& ch:all[k]) for (auto& v:ch) v*=gains[k];
    }
    return gains;
}
}
