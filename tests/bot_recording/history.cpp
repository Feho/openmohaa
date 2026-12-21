#include "playerbot_history.h"
#include <vector>

int main()
{
    BotHistory::Ring     history;
    BotHistory::Decision decision {};
    std::vector<int>     times;
    auto                 collect = [&](int time, const auto&)
    {
        times.push_back(time);
    };
    history.ForEach(collect);
    history.Record(10, decision);
    history.Record(20, decision);
    decision.hazard = BotHazardMode::Grenade;
    history.Record(30, decision);
    decision.scripted = true;
    history.Record(40, decision);
    history.ForEach(collect);
    if (times != std::vector<int> {10, 30, 40}) {
        return 1;
    }
    for (int time = 50; time < 100; ++time) {
        decision.visible = !decision.visible;
        history.Record(time, decision);
    }
    times.clear();
    history.ForEach(collect);
    if (times.size() != 32) {
        return 2;
    }
    for (int i = 0; i < 32; ++i) {
        if (times[i] != 68 + i) {
            return 3;
        }
    }
    history = {};
    times.clear();
    history.ForEach(collect);
    return times.empty() ? 0 : 4;
}
