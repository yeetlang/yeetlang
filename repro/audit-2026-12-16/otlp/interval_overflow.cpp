#include "yeet_net_otlp.h"
#include "yeet_net_http.h"
#include <cstdio>
using namespace Yeet::Net::OTLP; using namespace Yeet::Net::HTTP;
int main(int argc, char** argv) {
  auto x = OTLPExporter::to("http://c/v1/metrics").shared();
  long long iv = argc > 1 ? atoll(argv[1]) : 9223372036854775807LL;
  x->setIntervalMs(iv);
  x->start();
  std::this_thread::sleep_for(std::chrono::seconds(1));
  printf("interval=%lld ms -> posts in 1s: %d\n", iv, g_posts.load());
  fflush(stdout);
  _exit(0);
}
