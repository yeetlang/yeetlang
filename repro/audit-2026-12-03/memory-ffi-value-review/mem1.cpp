#include "yeet_system_memory.h"
#include <cstdio>
#include <functional>
#include <unistd.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <climits>
#include <cstring>
using namespace Yeet::System::Memory;
static std::string dir;
static void child(const char* what, std::function<std::string()> f) {
    fflush(stdout); pid_t pid = fork();
    if (pid == 0) { alarm(3); std::string r;
        try { r = f(); } catch (const Yeet::Core::Exception& e) { r = std::string("raises: ") + e.what(); }
        printf("   %-54s -> %s\n", what, r.substr(0, 130).c_str()); fflush(stdout); _exit(0); }
    int st; waitpid(pid, &st, 0);
    if (WIFSIGNALED(st)) printf("   %-54s -> %s\n", what, WTERMSIG(st) == SIGALRM ? "HANGS (stopped by the probe after 3 s)" : WTERMSIG(st) == SIGBUS ? "PROCESS KILLED (SIGBUS)" : "PROCESS KILLED");
}
static void put(const std::string& p, const std::string& body) { int fd = open(p.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644); (void)!write(fd, body.data(), body.size()); close(fd); }
int main() {
    char tmpl[] = "/tmp/memprobe.XXXXXX"; dir = mkdtemp(tmpl);
    put(dir + "/real", "real file contents"); put(dir + "/real.secret", "SECRET");
    mkfifo((dir + "/fifo").c_str(), 0644);
    printf("== what gets opened\n");
    child("mapFile: a named pipe nobody writes to", [] { auto m = MemoryMap::mapFile(dir + "/fifo"); return std::string("mapped"); });
    child("mapFileWritable: a named pipe", [] { auto m = MemoryMap::mapFileWritable(dir + "/fifo"); return std::string("mapped"); });
    child("mapFile: a directory", [] { auto m = MemoryMap::mapFile(dir); return std::string("mapped"); });
    child("mapFile: \"<dir>/real\\0.secret\" (a NUL in the path)", [] { auto m = MemoryMap::mapFile(dir + "/real" + std::string(1, '\0') + ".secret"); auto b = m->readRange(0, m->count()); return "mapped \"" + std::string(b._buf.begin(), b._buf.end()) + "\""; });
    printf("== values\n");
    child("setByte: 300 at: 0, then byteAt: 0", [] { auto m = MemoryMap::createShared(16); m->setByteAt(300, 0); return std::to_string(m->byteAt(0)); });
    child("setByte: -1 at: 0, then byteAt: 0", [] { auto m = MemoryMap::createShared(16); m->setByteAt(-1, 0); return std::to_string(m->byteAt(0)); });
    printf("== sync\n");
    child("sync on a read-only mapping", [] { auto m = MemoryMap::mapFile(dir + "/real"); m->sync(); return std::string("returned"); });
    child("sync after close", [] { auto m = MemoryMap::createShared(16); m->close(); m->sync(); return std::string("returned"); });
    printf("== descriptors and a child process\n");
    child("createShared: is its fd close-on-exec?", [] { auto m = MemoryMap::createShared(16); return std::string((fcntl((int)m->rawFd(), F_GETFD) & FD_CLOEXEC) ? "yes" : "no"); });
    child("mapFile: is its fd close-on-exec?", [] { auto m = MemoryMap::mapFile(dir + "/real"); return std::string((fcntl((int)m->rawFd(), F_GETFD) & FD_CLOEXEC) ? "yes" : "no"); });
    printf("== a peer that holds the fd shrinks the region (shared-memory IPC)\n");
    child("createShared, peer ftruncate(fd, 0), then byteAt: 0", [] { auto m = MemoryMap::createShared(1 << 16); m->setByteAt(7, 0);
        int peer = dup((int)m->rawFd());                       // what the other side of the socket has
        int r = ftruncate(peer, 0); if (r != 0) return std::string("the shrink was refused (") + strerror(errno) + "); byteAt: 0 = " + std::to_string(m->byteAt(0));
        return "byteAt: 0 = " + std::to_string(m->byteAt(0)); });
    child("fromFd: a peer's region, peer shrinks it, then byteAt: 0", [] { int fd = memfd_create("peer", 0); (void)!ftruncate(fd, 1 << 16);
        auto m = MemoryMap::fromFd(fd, 1 << 16); (void)!ftruncate(fd, 0); return "byteAt: 0 = " + std::to_string(m->byteAt(0)); });
    child("fromFd: a peer's SEALABLE region, peer shrinks it", [] { int fd = memfd_create("peer", MFD_ALLOW_SEALING); (void)!ftruncate(fd, 1 << 16);
        auto m = MemoryMap::fromFd(fd, 1 << 16); int r = ftruncate(fd, 0);
        if (r != 0) return std::string("the shrink was refused (") + strerror(errno) + "); byteAt: 0 = " + std::to_string(m->byteAt(0));
        return "byteAt: 0 = " + std::to_string(m->byteAt(0)); });
#ifdef HAVE_SHRINKPROOF
    child("isShrinkProof: createShared / unsealable fd / file", [] { auto a = MemoryMap::createShared(4096); int fd = memfd_create("peer", 0); (void)!ftruncate(fd, 4096);
        auto b = MemoryMap::fromFd(fd, 4096); auto c = MemoryMap::mapFile(dir + "/real");
        return std::string(a->get_isShrinkProof() ? "true" : "false") + " / " + (b->get_isShrinkProof() ? "true" : "false") + " / " + (c->get_isShrinkProof() ? "true" : "false"); });
#endif
    child("mapFile, another process truncates the file, byteAt: 0", [] { put(dir + "/shrink", std::string(8192, 'x')); auto m = MemoryMap::mapFile(dir + "/shrink");
        (void)!truncate((dir + "/shrink").c_str(), 0); return "byteAt: 0 = " + std::to_string(m->byteAt(0)); });
}
