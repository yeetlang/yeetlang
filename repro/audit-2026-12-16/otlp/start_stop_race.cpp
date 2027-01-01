#include "yeet_net_otlp.h"
#include "yeet_net_http.h"
#include <cstdio>
#include <csignal>
#include <unistd.h>
using namespace Yeet::Net::OTLP; using namespace Yeet::Net::HTTP;
static std::atomic<int> iter{0};
int main() {
  OTLPExporter::setStderrWarnings(false);
  auto x = OTLPExporter::to("http://c/v1/metrics").shared();
  x->setIntervalMs(60000);
  std::thread watchdog([]{ int last=-1; for(;;){ std::this_thread::sleep_for(std::chrono::seconds(3)); int now=iter.load(); if(now==last){ printf("HUNG: stop()/start() made no progress for 3s at iteration %d\n", now); fflush(stdout); _exit(2);} last=now; if(now>=20000){printf("no hang in %d iterations\n",now); fflush(stdout); _exit(0);} } });
  std::thread a([&]{ for(;;){ x->start(); std::this_thread::sleep_for(std::chrono::microseconds(300)); x->stop(); ++iter; } });
  std::thread b([&]{ for(;;){ x->start(); std::this_thread::sleep_for(std::chrono::microseconds(20)); } });
  a.join();
}
