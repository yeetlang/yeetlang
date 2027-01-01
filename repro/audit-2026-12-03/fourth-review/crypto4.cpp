// Fourth adversarial pass — Yeet.Foundation.Crypto.
#include "yeet_foundation_crypto.h"
#include <openssl/x509.h>
#include <openssl/pem.h>
#include <openssl/evp.h>
#include <iostream>
#include <chrono>
#include <sys/resource.h>
using namespace Yeet::Foundation::Crypto;
using Clock = std::chrono::steady_clock;
static double secs(Clock::time_point t){ return std::chrono::duration<double>(Clock::now()-t).count(); }
int main(int, char** argv) {
    std::string which = argv[1];
    if (which == "argon") {
        std::cout << "== spellings of an over-the-ceiling cost that the ceiling check might not read\n";
        const std::string tail = "$c29tZXNhbHRzb21lc2FsdA$RdescudvJCsgt3ub+b+dWRWJTmaaJObG";
        for (const char* p : {"m=1100000,t=3,p=1", "m=00000001100000,t=3,p=1", "m=1100000,t=00000000003,p=1", "m=1100000, t=3,p=1", "m=+1100000,t=3,p=1"}) {
            for (const char* pre : {"$argon2id$v=19$", "$argon2id$"}) {
                std::string h = std::string(pre) + p + tail;
                auto t = Clock::now(); std::string out;
                try { out = Password::verify("pw", h) ? "true" : "false"; } catch (std::exception&) { out = "threw (refused)"; }
                double s = secs(t);
                std::cout << "   " << pre << p << " -> " << out << " in " << s << " s" << (s > 1.0 ? "   <-- THE WORK WAS DONE" : "") << "\n";
            }
        }
    }
    if (which == "selfsigned") {
        std::cout << "== isSelfSigned on a certificate whose subject equals its issuer but which another key signed\n";
        EVP_PKEY* own = EVP_EC_gen("P-256"); EVP_PKEY* other = EVP_EC_gen("P-256");
        X509* x = X509_new(); X509_set_version(x, 2); ASN1_INTEGER_set(X509_get_serialNumber(x), 1);
        X509_gmtime_adj(X509_getm_notBefore(x), 0); X509_gmtime_adj(X509_getm_notAfter(x), 86400);
        X509_NAME* n = X509_get_subject_name(x);
        X509_NAME_add_entry_by_txt(n, "CN", MBSTRING_ASC, (const unsigned char*)"example.com", -1, -1, 0);
        X509_set_issuer_name(x, n); X509_set_pubkey(x, own);
        X509_sign(x, other, EVP_sha256());                    // signed by a DIFFERENT key
        BIO* b = BIO_new(BIO_s_mem()); PEM_write_bio_X509(b, x); char* d; long len = BIO_get_mem_data(b, &d);
        auto c = Certificate::fromPEM(std::string(d, (size_t)len));
        std::cout << "   isSelfSigned -> " << c->get_isSelfSigned() << "   (verifyAgainstCA: itself -> " << c->verifyAgainstCA(c) << ")\n";
    }
    if (which == "notca") {
        std::cout << "== verifyAgainstCA: where the 'CA' is a certificate marked CA:FALSE\n";
        auto caKey = KeyPair::generateEC("P-256");
        auto notCa = Certificate::selfSignedWith(caKey, "issuer.example", 30);       // basicConstraints CA:FALSE
        std::cout << "   the issuer certificate: isCA -> " << notCa->get_isCA() << "\n";
        std::string pem = caKey->privatePEM();
        BIO* kb = BIO_new_mem_buf(pem.data(), (int)pem.size()); EVP_PKEY* signer = PEM_read_bio_PrivateKey(kb, nullptr, nullptr, nullptr);
        EVP_PKEY* leafKey = EVP_EC_gen("P-256");
        X509* x = X509_new(); X509_set_version(x, 2); ASN1_INTEGER_set(X509_get_serialNumber(x), 7);
        X509_gmtime_adj(X509_getm_notBefore(x), -60); X509_gmtime_adj(X509_getm_notAfter(x), 86400);
        X509_NAME_add_entry_by_txt(X509_get_subject_name(x), "CN", MBSTRING_ASC, (const unsigned char*)"leaf.example", -1, -1, 0);
        X509_NAME* in = X509_NAME_new(); X509_NAME_add_entry_by_txt(in, "CN", MBSTRING_ASC, (const unsigned char*)"issuer.example", -1, -1, 0);
        X509_set_issuer_name(x, in); X509_set_pubkey(x, leafKey);
        X509_sign(x, signer, EVP_sha256());
        BIO* b = BIO_new(BIO_s_mem()); PEM_write_bio_X509(b, x); char* d; long len = BIO_get_mem_data(b, &d);
        auto leaf = Certificate::fromPEM(std::string(d, (size_t)len));
        std::cout << "   a leaf it signed: verifyAgainstCA -> " << leaf->verifyAgainstCA(notCa) << "\n";
    }
    return 0;
}
