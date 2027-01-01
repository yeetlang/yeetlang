#include "yeet_foundation_data.h"
#include <iostream>
using namespace Yeet::Foundation::Data;
int main(){
    std::string big = "["; for(int i=0;i<500;i++){ if(i) big+=","; big+=std::to_string(i);} big+="]";
    try { auto t = JSON::parse(big); std::cout<<"NO THROW count="<<t->count()<<"\n"; }
    catch(::Yeet::Core::ParseException& e){ std::cout<<"CAPPED: "<<e.what()<<"\n"; }
    // programmatic build of 500 must NOT be capped (parse_depth==0)
    auto d = DataTree::init(); for(int i=0;i<500;i++) d->appendInt(i);
    std::cout<<"programmatic count="<<d->count()<<" (uncapped expected)\n";
    return 0;
}
