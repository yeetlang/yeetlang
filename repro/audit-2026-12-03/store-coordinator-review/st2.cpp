// Deep and self-containing DataTrees: which operations survive them.
#include "yeet_foundation_store.h"
#include <cstdio>
#include <functional>
#include <unistd.h>
#include <sys/wait.h>
using namespace Yeet::Foundation::Store;
using Yeet::Foundation::Data::DataTree;
using Yeet::Foundation::Data::DataTreePtr;
static void child(const char* what, std::function<void()> f) {
    fflush(stdout); pid_t pid = fork();
    if (pid == 0) { try { f(); printf("   %-58s -> fine\n", what); } catch (const Yeet::Core::Exception& e) { printf("   %-58s -> raises: %.100s\n", what, std::string(e.what()).c_str()); } fflush(stdout); _exit(0); }
    int st; waitpid(pid, &st, 0);
    if (WIFSIGNALED(st)) printf("   %-58s -> PROCESS KILLED by signal %d\n", what, WTERMSIG(st));
}
static DataTreePtr nest(int depth) { DataTreePtr t = std::make_shared<DataTree>(); t->setInt("leaf", 1);
    for (int i = 0; i < depth; ++i) { auto p = std::make_shared<DataTree>(); p->appendChild(t); t = p; } return t; }
static DataTreePtr keep;   // "never released": the case under test is the only thing that can fail
int main() {
    const int depth = 200000;
    printf("== a tree nested %d deep (built with appendChild in a loop)\n", depth);
    child("build it and keep it", [=] { keep = nest(depth); });
    child("build it and release it", [=] { auto t = nest(depth); t.reset(); });
    child("the `copy` capture's deep copy", [=] { keep = nest(depth); auto c = keep->yeet_deep_copy(); new DataTreePtr(c); });
    child("Store setTree:to:", [=] { keep = nest(depth); auto s = Store::init(); s->setTree("t", keep); new StorePtr(s.shared()); });
    child("handing it to another lane (adoption walk)", [=] { keep = nest(depth); Yeet::Core::rt::yeet_adopt_to(keep, &Yeet::Core::rt::LaneRegistry::instance().main()); });
    child("JSON stringify", [=] { keep = nest(depth); auto j = Yeet::Foundation::Data::JSON::stringify(keep); });
    printf("== one set:to: with a path of %d segments (\"a.a.a. ...\"), as a key taken from input would be\n", depth);
    child("set:to: and keep it", [=] { std::string path; for (int i = 0; i < depth; ++i) path += "a."; path += "a"; keep = std::make_shared<DataTree>(); keep->set_to(path, "v"); });
    child("set:to: and release it", [=] { std::string path; for (int i = 0; i < depth; ++i) path += "a."; path += "a"; auto t = std::make_shared<DataTree>(); t->set_to(path, "v"); t.reset(); });
    printf("== a tree that contains itself ([t appendChild:t])\n");
    child("build it", [] { keep = std::make_shared<DataTree>(); keep->appendChild(keep); });
    child("the `copy` capture's deep copy", [] { keep = std::make_shared<DataTree>(); keep->appendChild(keep); auto c = keep->yeet_deep_copy(); });
    child("Store setTree:to:", [] { keep = std::make_shared<DataTree>(); keep->appendChild(keep); auto s = Store::init(); s->setTree("t", keep); });
    child("handing it to another lane (adoption walk)", [] { keep = std::make_shared<DataTree>(); keep->appendChild(keep); Yeet::Core::rt::yeet_adopt_to(keep, &Yeet::Core::rt::LaneRegistry::instance().main()); });
    child("JSON stringify", [] { keep = std::make_shared<DataTree>(); keep->appendChild(keep); auto j = Yeet::Foundation::Data::JSON::stringify(keep); });
}
