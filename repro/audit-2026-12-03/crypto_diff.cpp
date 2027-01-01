// Differential check: the same program built against the original and the fixed
// Crypto sources must print identical lines, and each build must open the other's blobs.
#include "yeet_foundation_crypto.h"
#include <iostream>
#include <fstream>
#include <sstream>
using namespace Yeet::Foundation::Crypto;
static std::string pat(size_t n, int seed){ std::string s(n,'\0'); unsigned x=seed*2654435761u+1; for(size_t i=0;i<n;++i){ x=x*1103515245u+12345u; s[i]=(char)(x>>16); } return s; }
int main(int argc,char**argv){
    std::string mode=argv[1];
    if(mode=="vectors"){
        size_t lens[]={0,1,3,55,56,57,63,64,65,119,120,127,128,129,1000,4097};
        for(size_t n:lens){ std::string m=pat(n,(int)n);
            std::cout<<"sha256 "<<n<<" "<<Hash::sha256(m)<<"\n";
            std::cout<<"md5 "<<n<<" "<<Hash::md5(m)<<"\n";
            for(size_t k:{(size_t)0,(size_t)1,(size_t)32,(size_t)64,(size_t)65,(size_t)200})
                std::cout<<"hmac "<<n<<" "<<k<<" "<<Hash::hmacSha256(m,pat(k,7))<<"\n";
        }
        const char* salts[]={"","00","00112233","000102030405060708090a0b0c0d0e0f","ff"};
        for(auto salt:salts) for(int it:{1,2,7,1000}) for(int len:{1,16,31,32,33,64,100})
            for(std::string pw:{std::string(""),std::string("pw"),pat(70,3),pat(200,4)})
                std::cout<<"pbkdf2 "<<salt<<" "<<it<<" "<<len<<" "<<pw.size()<<" "<<Crypto::pbkdf2(pw,salt,it,len)<<"\n";
        std::cout<<"hs256 "<<JWT::signHS256("{\"sub\":\"a\",\"n\":1}","key")<<"\n";
        std::cout<<"hs256e "<<JWT::signHS256("{}",pat(100,9))<<"\n";
        std::cout<<"b64 "<<Base64::encode(pat(50,1))<<" "<<(Base64::decode(Base64::encode(pat(50,1)))==pat(50,1))<<"\n";
        std::cout<<"b64ws "<<Base64::decode("QU\nJD")<<"|"<<Base64::decode("QUI=")<<"|"<<Base64::decode("QQ==")<<"\n";
    } else if(mode=="seal"){            // write blobs for the other build
        std::ofstream f(argv[2]);
        for(size_t n:{(size_t)0,(size_t)1,(size_t)15,(size_t)16,(size_t)17,(size_t)31,(size_t)32,(size_t)1000})
            f<<n<<" "<<AES::encrypt(pat(n,(int)n+11),"pass-"+std::to_string(n))<<"\n";
        f<<"hash "<<Password::hashWithIterations("hunter2",1500)<<"\n";
    } else if(mode=="open"){            // open the other build's blobs
        std::ifstream f(argv[2]); std::string a,b; int ok=0,bad=0;
        while(f>>a>>b){
            if(a=="hash"){ (Password::verify("hunter2",b) && !Password::verify("hunter3",b)) ? ++ok : ++bad; continue; }
            size_t n=std::stoul(a);
            try{ (AES::decrypt(b,"pass-"+a)==pat(n,(int)n+11)) ? ++ok : ++bad; }catch(std::exception&e){ ++bad; std::cout<<"  "<<e.what()<<"\n"; }
            try{ AES::decrypt(b,"wrong"); ++bad; }catch(...){ ++ok; }
            std::string t=b; t[t.size()/2]=(t[t.size()/2]=='A'?'B':'A');
            try{ AES::decrypt(t,"pass-"+a); ++bad; }catch(...){ ++ok; }
        }
        std::cout<<"opened ok="<<ok<<" bad="<<bad<<"\n";
    }
}
