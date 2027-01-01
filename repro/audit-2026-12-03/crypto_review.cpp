// Adversarial review harness — Yeet.Foundation.Crypto
#include "yeet_foundation_crypto.h"
#include <openssl/evp.h>
#include <openssl/err.h>
#include <chrono>
#include <iostream>
#include <climits>
using namespace Yeet::Foundation::Crypto;
using Clock = std::chrono::steady_clock;
static double ms(Clock::time_point a){ return std::chrono::duration<double,std::milli>(Clock::now()-a).count(); }
static std::string hex(const unsigned char* p,size_t n){ static const char*h="0123456789abcdef"; std::string o; for(size_t i=0;i<n;++i){o+=h[p[i]>>4];o+=h[p[i]&15];} return o; }

int main(int argc,char**argv){
    std::string which = argc>1?argv[1]:"all";
    auto on=[&](const char*n){ return which=="all"||which==n; };

    if(on("perf")){
        std::cout<<"== C1 PBKDF2 speed: module vs OpenSSL (200000 iterations, 32 bytes)\n";
        auto t=Clock::now(); std::string a=Crypto::pbkdf2("correct horse","00112233445566778899aabbccddeeff",200000,32); double m1=ms(t);
        unsigned char out[32]; unsigned char salt[16]={0x00,0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88,0x99,0xaa,0xbb,0xcc,0xdd,0xee,0xff};
        t=Clock::now(); PKCS5_PBKDF2_HMAC("correct horse",13,salt,16,200000,EVP_sha256(),32,out); double m2=ms(t);
        std::cout<<"   module : "<<m1<<" ms\n   openssl: "<<m2<<" ms\n   same output: "<<(a==hex(out,32))<<"   slowdown: "<<m1/m2<<"x\n";
        t=Clock::now(); std::string blob=AES::encrypt("hello","pw"); double e=ms(t);
        t=Clock::now(); AES::decrypt(blob,"pw"); double d=ms(t);
        std::cout<<"   AES.encrypt: "<<e<<" ms, AES.decrypt: "<<d<<" ms\n";
    }
    if(on("trunc")){
        std::cout<<"== C2 iteration count truncated to 32 bits\n";
        try {
            std::string one=Crypto::pbkdf2("pw","00",1,32);
            std::string big=Crypto::pbkdf2("pw","00",4294967297LL,32);
            std::cout<<"   pbkdf2(iterations=4294967297) == pbkdf2(iterations=1): "<<(one==big)<<"\n";
        } catch(std::exception& e){ std::cout<<"   pbkdf2(iterations=4294967297) threw: "<<e.what()<<"\n"; }
        try {
            auto t=Clock::now(); std::string h=Password::hashWithIterations("pw",4294967297LL);
            std::cout<<"   Password.hash:iterations:4294967297 took "<<ms(t)<<" ms -> "<<h.substr(0,28)<<"...\n";
            std::cout<<"   Password.verify of that hash with the right password: "<<Password::verify("pw",h)<<"\n";
        } catch(std::exception& e){ std::cout<<"   Password.hash:iterations:4294967297 threw: "<<e.what()<<"\n"; }
    }
    if(on("claims")){
        std::cout<<"== C3 JWT.claimsActive on malformed / shadowed exp (1 = treated as active)\n";
        const char* cases[]={
            "{\"exp\":1}",
            "{\"exp\":\"1\"}",
            "{\"exp\":null}",
            "{\"exp\":99999999999999999999}",
            "{\"meta\":{\"exp\":9999999999},\"exp\":1}",
            "{\"exp\":9999999999,\"exp\":1}",
        };
        for(auto c:cases) std::cout<<"   "<<JWT::claimsActive(c)<<"  "<<c<<"\n";
        std::cout<<"   (next line triggers signed overflow if UBSan is on)\n";
        std::cout<<"   "<<JWT::claimsActive("{\"nbf\":-9223372036854775808}")<<"  {\"nbf\":INT64_MIN}\n";
        std::cout<<"   "<<JWT::claimsActive("{\"exp\":9223372036854775807}")<<"  {\"exp\":INT64_MAX}\n";
    }
    if(on("b64")){
        std::cout<<"== C4 Base64 / token malleability\n";
        std::cout<<"   decode(\"QUJD\")           = '"<<Base64::decode("QUJD")<<"'\n";
        std::cout<<"   decode(\"QUJD=!!garbage!!\") = '"<<Base64::decode("QUJD=!!garbage!!")<<"'\n";
        std::cout<<"   decode(\"QUI=\")='"<<Base64::decode("QUI=")<<"' decode(\"QUJ=\")='"<<Base64::decode("QUJ=")<<"'\n";
        auto kp=KeyPair::generateEC("P-256");
        std::string tok=JWT::signES256("{\"sub\":\"a\"}",kp->privatePEM());
        std::string pub=kp->publicPEM();
        std::cout<<"   ES256 verify original            : "<<JWT::verifyES256(tok,pub)<<"\n";
        std::cout<<"   ES256 verify token + \"=junk\"     : "<<JWT::verifyES256(tok+"=junk",pub)<<"\n";
        std::string sp=tok; sp.insert(sp.size()-5," \n");
        std::cout<<"   ES256 verify with whitespace in sig: "<<JWT::verifyES256(sp,pub)<<"\n";
        try { std::string hs=JWT::signHS256("{\"sub\":\"a\"}","");
              std::cout<<"   HS256 sign+verify with EMPTY key : "<<JWT::verifyHS256(hs,"")<<"\n"; }
        catch(std::exception& e){ std::cout<<"   HS256 sign with EMPTY key threw: "<<e.what()<<"\n"; }
    }
    if(on("errq")){
        std::cout<<"== C5 OpenSSL error queue left dirty after a failed operation\n";
        ERR_clear_error();
        auto kp=KeyPair::generateEC("P-256"); auto other=KeyPair::generateEC("P-256");
        std::string tok=JWT::signES256("{\"sub\":\"a\"}",other->privatePEM());
        bool v=JWT::verifyES256(tok,kp->publicPEM());
        std::cout<<"   verifyES256(wrong key) = "<<v<<", queue non-empty: "<<(ERR_peek_error()!=0)<<"\n";
        ERR_clear_error();
        v=JWT::verifyRS256("eyJhbGciOiJSUzI1NiJ9.e30.AAAA","not a pem");
        std::cout<<"   verifyRS256(bad PEM)   = "<<v<<", queue non-empty: "<<(ERR_peek_error()!=0)<<"\n";
        ERR_clear_error();
        { auto r1=KeyPair::generateRSA(2048); auto r2=KeyPair::generateRSA(2048);
          std::string t2=JWT::signRS256("{}",r2->privatePEM());
          bool vv=JWT::verifyRS256(t2,r1->publicPEM());
          std::cout<<"   verifyRS256(wrong key) = "<<vv<<", queue non-empty: "<<(ERR_peek_error()!=0)<<"\n"; ERR_clear_error();
          vv=r1->verify("msg",r2->sign("msg"));
          std::cout<<"   KeyPair.verify(RSA, wrong key) = "<<vv<<", queue non-empty: "<<(ERR_peek_error()!=0)<<"\n"; ERR_clear_error(); }
        try{ KeyPair::fromPrivatePEM("garbage"); }catch(...){}
        std::cout<<"   KeyPair.fromPrivatePEM(garbage) threw, queue non-empty: "<<(ERR_peek_error()!=0)<<"\n";
        ERR_clear_error();
    }
    if(on("subject")){
        std::cout<<"== C6 Certificate.subject is an ambiguous one-line string\n";
        auto kp=KeyPair::generateEC("P-256");
        auto c=Certificate::selfSignedWith(kp,"evil.example/O=Trusted Corp/OU=Payments",1);
        std::cout<<"   subject = "<<c->get_subject()<<"\n";
        std::cout<<"   minted cert SANs: "<<c->subjectAltNames().size()<<"\n";
        std::cout<<"   KeyPair.sign output (doc says base64): "<<kp->sign("m").substr(0,40)<<"...\n";
    }
    if(on("days")){
        std::cout<<"== C7 selfSignedWith days overflow (UBSan)\n";
        auto kp=KeyPair::generateEC("P-256");
        try{ auto c=Certificate::selfSignedWith(kp,"x",200000000000000LL); std::cout<<"   notAfter="<<c->get_notAfter()<<" expired="<<c->get_isExpired()<<"\n"; }
        catch(std::exception&e){ std::cout<<"   threw: "<<e.what()<<"\n"; }
    }
    return 0;
}
