#include "playerbot_combat_record.h"
#include <iostream>
#include <cstdlib>

using namespace BotCapture;

static void Check(bool success, int line)
{
    if (!success) {
        std::cerr << "Observation check failed on line " << line << '\n';
        std::exit(1);
    }
}

#define CHECK(condition) Check((condition), __LINE__)

static void StationaryDuel()
{
    Recorder r;
    auto     shooter = r.Bind(0, Source::Human), victim = r.Bind(1, Source::Human);
    for (int t = 0; t <= 2500; t += 50) {
        r.Observe(shooter, r.New(t, Kind::Sample), shooter);
    }
    auto press          = r.New(2500, Kind::Command);
    press.state.pressed = 1;
    r.Observe(shooter, press, shooter, {}, true);
    CHECK(!r.Counters().shots);
    const auto shot     = r.Fire(2550, shooter, 7, true);
    auto       change   = r.New(2550, Kind::Switch);
    change.state.weapon = 8;
    r.Observe(shooter, change, shooter);
    r.Outcome(3550, Kind::Damage, shooter, victim, Relation::Enemy, shot, 90, 4);
    r.Outcome(3550, Kind::Death, shooter, victim, Relation::Enemy, shot, 0, 4);
    CHECK(r.Ready().size() == 2);
    const auto& fatal = r.Ready().back();
    CHECK(fatal.end == End::Death && fatal.records.size() == 2);
    CHECK(fatal.records.front().source == 2 && fatal.records.front().target == 1);
    CHECK(!fatal.records.back().owned);
    CHECK(fatal.records.front().order < fatal.records.back().order);
    r.Advance(6550);
    CHECK(r.Ready().size() == 2);
    r.Advance(6551);
    const auto& combat = r.Ready().back();
    CHECK(combat.end == End::Quiet && combat.records.front().time == 500);
    CHECK(combat.records.back().attack == shot.id && combat.records.back().state.weapon == 7);
    CHECK(combat.records.back().owned && combat.records.back().source == 1 && combat.records.back().target == 2);
    CHECK(combat.records[combat.records.size() - 2].damage == 90);
    CHECK(r.Counters().shots == 1 && r.Counters().damage == 1 && r.Counters().deaths == 1);
}

static void Attribution()
{
    Recorder r;
    auto     old = r.Bind(1, Source::Human), victim = r.Bind(2, Source::Human), bot = r.Bind(3, Source::Bot);
    auto     shot = r.Fire(0, old, 3, true);
    r.Disconnect(1);
    CHECK(r.Ready().back().end == End::Disconnect && r.Ready().back().incomplete);
    auto replacement = r.Bind(1, Source::Human);
    CHECK(!r.Live(old) && r.Live(replacement));
    r.Outcome(100, Kind::Damage, replacement, victim, Relation::Enemy, shot, 12, 4);
    r.Outcome(150, Kind::Damage, {}, victim, Relation::Unknown, {}, 5, 9);
    auto botShot = r.Fire(175, bot, 4, false);
    r.Outcome(200, Kind::Damage, bot, victim, Relation::Enemy, botShot, 1, 1);
    r.Finish(victim, End::Discontinuity);
    const auto& window = r.Ready().back();
    CHECK(window.incomplete && window.records.size() == 3);
    CHECK(!window.records[0].source && window.records[0].relation == Relation::Unknown);
    CHECK(window.records[1].cause == 9 && !window.records[1].attack && !window.records[1].source);
    CHECK(window.actors.size() == 2 && window.actors.back() == Source::Bot);
    CHECK(window.records.back().interactionWeight == 0);
    CHECK(r.Counters().shots == 1);
    CHECK(Weight(Source::Bot, Source::Human, Relation::Enemy) == 0);
    CHECK(Weight(Source::Unknown, Source::Human, Relation::Enemy) == 0);
    CHECK(Weight(Source::Human, Source::Human, Relation::Enemy) == 1);
    CHECK(Weight(Source::Human, Source::Bot, Relation::Enemy) == .5f);
    CHECK(Weight(Source::Human, Source::Human, Relation::Ally) == 0);
    r.Reset(true);
    CHECK(r.Live(replacement) && r.Ready().empty());
    r.Reset();
    CHECK(r.Ready().empty() && !r.Live(replacement));
    CHECK(r.Bind(1, Source::Human) != replacement);
}

