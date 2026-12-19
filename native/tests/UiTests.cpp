#include "UiPolicy.hpp"
#include "Ink.hpp"
#include "ErrorText.hpp"
#include <iostream>
using namespace d2::ui::v1;
static_assert(inkset::paper == 0xffe5d5aa && inkset::cobalt == 0xff2755a5);
static_assert(resolve("ko","en-us")==Locale::Ko && resolve("","en-gb")==Locale::En
              && resolve("xx","fr")==Locale::Ko && resolve("en","ko-kr")==Locale::En);
static_assert(tr(Locale::Ko,Key::NewLoop)=="새 루프" && tr(Locale::En,Key::NewLoop)=="New loop");
static_assert(route(false,false,true)==Drop::Reject && route(true,false,true)==Drop::Target
              && route(true,true,false)==Drop::Source && route(false,true,false)==Drop::Source
              && route(true,true,true)==Drop::Reject && route(true,false,false)==Drop::Reject);
static_assert(errorText(d2::core::ErrorCode::Silent)==Key::Silent);
int main(){
    for (int i=0;i<128;++i) {
        const State s{bool(i&1),bool(i&2),bool(i&4),bool(i&8),bool(i&16),bool(i&32),bool(i&64)};
        auto v=variation(s);
        const bool live=(i&15)==10;
        if(v.rhythm!=(live && !(i&16)) || v.kit!=(live && !(i&96))) return 1;
        if(v.enabled()!=(v.label()!=Key::AllLocked)) return 2;
        for(auto out:{Output::Loop,Output::Kit,Output::Stems,Output::Midi,Output::All,Output::Resynth}){
            const bool expect=(i&7)==(out==Output::Resynth?3:2);
            if (accepts(s,out)!=expect) return 3;
        }
    }
    for(int i=1;i<=static_cast<int>(d2::core::ErrorCode::NotFound);++i) {
        auto k=errorText(static_cast<d2::core::ErrorCode>(i));
        if(!k || *k==Key::Unknown) return 4;
    }
    std::cout << copy.size() << " text pairs, 128 states, 768 export checks: PASS\n";
}
