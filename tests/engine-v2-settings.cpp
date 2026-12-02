#include "../src/engine/modules/deferred/Settings.h"
#include <cassert>
#include <iostream>
using namespace optlevi::engine::deferred;
int main(){
    unsigned total=0;
    for(unsigned e=0;e<2;++e)for(unsigned p=1;p<=5;++p)
    for(unsigned s=0;s<3;++s)for(unsigned w=0;w<3;++w)for(unsigned t=0;t<3;++t){
        for(unsigned q=0;q<3;++q)for(unsigned f=0;f<2;++f)for(unsigned c=0;c<2;++c){
        Settings a{bool(e),Mode(p),s,w,t,q,bool(f),bool(c)},b;
        assert(a.valid()&&parse(serialize(a),b)&&a.encode()==b.encode());
        assert(b.mode()==(e?Mode(p):Mode::Off));++total;
        }
    }
    Settings settings;
    auto saved=settings.encode();
    for(auto text:{"","OptLevi-Deferred-v1\n0\n","OptLevi-Deferred-v1\n99999\n","OptLevi-Deferred-v1\n-1\n","OptLevi-Deferred-v1\n257x\n"})
        assert(!parse(text,settings)&&settings.encode()==saved);
    assert(Settings::decode(0xffffffffu).encode()==saved);
    std::cout<<"Deferred settings: "<<total<<" valid configurations round-trip; malformed imports rejected\n";
}