static void RulesAndPellets()
{
    Recorder r;
    Context  map {"dm/mohdm4", 123, 1, 20, 456};
    r.SetContext(map);
    auto human = r.Bind(0, Source::Human), bot = r.Bind(1, Source::Bot);
    auto shot = r.Fire(20, human, 5, false);
    for (int i = 0; i < 5; i++) {
        r.Outcome(20, Kind::Damage, human, bot, Relation::Enemy, shot, 4, 3);
    }
    r.SetContext(map);
    CHECK(r.Ready().empty());
    ++map.rules;
    r.SetContext(map);
    const auto& first = r.Ready().front();
    CHECK(first.context.rules == 456 && first.incomplete && first.records.size() == 6);
    for (size_t i = 1; i < first.records.size(); ++i) {
        CHECK(first.records[i].attack == shot.id && first.records[i].order == i);
        CHECK(first.records[i].interactionWeight == .5f);
    }
    r.Observe(human, r.New(21, Kind::Sample), human);
    r.Finish(human, End::Disconnect);
    CHECK(r.Ready().back().records.size() == 1 && r.Ready().back().context == map);
}

static void Limits()
{
    Recorder r;
    auto     player = r.Bind(0, Source::Human);
    for (int t = 0; t <= 12000; t += 50) {
        r.Observe(player, r.New(t, Kind::Contact), player, {}, true);
    }
    r.Finish(player, End::Disconnect);
    CHECK(r.Ready().size() == 2 && r.Ready().front().end == End::Split);
    int owned = 0, overlap = 0;
    for (const auto& window : r.Ready()) {
        for (const auto& record : window.records) {
            if (record.owned) {
                ++owned;
            } else {
                ++overlap;
            }
            CHECK(record.cue.checked == 0 && record.cue.visible == 0);
        }
    }
    CHECK(owned == 241 && overlap > 0);
    for (size_t i = 0; i < MaxRecords * (MaxWindows + 1); ++i) {
        r.Observe(player, r.New(13000, Kind::Command), player);
    }
    CHECK(r.Ready().size() == MaxWindows && r.Counters().evicted && r.Counters().overflows);
    for (const auto& window : r.Ready()) {
        CHECK(window.incomplete && window.records.size() <= MaxRecords);
    }
}

static void ContextEdges()
{
    Recorder r;
    auto     human = r.Bind(0, Source::Human), other = r.Bind(1, Source::Human);
    auto     contact    = r.New(10, Kind::Contact);
    contact.cue.checked = 3;
    contact.cue.visible = 2;
    contact.relation    = Relation::Enemy;
    r.Observe(human, contact, human, other, true);
    auto dry          = r.New(10, Kind::Command);
    dry.state.pressed = 1;
    dry.state.clip    = 0;
    r.Observe(human, dry, human);
    for (bool reloading : {true, false}) {
        auto edge            = r.New(reloading ? 50 : 900, Kind::Reload);
        edge.state.reloading = reloading;
        r.Observe(human, edge, human);
    }
    r.Finish(human, End::Discontinuity);
    const auto& events = r.Ready().front().records;
    CHECK(events.size() == 4 && events[0].target == 2 && events[0].interactionWeight == 1);
    CHECK(events[0].cue.visible == 2 && events[0].cue.checked == 3);
    CHECK(events[1].state.pressed && !events[1].state.clip && !events[1].attack && !r.Counters().shots);
    CHECK(events[2].state.reloading && !events[3].state.reloading);
    CHECK(r.Ready().front().incomplete);
    r.Pop();
    auto mine = r.Fire(1000, human, 12, false);
    r.Outcome(5000, Kind::Damage, human, other, Relation::Enemy, mine, 80, 5);
    r.Outcome(5001, Kind::Damage, {}, other, Relation::Unknown, {}, 10, 5);
    r.Finish(other, End::Death);
    const auto& hits = r.Ready().back().records;
    CHECK(hits.size() == 2 && hits[0].attack == mine.id && hits[0].state.weapon == 12);
    CHECK(!hits[1].source && !hits[1].attack);
}

int main()
{
    ContextEdges();
    StationaryDuel();
    Attribution();
    RulesAndPellets();
    Limits();
}
