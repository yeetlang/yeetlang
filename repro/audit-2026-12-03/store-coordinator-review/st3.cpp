// Every DataTree consumer against a tree nested 200,000 deep and against one that contains itself.
#include "yeet_foundation_store.h"
#include <cstdio>
#include <functional>
#include <unistd.h>
#include <sys/wait.h>
using namespace Yeet::Foundation::Data;
static void child(const char* what, std::function<void()> f) {
    fflush(stdout); pid_t pid = fork();
    if (pid == 0) { alarm(20); try { f(); printf("   %-34s -> fine\n", what); } catch (const Yeet::Core::Exception& e) { printf("   %-34s -> raises: %.90s\n", what, std::string(e.what()).c_str()); } fflush(stdout); _exit(0); }
    int st; waitpid(pid, &st, 0);
    if (WIFSIGNALED(st)) printf("   %-34s -> PROCESS KILLED by signal %d\n", what, WTERMSIG(st));
}
static DataTreePtr nest(int depth) { DataTreePtr t = std::make_shared<DataTree>(); t->setInt("leaf", 1);
    for (int i = 0; i < depth; ++i) { auto p = std::make_shared<DataTree>(); p->appendChild(t); t = p; } return t; }
static DataTreePtr self() { auto t = std::make_shared<DataTree>(); t->appendChild(t); return t; }
static DataTreePtr keep;
int main() {
    for (int which = 0; which < 2; ++which) {
        printf(which == 0 ? "== nested 200000 deep\n" : "== contains itself\n");
        auto make = [which] { keep = which == 0 ? nest(200000) : self(); return keep; };
        child("JSON stringify", [&] { JSON::stringify(make()); });
        child("JSON stringify, indented", [&] { JSON::stringify(make(), 2); });
        child("XML stringify", [&] { auto r = std::make_shared<DataTree>(); r->appendChild(make()); XML::stringify(r); });
        child("TOML stringify", [&] { TOML::stringify(make()); });
        child("CSV stringify", [&] { CSV::stringify(make()); });
        child("MessagePack encode", [&] { MessagePack::encode(make()); });
        child("CBOR encode", [&] { CBOR::encode(make()); });
        child("describe", [&] { make()->describe(); });
        child("count / keys", [&] { make()->count(); make()->keys(); });
    }
}
