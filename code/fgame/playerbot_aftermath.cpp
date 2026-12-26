// playerbot_aftermath.cpp: What bots do in the seconds after a fight, replayed from recorded players

#include "playerbot_spatial.h"
#include "g_local.h"
#include "playerbot.h"
#include "gamecvars.h"
#include "weapon.h"

#include <algorithm>
#include <cmath>

// Moments kept in memory. Those of the current map can also be replayed on their spot, so they get more room.
static constexpr size_t BOT_AFTERMATH_MAX_HERE = 512;
static constexpr size_t BOT_AFTERMATH_MAX_AWAY = 256;
static constexpr int    BOT_AFTERMATH_REST_MS  = 60000;
// How freely moments are drawn from their costs
static constexpr float  BOT_AFTERMATH_TEMPERATURE = 0.2f;
static constexpr size_t BOT_AFTERMATH_CHOICES     = 4;

// After a kill, the bot looks for another enemy this long before it relaxes
static constexpr int BOT_AFTERMATH_SCAN_MS = 250;
// Give up when something kept the bot from starting for this long
static constexpr int BOT_AFTERMATH_START_MS = 500;
// Time to check routes, over several frames when traces are short, before playing without moving
static constexpr int BOT_AFTERMATH_ROUTE_MS = 200;
// A kill longer than this after the bot saw an enemy is not the end of a fight, such as one by a mine
static constexpr int BOT_AFTERMATH_CONTACT_MS = 1500;
// An ally in an aftermath this close keeps the bot from starting one
static constexpr float BOT_AFTERMATH_ALLY_DIST = 512.0f;
// Playback can step this far to the recorded position while it aligns, without a walk along a path
static constexpr float BOT_AFTERMATH_STEP_DIST = 64.0f;

// The route is checked at points about this far apart, and at most this many of them
static constexpr float  BOT_AFTERMATH_ROUTE_STEP   = 32.0f;
static constexpr size_t BOT_AFTERMATH_ROUTE_POINTS = 24;

static constexpr float BOT_AFTERMATH_RELOAD_CLIP      = 0.6f;
static constexpr int   BOT_AFTERMATH_RELOAD_MIN_MS    = 300;
static constexpr int   BOT_AFTERMATH_RELOAD_RANDOM_MS = 900;

//
// BotAftermathMoments
//

void BotAftermathMoments::Clear()
{
    m_here.clear();
    m_away.clear();
}

void BotAftermathMoments::Cleanup()
{
    Clear();
    stats = {};
}

void BotAftermathMoments::Add(const BotSequence& take, const str& source)
{
    const bool here    = !str::icmp(take.map, level.mapname);
    auto&      moments = here ? m_here : m_away;
    const auto limit   = here ? BOT_AFTERMATH_MAX_HERE : BOT_AFTERMATH_MAX_AWAY;

    if (moments.size() >= limit) {
        return;
    }

    for (const BotAftermath::Moment& found : BotAftermath::Extract(take.samples, take.events)) {
        if (moments.size() >= limit) {
            break;
        }

        auto moment    = std::make_shared<BotAftermathMoment>();
        moment->info   = found;
        moment->source = source;
        moment->here   = here;
        moment->samples.assign(take.samples.begin() + found.first, take.samples.begin() + found.last + 1);
        moment->info.first = 0;
        moment->info.last  = moment->samples.size() - 1;
        moments.push_back(std::move(moment));
    }
}

bool BotAftermathMoments::SameSpot(const BotAftermathMoment& moment, const BotAftermath::Situation& bot)
{
    return moment.here && BotAftermath::SameSpot(moment.info, bot);
}

void BotAftermathMoments::Rest(BotAftermathMoment& moment)
{
    moment.restUntil = level.inttime + BOT_AFTERMATH_REST_MS;
}

