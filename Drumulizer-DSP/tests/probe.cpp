// Reproducible virtual PCM, not a codec benchmark. No audio is saved.
#include "dsp.hpp"
#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstdint>
#include <iostream>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <psapi.h>
#endif
using namespace drum;
using Clock=std::chrono::steady_clock;
constexpr int fs=48000, samples=fs*600;

double testPoint(int i){
    if(i<0 || i>=samples)return 0;
    uint32_t v=uint32_t(i)+1;
    v^=v>>16;v*=0x7feb352du;v^=v>>15;v*=0x846ca68bu;v^=v>>16;
    // Irregular isolated stress impulses in stationary floor noise.
    return (double(v)/4294967296.-.5)*.03 + ((v&0xfffff)==5432?.7:0.);
}
int main(){
    auto t0=Clock::now();
    Scan scan(fs);
    std::vector<Probe> bins;
    bins.reserve(60000);
    Signal l(8192),r(8192);
    for(int off=0;off<samples;off+=8192){
        int len=std::min(8192,samples-off);
        for(int i=0;i<len;++i){l[i]=testPoint(off+i);r[i]=-.75*l[i];}
        scan.push(View(l).first(len),View(r).first(len),bins);
    }
    scan.finish(bins);
    auto selected=shortlist(bins);
    auto t1=Clock::now();
    size_t attacks=0;
    double checksum=0;
    for(auto entry:selected){
        int before=fs/5;
        Channels local(2,Signal(fs/2));
        for(int j=0;j<fs/2;++j){
            local[0][j]=testPoint(entry.start-before+j);
            local[1][j]=-.75*local[0][j];
        }
        auto info=bins.at(entry.start/(fs/100));
        info.start=before;
        int at=entry.attack?refine(local[0],local[1],info):before;
        if(entry.attack) ++attacks;
        auto parts=split(local,fs);
        auto out=preview(parts,fs,at,fs/5,{});
        if(out.size()!=2 || out[0].size()!=fs/5)return 1;
        for(size_t i=0;i<out[0].size();++i){
            if(std::abs(out[0][i])>.950001 || std::abs(.75*out[0][i]+out[1][i])>1e-9)return 2;
            checksum+=out[0][i]*out[0][i];
        }
    }
    auto t2=Clock::now();
    auto ms=[](auto dt){return std::chrono::duration<double,std::milli>(dt).count();};
    std::cout<<"source_frames "<<samples<<" bins "<<bins.size()<<" candidates "<<selected.size()
             <<" attacks "<<attacks<<"\nscan_incl_fixture_ms "<<ms(t1-t0)
             <<" detailed_ms "<<ms(t2-t1)<<" total_ms "<<ms(t2-t0)<<" checksum "<<checksum<<"\n";
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS pm{};
    if(GetProcessMemoryInfo(GetCurrentProcess(),&pm,sizeof(pm)))
        std::cout<<"peak_working_set_bytes "<<pm.PeakWorkingSetSize<<"\n";
#endif
    return (bins.size()==60000 && attacks>=1 && selected.size()>=12 && selected.size()<=24 &&
        std::isfinite(checksum) && checksum>0)?0:3;
}
