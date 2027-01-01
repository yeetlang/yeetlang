// A mixed stress under ThreadSanitizer: subscribe / deactivate / publish on the bus and on a
// Broker (every overflow policy), cells, shutdown / restart, with the main lane pumping.
#include "yeet_foundation_controlbus.h"
#include <cstdio>
#include <thread>
#include <vector>
#include <atomic>
#include <random>
using namespace Yeet::Foundation::ControlBus;
namespace rt = Yeet::Core::rt;
int main() {
    rt::LaneRegistry::instance().main().bind_current_thread();
    std::atomic<bool> stop{false}; std::atomic<long> delivered{0}, faults{0};
    Broker brokers[4] = { Broker([&](BrokerFault) { faults++; }), Broker([&](BrokerFault) { faults++; }), Broker([&](BrokerFault) { faults++; }), Broker([&](BrokerFault) { faults++; }) };
    BrokerOverflow pol[4] = { BrokerOverflow::DropNewest, BrokerOverflow::DropOldest, BrokerOverflow::Disconnect, BrokerOverflow::Block };
    for (int i = 0; i < 4; ++i) { brokers[i].setMailboxCapacity(4); brokers[i].setOverflow(pol[i]); }
    std::vector<std::thread> ts;
    for (int t = 0; t < 6; ++t) ts.emplace_back([&, t] {
        std::mt19937 rng(t * 7919 + 1); std::vector<Subscription> subs;
        while (!stop.load()) {
            std::string topic = "t" + std::to_string(rng() % 3);
            try {
                switch (rng() % 12) {
                case 0: subs.push_back(ControlBus::subscribeMain(topic, std::make_shared<ClosurePacketHandler>([&](ControlBusPacket) { delivered++; }))); break;
                case 1: subs.push_back(ControlBus::subscribeBackground(topic, [&](ControlBusPacket) { delivered++; })); break;
                case 2: subs.push_back(brokers[rng() % 4].subscribe(topic, std::make_shared<ClosurePacketHandler>([&](ControlBusPacket p) { delivered++; if (p.payload == "throw") throw Yeet::Core::Exception("x"); }))); break;
                case 3: if (!subs.empty()) { subs[rng() % subs.size()].deactivate(); } break;
                case 4: if (subs.size() > 20) subs.erase(subs.begin(), subs.begin() + 10); break;
                case 5: case 6: ControlBus::publish(topic, "p"); break;
                case 7: case 8: brokers[rng() % 4].publish(topic, rng() % 5 ? "p" : "throw"); break;
                case 9: { auto c = brokers[rng() % 4].counter("c", 0); c.add(1); c.tryTake(1); c.update([](int64_t v) { return v + 1; }); } break;
                case 10: (void)ControlBus::subscriberCount(topic); (void)ControlBus::recentLog(3); for (auto& s : subs) (void)s.droppedCount(); break;
                case 11: if (rng() % 50 == 0) { ControlBus::shutdown(); ControlBus::restart(); } break;
                }
            } catch (const Yeet::Core::Exception&) {}
        }
        subs.clear();
    });
    auto end = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    while (std::chrono::steady_clock::now() < end) ControlBus::pumpMainLaneMs(20);
    stop = true;
    // Block publishers may be waiting for room: keep pumping until every thread has left
    std::atomic<int> left{0}; std::thread joiner([&] { for (auto& t : ts) t.join(); left = 1; });
    while (!left.load()) ControlBus::pumpMainLaneMs(10);
    joiner.join(); ControlBus::pumpMainLaneMs(50); ControlBus::shutdown();
    printf("   stress finished: %ld deliveries, %ld faults routed\n", delivered.load(), faults.load());
}
