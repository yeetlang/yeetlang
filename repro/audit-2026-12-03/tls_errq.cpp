// Does a failed Crypto call change what the next TLS read on the same thread reports?
#include "yeet_foundation_tls.h"
#include "yeet_foundation_crypto.h"
#include <openssl/ssl.h>
#include <openssl/err.h>
#include <thread>
#include <iostream>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
using namespace Yeet::Foundation;

static int listen_on(int& port){
    int s=socket(AF_INET,SOCK_STREAM,0); int one=1; setsockopt(s,SOL_SOCKET,SO_REUSEADDR,&one,sizeof one);
    sockaddr_in a{}; a.sin_family=AF_INET; a.sin_addr.s_addr=htonl(INADDR_LOOPBACK); a.sin_port=0;
    bind(s,(sockaddr*)&a,sizeof a); listen(s,4); socklen_t l=sizeof a; getsockname(s,(sockaddr*)&a,&l); port=ntohs(a.sin_port); return s;
}
// One-shot TLS server: handshake, send "hi", then a clean close_notify.
static void serve(int ls, const std::string& certPem, const std::string& keyPem){
    SSL_CTX* ctx=SSL_CTX_new(TLS_server_method());
    BIO* b=BIO_new_mem_buf(certPem.data(),(int)certPem.size()); X509* x=PEM_read_bio_X509(b,nullptr,nullptr,nullptr); BIO_free(b);
    b=BIO_new_mem_buf(keyPem.data(),(int)keyPem.size()); EVP_PKEY* k=PEM_read_bio_PrivateKey(b,nullptr,nullptr,nullptr); BIO_free(b);
    SSL_CTX_use_certificate(ctx,x); SSL_CTX_use_PrivateKey(ctx,k);
    int c=accept(ls,nullptr,nullptr); SSL* ssl=SSL_new(ctx); SSL_set_fd(ssl,c);
    if(SSL_accept(ssl)==1){ SSL_write(ssl,"hi",2); SSL_shutdown(ssl); char buf[8]; SSL_read(ssl,buf,8); }
    SSL_free(ssl); close(c); X509_free(x); EVP_PKEY_free(k); SSL_CTX_free(ctx);
}
static std::string run(bool failCryptoFirst, const std::string& cert, const std::string& key){
    int port=0; int ls=listen_on(port);
    std::thread th(serve,ls,cert,key);
    std::string outcome;
    try{
        auto s=TLS::TLSStream::connectVerify("127.0.0.1",port,false);
        auto first=s->readSome(2);                       // "hi"
        if(failCryptoFirst)                               // e.g. a client presented a bad token
            (void)Crypto::JWT::verifyRS256("eyJhbGciOiJSUzI1NiJ9.e30.AAAA","-----BEGIN PUBLIC KEY-----\nnope\n-----END PUBLIC KEY-----\n");
        auto next=s->readSome(16);                        // server has closed cleanly
        outcome = next._buf.empty() ? "clean EOF (empty read)" : "data";
        s->close();
    }catch(std::exception& e){ outcome=std::string("EXCEPTION: ")+e.what(); }
    th.join(); close(ls);
    return outcome;
}
int main(){
    auto kp=Crypto::KeyPair::generateEC("P-256");
    auto cert=Crypto::Certificate::selfSignedWith(kp,"localhost",1);
    std::string c=cert->get_pem(), k=kp->privatePEM();
    std::cout<<"   read after clean close, no crypto call in between : "<<run(false,c,k)<<"\n";
    std::cout<<"   same, after one failed JWT.verifyRS256 on the thread: "<<run(true,c,k)<<"\n";
}
