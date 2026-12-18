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
    current       = axis.Advance(current, -179, .05f, 8);
    CHECK(current == -179);
    float velocity = axis.speed;
    for (int i = 0; i < 50; ++i) {
        float target = i < 12 ? -60.f : 150.f;
        float next   = axis.Advance(current, target, .025f, 8);
        CHECK(std::abs(std::remainder(next - current, 360.f)) <= 9.001f);
        CHECK(std::abs(axis.speed - velocity) <= 90.001f);
        velocity = axis.speed;
        current  = next;
    }
    CHECK(std::abs(current - 150) < .01f);
}

static void LearnedAim()
{
    Model model;
    model.rules = 42;
    Key   key {4, 123, Phase::Exposure};
    auto& bucket                       = model.buckets[key];
    bucket.total[size_t(Action::Fire)] = 1000;
    bucket.squares = bucket.quality = 1000;
    bucket.sessions                 = 300;
    Gesture gesture;
    gesture.target           = true;
    gesture.key              = {Action::Fire, key.phase, key.family};
    gesture.weapon           = key.weapon;
    gesture.features.known   = Features::Health | Features::Range | Features::Bearing;
    gesture.features.health  = 100;
    gesture.features.range   = 400;
    gesture.features.bearing = 5;
    gesture.steps.resize(3);
    gesture.steps[0].yaw   = -5;
    gesture.steps[0].pitch = 2;
    gesture.steps[1].ms    = 200;
    gesture.steps[1].yaw   = 3;
    gesture.steps[1].held = gesture.steps[1].pressed = 1;
    gesture.steps[2].ms                              = 300;
    gesture.steps[2].released                        = 1;
    CHECK(model.gestures.Insert(42, gesture));
    Query q {gesture.key, gesture.features, model.rules, key.weapon};
    q.target = true;
    for (bool head : {false, true}) {
        Aim      aim;
        Reaction reaction;
        reaction.Begin(0, 200);
        uint32_t seed  = 1;
        auto     frame = [&](int time)
        {
            aim.Observe(time, {400, 0, 50}, head, 80);
            return aim.Advance(model, q, time, seed, reaction);
        };
        auto first = frame(100);
        CHECK(first && first->yaw == -5 && first->pitch == (head ? 0 : 2));
        CHECK(reaction.fireAt == 300);
        auto mid = frame(200);
        CHECK(mid && mid->yaw == -1 && mid->pitch == (head ? 0 : 1));
        auto late = frame(300);
        CHECK(late && late->yaw == 3 && reaction.Ready(300));
        // No fresh observation, no tracking, even with an active clip.
        CHECK(!aim.Advance(model, q, 350, seed, reaction));
        aim.Interrupt();
        q.weapon++;
        CHECK(!frame(400));
        --q.weapon;
    }
    Aim      aim;
    Reaction reaction;
    uint32_t seed = 1;
    aim.Observe(50, {400, 0, 50}, false, 80);
    CHECK(aim.Advance(model, q, 50, seed, reaction));
    CHECK(reaction.fireAt == 0);
    // A weapon change interrupts even before the next scheduled query.
    ++q.weapon;
    aim.Observe(100, {400, 0, 50}, false, 80);
    CHECK(!aim.Advance(model, q, 100, seed, reaction));
    --q.weapon;
    aim.Observe(150, {400, 0, 50}, false, 80);
    CHECK(!aim.Advance(model, q, 150, seed, reaction));
    aim.Interrupt();
    q.target = false;
    aim.Observe(300, {400, 0, 50}, false, 80);
    CHECK(!aim.Advance(model, q, 300, seed, reaction));
}

int main()
{
    Attention();
    Tracking();
    LearnedAim();
}
