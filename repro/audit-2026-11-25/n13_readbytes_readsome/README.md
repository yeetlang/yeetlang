# readBytes (exactly n) vs readSome (up to n)

After the fix, on BOTH `Socket` and `TLSSocket`:

* `readBytes:n` — reads **exactly** n bytes, blocking until they arrive; raises on a
  timeout, or on EOF before n have arrived (never returns a short buffer silently).
* `readSome:n` — **one** underlying read, returns **up to** n bytes; empty Bytes **only**
  at a clean EOF; a timeout **raises** (so a caller can tell EOF from a stall).

Previously `TLSSocket.readBytes` was a single `SSL_read` that returned up-to-n, diverging
from `Socket.readBytes` (exactly-n). The two are now consistent; the old up-to-n use is
served by `readSome`.

## Building the repros (standalone, outside the platform build)

```
INC=$(for d in platform/modules/*/extern; do echo -n "-I$d "; done)
INC="$INC -Iplatform/vendor -Iplatform/vendor/stb"
g++ -std=c++20 -c $INC platform/modules/Yeet.Net.Sockets/extern/yeet_net_sockets.cpp -o sockets.o
g++ -std=c++20 -c $INC platform/modules/Yeet.Foundation.EventLoop/extern/*.cpp -o eventloop.o
g++ -std=c++20 -c $INC platform/modules/Yeet.Foundation.Crypto/extern/*.cpp -o crypto.o
g++ -std=c++20 $INC plain_socket_repro.cpp sockets.o eventloop.o crypto.o -lssl -lcrypto -lpthread -o plain && ./plain
# tls_socket_repro.cpp additionally needs cert.pem/key.pem in the cwd:
openssl req -x509 -newkey rsa:2048 -keyout key.pem -out cert.pem -days 1 -nodes -subj "/CN=localhost"
g++ -std=c++20 $INC tls_socket_repro.cpp sockets.o eventloop.o crypto.o -lssl -lcrypto -lpthread -o tls && ./tls
```

Both print `RESULT: all passed`. The same request/response path is also covered inside the
platform test suite by `platform/modules/Yeet.Net.Sockets/tests/cpp/test_tls.cpp` (now using
`readSome`).
