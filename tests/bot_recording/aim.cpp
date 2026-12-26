#include "playerbot_view.h"
#include "playerbot_combat_aim.h"
#include "playerbot_combat_model.h"
#include <cmath>
#include <cstdlib>
#include <iostream>

using namespace BotLearn;
#define CHECK(test)                                                  \
    do {                                                             \
        if (!(test)) {                                               \
            std::cerr << "Aim failure at " << __LINE__ << std::endl; \
            std::exit(1);                                            \
        }                                                            \
    } while (false)

using View = BotAimDirective;
static_assert(BotCanGlanceAtSound(false, false));
static_assert(!BotCanGlanceAtSound(true, false));
static_assert(!BotCanGlanceAtSound(false, true));
static_assert(!BotCanGlanceAtSound(true, true));
static_assert(BotProfileScatter(true, View::AimAtPoint));
static_assert(!BotProfileScatter(false, View::AimAtPoint));
static_assert(!BotProfileScatter(true, View::PlayAngles));
static_assert(!BotProfileScatter(true, View::TrackAngles));
static_assert(BotTravelView(View::AimAlongPath, true, true) == View::TravelAngles);
static_assert(BotTravelView(View::AimAlongPath, false, true) == View::AimAlongPath);
static_assert(BotTravelView(View::AimAlongPath, true, false) == View::AimAlongPath);
static_assert(BotTravelView(View::AimAtPoint, true, true) == View::AimAtPoint);
static_assert(BotTravelView(View::PlayAngles, true, true) == View::PlayAngles);

static void Attention()
{
    Reaction focus;
    focus.Begin(100, 300);
    CHECK(focus.turnAt == 250 && !focus.Ready(399) && focus.Ready(400));
    CHECK(Reaction::Recognized(600, 400) && !Reaction::Recognized(800, 400));
    focus.Begin(800, 0);
    CHECK(focus.Ready(800) && focus.turnAt == 800);
    // After a kill the turn waits, and the shot keeps its distance from it
    focus.Begin(1000, 200);
    focus.NotBefore(1400);
    CHECK(focus.turnAt == 1400 && focus.fireAt == 1500);
    focus.NotBefore(1200);
    CHECK(focus.turnAt == 1400 && focus.fireAt == 1500);
    CHECK(RefocusDelay(.1f, 1, 0) == 250 && RefocusDelay(.2f, .5f, 1) == 530);
    CHECK(RefocusDelay(2, 0, 1) <= 650 && RefocusDelay(.5f, .5f, 0) > RefocusDelay(.1f, .5f, 0));
    // The burst outlasts the enemy but ends before the turn
    CHECK(FireThroughTime(250, 0) == 125 && FireThroughTime(650, 1) < 650);
    CHECK(FireThroughTime(400, 1) > FireThroughTime(400, 0));
    focus.Begin(800, 0);
    int                 left = 1, right = 2, draws = 0;
    PendingFocus<int *> pending;
    auto                sample = [&]()
    {
        ++draws;
        return 300;
    };
    CHECK(!pending.Ready(&left, 850, 900, sample, focus));
    CHECK(!pending.Ready(&left, 900, 1000, sample, focus));
    CHECK(draws == 1 && focus.fireAt == 800);
    CHECK(!pending.Ready(&right, 1050, 1100, sample, focus));
    CHECK(!pending.Ready(&right, 1100, 1349, sample, focus));
    CHECK(pending.Ready(&right, 1300, 1350, sample, focus));
    CHECK(draws == 2 && !pending.target && focus.Ready(1350));
    // Spotting took longer than the sampled response.
    CHECK(pending.Ready(&left, 1500, 1900, sample, focus) && focus.fireAt == 1800);
}

static void Tracking()
{
    Aim aim;
    CHECK(aim.Observe(0, {100, 0, 50}, false, 100).y == 0);
    CHECK(aim.Observe(50, {100, 20, 50}, false, 100).y == 0);
    CHECK(aim.Observe(100, {100, 40, 50}, false, 100).y == 0);
    CHECK(aim.Observe(150, {100, 20, 50}, false, 100).y == 20);
    CHECK(aim.Observe(200, {100, 0, 50}, false, 100).y == 40);
    CHECK(aim.Observe(250, {100, -20, 50}, false, 100).y == 20);
    CHECK(aim.Observe(300, {100, -40, 72}, true, 100).z == 72);
    aim.Interrupt();
    CHECK(aim.Observe(350, {200, 0, 72}, true, 100).x == 200);

    Axis  axis;
    float current = 179;
    current       = axis.Advance(current, -179, .05f, 360, 3600);
    CHECK(current == -179);
    float velocity = axis.speed;
    for (int i = 0; i < 50; ++i) {
        float target = i < 12 ? -60.f : 150.f;
        float next   = axis.Advance(current, target, .025f, 360, 3600);
        CHECK(std::abs(std::remainder(next - current, 360.f)) <= 9.001f);
        CHECK(std::abs(axis.speed - velocity) <= 90.001f);
        velocity = axis.speed;
        current  = next;
    }
    CHECK(std::abs(current - 150) < .01f);
}

