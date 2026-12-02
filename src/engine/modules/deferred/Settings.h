#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <charconv>
namespace optlevi::engine::deferred {
enum class Mode { Off=0, Proof=1, Contact=2, Water=3, Combined=4, JavaProbe=5 };
inline bool shadowEnabled(Mode m){return m==Mode::Proof||m==Mode::Contact||m==Mode::Combined;}
inline bool waterEnabled(Mode m){return m==Mode::Water||m==Mode::Combined;}
struct Settings {
    bool enabled=false;
    Mode profile=Mode::Combined;
    unsigned shadow=1,water=1,speed=1;
    unsigned quality=0; // half by default; 1=quarter, 2=full
    bool fog=false,clouds=false;
    Mode mode() const {return enabled?profile:Mode::Off;}
    bool valid()const{return unsigned(profile)>=1&&unsigned(profile)<=5&&shadow<=2&&water<=2&&speed<=2&&quality<=2;}
    bool atmosphere()const{return enabled&&profile!=Mode::Proof&&profile!=Mode::JavaProbe&&(fog||clouds);}
    bool postprocess()const{return shadowEnabled(mode())||atmosphere()||mode()==Mode::JavaProbe;}
    float shadowStrength()const{return shadow==0?0.10f:shadow==1?0.16f:0.23f;}
    float waterStrength()const{return water==0?0.55f:water==1?1.f:1.35f;}
    float waterSpeed()const{return speed==0?0.5f:speed==1?1.f:1.6f;}
    uint32_t encode()const{
        return unsigned(enabled)|(unsigned(profile)<<1)|(shadow<<4)|(water<<6)|(speed<<8)|(quality<<10)|(unsigned(fog)<<12)|(unsigned(clouds)<<13);
    }
    static Settings decode(uint32_t v){
        Settings s{bool(v&1),Mode((v>>1)&7),(v>>4)&3,(v>>6)&3,(v>>8)&3,(v>>10)&3,bool(v&4096),bool(v&8192)};
        return s.valid()&&s.encode()==v?s:Settings{};
    }
};
inline std::string serialize(Settings s){return "OptLevi-Deferred-v1\n"+std::to_string(s.encode())+"\n";}
inline bool parse(std::string_view input,Settings& out){
    constexpr std::string_view prefix="OptLevi-Deferred-v1\n";
    if(input.size()>64||input.substr(0,prefix.size())!=prefix)return false;
    input.remove_prefix(prefix.size());
    if(!input.empty()&&input.back()=='\n')input.remove_suffix(1);
    if(input.empty())return false;
    uint32_t v=0;auto r=std::from_chars(input.data(),input.data()+input.size(),v);
    if(r.ec!=std::errc{}||r.ptr!=input.data()+input.size())return false;
    auto s=Settings::decode(v);if(s.encode()!=v)return false;
    out=s;return true;
}
}
