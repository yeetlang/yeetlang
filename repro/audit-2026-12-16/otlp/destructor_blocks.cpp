#include "yeet_net_otlp.h"
#include "yeet_net_http.h"
#include <cstdio>
using namespace Yeet::Net::OTLP; using namespace Yeet::Net::HTTP;
int main() {
  OTLPExporter::setStderrWarnings(false);
  g_delay_ms = 60000;                      // a collector that accepts the connection and never answers; each request runs to the 5 s default timeout
  auto t0 = std::chrono::steady_clock::now();
  {
    auto x = OTLPExporter::to("http://c/v1/metrics").shared();
    x->exportTraces(Yeet::Foundation::Observe::Tracer::shared().shared(), "http://c/v1/traces");
    { auto s = Yeet::Foundation::Observe::Tracer::shared().shared()->start("s"); }
    x->setIntervalMs(10);
    x->start();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }                                        // last reference dropped, no stop(): the destructor runs
  auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
  printf("dropping the exporter blocked the caller for %lld ms\n", (long long)ms - 100);
}
