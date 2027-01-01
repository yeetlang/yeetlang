#include <cstdint>
#include <string>
#include <cctype>
#include <iostream>
struct BLRgba32 { uint32_t v; BLRgba32(uint32_t x):v(x){} };
// Mirror of the guarded _parse from ui.h
static BLRgba32 _parse(const std::string& hex){
    std::string h=hex;
    if(!h.empty()&&h[0]=='#') h=h.substr(1);
    if(h.size()==3) h=std::string(2,h[0])+std::string(2,h[1])+std::string(2,h[2]);
    else if(h.size()==4) h=std::string(2,h[0])+std::string(2,h[1])+std::string(2,h[2])+std::string(2,h[3]);
    if(h.size()!=6&&h.size()!=8) return BLRgba32(0xFF000000);
    for(char _c:h) if(!std::isxdigit((unsigned char)_c)) return BLRgba32(0xFF000000);
    uint32_t r=std::stoul(h.substr(0,2),nullptr,16);
    uint32_t g=std::stoul(h.substr(2,2),nullptr,16);
    uint32_t b=std::stoul(h.substr(4,2),nullptr,16);
    uint32_t a=(h.size()==8)?std::stoul(h.substr(6,2),nullptr,16):0xFF;
    return BLRgba32((a<<24)|(r<<16)|(g<<8)|b);
}
static int fails=0;
#define CHECK(c,m) do{ if(c)std::cout<<"  PASS  "<<m<<"\n"; else{std::cout<<"  FAIL  "<<m<<"\n";++fails;} }while(0)
static bool noThrow(const std::string& s, uint32_t& out){ try{ out=_parse(s).v; return true; }catch(...){ return false; } }
int main(){
    uint32_t v;
    CHECK(_parse("#38bdf8").v==0xFF38BDF8, "valid #38bdf8 parses");
    CHECK(_parse("#fff").v==0xFFFFFFFF,    "shorthand #fff -> white");
    CHECK(_parse("#00ff4180").v==0x8000FF41, "8-digit #RRGGBBAA parses with alpha");
    CHECK(noThrow("$surface",v)&&v==0xFF000000, "\"$surface\" (8 chars) -> fallback, no throw");
    CHECK(noThrow("$bg",v)     &&v==0xFF000000, "\"$bg\" (3->expanded $$bbgg) -> fallback, no throw");
    CHECK(noThrow("$accent",v) &&v==0xFF000000, "\"$accent\" (7 chars) -> fallback, no throw");
    CHECK(noThrow("12zz45",v)  &&v==0xFF000000, "partial-hex 12zz45 -> fallback, no throw");
    CHECK(noThrow("",v)        &&v==0xFF000000, "empty string -> fallback, no throw");
    std::cout<<"\n"<<(fails?"FAILURES: "+std::to_string(fails):"ALL PASS")<<"\n";
    return fails?1:0;
}