std::vector<std::shared_ptr<BotAftermathMoment>>
BotAftermathMoments::Find(const BotAftermath::Situation& bot, size_t count, const std::function<float()>& random01)
{
    // Reads the take files again if some were saved
    botManager.GetLookClips().GetClips();

    // Positions on another map mean nothing here
    BotAftermath::Situation away = bot;
    away.z += 1000000.0f;

    std::vector<std::shared_ptr<BotAftermathMoment>> rested, found;
    std::vector<float>                               costs;
    for (const auto *moments : {&m_here, &m_away}) {
        for (const auto& moment : *moments) {
            if (level.inttime >= moment->restUntil) {
                rested.push_back(moment);
                costs.push_back(BotAftermath::Cost(moment->info, moment->here ? bot : away));
            }
        }
    }

    for (size_t index : BotPatrol::RankEntries(costs, count, BOT_AFTERMATH_TEMPERATURE, random01)) {
        found.push_back(rested[index]);
    }
    return found;
}

void BotAftermathMoments::PrintStatus(const BotSequenceCaller& caller)
{
    botManager.GetLookClips().GetClips();

    caller.Print(
        "%d aftermath moments on this map, %d elsewhere: played on their spot %d, elsewhere %d, still %d, nothing fit "
        "%d, completed %d, interrupted %d, failed %d, reloads %d",
        (int)m_here.size(),
        (int)m_away.size(),
        stats.sameSpot,
        stats.elsewhere,
        stats.still,
        stats.none,
        stats.completed,
        stats.interrupted,
        stats.failed,
        stats.reloads
    );
}

//
// BotController
//

// Called once when the bot killed its enemy, or found nothing where it lost one. Whether it lingers is decided here.
void BotController::FightEnded(bool kill)
{
    if (kill && m_aftermath.pendingAt && m_enemy.lastPos != vec_zero) {
        // Another kill in the same fight does not change the decision
        m_aftermath.pendingAt      = Q_max(level.inttime + BOT_AFTERMATH_SCAN_MS, m_combat.fireThroughUntil);
        m_aftermath.enemyPos       = m_enemy.lastPos;
        m_combat.attackStopAimTime = Q_max(m_combat.attackStopAimTime, m_aftermath.pendingAt);
        return;
    }

    m_aftermath.reset();
    if (g_bot_aftermath_chance->value <= 0) {
        return;
    }

    if (m_enemy.lastPos == vec_zero || m_sequence.IsActive() || IsScriptControlled() || controlledEnt->IsDead()
        || (kill && level.inttime - m_combat.lastSeenTime > BOT_AFTERMATH_CONTACT_MS)) {
        return;
    }

    const bool lingers = BotRandom() < BotAftermath::Chance(g_bot_aftermath_chance->value, m_style.caution);
    if (g_bot_debug_state->integer) {
        gi.Printf(
            "BOT %s: Aftermath of a %s, %s\n",
            controlledEnt->client->pers.netname,
            kill ? "kill" : "search",
            lingers ? "lingers" : "moves on"
        );
    }
    if (!lingers) {
        return;
    }

    // The recorded moments start after the last shot, so let the burst end first
    m_aftermath.pendingAt =
        kill ? Q_max(level.inttime + BOT_AFTERMATH_SCAN_MS, m_combat.fireThroughUntil) : level.inttime;
    m_aftermath.afterKill = kill;
    m_aftermath.enemyPos  = m_enemy.lastPos;
    if (kill) {
        // Keep looking where the enemy fell instead of patrolling in the meantime
        m_combat.attackStopAimTime = Q_max(m_combat.attackStopAimTime, m_aftermath.pendingAt);
    }
}

// Whether nothing more important than an aftermath wants the bot
bool BotController::CanStartAftermath()
{
    if (m_enemy.enemy || m_combat.challenger.target || m_curious.time > level.inttime || m_grenade.grenade
        || m_grenade.avoidTime > level.inttime || m_reaction.damageAt >= 0 || m_reaction.lookUntil > level.inttime
        || IsScriptControlled() || m_scriptControl.reloadRequested || level.intermissiontime || m_overwatch.dwellUntil
        || m_combat.fragUntil || m_combat.cover.plan.Active() || controlledEnt->GetLadder()) {
        return false;
    }

    if (g_gametype->integer >= GT_TEAM) {
        const Container<BotController *>& controllers = botManager.getControllerManager().getControllers();
        for (int i = 1; i <= controllers.NumObjects(); i++) {
            const BotController *other = controllers.ObjectAt(i);
            if (other != this && other->controlledEnt && other->m_aftermath.playing
                && other->controlledEnt->GetTeam() == controlledEnt->GetTeam()
                && (other->controlledEnt->origin - controlledEnt->origin).lengthSquared()
                       < Square(BOT_AFTERMATH_ALLY_DIST)) {
                return false;
            }
        }
    }

    // Team tasks are not chosen in combat, and the bot is still in it after a kill
    const int attackTime = m_combat.attackTime;
    m_combat.attackTime  = 0;
    m_team.nextUpdate    = 0;
    RefreshTeam();
    m_combat.attackTime = attackTime;
    return m_team.goal.task == BotTeam::Task::None && m_team.support.ally < 0;
}

