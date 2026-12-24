#include "playerbot_aftermath.h"
#include <iostream>

using namespace BotAftermath;
#define CHECK(test)                                                   \
    do {                                                              \
        if (!(test)) {                                                \
            std::cerr << "Aftermath failure at " << __LINE__ << '\n'; \
            return 1;                                                 \
        }                                                             \
    } while (false)

struct Sample : BotSampleFields {
    std::array<float, 3> origin {};
    bool                 wantCrouch = false;
};

using Track  = std::vector<Sample>;
using Events = std::vector<BotTakeEvent>;

// Fires at 1 s facing 90, stands, then runs along +x at 200 units per second from runAt
static Track MakeTrack(int runAt, int length = 12000)
{
    Track track;
    for (int time = 0; time <= length; time += 50) {
        Sample sample;
        sample.time      = time;
        sample.yaw       = 90;
        sample.origin[0] = time > runAt ? (time - runAt) * .2f : 0;
        sample.marks     = time == 1000 ? BOT_SEQ_MARK_FIRE : 0;
        sample.pressed   = time == 1000 ? PRIMARY_ATTACK : 0;
        track.push_back(sample);
    }
    return track;
}

int main()
{
    CHECK(Extract(Track {}, {}).empty());
    CHECK(Extract(Track(1), {}).empty());

    // Ends just after the run begins
    const Track track   = MakeTrack(3000);
    auto        moments = Extract(track, {});
    CHECK(moments.size() == 1);
    CHECK(moments[0].first == 21 && moments[0].movesOff && !moments[0].kill && moments[0].reloadMs == -1);
    CHECK(moments[0].durationMs == 3000 + DEPART_LEAD_MS - 1050);
    CHECK(moments[0].shotYaw == 90 && moments[0].enemyYaw == 90 && moments[0].weapon.empty());

    // Never leaves, or leaves at once
    moments = Extract(MakeTrack(99999), {});
    CHECK(moments.size() == 1 && !moments[0].movesOff && moments[0].durationMs == MAX_DURATION_MS);
    CHECK(Extract(MakeTrack(1200), {}).empty());

    // The next fight cuts the quiet time short, unless the player had left before it
    Track cut                     = MakeTrack(99999);
    cut[(1000 + 3000) / 50].marks = BOT_SEQ_MARK_HURT;
    CHECK(Extract(cut, {}).empty());
    cut                           = MakeTrack(2000);
    cut[(1000 + 3000) / 50].marks = BOT_SEQ_MARK_FIRE;
    moments                       = Extract(cut, {});
    CHECK(!moments.empty() && moments[0].movesOff && moments[0].durationMs == 2000 + DEPART_LEAD_MS - 1050);
    // Aiming through a scope is not a shot
    cut             = MakeTrack(3000);
    cut[20].pressed = 2;
    CHECK(Extract(cut, {}).empty());
    // The trigger can be released between two samples
    cut[20].pressed  = 0;
    cut[20].released = PRIMARY_ATTACK;
    CHECK(Extract(cut, {}).size() == 1);
    // Only the last shot of a burst counts
    cut             = MakeTrack(3000);
    cut[22].marks   = BOT_SEQ_MARK_FIRE;
    cut[22].pressed = PRIMARY_ATTACK;
    moments         = Extract(cut, {});
    CHECK(moments.size() == 1 && moments[0].first == 23);

    // Moments with something a replay cannot do
    for (int kind = 0; kind < 3; kind++) {
        Track odd = track;
        if (kind == 0) {
            odd[40].onGround = false;
        } else if (kind == 1) {
            odd[40].grenade = BotThrow::Primary;
        } else {
            odd[40].pressed = USE_BUTTON;
        }
        CHECK(Extract(odd, {}).empty());
    }

    // Events of this shot, and of others
    const auto event = [](BotTakeEventKind kind, int time, const char *weapon, float x = 0, float y = 0)
    {
        return BotTakeEvent {kind, time, weapon, x, y, 0};
    };
    moments = Extract(
        track,
        {event(BotTakeEventKind::Weapon, 200, "Thompson"),
         event(BotTakeEventKind::Kill, 950, "Thompson", -100, 0),
         event(BotTakeEventKind::Reload, 1550, "Thompson"),
         event(BotTakeEventKind::Weapon, 8000, "Colt 45")}
    );
    CHECK(moments[0].kill && BotPatrol::YawBetween(moments[0].enemyYaw, 180) < .01f && moments[0].shotYaw == 90);
    CHECK(moments[0].weapon == "Thompson" && moments[0].reloadMs == 500);
    moments = Extract(
        track,
        {event(BotTakeEventKind::Reload, 100, ""),
         event(BotTakeEventKind::Kill, 1600, "", 100, 0),
         event(BotTakeEventKind::Reload, 9000, "")}
    );
    CHECK(!moments[0].kill && moments[0].reloadMs == -1 && moments[0].enemyYaw == 90);

    // Same spot
    Moment moment;
    moment.enemyYaw   = 175;
    moment.durationMs = 3000;
    moment.kill       = true;
    Situation bot;
    bot.enemyYaw  = -175;
    bot.afterKill = true;
    CHECK(SameSpot(moment, bot));
    bot.enemyYaw = 90;
    CHECK(!SameSpot(moment, bot));
    bot.enemyYaw = 175;
    bot.x        = 129;
    CHECK(!SameSpot(moment, bot));
    bot.x = 0;
    bot.z = 49;
    CHECK(!SameSpot(moment, bot));

    // Cost
    const float elsewhere = Cost(moment, bot);
    bot.z                 = 0;
    const float best      = Cost(moment, bot);
    CHECK(best == 0 && elsewhere > best);
    bot.afterKill = false;
    CHECK(Cost(moment, bot) > best);
    bot.afterKill = true;
    bot.crouched  = true;
    CHECK(Cost(moment, bot) > best);
    bot.crouched = false;
    bot.weapon   = "Thompson";
    CHECK(Cost(moment, bot) == best);
    moment.weapon = "Colt 45";
    CHECK(Cost(moment, bot) > best);

    Moment brief = moment, lengthy = moment;
    brief.durationMs   = 800;
    lengthy.durationMs = 6000;
    bot.caution        = 0;
    CHECK(Cost(brief, bot) < Cost(lengthy, bot));
    bot.caution = 1;
    CHECK(Cost(brief, bot) > Cost(lengthy, bot));

    // Adapt
    Track recorded           = track;
    recorded[60].lean        = 1;
    recorded[65].forwardmove = 127;
    recorded[65].buttons     = 4;
    moments                  = Extract(recorded, {});
    const std::array<float, 3> position {10, 20, 30};
    const auto                 turned = Adapt(recorded, moments[0], position, 100, false);
    CHECK(turned.size() == moments[0].last - moments[0].first + 1);
    CHECK(turned.front().time == 0 && turned.back().time == moments[0].durationMs && turned.front().origin == position);
    CHECK(BotPatrol::YawBetween(turned.front().yaw, 190) < .01f && std::fabs(turned.front().yaw) <= 180);

    const auto quarter = Adapt(recorded, moments[0], position, 90, false);
    CHECK(std::fabs(quarter.back().origin[0] - 10) < .01f);
    CHECK(std::fabs(quarter.back().origin[1] - 20 - DEPART_LEAD_MS * .2f) < .01f && quarter.back().origin[2] == 30);
    CHECK(quarter[60 - 21].lean == 1 && quarter[65 - 21].forwardmove == 127 && !quarter[65 - 21].buttons);

    const auto still = Adapt(recorded, moments[0], position, 90, true);
    CHECK(still.back().origin == position && still[60 - 21].lean == 1 && !still[65 - 21].forwardmove);
    CHECK(BotPatrol::YawBetween(still.back().yaw, 180) < .01f);

    CHECK(PIVOTS[0] == 0);

    CHECK(Chance(0, 1) == 0 && Chance(-1, 1) == 0 && Chance(1, 0) == 1 && Chance(.7f, .5f) == .7f);
    CHECK(Chance(.7f, 0) < .7f && Chance(.7f, 1) > .7f && Chance(.7f, 1) < 1);
    return 0;
}
