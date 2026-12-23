#include "TextureInputRetries.h"
#include <cassert>
#include <set>

int main() {
    using Retry = Mus::TextureInputRetries;
    Retry queue;
    std::vector<Retry::Ticket> tickets;
    auto save = [&](Retry::Ticket t) { tickets.push_back(t); };
    Retry::Failures body{{2, {"skin", "feet"}}};
    queue.Complete(7, 100, 4, body, save);
    queue.Complete(7, 100, 1, {}, save);
    queue.Complete(7, 100, 4, {{2, {"feet", "skin"}}}, save);
    assert(tickets.size() == 1 && tickets[0].delay == 30);
    assert(queue.Consume(tickets[0], 100) && !queue.Consume(tickets[0], 100));
    queue.Complete(7, 100, 4, body, save);
    assert(tickets.size() == 2 && tickets[1].delay == 60 && queue.Consume(tickets[1], 100));
    queue.Complete(7, 100, 4, body, save);
    assert(tickets.size() == 2);
    queue.Complete(7, 100, 4, {{2, {"new shape"}}}, save);
    assert(tickets.size() == 3 && tickets.back().delay == 30);
    queue.Complete(7, 100, 4, {}, save);
    queue.Complete(7, 100, 4, body, save);
    assert(!queue.Consume(tickets[2], 100));
    assert(!queue.Consume(tickets[3], 101));
    queue.Complete(7, 101, 4, body, save);
    assert(tickets.back().delay == 30);
    queue.clear();
    assert(!queue.Consume(tickets.back(), 101));

    // One slot, two members. Changing the failed subset or moving one member
    // to the cache must not restart the retry sequence.
    struct Input { unsigned slot; std::string textureName, detailTexturePath, overlayTexturePath, maskTexturePath; };
    struct Result { unsigned slot; std::string textureName; int* geometry; bool existResource; std::size_t auxiliaryKey{}; };
    int a=0,b=0;
    std::vector<std::pair<int*,Input>> inputs{{&a,{2,"skin"}},{&b,{2,"feet"}}};
    inputs[1].second.maskTexturePath = "feet-mask";
    auto feetKey = Retry::AuxiliaryKey(inputs[1].second);
    std::vector<Result> results;
    tickets.clear();
    queue.Complete(7, 101, 4, Retry::FailedSlots(inputs,results,std::set<std::string>{"skin"}), save);
    assert(tickets.size()==1 && queue.Consume(tickets[0],101));
    queue.Complete(7, 101, 4, Retry::FailedSlots(inputs,results,std::set<std::string>{"feet"}), save);
    assert(tickets.size()==2 && tickets[1].delay==60 && queue.Consume(tickets[1],101));
    inputs.pop_back();
    results.push_back({2,"feet",&b,true,feetKey});
    queue.Complete(7, 101, 4, Retry::FailedSlots(inputs,results,std::set<std::string>{"skin"}), save);
    assert(tickets.size()==2);
    for (auto path : {&Input::detailTexturePath, &Input::overlayTexturePath, &Input::maskTexturePath}) {
        inputs.front().second.*path = "changed.dds";
        const auto count = tickets.size();
        queue.Complete(7, 101, 4, Retry::FailedSlots(inputs,results,std::set<std::string>{"skin"}), save);
        assert(tickets.size()==count+1 && tickets.back().delay==30);
        assert(queue.Consume(tickets.back(),101));
    }
    results.clear();
    queue.Complete(7, 101, 4, Retry::FailedSlots(inputs,results,std::set<std::string>{"skin"}), save);
    assert(tickets.size()==6 && tickets.back().delay==30);
}
