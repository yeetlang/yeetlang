import socket, sys, time, os, subprocess
pid = int(sys.argv[1]); total_mb = int(sys.argv[2])
def rss():
    for l in open(f"/proc/{pid}/status"):
        if l.startswith("VmRSS"): return int(l.split()[1])//1024
s = socket.create_connection(("127.0.0.1", 18089))
print("rss before MB:", rss())
chunk = b"A" * (1<<20)
t=time.time()
for i in range(total_mb):
    s.sendall(chunk)
time.sleep(1.5)
print(f"sent {total_mb} MB with no newline in {time.time()-t:.1f}s; rss now MB:", rss())