void BotController::ListAftermathAttempts()
{
    const Vector& origin = controlledEnt->origin;
    Weapon       *weapon = controlledEnt->GetActiveWeapon(WEAPON_MAIN);

    BotAftermath::Situation bot;
    bot.x         = origin.x;
    bot.y         = origin.y;
    bot.z         = origin.z;
    bot.enemyYaw  = BotPatrol::YawOf(m_aftermath.enemyPos.x - origin.x, m_aftermath.enemyPos.y - origin.y);
    bot.viewYaw   = controlledEnt->GetViewAngles()[YAW];
    bot.afterKill = m_aftermath.afterKill;
    bot.caution   = m_style.caution;
    bot.crouched  = controlledEnt->maxs.z <= CROUCH_RUN_MAXS_Z;
    bot.weapon    = weapon ? weapon->getName().c_str() : "";

    const auto moments =
        botManager.GetAftermathMoments().Find(bot, BOT_AFTERMATH_CHOICES, [this]() { return BotRandom(); });

    for (const auto& moment : moments) {
        if (!BotAftermathMoments::SameSpot(*moment, bot)) {
            continue;
        }
        if (std::hypot(moment->info.x - origin.x, moment->info.y - origin.y) <= BOT_AFTERMATH_STEP_DIST) {
            m_aftermath.attempts.push_back({moment, 0.0f, true, true});
        }
        m_aftermath.attempts.push_back({moment, 0.0f, true, false});
    }
    for (const auto& moment : moments) {
        for (float pivot : BotAftermath::PIVOTS) {
            m_aftermath.attempts.push_back({moment, pivot, false, false});
        }
    }
}

// Whether the bot can walk the samples from where it is, with room for its stances and leans, and ground to stand on
BotController::RouteCheck BotController::CheckAftermathRoute(const std::vector<BotSequenceSample>& samples)
{
    static constexpr unsigned TRACES_PER_POINT = 4; // Hull, two for the ground, lean

    const Vector origin = controlledEnt->origin;
    const auto   clear  = BotLearn::CheckRoute(*controlledEnt, movement, 0);
    if (!clear || samples.empty()) {
        return RouteCheck::Blocked;
    }

    float length = (samples.front().origin - origin).lengthXY();
    for (size_t i = 1; i < samples.size(); i++) {
        length += (samples[i].origin - samples[i - 1].origin).lengthXY();
    }
    const float spacing = Q_max(BOT_AFTERMATH_ROUTE_STEP, length / BOT_AFTERMATH_ROUTE_POINTS);

    BotLearn::Step from;
    from.stance = controlledEnt->maxs.z <= CROUCH_RUN_MAXS_Z ? 1 : 0;

    float  walked = 0.0f;
    int    lean   = 0; // Side already checked since the last point
    Vector last   = origin;
    for (size_t i = 0; i < samples.size(); i++) {
        const BotSequenceSample& sample = samples[i];
        const bool               final  = i + 1 == samples.size();

        walked += (sample.origin - last).lengthXY();
        last = sample.origin;
        if (!final && walked < spacing && (!sample.lean || sample.lean == lean)) {
            continue;
        }

        if (!BotSpatial::TryReserve(TRACES_PER_POINT)) {
            return RouteCheck::Deferred;
        }

        // With a basis of 0 degrees, along is x and lateral is -y
        BotLearn::Step to;
        to.along   = sample.origin.x - origin.x;
        to.lateral = origin.y - sample.origin.y;
        to.height  = sample.origin.z - origin.z;
        to.yaw     = sample.yaw;
        to.lean    = sample.lean;
        to.stance  = (uint8_t)sample.stance;
        if (!clear(from, to, final)) {
            return RouteCheck::Blocked;
        }

        if (walked >= spacing) {
            walked = 0.0f;
            lean   = 0;
        }
        lean = sample.lean ? sample.lean : lean;
        from = to;
    }
    return RouteCheck::Clear;
}

