#include "dsp.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
using namespace drum;
using Clock=std::chrono::steady_clock;
int checks=0;
void check(bool pass,const char* name){
    if(!pass) throw std::runtime_error(name);
    ++checks;
    std::cout<<"PASS "<<name<<"\n";
}
template<class F> bool rejects(F fn){
    try{fn();}catch(const std::invalid_argument&){return true;}
    return false;
}
double energy(View x){double e=0;for(double v:x)e+=v*v;return e;}
int main(int argc,char** argv) try {
    if(argc==4){ // Test-only binary interface. Mono f64 input, contiguous S,T,N planes.
        int fs=std::stoi(argv[1]);
        std::ifstream file(argv[2],std::ios::binary|std::ios::ate);
        auto bytes=std::streamoff(file.tellg());
        if(bytes<=0 || bytes>96000*8 || bytes%8) throw std::runtime_error("bad length");
        Signal x(size_t(bytes/8),0.);
        file.seekg(0); file.read(reinterpret_cast<char*>(x.data()),bytes);
        if(!file) throw std::runtime_error("read");
        auto q=split({x},fs)[0];
        std::ofstream dst(argv[3],std::ios::binary);
        for(auto buf:{&q.s,&q.t,&q.n})dst.write(reinterpret_cast<const char*>(buf->data()),bytes);
        dst.close();
        return dst?0:1;
    }
    if(argc!=1)return 2;
#ifdef _MSC_VER
    std::cout<<"MSVC "<<_MSC_VER<<"\n";
#endif
    for(int fs:{44100,48000}){
        std::cout<<"fs "<<fs<<"\n";
        const int n=fs/2+37,mid=fs/4;
        Signal hit(n),tone(n),rev(n),zero(n);
        hit[mid]=.9;
        for(int i=0;i<n;++i){
            tone[i]=.4*std::sin(6.283185307179586*933*i/fs);
            rev[i]=-hit[i];
        }
        auto start=Clock::now();
        auto p=split({hit,rev},fs);
        std::cout<<"stereo_0.5s_ms "<<std::chrono::duration<double,std::milli>(Clock::now()-start).count()<<"\n";
        check(p.size()==2 && p[0].t.size()==size_t(n),"unaligned length");
        double err=0,anti=0;
        for(int i=0;i<n;++i){
            err=std::max(err,std::abs(p[0].s[i]+p[0].t[i]+p[0].n[i]-hit[i]));
            anti=std::max(anti,std::abs(p[0].t[i]+p[1].t[i]));
        }
        check(err<1e-10,"reconstruction");
        check(anti<1e-10 && p[0].t[mid]>.75,"stereo anti-phase T");
        auto q=split({tone},fs);
        check(energy(q[0].s)>.78*energy(tone),"stationary probe in S");
        auto sil=split({zero},fs);
        check(energy(sil[0].s)+energy(sil[0].t)+energy(sil[0].n)==0,"no signal invented");
        auto out=preview(p,fs,mid,fs/8,{});
        check(out[0].front()==0 && out[0].back()==0 && out[0][fs/500]>.8,"2 ms pre-roll and fades");
        check(std::abs(out[0][fs/500]+out[1][fs/500])<1e-10 &&
              *std::max_element(out[0].begin(),out[0].end())<=.9500001,"linked sample peak");
        auto weak=preview(p,fs,mid,fs/8,{.1,.6,.1});
        check(weak[0][fs/500]>.8,"T survives short decay");
        auto dr=describe(p[0],fs,mid);
        auto dt=describe(q[0],fs,mid);
        auto small=p[0];
        for(auto b:{&small.s,&small.t,&small.n}) for(auto& v:*b)v*=.3;
        std::array bank{dt,dr,dr};
        auto m=closest(bank,describe(small,fs,mid));
        check(m.index==1 && m.error<1e-20,"gain invariance and stable tie");
        check(rejects([&]{describe(sil[0],fs,mid);}),"silent descriptor excluded");
        check(rejects([&]{preview(p,fs,-1,8,{});}),"invalid range");
        check(rejects([&]{preview(p,fs,0,8,{1.01,.5,.5});}),"invalid knob");
        check(rejects([&]{split({hit,Signal(5)},fs);}),"unequal channels");
        check(rejects([&]{split({Signal(2*fs+1)},fs);}),"long buffer rejected");
        check(rejects([&]{split({{std::numeric_limits<double>::quiet_NaN()}},fs);}),"NaN rejected");
        for(int len:{1,17,257,fs/20}){
            auto edge=split({Signal(len,.25)},fs);
            check(edge[0].n.size()==size_t(len) && std::isfinite(edge[0].n.back()),"short buffer");
        }
        Scan a(fs),b(fs); std::vector<Probe> va,vb;
        a.push(hit,rev,va); a.finish(va);
        for(int j=0;j<n;j+=137){
            int len=std::min(137,n-j);
            b.push(View(hit).subspan(j,len),View(rev).subspan(j,len),vb);
        }
        b.finish(vb);
        check(va.size()==vb.size() && va.back().bin==37,"scan partial final bin");
        bool same=true;
        for(size_t i=0;i<va.size();++i)same=same && va[i].start==vb[i].start &&
            va[i].rms==vb[i].rms && va[i].novelty==vb[i].novelty && va[i].crest==vb[i].crest;
        check(same && va[25].novelty>0,"scan chunk invariance and antiphase");
    }
    {
        constexpr int fs=48000;
        Signal raw(fs*2);
        raw[173]=.008;
        raw[fs+58]=.90;
        raw[fs+1451]=.89;
        Scan s(fs);
        std::vector<Probe> v;
        s.push(raw,{},v);s.finish(v);
        auto list=shortlist(v,2);
        check(list.size()==2 && list[0].start==0 && list[1].start==fs,"quiet section plus loud section, exclude double");
        check(refine(raw,{},v[0])==173 && refine(raw,{},v[100])==fs+58,"two within-bin onsets");
        auto empty=v;
        for(auto& b:empty) b.rms=0;
        check(shortlist(empty).empty(),"silence gives no candidate");
        Scan st(fs);
        std::vector<Probe> flat;
        for(int i=0;i<2*fs;++i)raw[i]=.28*std::sin(6.283185307179586*700*i/fs);
        st.push(raw,{},flat); st.finish(flat);
        auto other=shortlist(flat,2);
        check(other.size()==2 && !other[0].attack && !other[1].attack,"sustained fallback");
        Signal border(fs/5);
        border[0]=.71;
        auto q=split({border},fs);
        auto clip=preview(q,fs,0,fs/8,{});
        check(clip[0][fs/500]>.5 && clip[0][0]==0,"first-sample impact protected");
        check(rejects([&]{shortlist(v,0);}),"invalid region count");
    }
    Scan longScan(48000); std::vector<Probe> rows;
    rows.reserve(60000);
    Signal page(48000,.125);
    auto start=Clock::now();
    for(int i=0;i<600;++i)longScan.push(page,page,rows);
    longScan.finish(rows);
    std::cout<<"600s_scan_ms "<<std::chrono::duration<double,std::milli>(Clock::now()-start).count()
             <<" descriptor_bytes "<<rows.size()*sizeof(Probe)<<"\n";
    auto selected=shortlist(rows);
    check(selected.size()==12,"600s default region coverage");
    check(rows.size()==60000 && rows.back().start==28800000-480,"600s positions");
    check(rejects([&]{longScan.push(Signal(1),{},rows);}),"600s plus one rejected");
    check(rejects([]{split({{0.}},96000);}),"unsupported internal rate");
    std::cout<<checks<<" checks passed\n";
    return 0;
} catch(const std::exception& e){std::cerr<<"FAIL "<<e.what()<<"\n"; return 1;}
