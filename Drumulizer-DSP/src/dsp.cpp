#include "dsp.hpp"
#include <algorithm>
#include <cmath>
#include <complex>
#include <limits>
#include <numbers>
#include <stdexcept>

namespace drum {
namespace {
constexpr double pi=std::numbers::pi;
using C=std::complex<double>;
using Spectrum=std::vector<C>;
void require(bool ok){ if(!ok) throw std::invalid_argument("DSP input outside contract"); }
void rate(int fs){require(fs==44100 || fs==48000);}
void level(double v){ require(std::isfinite(v) && std::abs(v)<=1.0); }
double unit(double x){return std::clamp(x,0.,1.);}

// Radix-2 offline reference transform, not the production FFT backend.
void transform(Spectrum& a,bool inverse){
    int n=int(a.size());
    for(int i=1,j=0;i<n;++i){
        int b=n>>1;
        while(j&b){j^=b;b>>=1;}
        j^=b;
        if(i<j) std::swap(a[i],a[j]);
    }
    for(int width=2;width<=n;width*=2){
        C step=std::polar(1.,(inverse?2.:-2.)*pi/width);
        for(int k=0;k<n;k+=width){
            C w=1;
            for(int i=k;i<k+width/2;++i){
                C x=a[i], y=w*a[i+width/2];
                a[i]=x+y;
                a[i+width/2]=x-y;
                w*=step;
            }
        }
    }
    if(inverse) for(auto& v:a) v/=double(n);
}

// Upper median for even kernels, zero outside the spectrogram.
double axisMedian(const Signal& m,int center,int stride,int point,int size,int width){
    std::array<double,160> tmp;
    require(width>0 && width<=int(tmp.size()));
    int h=width/2;
    for(int i=0;i<width;++i){
        int d=i-h;
        tmp[i]=(point+d<0 || point+d>=size)?0.:m[center+d*stride];
    }
    std::nth_element(tmp.begin(),tmp.begin()+h,tmp.begin()+width);
    return tmp[h];
}

// Build one RMS magnitude field for L/R, then apply identical real masks to
// the original complex spectra. This avoids anti-phase cancellation during analysis.
Channels extract(const Channels& x,int fs,int n,bool tonal){
    int len=int(x[0].size()), hop=n/8, bins=n/2+1, frames=len/hop+1;
    int timeWidth=fs/(5*hop)+1, freqWidth=500*n/fs+1;
    Signal win(n), mag(frames*bins), norm(len);
    for(int i=0;i<n;++i) win[i]=.5-.5*std::cos(2*pi*i/n);
    std::vector<Spectrum> spectra(x.size(),Spectrum(frames*bins));
    Spectrum buf(n);
    for(int f=0;f<frames;++f){
        int begin=f*hop-n/2;
        for(int i=0;i<n;++i) if(begin+i>=0 && begin+i<len)
            norm[begin+i]+=win[i]*win[i];
        for(size_t c=0;c<x.size();++c){
            for(int i=0;i<n;++i)
                buf[i]=(begin+i>=0 && begin+i<len)?x[c][begin+i]*win[i]:0.;
            transform(buf,false);
            for(int k=0;k<bins;++k){
                spectra[c][f*bins+k]=buf[k];
                mag[f*bins+k]+=std::norm(buf[k]);
            }
        }
    }
    for(auto& m:mag) m=std::sqrt(m/double(x.size()))/(n*.5);
    Channels y(x.size(),Signal(len));
    for(int f=0;f<frames;++f){
        for(int k=0;k<bins;++k){
            int p=f*bins+k;
            double h=axisMedian(mag,p,bins,f,frames,timeWidth);
            double v=axisMedian(mag,p,1,k,bins,freqWidth);
            double vertical=v/(v+h+std::numeric_limits<double>::epsilon());
            double score=tonal?1.-vertical:vertical;
            double u=unit((score-(tonal?.70:.75))/.10);
            double gain=.5-.5*std::cos(pi*u);
            for(auto& a:spectra) a[p]*=gain;
        }
        for(size_t c=0;c<x.size();++c){
            for(int k=0;k<bins;++k) buf[k]=spectra[c][f*bins+k];
            for(int k=1;k<n/2;++k) buf[n-k]=std::conj(buf[k]);
            transform(buf,true);
            for(int i=0;i<n;++i){
                int t=f*hop+i-n/2;
                if(t>=0 && t<len) y[c][t]+=buf[i].real()*win[i]/norm[t];
            }
        }
    }
    return y;
}
void bounds(const Parts& p,int onset,int length){
    require(onset>=0 && length>0 && p.s.size()==p.t.size() && p.s.size()==p.n.size()
        && size_t(onset)+size_t(length)<=p.s.size());
}
}

std::vector<Parts> split(const Channels& pcm,int fs){
    rate(fs);
    require(pcm.size()==1 || pcm.size()==2);
    auto len=pcm.front().size();
    require(len>0 && len<=size_t(2*fs));
    Channels rem=pcm;
    for(auto& ch:rem){
        require(ch.size()==len);
        for(double x:ch) level(x);
        ch.resize(((len+255)/256)*256);
    }
    auto s=extract(rem,fs,2048,true);
    for(size_t c=0;c<rem.size();++c)
        for(size_t i=0;i<rem[c].size();++i) rem[c][i]-=s[c][i];
    auto t=extract(rem,fs,512,false);
    std::vector<Parts> result;
    for(size_t c=0;c<rem.size();++c){
        s[c].resize(len); t[c].resize(len); rem[c].resize(len);
        for(size_t i=0;i<len;++i) rem[c][i]-=t[c][i];
        result.push_back({std::move(s[c]),std::move(t[c]),std::move(rem[c])});
    }
    return result;
}

Scan::Scan(int fs):fs_(fs){rate(fs);}
void Scan::emit(std::vector<Probe>& out){
    double r=std::sqrt(sum_/count_);
    out.push_back({pos_-count_,count_,r,std::max(0.,r-previous_),r>0?peak_/r:0.});
    previous_=r;
    count_=0; sum_=peak_=0;
}
void Scan::push(View l,View r,std::vector<Probe>& out){
    require((r.empty() || l.size()==r.size()) && l.size()<=size_t(fs_*600-pos_));
    for(size_t i=0;i<l.size();++i){
        double a=l[i],b=r.empty()?a:r[i]; level(a); level(b);
        sum_+=(a*a+b*b)*.5;
        peak_=std::max({peak_,std::abs(a),std::abs(b)});
        ++pos_;
        if(++count_==fs_/100) emit(out);
    }
}
void Scan::finish(std::vector<Probe>& out){ if(count_) emit(out); }

std::vector<Candidate> shortlist(std::span<const Probe> bins,int regions){
    require(regions>0 && regions<=64 && bins.size()<=60000);
    std::vector<Candidate> picks;
    int count=int(bins.size());
    auto available=[&](int i){
        for(auto& p:picks) if(std::abs(p.start-bins[i].start)<5*bins[0].bin)return false;
        return true;
    };
    for(int r=0;r<regions;++r){
        int start=r*count/regions,end=(r+1)*count/regions;
        double floor=1e-5;
        for(int i=start;i<end;++i)floor=std::max(floor,bins[i].rms*.01);
        for(bool attack:{true,false}){
            int best=-1;
            double score=-1;
            for(int i=start;i<end;++i){
                const auto& b=bins[i];
                if(b.rms<floor || !available(i))continue;
                double rise=b.novelty/b.rms;
                if(attack && (rise<.18 || (i==0 && b.crest<2)))continue;
                if(!attack && (rise>.15 || i+1==count || bins[i+1].rms<b.rms*.55))continue;
                double s=attack?rise*(1.+std::min(10.,b.crest)*.1)
                               :b.rms/(1.+std::abs(b.rms-bins[i+1].rms)/b.rms);
                if(s>score){best=i;score=s;}
            }
            if(best>=0)picks.push_back({bins[best].start,attack,score});
        }
    }
    return picks;
}

int refine(View l,View r,const Probe& b){
    require((r.empty() || r.size()==l.size()) && b.start>=0 && b.bin>0
        && size_t(b.start)+size_t(b.bin)<=l.size() && l.size()<=28800000);
    auto amp=[&](int i){return std::max(std::abs(l[i]),r.empty()?0.:std::abs(r[i]));};
    double peak=0;
    for(int i=b.start;i<b.start+b.bin;++i)peak=std::max(peak,amp(i));
    for(int i=b.start;i<b.start+b.bin;++i)if(amp(i)>=peak*.25)return i;
    return b.start;
}

Channels preview(const std::vector<Parts>& parts,int fs,int onset,int length,Settings p){
    rate(fs); require(parts.size()==1 || parts.size()==2);
    for(double v:{p.identity,p.punch,p.decay}) require(v>=0 && v<=1);
    const int lead=fs/500;
    require(length>lead+fs/500 && length<=2*fs);
    for(auto& q:parts) bounds(q,onset,length-lead);
    Channels y(parts.size(),Signal(length));
    double peak=0;
    for(int i=0;i<length;++i){
        const int j=onset+i-lead;
        if(j<0) continue;
        double sec=double(std::max(0,i-lead))/fs;
        // Let T bypass body damping. A common microfade bounds both cut edges.
        double fade=unit(std::min(i/(.0004*fs),(length-1-i)/(.002*fs)));
        double a=std::exp(-sec/(.020+.160*p.decay));
        double b=std::exp(-sec/(.010+.120*p.decay));
        double guard=std::exp(-std::max(0.,sec-.018)/(.025+.115*p.decay));
        for(size_t c=0;c<parts.size();++c){
            const auto& q=parts[c];
            double v=fade*((1+.75*p.punch)*guard*q.t[j]
                    +(.15+.85*p.identity)*a*q.s[j]+(.65+.35*p.identity)*b*q.n[j]);
            require(std::isfinite(v));
            peak=std::max(peak,std::abs(v));
            y[c][i]=v;
        }
    }
    if(peak>.95) for(auto& ch:y) for(auto& v:ch) v*=.95/peak;
    return y;
}

// Compare relative S/T/N energies across eight windows, invariant to global gain.
std::array<double,24> describe(const Parts& p,int fs,int onset){
    rate(fs); bounds(p,onset,fs/10);
    constexpr int ms[]={0,2,5,10,16,25,40,65,100};
    std::array<double,24> d{};
    double total=0;
    for(int b=0;b<8;++b) for(int i=onset+fs*ms[b]/1000;i<onset+fs*ms[b+1]/1000;++i){
        double v[]={p.s[i],p.t[i],p.n[i]};
        for(int k=0;k<3;++k){d[3*b+k]+=v[k]*v[k];total+=v[k]*v[k];}
    }
    require(std::isfinite(total) && total>1e-14);
    for(auto& v:d) v=std::sqrt(v/total);
    return d;
}
Match closest(std::span<const std::array<double,24>> pool,const std::array<double,24>& query){
    require(!pool.empty());
    Match best{-1,std::numeric_limits<double>::infinity()};
    for(int i=0;i<int(pool.size());++i){
        double e=0;
        for(int k=0;k<24;++k){double d=query[k]-pool[i][k];e+=d*d;}
        require(std::isfinite(e));
        if(e<best.error) best={i,e};
    }
    return best;
}
}
