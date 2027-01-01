#include "yeet_foundation_store.h"
#include <cstdio>
#include <functional>
#include <unistd.h>
#include <sys/wait.h>
#include <climits>
#include <cmath>
using namespace Yeet::Foundation::Store;
using Yeet::Foundation::Data::DataTree;
using Yeet::Foundation::Data::DataTreePtr;
static void child(const char* what, std::function<std::string()> f) {
    fflush(stdout); pid_t pid = fork();
    if (pid == 0) { std::string r;
        try { r = f(); } catch (const Yeet::Core::Exception& e) { r = std::string("raises: ") + e.what(); }
        catch (const std::exception& e) { r = std::string("NATIVE: ") + e.what(); }
        printf("   %-56s -> %s\n", what, r.substr(0, 120).c_str()); fflush(stdout); _exit(0); }
    int st; waitpid(pid, &st, 0);
    if (WIFSIGNALED(st)) printf("   %-56s -> PROCESS KILLED by signal %d\n", what, WTERMSIG(st));
}
static DataTreePtr nest(int depth) { DataTreePtr t = std::make_shared<DataTree>(); t->setInt("leaf", 1);
    for (int i = 0; i < depth; ++i) { auto p = std::make_shared<DataTree>(); p->appendChild(t); t = p; } return t; }
int main() {
    printf("== atomic members\n");
    child("add:by: 1 at Int.max", [] { auto s = Store::init(); s->setInt("n", INT64_MAX); return std::to_string(s->add("n", 1)); });
    child("add:by: -1 at Int.min", [] { auto s = Store::init(); s->setInt("n", INT64_MIN); return std::to_string(s->add("n", -1)); });
    child("tryTake:by: -5 on a quota of 10", [] { auto s = Store::init(); s->setInt("q", 10); bool ok = s->tryTake("q", -5); return std::string(ok ? "true" : "false") + ", quota now " + std::to_string(s->int_or("q", -1)); });
    child("tryTake:by: Int.min on 0", [] { auto s = Store::init(); s->setInt("q", 0); bool ok = s->tryTake("q", INT64_MIN); return std::string(ok ? "true" : "false") + ", quota now " + std::to_string(s->int_or("q", -1)); });
    child("tryTake:by: 1 on a key that does not exist", [] { auto s = Store::init(); bool ok = s->tryTake("q", 1); return std::string(ok ? "true" : "false") + ", has:\"q\" afterwards = " + (s->has("q") ? "true" : "false"); });
    child("add:by: on a String key", [] { auto s = Store::init(); s->setString("k", "x"); return std::to_string(s->add("k", 1)); });
    printf("== trees\n");
    child("setTree:to: nil, then has: / tree:", [] { auto s = Store::init(); s->setTree("t", nullptr); return std::string("has=") + (s->has("t") ? "true" : "false") + " tree=" + (s->tree_("t") ? "a tree" : "nil"); });
    for (int depth : {1000, 20000, 200000}) {
        static char label[80]; snprintf(label, sizeof label, "setTree:to: a tree nested %d deep", depth);
        child(label, [depth] { auto s = Store::init(); auto t = nest(depth); s->setTree("t", t); auto back = s->tree_("t"); return std::string(back ? "stored and read back" : "nil"); });
    }
    child("setTree:to: a tree that contains itself", [] { auto s = Store::init(); auto t = std::make_shared<DataTree>(); t->appendChild(t); s->setTree("t", t); return std::string("stored"); });
    printf("== floats\n");
    child("setFloat NaN, float:", [] { auto s = Store::init(); s->setFloat("f", NAN); auto v = s->float_("f"); return std::string(v && std::isnan(*v) ? "NaN back" : "other"); });
}