bool BotController::StartAftermath(
    const BotAftermathState::Attempt& attempt, std::vector<BotSequenceSample> samples, bool still
)
{
    BotAftermathMoment& moment = *attempt.moment;
    auto                take   = std::make_shared<BotSequence>();

    take->name    = moment.source;
    take->map     = level.mapname;
    take->samples = std::move(samples);
    take->Prepare();

    str error;
    if (!PlaySequence(take, true, BotSequenceCaller::Quiet(), error, 0, true, true)) {
        return false;
    }

    auto& stats = botManager.GetAftermathMoments().stats;
    (still ? stats.still : attempt.sameSpot ? stats.sameSpot : stats.elsewhere)++;
    BotAftermathMoments::Rest(moment);

    const BotAftermath::Moment info  = moment.info;
    const char                *where = still            ? "still"
                                     : attempt.recorded ? "on its spot"
                                     : attempt.sameSpot ? "near its spot"
                                                        : "elsewhere";
    m_aftermath.reset();
    m_aftermath.playing   = true;
    m_aftermath.startTime = level.inttime;

    Weapon *weapon = controlledEnt->GetActiveWeapon(WEAPON_MAIN);
    if (weapon && weapon->GetClipSize(FIRE_PRIMARY) > 0
        && weapon->ClipAmmo(FIRE_PRIMARY) < weapon->GetClipSize(FIRE_PRIMARY) * BOT_AFTERMATH_RELOAD_CLIP) {
        m_aftermath.reloadAt =
            level.inttime
            + (info.reloadMs >= 0 ? info.reloadMs
                                  : BOT_AFTERMATH_RELOAD_MIN_MS + BotRandomInt(BOT_AFTERMATH_RELOAD_RANDOM_MS));
    }

    if (g_bot_debug_state->integer) {
        gi.Printf(
            "BOT %s: Aftermath plays '%s' %s, recorded kill %d, pivot %.0f, planned %.1f s, reload in %d ms\n",
            controlledEnt->client->pers.netname,
            take->name.c_str(),
            where,
            info.kill ? 1 : 0,
            still ? 0.0f : attempt.pivot,
            take->Duration() / 1000.0f,
            m_aftermath.reloadAt ? m_aftermath.reloadAt - level.inttime : -1
        );
    }
    return true;
}

