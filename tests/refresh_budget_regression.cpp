#include "../include/ActorRefresh.h"
#include "../include/AsyncWork.h"
#include "../include/VertexFaces.h"
#include "../include/MeshTopologyCache.h"
#include <cassert>
#include <thread>

int main() {
    using namespace std::chrono_literals;
    using Mus::ActorRefresh;
    const auto start = ActorRefresh::Clock::time_point{};
    for (auto gap : {1200ms,1240ms,1250ms,1260ms}) {
        ActorRefresh spaced;
        spaced.Request(1, start, false);
        spaced.Start(1, start);
        spaced.Request(1, start + gap, false);
        assert(spaced.Ready(start + gap));
    }
    Mus::DeferredRefreshes waiting;
    Mus::DeferredRefreshes::ReadyQueue ready;
    waiting.Queue(ready, 10, 1, start + 1s, start);
    waiting.Queue(ready, 10, 4, start + 2s, start + 100ms);
    waiting.Promote(ready, start + 1s);
    assert(ready.empty() && waiting.Waiting().size() == 1);
    waiting.Retry(ready, 10, 16);
    assert(ready.empty());
    waiting.Promote(ready, start + 2s);
    assert(ready.at(10) == 21 && waiting.Waiting().empty());
    waiting.Queue(ready, 10, 8, start + 3s, start + 2s);
    waiting.Queue(ready, 10, 2, start + 2s, start + 2s);
    assert(ready.at(10) == 31 && waiting.Waiting().empty());
    ActorRefresh refresh;
    assert(refresh.Request(4, start, false) == 4 && refresh.Ready(start));
    auto old = refresh.Start(4, start);
    auto slots = refresh.Request(1, start + 100ms, false);
    assert(slots == 5 && !old->BeginGeneration());
    slots |= refresh.Request(8, start + 1100ms, false);
    slots |= refresh.Request(4, start + 2200ms, false);
    assert(slots == 13 && !refresh.Ready(start + 2399ms) && refresh.Ready(start + 2400ms));
    auto forced = refresh.Start(slots, start + 2400ms);
    assert(refresh.Request(1, start + 2410ms, false) == 1);
    assert(forced->BeginGeneration());
    assert(refresh.Ready(start + 3610ms));
    refresh.Request(8, start + 2420ms, true);
    assert(refresh.Ready(start + 2420ms));
    auto manual = refresh.Start(8, start + 2420ms);
    assert(refresh.Request(4, start + 2421ms, false) == 4);
    assert(manual->BeginGeneration());
    ActorRefresh equipment;
    equipment.Request(4, start, false);
    auto changing = equipment.Start(4, start);
    assert(equipment.Supersede(start + 2ms) == 4 && !changing->BeginGeneration());
    equipment.Request(~0u, start + 50ms, false);
    equipment.Request(~0u, start + 1240ms, false);
    assert(equipment.Ready(start + 2400ms));
    for (int test = 0; test < 100; ++test) {
        ActorRefresh actor;
        actor.Request(4, start, false);
        auto capture = actor.Start(4, start);
        bool generated = false;
        std::thread worker([&] { generated = capture->BeginGeneration(); });
        const auto remaining = actor.Request(1, start + 1ms, false);
        worker.join();
        assert(remaining == (generated ? 1u : 5u));
    }
    auto active = std::make_shared<Mus::ActorWorkState>();
    auto work = Mus::ActorWorkState::Claim(active, 10);
    assert(active->Count() == 1);
    work.reset();
    assert(active->Count() == 0);

    Mus::VertexFaces adjacency;
    const std::vector<std::uint32_t> input{3, 2, 3, 1, 2, 3};
    adjacency.Build(5, input);
    assert(adjacency[0].empty() && adjacency[4].empty());
    assert(adjacency[3].size() == 3 && adjacency[3][0] == 0 && adjacency[3][1] == 0 && adjacency[3][2] == 1);
    adjacency.Build(5, {});
    assert(adjacency[3].empty());
    try { adjacency.Build(3, input); assert(false); } catch (const std::out_of_range&) {}

    Mus::MeshTopologyCache topology;
    std::vector<std::uint8_t> boundary;
    unsigned builds=0;
    auto mark=[&](auto& flags){++builds;flags[1]=1;};
    topology.Prepare(5,input,true,adjacency,boundary,mark);
    assert(builds==1 && boundary[1] && adjacency[3].size()==3);
    adjacency.Build(5,{});
    boundary[1]=0;
    topology.Prepare(5,input,true,adjacency,boundary,mark);
    assert(builds==1 && boundary[1] && adjacency[3].size()==3);
    topology.Prepare(5,input,false,adjacency,boundary,mark);
    assert(boundary.empty() && builds==1);
    topology.Prepare(6,input,true,adjacency,boundary,mark);
    assert(builds==2 && boundary.size()==6);
    auto changed=input;
    changed[0]=0;
    topology.Prepare(5,changed,true,adjacency,boundary,mark);
    assert(builds==3 && adjacency[0].size()==1);
    topology.Prepare(5,input,true,adjacency,boundary,mark);
    assert(builds==3 && adjacency[0].empty());
}
