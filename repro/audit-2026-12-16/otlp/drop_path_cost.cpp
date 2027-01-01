#include "yeet_foundation_observe.h"
#include <chrono>
#include <cstdio>
#include <thread>
using namespace Yeet::Foundation::Observe;
static double run(bool past_limit, int threads) {
  Meter::setStderrWarnings(false);
  auto m = Meter::init().shared();
  m->setLabelLimit(100);
  auto c = m->counterLabels(past_limit ? "over" : "under", {"route"}).shared();
  for (int i = 0; i < 100; ++i) c->incByAt(1, {"r" + std::to_string(i)});     // fill to the limit
  const int N = 300000;
  auto t0 = std::chrono::steady_clock::now();
  std::vector<std::thread> ts;
  for (int t = 0; t < threads; ++t) ts.emplace_back([&, t] {
    for (int i = 0; i < N; ++i) c->incByAt(1, {past_limit ? "attacker-" + std::to_string(i) : "r" + std::to_string(i % 100)});
  });
  for (auto& th : ts) th.join();
  return std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / N;
}
int main() {
  printf("recording into an existing series, 2 threads:      %.0f ns per call\n", run(false, 2));
  printf("recording a NEW label value past the limit, 2 thr: %.0f ns per call\n", run(true, 2));
}
