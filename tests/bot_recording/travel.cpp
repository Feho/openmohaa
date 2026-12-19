#include "playerbot_patrol.h"
#include "playerbot_travel.h"
#include <cstdlib>
#include <iostream>
using namespace BotLearn;
#define CHECK(x)                                                        \
    do {                                                                \
        if (!(x)) {                                                     \
            std::cerr << "Travel failure at " << __LINE__ << std::endl; \
            std::exit(1);                                               \
        }                                                               \
    } while (false)

static void CheckPatrol()
{
    using namespace BotPatrol;
    CHECK(Eligible("axis", "axis", 768.f * 768.f, 768));
    CHECK(!Eligible("axis", "allies", 0, 768));
    CHECK(!Eligible("allies", "axis", 0, 768));
    CHECK(!Eligible("ffa", "allies", 0, 768));
    CHECK(!Eligible("allies", "allies", 769.f * 769.f, 768));

    for (bool reachable : {false, true}) {
        int attempts = 0, takes = 0, points = 0, autonomous = 0;
        for (int i = 0; i < 1000; ++i) {
            const auto choice = Choose((i + .5f) / 1000.f, .5f, .2f, [&]() {
                ++attempts;
                return reachable;
            });
            takes += choice == Choice::Take;
            points += choice == Choice::Tactical;
            autonomous += choice == Choice::Autonomous;
        }
        CHECK(attempts == 500);
        CHECK(takes == (reachable ? 500 : 0));
        CHECK(points == (reachable ? 200 : 400));
        CHECK(autonomous == (reachable ? 300 : 600));
    }
    CHECK(Choose(0.f, 0.f, 0.f, []() { return true; }) == Choice::Autonomous);
    CHECK(Choose(.99f, 1.f, .2f, []() { return true; }) == Choice::Take);
}

int main()
{
    CheckPatrol();
    using namespace BotCapture;
    Window w;
    w.context = {"dm/test", 123, 1, 20, 42};
    w.session = {1, Source::Human};
    w.actors  = {Source::Human, Source::Human};
    Record r;
    r.source         = 1;
    r.state.grounded = true;
    r.state.origin   = {185, 0, 0};
    r.owned          = false;
    w.records.push_back(r);
    r.owned          = true;
    r.time           = 50;
    r.state.origin.x = 200;
    w.records.push_back(r);
    Record seen      = r;
    seen.kind        = Kind::Contact;
    seen.target      = 2;
    seen.relation    = Relation::Enemy;
    seen.cue.visible = seen.cue.checked = 1;
    w.records.push_back(seen);
    for (int i = 2; i < 7; ++i) {
        r.time           = i * 50;
        r.state.origin.x = 200 + i * 10;
        w.records.push_back(r);
    }
    Learner l;
    l.candidate.rules = 42;
    auto& places      = l.candidate.places;
    l.Accumulate(w);
    CHECK(places.size() == 1);
    auto& p = places.begin()->second;
    CHECK(p.samples == 6 && p.exposed == 4 && p.visits == 1 && p.arrivals[0] == 1);
    w.session.source = Source::Bot;
    l.Accumulate(w);
    CHECK(p.samples == 6);
    w.session.source = Source::Human;
    for (int i = 0; i < 50; ++i) {
        l.Accumulate(w);
    }
    CHECK(p.samples == 32);
    auto map = MapKey("dm/test", 123);
    CHECK(!places.contains(*Locate(map, {200, 0, 100})));
    CHECK(!places.contains(*Locate(MapKey("dm/test", 124), p.spot)));
    CHECK(!places.contains(*Locate(MapKey("dm/other", 123), p.spot)));
    Model restored;
    CHECK(Decode(Encode(l.candidate), 42, restored) && restored.places.size() == 1);
    Patrol patrol;
    auto   free = [](Point)
    {
        return 0.f;
    };
    auto ok = [](Point)
    {
        return true;
    };
    Point from {-250, 0, 0};
    CHECK(!patrol.Choose(places, map, from, {}, free, [](Point) { return false; }));
    CHECK(patrol.eligible == 1 && patrol.rejected == 1);
    Places floors = places;
    for (int z : {80, 160, 240}) {
        Place upper = p;
        upper.visits = 10;
        upper.spot.z = float(z);
        floors[*Locate(map, upper.spot)] = upper;
    }
    Patrol level;
    CHECK(level.Choose(floors, map, from, {}, free, ok)->z == 0);
    CHECK(level.eligible == 1 && level.rejected == 0);
    CHECK(!patrol.Choose(places, map, from, Point {-900, 0, 0}, free, ok));
    CHECK(!patrol.Choose(places, map, from, {}, [](Point) { return 2.f; }, ok));
    CHECK(patrol.Choose(places, map, from, {}, free, ok));
    CHECK(!patrol.Choose(places, map, from, {}, free, ok));
    p.exposed = 33;
    CHECK(!Decode(Encode(l.candidate), 42, restored));

    Model m;
    m.rules = 42;
    Travel      travel;
    TravelFrame f {
        0, 50, {0, 0, 0},
          90, 320
    };
    uint32_t seed = 1;
    Gesture  g;
    g.key            = {Action::Advance, Phase::Travel, 4};
    g.weapon         = 123;
    g.features.known = Features::Health;
    Query q {g.key, g.features, 42, 123};
    bool  blocked = false;
    auto  advance = [&]()
    {
        return travel.Advance(m, q, f, seed, [&](const Step&, const Step&, bool) { return !blocked; });
    };
    CHECK(!advance().id);
    auto& b                          = m.buckets[Key {4, 123}];
    b.total[size_t(Action::Advance)] = b.squares = b.quality = 1000;
    b.sessions                                               = 500;
    for (int i = 0; i < 5; ++i) {
        Step s;
        s.ms       = i * 50;
        s.along    = i * 8;
        s.height   = i * 3;
        s.held     = i == 1 ? 20 : 4;
        s.pressed  = i == 1 ? 16 : 0;
        s.released = i == 2 ? 16 : 0;
        g.steps.push_back(s);
    }
    CHECK(m.gestures.Insert(42, g));
    auto first = advance();
    CHECK(first.id && first.basis == 90 && first.step.along == 8 && (first.step.held & 48));
    f.now += 50;
    f.origin  = {0, 7, 3};
    auto next = advance();
    CHECK(next.id && next.step.along == 9 && next.step.height == 3 && next.step.held == 4 && !next.step.released);
    blocked = true;
    f.now += 50;
    CHECK(!advance().id && !travel.Active());
    f.now = 500;
    CHECK(!advance().id);
    blocked  = false;
    f.now    = 1000;
    f.origin = {800, 400, 0};
    CHECK(advance().id);
    travel.Interrupt();
    f.now += 50;
    CHECK(!advance().id);
    f.now = 1500;
    CHECK(advance().id);
    f.now += 300;
    CHECK(!advance().id && !travel.Active());
}
