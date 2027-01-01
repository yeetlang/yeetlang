// Lifetimes under AddressSanitizer: Brokers destroyed while their mailboxes still hold
// messages and their drains are queued; Subscriptions and cells that outlive their Broker.
#include "yeet_foundation_controlbus.h"
#include <cstdio>
#include <thread>
#include <vector>
using namespace Yeet::Foundation::ControlBus;
namespace rt = Yeet::Core::rt;
int main() {
    rt::LaneRegistry::instance().main().bind_current_thread();
    long delivered = 0, faults = 0;
    std::vector<Subscription> orphans; std::vector<BrokerCounter> cells;
    for (int round = 0; round < 2000; ++round) {
        auto b = std::make_unique<Broker>([&](BrokerFault) { ++faults; });
        b->setMailboxCapacity(8); b->setOverflow(round % 2 ? BrokerOverflow::Disconnect : BrokerOverflow::DropOldest);
        auto s = b->subscribe("t", std::make_shared<ClosurePacketHandler>([&](ControlBusPacket p) { ++delivered; if (p.payload == "throw") throw Yeet::Core::Exception("x"); }));
        std::thread([&] { for (int i = 0; i < 20; ++i) b->publish("t", i % 4 ? "p" : "throw"); }).join();
        cells.push_back(b->counter("c", round));
        if (round % 3 == 0) orphans.push_back(s);          // the Subscription outlives its Broker
        b.reset();                                         // Broker gone; its drain is still queued on the main lane
        if (round % 5 == 0) ControlBus::drainMainLane();   // sometimes delivered after the Broker, sometimes never
        if (round % 7 == 0 && !orphans.empty()) { orphans.back().deactivate(); (void)orphans.back().droppedCount(); }
    }
    ControlBus::drainMainLane();
    for (auto& c : cells) c.add(1);
    orphans.clear();
    printf("   lifetimes finished: %ld deliveries, %ld faults routed after 2000 Brokers\n", delivered, faults);
}