static void LearnedAim()
{
    using namespace BotCapture;
    Learner learner;
    learner.candidate.rules = 42;
    Window w;
    w.session       = {1, Source::Human};
    w.actors        = {Source::Human, Source::Human};
    w.context.rules = 42;
    auto record     = [&](int time, Kind kind, float yaw) -> Record&
    {
        auto& r        = w.records.emplace_back();
        r.source       = 1;
        r.kind         = kind;
        r.time         = time;
        r.state.weapon = 123;
        r.state.yaw    = yaw;
        return r;
    };
    for (int time = 0; time <= 1300; time += 50) {
        float yaw = time == 0 ? 340 : time == 50 ? 345 : time == 100 ? 355 : 0;
        record(time, Kind::Sample, yaw);
        if (!(time % 100)) {
            auto& r       = record(time, Kind::Contact, yaw);
            r.relation    = Relation::Enemy;
            r.target      = 2;
            r.cue.range   = 400;
            r.cue.bearing = std::remainder(1.f - yaw, 360.f);
            r.cue.visible = r.cue.checked = 3;
        }
        if (time == 250 || time == 750) {
            record(time, Kind::Command, yaw).state.pressed = 1;
        }
        if (time == 550 || time == 1050) {
            record(time, Kind::Command, yaw).state.released = 1;
        }
    }

    auto& model = learner.candidate;
    CHECK(!model.AimFor(123, 400).Ready());
    learner.Accumulate(w);
    auto stats = model.AimFor(123, 400);
    CHECK(stats.Ready() && stats.speed.weight == 3 && stats.acceleration.weight == 1);
    CHECK(stats.scatter.mean > .4f && stats.scatter.mean < .5f);
    CHECK(stats.trigger.mean == stats.scatter.mean && stats.response.mean == 250);
    CHECK(stats.burst.mean == 300 && stats.pause.mean == 200);
    CHECK(stats.burst.Blend(500) == 500);
    CHECK(!model.AimFor(124, 400).Ready() && !model.AimFor(123, 1400).Ready());
    for (auto& r : w.records) {
        r.owned = false;
    }
    learner.Accumulate(w);
    CHECK(model.AimFor(123, 400).speed.weight == 3);
    for (auto& r : w.records) {
        r.owned = true;
    }
    w.session.source = Source::Bot;
    learner.Accumulate(w);
    CHECK(model.AimFor(123, 400).speed.weight == 3);
    w.session.source = Source::Human;
    for (int i = 0; i < 10; ++i) {
        learner.Accumulate(w);
    }
    CHECK(model.AimFor(123, 400).scatter.weight == 64);
    Model copy;
    CHECK(Decode(Encode(model), 42, copy));
    CHECK(Encode(model) == Encode(copy));
    CHECK(copy.AimFor(123, 400).burst.Blend(500) < 400);
    model.aiming.begin()->second.speed.weight = -1;
    CHECK(!Decode(Encode(model), 42, copy));

    Aim aim;
    aim.Configure(copy, 123, 400);
    uint32_t seed = 1;
    for (int time = 0; time <= 1000; time += 50) {
        auto point = aim.Observe(time, {400, time * .2f, 50}, false, 100);
        if (time >= 150) {
            CHECK(std::abs(point.y - time * .2f) < .001f);
        }
        auto [yaw, pitch] = aim.Drift(time, .05f, seed);
        CHECK(std::abs(yaw) <= 1.15f && std::abs(pitch) <= .7f);
    }
    CHECK(aim.Observe(1050, {400, 190, 50}, false, 100).y > 200);
    aim.Observe(1100, {400, 180, 60}, true, 100);
    CHECK(aim.Drift(1100, .05f, seed).second == 0);
    aim.Configure(copy, 124, 400);
    CHECK(!aim.stats.Ready() && aim.Observe(1150, {400, 10, 60}, true, 100).y == 10);
}

static void Control()
{
    for (float dt : {.1f, .05f, .025f, .016f}) {
        for (float target : {-90.f, -1.f, 15.f, 45.f, 179.f}) {
            Axis  axis;
            float current = 0;
            for (int i = 0; i < 100; ++i) {
                float next = axis.Advance(current, target, dt, 540, 5400);
                CHECK(std::abs(next) <= std::abs(target) + .001f);
                CHECK(std::abs(target - next) <= std::abs(target - current) + .001f);
                current = next;
            }
            CHECK(std::abs(target - current) < .001f);
        }
    }
    CHECK(Aligned(359, 1, Radius(16, 400), Radius(24, 400), 1));
    CHECK(!Aligned(1, 0, Radius(16, 1400), Radius(24, 1400), 1));
    CHECK(!Aligned(0, 5, Radius(16, 400), Radius(24, 400), 1));
    Burst burst;
    burst.Fired(100, 50, 100, 150);
    CHECK(burst.remaining == 50 && !burst.resume);
    burst.Fired(150, 50, 500, 150);
    CHECK(!burst.remaining && burst.resume == 350);
}

int main()
{
    Attention();
    Tracking();
    LearnedAim();
    Control();
}