// Start the aftermath of the fight that just ended, once the bot had a look around
void BotController::RefreshAftermath()
{
    if (!m_aftermath.pendingAt || level.inttime < m_aftermath.pendingAt) {
        return;
    }

    const int waited = level.inttime - m_aftermath.pendingAt;
    if (waited > BOT_AFTERMATH_START_MS) {
        m_aftermath.reset();
        return;
    }

    // Somebody is about to be noticed, or the bot is in the air: wait for the outcome
    if (!m_enemy.enemy && (m_combat.spotAwarenessEnemy || !controlledEnt->groundentity)) {
        return;
    }

    if (!CanStartAftermath()) {
        m_aftermath.reset();
        return;
    }

    if (m_aftermath.attempts.empty()) {
        ListAftermathAttempts();
    }
    if (m_aftermath.attempts.empty()) {
        botManager.GetAftermathMoments().stats.none++;
        m_aftermath.reset();
        return;
    }

    const Vector& origin   = controlledEnt->origin;
    const float   enemyYaw = BotPatrol::YawOf(m_aftermath.enemyPos.x - origin.x, m_aftermath.enemyPos.y - origin.y);
    const auto    rotation = [&](const BotAftermathState::Attempt& attempt)
    {
        return attempt.sameSpot ? 0.0f : enemyYaw - attempt.moment->info.enemyYaw + attempt.pivot;
    };

    for (; m_aftermath.nextAttempt < m_aftermath.attempts.size(); m_aftermath.nextAttempt++) {
        const BotAftermathState::Attempt attempt = m_aftermath.attempts[m_aftermath.nextAttempt];
        const BotAftermathMoment&        moment  = *attempt.moment;

        auto samples = BotAftermath::Adapt(
            moment.samples,
            moment.info,
            attempt.recorded ? moment.samples.front().origin : origin,
            rotation(attempt),
            false
        );
        const RouteCheck route = CheckAftermathRoute(samples);
        if (route == RouteCheck::Deferred) {
            if (waited < BOT_AFTERMATH_ROUTE_MS) {
                return; // Go on from this attempt next frame
            }
            break;
        }
        if (route == RouteCheck::Clear && StartAftermath(attempt, std::move(samples), false)) {
            return;
        }
    }

    // Nowhere to move: only the view, the stance and the lean of the best moment
    const BotAftermathState::Attempt best = m_aftermath.attempts.front();
    auto samples = BotAftermath::Adapt(best.moment->samples, best.moment->info, origin, rotation(best), true);
    if (!StartAftermath(best, std::move(samples), true)) {
        botManager.GetAftermathMoments().stats.none++;
        m_aftermath.reset();
    }
}

// Whether to press reload this frame. Tried until the weapon does it, as it may still be busy with the last shot.
bool BotController::AdvanceAftermathReload()
{
    if (!m_aftermath.playing || !m_aftermath.reloadAt || level.inttime < m_aftermath.reloadAt) {
        return false;
    }

    Weapon *weapon = controlledEnt->GetActiveWeapon(WEAPON_MAIN);
    if (!weapon || controlledEnt->GetNewActiveWeapon()) {
        return false;
    }

    if (weapon->GetState() == WEAPON_RELOADING) {
        m_aftermath.reloadAt = 0;
        botManager.GetAftermathMoments().stats.reloads++;
        if (g_bot_debug_state->integer) {
            gi.Printf(
                "BOT %s: Aftermath reload after %d ms\n",
                controlledEnt->client->pers.netname,
                level.inttime - m_aftermath.startTime
            );
        }
        return false;
    }
    return weapon->GetState() == WEAPON_READY;
}

void BotController::EndAftermath(BotSequenceResult result, const char *reason, bool interrupted)
{
    auto&      stats     = botManager.GetAftermathMoments().stats;
    const bool completed = !interrupted && result == BotSequenceResult::Completed;

    (interrupted ? stats.interrupted : completed ? stats.completed : stats.failed)++;
    if (g_bot_debug_state->integer && controlledEnt) {
        gi.Printf(
            "BOT %s: Aftermath %s after %.1f s%s%s\n",
            controlledEnt->client->pers.netname,
            interrupted ? "interrupted"
            : completed ? "completed"
                        : "failed",
            (level.inttime - m_aftermath.startTime) / 1000.0f,
            completed ? "" : ": ",
            completed ? "" : reason
        );
    }
    m_aftermath.reset();
}

// Rejoin the patrol take that the fight interrupted if it is close, or go into another one
bool BotController::ContinueAfterAftermath()
{
    if (!CanChoosePatrol() || m_combat.spotAwarenessEnemy) {
        return false;
    }

    if (m_patrolTake.resumePending) {
        m_patrolTake.nextResumeTry = 0;
        if (m_team.goal.task != BotTeam::Task::None || m_team.support.ally >= 0) {
            return false;
        }
        if (TryResumePatrolTake()) {
            return true;
        }
    }
    // Still pending when there is no path right now. RefreshPatrolState tries again.
    return !m_patrolTake.resumePending && TryChainPatrolTake();
}

// End a playback for something the bot noticed. After an aftermath, it may still rejoin its patrol take.
void BotController::InterruptSequence(const char *reason)
{
    if (m_aftermath.playing) {
        EndSequence(BotSequenceResult::Aborted, reason, true);
    } else {
        StopSequence(reason);
    }
}
