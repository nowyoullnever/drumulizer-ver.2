#include "contracts.hpp"
#include <iostream>
#include <limits>
#include <numeric>
using namespace lab;
int passed=0;
void expect(bool a,const char* message) {
    if(!a) throw std::runtime_error(message);
    ++passed; std::cout<<"PASS "<<message<<"\n";
}
template<class F> bool rejected(F f) {
    try {f();} catch (const std::exception&) {return true;}
    return false;
}
int main() try {
    using enum Decision;
    for (int fs:{44100,48000}) {
        std::cout<<"fs="<<fs<<"\n";
        for (Role role:{Role::Source,Role::Target}) {
            const Frame min=fs/(role==Role::Source?20:10);
            const Frame max=fs*(role==Role::Source?600:30);
            expect(decide(role,fs,min,0,min)==Ready,"minimum");
            expect(decide(role,fs,min,0,min-1)==TooShort,"one frame short");
            expect(decide(role,fs,max,0,max)==Ready,"maximum");
            expect(decide(role,fs,max+1,0,max+1)==SelectRange,"one frame over");
            expect(decide(role,fs,max+1,1,max+1)==Ready,"cropped");
            expect(decide(role,fs,max,-1,max)==Invalid,"negative");
        }
        const int n=fs/20; drum::Signal in(n);
        auto read=[&](Frame pos,int size,drum::Channels& out,int dst) {
            std::copy_n(in.begin()+pos,size,out[0].begin()+dst);
            for(int i=0;i<size;++i)out[1][dst+i]=-in[pos+i];
            return size;
        };
        for (int hit:{0,n-1}) {
            std::fill(in.begin(),in.end(),0.); in[hit]=.68;
            drum::Probe b{hit==0?0:n-fs/100,fs/100,0,0,0};
            auto w=gather(fs,2,n,b,true,read);
            expect(w.base+w.hit==hit,"file position");
            auto a=variants(w,fs,{});
            auto c=drum::preview(drum::split(w.pcm,fs),fs,w.hit,fs/5,{});
            expect(a[2]==c,"C equals Lab");
            auto gains=matchAudition(a,fs);
            bool ok=true;double previous=0;
            for (int k=0;k<4;++k) {
                double e=0;
                for (int i=0;i<fs/5;++i) {
                    const double v=a[k][0][i];
                    ok &= std::abs(v+a[k][1][i])<1e-10 && std::abs(v)<=.95000001;
                    if(i>=fs/500 && i<fs/500+fs/10)e+=v*v;
                }
                ok &= gains[k]<=1 && e>0 && (k==0||std::abs(e-previous)<1e-9);
                ok &= std::abs(a[k][0][fs/500])>.4;
                previous=e;
            }
            expect(ok,"aligned RMS ceiling antiphase");
        }
        expect(rejected([&]{gather(fs,2,n,{0,5,0,0,0},true,
            [](auto,auto,auto&,auto){return 0;});}),"short read rejected");
        Set silent;for(auto& a:silent)a={{}};for(auto& a:silent)a[0].resize(fs/5);
        expect(rejected([&]{matchAudition(silent,fs);}),"no silence amplification");
    }
    expect(weights(0,0)[0]==1,"center");
    expect(weights(-1,-1)[1]==1 && weights(1,-1)[2]==1 &&
           weights(-1,1)[3]==1 && weights(1,1)[4]==1,"corners");
    bool ok=true;
    for(int x=-50;x<=50;++x) for(int y=-50;y<=50;++y){
        auto v=weights(x/50.,y/50.);
        ok &= std::abs(std::accumulate(v.begin(),v.end(),0.)-1.)<1e-12
              && *std::min_element(v.begin(),v.end())>=0;
    }
    expect(ok,"10201 positions");
    expect(rejected([]{weights(std::numeric_limits<double>::infinity(),0);}),"nonfinite");
    expect(!accept({3,2,1},{2,2,1},false),"old source");
    expect(!accept({3,2,1},{3,1,1},true),"old target");
    expect(accept({3,2,1},{3,1,1},false),"target-independent source view");
    expect(!accept({3,2,2},{3,2,1},true),"old controls");
    std::cout<<passed<<" checks passed\n";
} catch (const std::exception& e) {std::cerr<<e.what()<<"\n";return 1;}
