/*
===========================================================================
Copyright (C) 2024 the OpenMoHAA team

This file is part of OpenMoHAA source code.

OpenMoHAA source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

OpenMoHAA source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with OpenMoHAA source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/
// playerbot.cpp: Multiplayer bot system.
//
// FIXME: Refactor code and use OOP-based state system

#include "../corepp/tiki.h"
#include "playerbot_combat_model.h"
#include "playerbot_learning.h"
#include "playerbot_observation.h"
#include "g_local.h"
#include "actor.h"
#include "playerbot.h"
#include "playerbot_patrol.h"
#include "playerbot_profile.h"
#include "consoleevent.h"
#include "debuglines.h"
#include "dm_manager.h"
#include "playerstart.h"
#include "scriptexception.h"
#include "vehicleturret.h"
#include "weaputils.h"
#include "g_bot.h"
#include "gamecvars.h"
#include "windows.h"
#include <float.h>
#include <algorithm>
#include <limits>

// We assume that we have limited access to the server-side
// and that most logic come from the playerstate_s structure

CLASS_DECLARATION(Listener, BotController, NULL) {
    {NULL, NULL}
};

// Sound investigation tuning. Distances are in world units, times in milliseconds.

// Gunfire, explosions and grenades within this distance are always noticed
static constexpr float BOT_SOUND_CLOSE_DIST = 1000.0f;
// Footsteps are heard from much farther, but nobody turns or walks toward steps beyond this distance
static constexpr float BOT_SOUND_FOOTSTEP_DIST = 700.0f;
// A sound this close to the one being investigated is treated as the same sound
static constexpr float BOT_SOUND_SAME_DIST = 512.0f;
// A closer sound within this of the one being checked is the same player moving: the bot follows it
static constexpr float BOT_SOUND_FOLLOW_DIST = 1024.0f;
// Elsewhere, a sound replaces the one being checked only when at most this fraction as far
static constexpr float BOT_SOUND_SWITCH_FRACTION = 0.6f;
// Horizontal hearing error: fraction of the distance, and its cap
static constexpr float BOT_SOUND_ERROR_FRACTION = 0.12f;
static constexpr float BOT_SOUND_ERROR_MAX      = 384.0f;
// Belief weight of a sound the bot does not investigate, fights excepted. Such sounds also stay below
// this fraction of g_bot_belief_min_patrol, as repeated ones would otherwise add up to a patrol target.
static constexpr float BOT_SOUND_IDLE_BELIEF_SCALE = 0.25f;
static constexpr float BOT_SOUND_IDLE_BELIEF_CAP   = 0.9f;

static constexpr int BOT_GLANCE_MIN_MS             = 700;
static constexpr int BOT_GLANCE_RANDOM_MS          = 500;
static constexpr int BOT_GLANCE_COOLDOWN_MIN_MS    = 3000;
static constexpr int BOT_GLANCE_COOLDOWN_RANDOM_MS = 4000;
static constexpr int BOT_OVERWATCH_GLANCE_MS       = 1500;

// Time allowed to reach one sound, and for a chain of retargets to closer sounds
static constexpr int BOT_INVESTIGATE_TIME_MS       = 20000;
static constexpr int BOT_INVESTIGATE_CHAIN_MS      = 30000;
static constexpr int BOT_INVESTIGATE_MIN_REMAIN_MS = 5000;
static constexpr int BOT_INVESTIGATE_DAMAGE_MS     = 5000;
// How long a place that was just checked, or not reachable, is not investigated again by the same bot
static constexpr int BOT_INVESTIGATE_IGNORE_MIN_MS    = 10000;
static constexpr int BOT_INVESTIGATE_IGNORE_RANDOM_MS = 5000;

// The bot stops once to listen at this distance, unless it is already closer than the skip distance
static constexpr float BOT_INVESTIGATE_LISTEN_DIST      = 550.0f;
static constexpr float BOT_INVESTIGATE_LISTEN_SKIP_DIST = 200.0f;
static constexpr int   BOT_INVESTIGATE_LISTEN_MIN_MS    = 700;
static constexpr int   BOT_INVESTIGATE_LISTEN_RANDOM_MS = 800;
// The listen distance is a straight line. Run again after walking this long, as the way there may be
// much longer (other floor, other side of a wall).
static constexpr int BOT_INVESTIGATE_WALK_MAX_MS = 4000;
// MoveNear radius when no reachable point was found
static constexpr float BOT_INVESTIGATE_NEAR_RADIUS = 512.0f;
// How far from the target a finished move still counts as an arrival, and the same when the bot
// cannot get closer
static constexpr float BOT_INVESTIGATE_ARRIVE_DIST      = 128.0f;
static constexpr float BOT_INVESTIGATE_ARRIVE_NEAR_DIST = 640.0f;
// Closer than this the target gives no useful view direction
static constexpr float BOT_INVESTIGATE_MIN_AIM_DIST = 128.0f;
static constexpr float BOT_INVESTIGATE_GROUND_DIST  = 256.0f;

// Height of the chest aim point as a fraction of the eye height, and vertical aim spread around it
static constexpr float BOT_AIM_CHEST_FRACTION  = 0.7f;
static constexpr float BOT_AIM_VERTICAL_SPREAD = 0.2f;
// Idle pauses: at a turn of the path sharper than 60 degrees or on arrival, then not for 6 to 12 s
static constexpr float BOT_IDLE_CORNER_COS           = 0.5f;
static constexpr int   BOT_IDLE_CORNER_PAUSE_ONE_IN  = 3;
static constexpr int   BOT_IDLE_ARRIVAL_PAUSE_ONE_IN = 2;
static constexpr int   BOT_IDLE_PAUSE_GAP_MS         = 6000;

// Spotting speed for an enemy that only shows its head, relative to a full body
static constexpr float BOT_HEAD_ONLY_SPOT_SCALE = 0.4f;

// Interval between two presses of the crouch key to stand up, as there may be no room for it at once
static constexpr int BOT_STAND_RETRY_MS = 250;

static void BotSetMoveClearReason(BotMoveClearReason& current, BotMoveClearReason requested)
{
    if (current == BotMoveClearReason::None) {
        current = requested;
    }
}

BotController::BotController()
{
    if (LoadingSavegame) {
        return;
    }

    m_botCmd.serverTime = 0;
    m_botCmd.msec       = 0;
    m_botCmd.buttons    = 0;
    m_botCmd.angles[0]  = ANGLE2SHORT(0);
    m_botCmd.angles[1]  = ANGLE2SHORT(0);
    m_botCmd.angles[2]  = ANGLE2SHORT(0);

    m_botCmd.forwardmove = 0;
    m_botCmd.rightmove   = 0;
    m_botCmd.upmove      = 0;

    m_botEyes.angles[0] = 0;
    m_botEyes.angles[1] = 0;
    m_botEyes.ofs[0]    = 0;
    m_botEyes.ofs[1]    = 0;
    m_botEyes.ofs[2]    = DEFAULT_VIEWHEIGHT;

    // Reset grouped state
    m_combat.reset();
    m_enemy.reset();
    m_curious.reset();
    m_grenade.reset();
    m_overwatch.reset();
    m_idle.reset();
    m_reaction.reset();
    m_scriptControl.reset();

    m_iNextTauntTime    = 0;
    m_iLastFireTime     = 0;
    m_iLastPosDebugTime = 0;
    m_randomSeed        = 1;

    m_bFirstSpawn    = true;
    m_engagementMode = BotEngagementMode::None;
    m_tacticalMode   = BotTacticalMode::None;
    m_hazardMode     = BotHazardMode::None;
}

BotController::~BotController()
{
    StopSequence("the bot was removed");

    if (controlledEnt) {
        botManager.GetTacticalMemory().ReleaseOccupant(controlledEnt->entnum);
        controlledEnt->delegate_gotKill.Remove(delegateHandle_gotKill);
        controlledEnt->delegate_killed.Remove(delegateHandle_killed);
        controlledEnt->delegate_stufftext.Remove(delegateHandle_stufftext);
        controlledEnt->delegate_spawned.Remove(delegateHandle_spawned);
    }
}

BotMovement& BotController::GetMovement()
{
    return movement;
}

BotBeliefMap& BotController::GetBeliefMap()
{
    return beliefMap;
}

float BotController::BotRandom(void)
{
    return Q_random(&m_randomSeed);
}

float BotController::BotRandom(float n)
{
    return BotRandom() * n;
}

float BotController::BotCRandom(void)
{
    return Q_crandom(&m_randomSeed);
}

int BotController::BotRandomInt(int upperExclusive)
{
    if (upperExclusive <= 0) {
        return 0;
    }

    int value = (int)BotRandom((float)upperExclusive);
    return Q_min(value, upperExclusive - 1);
}

bool BotController::BotRandomOneIn(int n)
{
    return n > 0 && BotRandomInt(n) == 0;
}

bool BotController::BotRandomPercent(float percent)
{
    return percent > 0.0f && BotRandom(100.0f) < percent;
}

// Added in OPM
//  Draw debug visualization of belief zones. Each zone is drawn as a
//  colored circle at its centroid: green (low) -> yellow -> red (high).
//  The current patrol target zone gets a cyan pyramid marker.
//  A cyan arrow is drawn from the bot to its target zone.
//  Only drawn for the first bot to avoid visual clutter.
//  Periodic console output summarizes belief state.
void BotController::DrawDebugBeliefs()
{
    if (!beliefMap.IsInitialized()) {
        return;
    }

    // Only draw for the first bot to avoid clutter
    const Container<BotController *>& controllers = botManager.getControllerManager().getControllers();
    if (controllers.NumObjects() > 0 && controllers.ObjectAt(1) != this) {
        return;
    }

    const Container<BeliefZone>& zones    = beliefMap.GetZones();
    Vector                       botPos   = controlledEnt->origin;
    int                          bestZone = beliefMap.GetBestZone(botPos);

    int activeCount = 0;

    for (int i = 1; i <= zones.NumObjects(); i++) {
        const BeliefZone& zone = zones.ObjectAt(i);
        if (zone.belief < 0.01f) {
            continue;
        }

        activeCount++;

        float r, g, b;
        if (zone.belief < 0.5f) {
            // Green to yellow
            r = zone.belief * 2.0f;
            g = 1.0f;
            b = 0.0f;
        } else {
            // Yellow to red
            r = 1.0f;
            g = 1.0f - (zone.belief - 0.5f) * 2.0f;
            b = 0.0f;
        }

        float  radius = 32.0f + zone.belief * 64.0f;
        Vector pos    = zone.centroid;
        G_DebugCircle((float *)pos, radius, r, g, b, zone.belief, qtrue);

        // Mark the current patrol target with a cyan pyramid
        if ((i - 1) == bestZone) {
            Vector pyramidPos = zone.centroid;
            pyramidPos.z += 96.0f;
            G_DebugPyramid(pyramidPos, 48.0f, 0.0f, 1.0f, 1.0f, 1.0f);
        }
    }

    // Draw arrow from bot to target zone
    if (bestZone >= 0 && bestZone < zones.NumObjects()) {
        const BeliefZone& target = zones.ObjectAt(bestZone + 1);
        Vector            dir    = target.centroid - botPos;
        float             len    = dir.length();
        if (len > 1.0f) {
            VectorNormalize(dir);
            G_DebugArrow(botPos, dir, len, 0.0f, 1.0f, 1.0f, 1.0f);
        }
    }

    // Periodic console summary (every 2 seconds)
    static int lastPrintTime = 0;
    if (level.inttime - lastPrintTime >= 2000) {
        lastPrintTime = level.inttime;

        gi.Printf(
            "--- Belief Map [%s]: %d/%d active zones ---\n",
            controlledEnt->client->pers.netname,
            activeCount,
            zones.NumObjects()
        );

        if (bestZone >= 0 && bestZone < zones.NumObjects()) {
            const BeliefZone& target = zones.ObjectAt(bestZone + 1);
            gi.Printf(
                "  Target zone %d: belief=%.2f pos=(%.0f, %.0f, %.0f)\n",
                bestZone,
                target.belief,
                target.centroid.x,
                target.centroid.y,
                target.centroid.z
            );
        } else {
            gi.Printf("  No target zone (all beliefs below threshold)\n");
        }
    }
}

void BotController::Init(void) {}

void BotController::GetUsercmd(usercmd_t *ucmd)
{
    *ucmd = m_botCmd;
}

void BotController::GetEyeInfo(usereyes_t *eyeinfo)
{
    *eyeinfo = m_botEyes;
}

const char *BotController::GetEngagementModeName(BotEngagementMode mode) const
{
    switch (mode) {
    case BotEngagementMode::Attack:
        return "Attack";
    case BotEngagementMode::Curious:
        return "Curious";
    default:
        return "None";
    }
}

const char *BotController::GetTacticalModeName(BotTacticalMode mode) const
{
    switch (mode) {
    case BotTacticalMode::Idle:
        return "Idle";
    case BotTacticalMode::Objective:
        return "Objective";
    case BotTacticalMode::Overwatch:
        return "Overwatch";
    case BotTacticalMode::Sequence:
        return "Sequence";
    default:
        return "None";
    }
}

const char *BotController::GetHazardModeName(BotHazardMode mode) const
{
    switch (mode) {
    case BotHazardMode::Grenade:
        return "Grenade";
    default:
        return "None";
    }
}

const char *BotController::GetMoveClearReasonName(BotMoveClearReason reason) const
{
    switch (reason) {
    case BotMoveClearReason::ModeTransition:
        return "ModeTransition";
    case BotMoveClearReason::AttackExpired:
        return "AttackExpired";
    case BotMoveClearReason::CuriousExpired:
        return "CuriousExpired";
    case BotMoveClearReason::CombatStop:
        return "CombatStop";
    case BotMoveClearReason::InvestigateListen:
        return "InvestigateListen";
    case BotMoveClearReason::OverwatchAnchor:
        return "OverwatchAnchor";
    case BotMoveClearReason::IdlePause:
        return "IdlePause";
    case BotMoveClearReason::Reaction:
        return "Reaction";
    case BotMoveClearReason::ScriptHold:
        return "ScriptHold";
    case BotMoveClearReason::ScriptMoveComplete:
        return "ScriptMoveComplete";
    case BotMoveClearReason::Sequence:
        return "Sequence";
    case BotMoveClearReason::None:
    default:
        return "None";
    }
}

void BotController::ApplyButtonAction(int buttonMask, BotButtonAction action)
{
    switch (action) {
    case BotButtonAction::Clear:
        m_botCmd.buttons &= ~buttonMask;
        break;
    case BotButtonAction::Hold:
        m_botCmd.buttons |= buttonMask;
        break;
    case BotButtonAction::Toggle:
        m_botCmd.buttons ^= buttonMask;
        break;
    case BotButtonAction::Leave:
    default:
        break;
    }
}

static const char *PatrolTeam(Player *player)
{
    return player->GetTeam() == TEAM_ALLIES ? "allies" : player->GetTeam() == TEAM_AXIS ? "axis" : "ffa";
}

BotMoveClearReason BotController::RefreshPerceptionState(void)
{
    m_attention.Advance(level.inttime);
    if (m_reaction.damageAt >= 0 && level.inttime >= m_reaction.damageAt) {
        if (!m_enemy.visible) {
            m_reaction.lookPos         = m_reaction.damagePos;
            m_reaction.lookUntil       = level.inttime + 750;
            m_reaction.moveClearReason = BotMoveClearReason::Reaction;
        }
        m_reaction.damageAt = -1;
    }
    if (m_reaction.lookUntil && level.inttime >= m_reaction.lookUntil) {
        m_reaction.clearLook();
    }

    if (m_patrolTake.take && m_patrolTake.take->team != PatrolTeam(controlledEnt)) {
        StopSequence("team changed");
    }
    if (m_patrolTake.resumePending && (level.inttime >= m_patrolTake.resumeUntil || IsScriptControlled())) {
        AbandonPatrolTakeResume("expired or under script control");
    }

    if (m_sequence.IsActive()) {
        // A live sequence only yields to a threat, a rehearsed one ignores everything
        if (m_sequence.IsLive()) {
            RefreshAttackState();
            RefreshFragMemory();
            RefreshGrenadeState();
        }
        CheckSequenceInterruption();
        return BotMoveClearReason::None;
    }

    BotMoveClearReason moveClearReason = RefreshAttackState();
    RefreshFragMemory();
    BotSetMoveClearReason(moveClearReason, RefreshCuriousState());
    RefreshGrenadeState();
    RefreshTeam();
    if (m_team.goal.task == BotTeam::Task::None) {
        RefreshPatrolState();
    }

    return moveClearReason;
}

BotPerceptionSnapshot BotController::BuildPerceptionSnapshot(void) const
{
    BotPerceptionSnapshot snapshot = {};
    const float            grenadeRadiusSq = Square(g_bot_grenade_avoid_radius->value);

    snapshot.attackActive = (m_combat.attackTime > level.inttime);
    snapshot.objectiveActive = m_team.goal.task != BotTeam::Task::None && !snapshot.attackActive
                            && !m_sequence.IsActive() && m_grenade.avoidTime <= level.inttime;
    snapshot.curiousActive = !snapshot.attackActive && !snapshot.objectiveActive && m_curious.time > level.inttime;
    snapshot.grenadeActive =
        (m_grenade.grenade && m_grenade.grenade->IsSubclassOfProjectile()
         && (m_grenade.grenade->origin - controlledEnt->origin).lengthSquared() < grenadeRadiusSq)
        || (m_grenade.avoidTime > level.inttime);
    snapshot.overwatchActive =
        m_overwatch.dwellUntil && (!m_overwatch.committedSince || m_overwatch.dwellUntil > level.inttime);
    snapshot.sequenceActive = m_sequence.IsActive();
    snapshot.idleActive =
        !snapshot.curiousActive && !snapshot.attackActive && !snapshot.overwatchActive && !snapshot.sequenceActive
        && !snapshot.objectiveActive;
    snapshot.moving            = movement.IsMoving();
    snapshot.anchorDistSq      = FLT_MAX;
    snapshot.enemyAnchorDistSq = FLT_MAX;

    if (snapshot.overwatchActive) {
        Vector flatOffset     = controlledEnt->origin - m_overwatch.standPos;
        flatOffset.z          = 0;
        snapshot.anchorDistSq = flatOffset.lengthSquared();

        if (m_enemy.lastPos != vec_zero) {
            Vector enemyOffset         = m_enemy.lastPos - m_overwatch.standPos;
            enemyOffset.z              = 0;
            snapshot.enemyAnchorDistSq = enemyOffset.lengthSquared();
        }
    }

    return snapshot;
}

void BotController::ClearOverwatchAnchor(const char *reason, bool startCooldown)
{
    if (g_bot_debug_state->integer && m_overwatch.dwellUntil) {
        gi.Printf("BOT %s: Overwatch anchor cleared (%s)\n", controlledEnt->client->pers.netname, reason);
    }

    if (startCooldown) {
        m_overwatch.cooldownUntil = level.inttime + 10000 + (int)BotRandom(20000.0f);
    }

    botManager.GetTacticalMemory().ReleaseOccupant(controlledEnt ? controlledEnt->entnum : -1);

    m_overwatch.windowPos        = vec_zero;
    m_overwatch.standPos         = vec_zero;
    m_overwatch.lookDir          = vec_zero;
    m_overwatch.anchorPos        = vec_zero;
    m_overwatch.dwellUntil       = 0;
    m_overwatch.scanTime         = 0;
    m_overwatch.displacedSince   = 0;
    m_overwatch.travelPauseSince = 0;
    m_overwatch.committedSince   = 0;
    m_overwatch.pathFailCount    = 0;
    m_overwatch.spotIndex        = -1;
}

BotMoveClearReason BotController::UpdateModeTransitions(const BotPerceptionSnapshot& snapshot)
{
    BotMoveClearReason moveClearReason = BotMoveClearReason::None;
    BotEngagementMode nextEngagement = BotEngagementMode::None;
    if (snapshot.attackActive) {
        nextEngagement = BotEngagementMode::Attack;
    } else if (snapshot.curiousActive) {
        nextEngagement = BotEngagementMode::Curious;
    }

    BotTacticalMode nextTactical = BotTacticalMode::None;
    if (snapshot.sequenceActive) {
        nextTactical = BotTacticalMode::Sequence;
    } else if (snapshot.objectiveActive) {
        nextTactical = BotTacticalMode::Objective;
    } else if (snapshot.overwatchActive) {
        nextTactical = BotTacticalMode::Overwatch;
    } else if (snapshot.idleActive) {
        nextTactical = BotTacticalMode::Idle;
    }

    BotHazardMode nextHazard = snapshot.grenadeActive ? BotHazardMode::Grenade : BotHazardMode::None;

    if (m_engagementMode != nextEngagement) {
        if (g_bot_debug_state->integer) {
            gi.Printf(
                "BOT %s: engagement %s -> %s\n",
                controlledEnt->client->pers.netname,
                GetEngagementModeName(m_engagementMode),
                GetEngagementModeName(nextEngagement)
            );
        }

        if (nextEngagement == BotEngagementMode::Attack || nextEngagement == BotEngagementMode::Curious) {
            m_idle.reset();
            moveClearReason = BotMoveClearReason::ModeTransition;
        }

        if (nextEngagement == BotEngagementMode::Curious) {
            // The transition clears the current move, so the approach has to be issued.
            m_curious.moveIssued = false;
        }

        if (m_engagementMode == BotEngagementMode::Attack && nextEngagement != BotEngagementMode::Attack) {
            moveClearReason        = BotMoveClearReason::ModeTransition;
            m_combat.strafeTime    = 0;
            m_combat.strafeDir     = 0;
            m_combat.standingStill = false;
            m_combat.crouching     = false;
            m_combat.crouchDecided = false;
            m_idle.leanDir         = 0;
            controlledEnt->ZoomOff();
        }

        m_engagementMode = nextEngagement;
    }

    if (m_tacticalMode != nextTactical) {
        if (g_bot_debug_state->integer) {
            gi.Printf(
                "BOT %s: tactical %s -> %s\n",
                controlledEnt->client->pers.netname,
                GetTacticalModeName(m_tacticalMode),
                GetTacticalModeName(nextTactical)
            );
        }

        if (nextTactical == BotTacticalMode::Objective || m_tacticalMode == BotTacticalMode::Objective) {
            moveClearReason = BotMoveClearReason::ModeTransition;
        }
        if (nextTactical == BotTacticalMode::Overwatch) {
            m_idle.reset();
            if (g_bot_debug_state->integer) {
                gi.Printf(
                    "BOT %s: Overwatch anchor at (%.0f, %.0f, %.0f)\n",
                    controlledEnt->client->pers.netname,
                    m_overwatch.standPos.x,
                    m_overwatch.standPos.y,
                    m_overwatch.standPos.z
                );
            }
        }

        m_tacticalMode = nextTactical;
    }

    if (m_hazardMode != nextHazard) {
        if (g_bot_debug_state->integer) {
            gi.Printf(
                "BOT %s: hazard %s -> %s\n",
                controlledEnt->client->pers.netname,
                GetHazardModeName(m_hazardMode),
                GetHazardModeName(nextHazard)
            );
        }

        if (nextHazard == BotHazardMode::Grenade) {
            m_idle.reset();
        } else if (snapshot.idleActive && !IsMovementScripted()) {
            moveClearReason = BotMoveClearReason::ModeTransition;
        }

        m_hazardMode = nextHazard;
    }

    return moveClearReason;
}

bool BotController::IsValidEnemy(Sentient *sent) const
{
    if (sent == controlledEnt) {
        return false;
    }

    if (sent->hidden() || (sent->flags & FL_NOTARGET)) {
        return false;
    }

    if (sent->IsDead()) {
        return false;
    }

    if (sent->getSolidType() == SOLID_NOT) {
        return false;
    }

    if (sent->IsSubclassOfPlayer()) {
        Player *player = static_cast<Player *>(sent);

        if (g_gametype->integer >= GT_TEAM && player->GetTeam() == controlledEnt->GetTeam()) {
            return false;
        }
    } else if (sent->m_Team == controlledEnt->m_Team) {
        return false;
    }

    return true;
}

float BotController::GetVisionDistance(void) const
{
    return Q_min(world->m_fAIVisionDistance, world->farplane_distance * 0.828f) * m_profile.visionDistanceMult;
}

float BotController::GetHorizontalViewOffset(const Vector& pos) const
{
    Vector delta   = pos - controlledEnt->centroid;
    Vector forward = controlledEnt->orientation[0];

    delta.z   = 0.0f;
    forward.z = 0.0f;

    const float deltaLenSq   = delta.lengthSquared();
    const float forwardLenSq = forward.lengthSquared();

    if (deltaLenSq <= Square(1.0f) || forwardLenSq <= Square(0.001f)) {
        return 0.0f;
    }

    const float dot = DotProduct(delta, forward) / sqrtf(deltaLenSq * forwardLenSq);
    return RAD2DEG(acosf(Q_clamp_float(dot, -1.0f, 1.0f)));
}

float BotController::GetPassiveSpotRate(Sentient *sent, float distSq, float *traceFov, bool *immediate) const
{
    const float viewOffset = GetHorizontalViewOffset(sent->centroid);

    if (traceFov) {
        *traceFov = m_profile.spotPeripheralFov;
    }
    if (immediate) {
        *immediate = false;
    }

    if (viewOffset <= m_profile.spotImmediateFov * 0.5f) {
        if (immediate) {
            *immediate = true;
        }
        return m_profile.spotAwarenessThreshold;
    }

    if (viewOffset <= m_profile.spotLikelyFov * 0.5f) {
        return m_profile.spotLikelyRate;
    }

    if (viewOffset <= m_profile.spotPeripheralFov * 0.5f) {
        return m_profile.spotPeripheralRate;
    }

    if (distSq <= Square(m_profile.spotCloseFlankerRange)) {
        if (traceFov) {
            *traceFov = 360.0f;
        }
        return m_profile.spotCloseFlankerRate;
    }

    return 0.0f;
}

void BotController::ResetPassiveSpotAwareness(void)
{
    m_combat.spotAwarenessEnemy = NULL;
    m_combat.spotAwareness      = 0.0f;
}

void BotController::DecayPassiveSpotAwareness(void)
{
    if (!m_combat.spotAwarenessEnemy) {
        m_combat.spotAwareness = 0.0f;
        return;
    }

    m_combat.spotAwareness -= level.frametime * 0.75f;
    if (m_combat.spotAwareness <= 0.0f) {
        ResetPassiveSpotAwareness();
    }
}

bool BotController::AdvancePassiveSpotAwareness(Sentient *sent, float rate)
{
    if (!sent || rate <= 0.0f) {
        DecayPassiveSpotAwareness();
        return false;
    }

    if (m_combat.spotAwarenessEnemy != sent) {
        m_combat.spotSince          = level.inttime;
        m_combat.spotAwarenessEnemy = sent;
        m_combat.spotAwareness      = 0.0f;
    }

    m_combat.spotAwareness += rate * level.frametime;
    return m_combat.spotAwareness >= m_profile.spotAwarenessThreshold;
}

int BotController::CombatReactionDelay(bool surprise, bool competing, Sentient *seen)
{
    const int minimum = Q_max(0, int(m_profile.reactionMinDelay * 1000));
    const int random  = Q_max(0, int(m_profile.reactionRandomDelay * 1000));
    int       delay   = minimum + (random ? int(BotRandom(float(random))) : 0);
    if (seen) {
        if (auto weapon = controlledEnt->GetActiveWeapon(WEAPON_MAIN)) {
            auto stats = BotLearn::Active().AimFor(
                BotCapture::WeaponVariant(weapon), (seen->centroid - controlledEnt->EyePosition()).length()
            );
            if (stats.response.weight >= 3) {
                delay = int(std::clamp(stats.response.Blend(delay, BotRandom(2.f) - 1), 80.f, 650.f));
            }
        }
    }
    return delay + m_attention.Hesitation(level.inttime, surprise, competing);
}

// Added in OPM
//  Sight from the eyes of the bot to the chest, the middle and the head of the enemy. Checking from body
//  center to body center, a bot could neither see an enemy over a low wall nor look over one itself.
BotEnemyVisibility BotController::GetEnemyVisibility(Sentient *sent, float fov, float maxDistance) const
{
    const Vector eyePos = controlledEnt->EyePosition();
    vec2_t       delta;

    VectorSub2D(sent->centroid, eyePos, delta);

    if (maxDistance > 0 && Square(maxDistance) < VectorLength2DSquared(delta)) {
        return BotEnemyVisibility::None;
    }

    if (!controlledEnt->AreasConnected(sent)) {
        return BotEnemyVisibility::None;
    }

    if (fov > 0 && fov < 360 && !controlledEnt->FovCheck(delta, cos(DEG2RAD(fov / 2.f)))) {
        return BotEnemyVisibility::None;
    }

    const Vector headPos   = sent->EyePosition();
    const float  eyeHeight = Q_max(headPos.z - sent->origin.z, 16.0f);
    const Vector chestPos  = sent->origin + Vector(0, 0, eyeHeight * BOT_AIM_CHEST_FRACTION);

    const auto canSee = [&](const Vector& point)
    {
        return G_SightTrace(
            eyePos,
            vec_zero,
            vec_zero,
            point,
            controlledEnt,
            sent,
            MASK_CANSEE,
            qfalse,
            "BotController::GetEnemyVisibility"
        );
    };

    if (canSee(chestPos)) {
        return BotEnemyVisibility::Body;
    }
    if (canSee(sent->centroid)) {
        return BotEnemyVisibility::Center;
    }

    if (canSee(headPos)) {
        return BotEnemyVisibility::HeadOnly;
    }

    return BotEnemyVisibility::None;
}

BotMoveClearReason BotController::RefreshAttackState(void)
{
    const int          now         = level.inttime;
    const float        maxDistance = GetVisionDistance();
    Sentient          *current     = m_enemy.enemy;
    BotEnemyVisibility visibility  = BotEnemyVisibility::None;
    if (current && IsValidEnemy(current) && m_combat.attackTime > now) {
        visibility = GetEnemyVisibility(current, m_profile.spotPeripheralFov, maxDistance);
    }

    const bool distracted = m_curious.time > now || m_reaction.lookUntil > now || m_grenade.avoidTime > now;
    auto       surprised  = [&](Sentient *seen)
    {
        return distracted || GetHorizontalViewOffset(seen->centroid) > m_profile.spotLikelyFov * .5f;
    };
    if (visibility != BotEnemyVisibility::None && !m_enemy.visible
        && !BotLearn::Reaction::Recognized(now, m_combat.lastSeenTime)) {
        m_combat.reaction.Begin(now, CombatReactionDelay(surprised(current), false, current));
    }

    // Recheck the focus every frame. Stagger scans for a nearer competing threat.
    Sentient *best = visibility != BotEnemyVisibility::None ? current : nullptr;
    if (!best || m_combat.challenger.target || m_combat.spotAwarenessEnemy || now >= m_combat.nextScan) {
        m_combat.nextScan                = now + 150 + (controlledEnt->entnum % 5) * 10;
        const Vector       origin        = controlledEnt->origin;
        float              nearest       = FLT_MAX;
        Sentient          *candidate     = nullptr;
        BotEnemyVisibility candidateView = BotEnemyVisibility::None;
        float              rate          = 0;
        bool               immediate     = false;
        const float        cutoff        = best ? (best->origin - origin).lengthSquared() * .36f : FLT_MAX;
        for (int i = 1; i <= SentientList.NumObjects(); ++i) {
            Sentient *sent = SentientList.ObjectAt(i);
            if (sent == best || !IsValidEnemy(sent)) {
                continue;
            }
            float distance = (sent->origin - origin).lengthSquared();
            if (distance >= cutoff || (immediate && distance >= nearest)) {
                continue;
            }
            float fov;
            bool  instant;
            float score = GetPassiveSpotRate(sent, distance, &fov, &instant);
            if (score <= 0) {
                continue;
            }
            auto view = GetEnemyVisibility(sent, fov, maxDistance);
            if (view == BotEnemyVisibility::None) {
                continue;
            }
            if (view == BotEnemyVisibility::HeadOnly) {
                instant = false;
                score *= BOT_HEAD_ONLY_SPOT_SCALE;
            }
            if (sent->velocity.lengthXYSquared() > Square(120)) {
                score *= 1.2f;
            }
            score *= m_attention.SpotScale(best || distracted, m_style.concentration);
            const bool better = score > rate || (score == rate && distance < nearest);
            if (instant != immediate ? instant : better) {
                nearest       = distance;
                candidate     = sent;
                candidateView = view;
                rate          = score;
                immediate     = instant;
            }
        }

        if (!candidate) {
            DecayPassiveSpotAwareness();
        }
        auto& pending = m_combat.challenger;
        if (candidate != pending.target) {
            pending.target = nullptr;
        }
        if (candidate && (immediate || AdvancePassiveSpotAwareness(candidate, rate))) {
            const int  noticed   = m_combat.spotAwarenessEnemy == candidate ? m_combat.spotSince : now;
            const bool switching = best || pending.target;
            if (!switching
                || pending.Ready(
                    candidate,
                    noticed,
                    now,
                    [&] { return CombatReactionDelay(surprised(candidate), true, candidate); },
                    m_combat.reaction
                )) {
                if (!switching
                    && (candidate != current || !BotLearn::Reaction::Recognized(now, m_combat.lastSeenTime))) {
                    if (candidate == m_reaction.damageSource && now - m_reaction.damageTime < 1000) {
                        m_combat.reaction = m_reaction.damageReaction;
                    } else {
                        m_combat.reaction.Begin(noticed, CombatReactionDelay(surprised(candidate), false, candidate));
                    }
                }
                best       = candidate;
                visibility = candidateView;
                ResetPassiveSpotAwareness();
            }
        }
    }

    m_enemy.visible = best != nullptr;
    if (best) {
        if (current != best) {
            m_combat.pendingSwitch = {};
            m_combat.motion.Interrupt();
            m_combat.aim.Interrupt();
            m_combat.aimOffset = m_combat.aimOffsetTarget = vec_zero;
            m_combat.aimRaise = m_combat.aimRaiseTarget = 0;
            m_combat.motion.ResetPeeks();
            if (g_bot_debug_reaction->integer) {
                gi.Printf(
                    "BOT %d focus %d, reaction remaining %d ms stress %.2f\n",
                    controlledEnt->entnum,
                    best->entnum,
                    Q_max(0, m_combat.reaction.fireAt - now),
                    m_attention.stress
                );
            }
        }
        const bool stopSearch = m_combat.search.action != BotTactics::Action::None;
        m_combat.search = {};
        m_enemy.enemy = best;
        if (m_reaction.moveClearReason == BotMoveClearReason::Reaction) {
            m_reaction.clearLook();
        }
        m_enemy.headOnly = visibility == BotEnemyVisibility::HeadOnly;
        m_enemy.oldPos   = m_enemy.lastPos;
        m_enemy.lastPos  = best->origin;
        m_enemy.lastAim  = best->EyePosition();
        if (visibility == BotEnemyVisibility::Center) {
            m_enemy.lastAim = best->centroid;
        } else if (!m_enemy.headOnly) {
            const float height = Q_max(16.f, m_enemy.lastAim.z - best->origin.z);
            m_enemy.lastAim    = best->origin + Vector(0, 0, height * BOT_AIM_CHEST_FRACTION);
        }
        m_combat.lastSeenTime      = now;
        m_combat.attackTime        = now + 500 + (int)BotRandom(1000.f);
        m_combat.attackStopAimTime = now + 500;
        beliefMap.UpdateFromSighting(m_enemy.lastPos);
        const Vector& seen = m_enemy.lastAim;
        if (best->IsSubclassOfPlayer() && beliefMap.match.See(best->entnum, {seen.x, seen.y, seen.z}, now)
            && g_bot_debug_reaction->integer >= 2) {
            gi.Printf("BOT %d recognized a repeated position\n", controlledEnt->entnum);
        }
        if (stopSearch) {
            return BotMoveClearReason::CombatStop;
        }
    } else {
        m_combat.aim.Interrupt();
        if (m_combat.attackTime && now >= m_combat.attackTime) {
            ClearEnemy();
            return BotMoveClearReason::AttackExpired;
        }
    }
    return BotMoveClearReason::None;
}

BotMoveClearReason BotController::RefreshCuriousState(void)
{
    if (m_combat.attackTime > level.inttime) {
        EndInvestigation("in combat", false);
        return BotMoveClearReason::None;
    }

    if (IsMovementScripted()) {
        // Scripted movement would never get the bot there, so free the slot.
        EndInvestigation("script control", false);
        return BotMoveClearReason::None;
    }

    const bool committedHold =
        m_overwatch.committedSince != 0 && m_overwatch.displacedSince == 0
        && level.inttime >= m_overwatch.committedSince + g_bot_tactical_commit_ms->integer;

    if (committedHold && m_curious.time > level.inttime) {
        // The anchor owns movement for its sampled dwell. React to sounds by
        // looking toward them, but do not turn curiosity into a move request
        // that abandons the position early. Grenade avoidance remains a
        // separate, higher-priority hazard intent.
        if (m_reaction.lookUntil < level.inttime) {
            m_reaction.lookPos   = m_curious.targetPos;
            m_reaction.lookUntil = level.inttime + BOT_OVERWATCH_GLANCE_MS;
        }
        EndInvestigation("holding overwatch", false);
        return BotMoveClearReason::None;
    }

    if (m_curious.time && level.inttime >= m_curious.time) {
        EndInvestigation("out of time", true);
        return BotMoveClearReason::CuriousExpired;
    }

    return BotMoveClearReason::None;
}

void BotController::RefreshGrenadeState(void)
{
    if (m_grenade.grenade && m_grenade.grenade->IsSubclassOfProjectile()) {
        float distSq = (m_grenade.grenade->origin - controlledEnt->origin).lengthSquared();
        float radius = g_bot_grenade_avoid_radius->value;

        if (distSq < radius * radius) {
            return;
        }
    }

    m_grenade.grenade = NULL;

    float      radiusSq = Square(g_bot_grenade_avoid_radius->value);
    gentity_t *edict;
    int        i;

    for (i = game.maxclients, edict = &g_entities[i]; i < globals.num_entities; i++, edict++) {
        if (!edict->inuse || !edict->entity) {
            continue;
        }

        Entity *ent = edict->entity;
        if (!ent->IsSubclassOfProjectile()) {
            continue;
        }

        Projectile *proj = static_cast<Projectile *>(ent);
        if (proj->GetOwner() == controlledEnt) {
            continue;
        }

        Sentient *projOwner = proj->GetOwner();
        if (projOwner && projOwner->IsSubclassOfPlayer() && g_gametype->integer >= GT_TEAM) {
            Player *p = static_cast<Player *>(projOwner);
            if (p->GetTeam() == controlledEnt->GetTeam()) {
                continue;
            }
        }

        float distSq = (ent->origin - controlledEnt->origin).lengthSquared();
        if (distSq < radiusSq) {
            m_grenade.grenade   = ent;
            m_grenade.avoidTime = level.inttime + 3000;
            return;
        }
    }
}

void BotController::RefreshPatrolState(void)
{
    if (m_overwatch.dwellUntil) {
        // Travel time must not consume the hold. committedSince is set on first
        // arrival, at which point dwellUntil is re-armed for the sampled duration.
        if (!m_overwatch.committedSince || m_overwatch.dwellUntil > level.inttime) {
            return;
        }

        ClearOverwatchAnchor("dwell complete", true);
        return;
    }

    if (m_combat.attackTime > level.inttime || m_curious.time > level.inttime || m_grenade.avoidTime > level.inttime) {
        return;
    }

    if (IsScriptControlled() || m_scriptControl.reloadRequested || m_grenade.grenade || level.intermissiontime) {
        return;
    }
    if (TryResumePatrolTake() || m_patrolTake.resumePending) {
        return;
    }
    if (level.inttime < m_patrolTake.nextChoiceTime) {
        return;
    }
    m_patrolTake.nextChoiceTime = level.inttime + 5000;

    const auto choice = BotPatrol::Choose(
        BotRandom(), g_bot_patrol_take_chance->value, g_bot_patrol_tactical_chance->value,
        [this]() { return g_bot_patrol_take_distance->value > 0 && TryStartPatrolTake(); }
    );
    if (choice != BotPatrol::Choice::Tactical || m_overwatch.cooldownUntil > level.inttime) {
        return;
    }

    {
        int team = (int)controlledEnt->GetTeam();

        PathSearchParameter params;
        params.entity     = controlledEnt;
        params.fallHeight = 128.0f;

        int idx = botManager.GetTacticalMemory().QueryBestSpot(team, controlledEnt->origin, 2048.0f, controlledEnt, params);
        if (idx >= 0) {
            const TacticalSpot& spot = botManager.GetTacticalMemory().GetSpot(idx);
            m_overwatch.standPos         = spot.standPos;
            m_overwatch.lookDir          = spot.lookDir;
            m_overwatch.anchorPos        = spot.standPos + spot.lookDir * 256.0f;
            m_overwatch.windowPos        = m_overwatch.anchorPos;
            m_overwatch.dwellUntil       = level.inttime + 5000 + (int)BotRandom(5000.0f);
            m_overwatch.scanTime         = 0;
            m_overwatch.displacedSince   = 0;
            m_overwatch.travelPauseSince = 0;
            m_overwatch.committedSince   = 0;
            m_overwatch.pathFailCount    = 0;
            m_overwatch.spotIndex        = idx;
            botManager.GetTacticalMemory().SetOccupant(idx, controlledEnt->entnum);
            return;
        }
    }

    static const float kWindowDetectDistance = 384.0f;
    static const float kWindowYawOffsets[]   = {0.0f, 20.0f, -20.0f, 40.0f, -40.0f};

    Vector  eyePos = controlledEnt->origin + Vector(0, 0, controlledEnt->viewheight);
    trace_t trace;
    bool    foundWindow = false;

    for (unsigned int i = 0; i < ARRAY_LEN(kWindowYawOffsets); ++i) {
        Vector testAngles = controlledEnt->angles;
        testAngles.y += kWindowYawOffsets[i];

        Vector dir;
        AngleVectorsLeft(testAngles, dir, NULL, NULL);

        Vector end = eyePos + dir * kWindowDetectDistance;
        trace      = G_Trace(
            eyePos, vec_zero, vec_zero, end, controlledEnt, MASK_PLAYERSOLID, false, "BotOverwatchCondition"
        );

        if (trace.fraction < 1.0f && trace.ent && trace.ent->entity->isSubclassOf(WindowObject)) {
            foundWindow = true;
            break;
        }
    }

    if (!foundWindow) {
        return;
    }

    Vector windowCentroid = trace.ent->entity->centroid;
    Vector windowNormal   = trace.plane.normal;
    windowNormal.z        = 0;

    if (windowNormal.lengthSquared() < Square(0.01f)) {
        windowNormal = controlledEnt->origin - windowCentroid;
        windowNormal.z = 0;
    }

    if (windowNormal.lengthSquared() < Square(0.01f)) {
        return;
    }

    VectorNormalizeFast(windowNormal);

    Vector moveDir = windowCentroid - controlledEnt->origin;
    moveDir.z      = 0;

    if (moveDir.lengthSquared() < Square(1.0f)) {
        moveDir = -windowNormal;
    } else {
        VectorNormalizeFast(moveDir);
    }

    static const float kWindowStandOffsets[] = {28.0f, 36.0f, 44.0f};
    Vector             standPos              = vec_zero;
    bool               foundStandPos         = false;

    for (unsigned int i = 0; i < ARRAY_LEN(kWindowStandOffsets); ++i) {
        Vector candidate = trace.endpos + windowNormal * kWindowStandOffsets[i];
        candidate.z      = controlledEnt->origin.z;

        trace_t standTrace = G_Trace(
            controlledEnt->origin + Vector(0, 0, controlledEnt->viewheight),
            vec_zero,
            vec_zero,
            candidate + Vector(0, 0, controlledEnt->viewheight),
            controlledEnt,
            MASK_PLAYERSOLID,
            false,
            "BotOverwatchStand"
        );

        if (standTrace.fraction >= 1.0f) {
            standPos      = candidate;
            foundStandPos = true;
            break;
        }
    }

    if (!foundStandPos) {
        return;
    }

    Vector lookDir = windowCentroid - standPos;
    lookDir.z      = 0;

    if (lookDir.lengthSquared() < Square(1.0f)) {
        lookDir = moveDir;
    }

    VectorNormalizeFast(lookDir);

    Vector anchorPos = standPos + lookDir * 256.0f;
    anchorPos.z      = standPos.z + controlledEnt->viewheight;

    m_overwatch.windowPos        = windowCentroid;
    m_overwatch.standPos         = standPos;
    m_overwatch.lookDir          = lookDir;
    m_overwatch.anchorPos        = anchorPos;
    m_overwatch.dwellUntil       = level.inttime + 3000 + (int)BotRandom(4000.0f);
    m_overwatch.scanTime         = 0;
    m_overwatch.displacedSince   = 0;
    m_overwatch.travelPauseSince = 0;
    m_overwatch.committedSince   = 0;
    m_overwatch.pathFailCount    = 0;
    m_overwatch.spotIndex        = -1;
}

Vector BotController::ProbeLOSPosition(BotTactics::Action action, int side)
{
    using BotTactics::Action;
    const Vector origin  = controlledEnt->origin;
    Vector       forward = m_enemy.lastPos - origin;
    forward.z            = 0;
    if (forward.lengthSquared() < 1) {
        return vec_zero;
    }
    VectorNormalizeFast(forward);
    const Vector lateral = Vector(-forward.y, forward.x, 0) * side;
    if (action == Action::Feint) {
        // A feint must look like a short withdrawal. Never path around an obstacle for it.
        const Vector   goal  = origin - forward * 96;
        auto           clear = BotLearn::CheckRoute(*controlledEnt, movement, (-forward).toYaw());
        BotLearn::Step end;
        end.along = 96;
        return clear && clear({}, end, true) ? goal : vec_zero;
    }

    // Probe one side at a time. Use world geometry so an unseen player
    // crossing the remembered sight line cannot influence the choice.
    for (float radius : {192.f, 320.f, 448.f}) {
        const Vector goal = origin + lateral * radius + forward * (action == Action::Flank ? radius * .6f : -64.f);
        if (action == Action::Flank) {
            const Vector eye = goal + Vector(0, 0, controlledEnt->viewheight);
            auto hit = G_Trace(eye, vec_zero, vec_zero, m_enemy.lastAim, controlledEnt, MASK_SOLID, false, "BotFlank");
            if (hit.startsolid || hit.fraction < 1) {
                continue;
            }
        }
        if (!movement.IsPositionBanned(goal) && movement.CanMoveTo(goal)) {
            return goal;
        }
    }
    return vec_zero;
}

void BotController::AdvanceSearch(BotCombatIntent& intent)
{
    using BotTactics::Action;
    auto&        search       = m_combat.search;
    const int    now          = level.inttime;
    const Vector origin       = controlledEnt->origin;
    const int    age          = now - m_combat.lastSeenTime;
    m_combat.attackTime       = m_combat.lastSeenTime + BotTactics::Search::Lifetime;
    intent.aimType            = BotAimDirective::AimAtPoint;
    intent.aimTarget          = m_enemy.lastAim;
    const Action previous     = search.action;
    const int    previousSide = search.side;
    if (age >= BotTactics::Search::Lifetime) {
        search.action = Action::Leave;
    } else if (previous == Action::None) {
        const bool hit    = m_reaction.damageTime >= 0 && m_reaction.damageAt < 0 && now - m_reaction.damageTime < 1000;
        const bool window = m_enemy.headOnly || m_enemy.lastAim.z > controlledEnt->EyePosition().z + 96;
        const bool pressured =
            hit || m_combat.motion.ExhaustedPeeks() || m_attention.stress > .95f - .3f * m_style.caution;
        const int bias = m_style.initiative < .33f ? 2 : m_style.initiative > .67f ? -2 : 0;
        search.Begin(
            now, (m_enemy.lastPos - origin).length(), window, pressured, Q_clamp_int(BotRandomInt(10) + bias, 0, 9)
        );
    } else {
        search.Advance(now, age, (m_combat.searchGoal - origin).length(), movement.IsMoving());
    }

    if (previous == Action::None || search.action != previous || search.side != previousSide) {
        while (search.action != Action::Hold && search.action != Action::Leave) {
            Vector goal =
                search.action == Action::Pursue ? m_enemy.lastPos : ProbeLOSPosition(search.action, search.side);
            if (goal != vec_zero && !movement.IsPositionBanned(goal)
                && (search.action != Action::Pursue || movement.CanMoveTo(goal))) {
                m_combat.searchGoal = goal;
                search.Issued(now, (goal - origin).length());
                intent.moveType    = BotMoveRequestType::MoveTo;
                intent.stuckPolicy = BotStuckPolicy::TrackAndRecover;
                intent.moveTarget  = goal;
                break;
            }
            search.Blocked();
        }
        if (search.action == Action::Leave && BotLearn::Reaction::Recognized(now, m_combat.lastSeenTime)) {
            search.action = Action::Hold;
            search.until  = m_combat.lastSeenTime + 400;
        }
        if (g_bot_debug_reaction->integer >= 2) {
            static constexpr const char *names[] = {"none", "hold", "pursue", "flank", "relocate", "feint", "leave"};
            gi.Printf(
                "BOT %d search %s side=%d alternate=%d age=%d\n",
                controlledEnt->entnum,
                names[int(search.action)],
                search.side,
                int(search.alternate),
                age
            );
        }
    }
    intent.run = search.action != Action::Hold && (search.action != Action::Flank || search.best > 192);
    if (search.action == Action::Hold || search.action == Action::Leave) {
        intent.moveClearReason = BotMoveClearReason::CombatStop;
        if (search.action == Action::Leave) {
            ClearEnemy();
        }
    }
}

bool BotController::CheckWindows(Vector *outWindowPos, Vector *outLookDir)
{
    trace_t trace;
    Vector  start, end;
    Vector  dir;

    controlledEnt->angles.AngleVectorsLeft(&dir);
    start = controlledEnt->origin + Vector(0, 0, controlledEnt->viewheight);
    end   = start + dir * 128.0f;

    trace = G_Trace(start, vec_zero, vec_zero, end, controlledEnt, MASK_PLAYERSOLID, false, "BotController::CheckWindows");

    if (trace.fraction != 1 && trace.ent && trace.ent->entity->isSubclassOf(WindowObject)) {
        if (outWindowPos) {
            *outWindowPos = trace.ent->entity->centroid;
        }
        if (outLookDir) {
            Vector d = trace.ent->entity->centroid - start;
            VectorNormalizeFast(d);
            *outLookDir = d;
        }
        return true;
    }

    return false;
}

void BotController::AdvanceCombatAim(BotCombatIntent& intent, Weapon *weapon, const Vector& target, bool allowMotion)
{
    const int now = level.inttime;
    if (m_scriptControl.hasLookTarget || now < m_combat.reaction.turnAt) {
        m_combat.aim.Interrupt();
        intent.aimType   = BotAimDirective::PlayAngles;
        intent.aimAngles = controlledEnt->GetViewAngles();
        return;
    }

    const auto& model = BotLearn::Active();
    auto&       aim     = m_combat.aim;
    const auto  variant = BotCapture::WeaponVariant(weapon);
    const float range   = (target - controlledEnt->EyePosition()).length();
    aim.Configure(model, variant, range);
    const int         baseline = Q_clamp_int(int(m_profile.reactionMinDelay * 400), 50, 150);
    const int         lag = int(std::clamp(aim.stats.lag.Blend(baseline), 30.f, 150.f)) + m_attention.TrackingLag(now);
    BotCapture::Point point {target.x, target.y, target.z};
    // The profile rotation already lags behind a moving target.
    if (m_enemy.visible && aim.stats.Ready()) {
        point = aim.Observe(now, point, m_enemy.headOnly, lag);
    }
    intent.aimType   = BotAimDirective::AimAtPoint;
    intent.aimTarget = Vector(point.x, point.y, point.z);
    Vector delta     = intent.aimTarget - controlledEnt->EyePosition();
    Vector angles    = delta.toAngles();
    if (m_enemy.visible && aim.stats.Ready()) {
        auto [yaw, pitch]  = aim.Drift(now, level.frametime, m_combat.aimSeed);
        const float width  = m_enemy.headOnly ? 7.f : (m_enemy.enemy->maxs.x - m_enemy.enemy->mins.x) * .5f;
        const float radius = std::min(3.f, BotLearn::Radius(width, range)) * m_profile.aimSpreadMult;
        intent.aimType     = BotAimDirective::TrackAngles;
        intent.aimAngles   = angles + Vector(pitch * radius, yaw * radius, 0);
    }
    if (!allowMotion) {
        return;
    }
    BotLearn::Query query;
    query.rules      = model.rules;
    query.target     = true;
    query.key.family = weapon->GetWeaponClass();

    query.weapon    = variant;
    query.minimumMs = 400;
    query.stance    = controlledEnt->maxs.z <= PRONE_MAXS_Z ? 2 : controlledEnt->maxs.z <= CROUCH_RUN_MAXS_Z ? 1 : 0;
    auto& f         = query.features;
    f.known         = BotLearn::Features::Health | BotLearn::Features::Range | BotLearn::Features::Bearing;
    f.health        = controlledEnt->health;
    f.range         = delta.length();
    f.bearing       = AngleSubtract(angles[YAW], controlledEnt->GetViewAngles()[YAW]);
    query.key.phase = std::abs(f.bearing) > 12                        ? BotLearn::Phase::Acquire
                    : m_iLastFireTime && now - m_iLastFireTime <= 600 ? BotLearn::Phase::Engage
                                                                      : BotLearn::Phase::Exposure;
    int ammo        = weapon->ClipAmmo(FIRE_PRIMARY);
    if (ammo >= 0) {
        f.ammo = ammo;
        f.known |= BotLearn::Features::Ammo;
    }
    auto&                 motion = m_combat.motion;
    const float           basis  = motion.Basis(angles[YAW]);
    const auto            origin = controlledEnt->origin;
    BotLearn::MotionFrame frame {
        now,
        level.intframetime,
        origin.x,
        origin.y,
        angles[YAW],
        controlledEnt->GetViewAngles()[YAW],
        sv_runspeed->value,
        m_enemy.visible,
        m_reaction.damageTime >= 0 && m_reaction.damageAt < 0 && now - m_reaction.damageTime < 650,
        m_posture.Current(now),
        m_posture.Leaning(now)
    };
    auto sight = [&](const BotLearn::Step& offset)
    {
        Vector forward, right;
        Vector(0, basis, 0).AngleVectors(&forward, &right);
        Vector eye = controlledEnt->EyePosition() + forward * offset.along + right * offset.lateral;
        auto   hit = G_Trace(eye, vec_zero, vec_zero, intent.aimTarget, controlledEnt, MASK_SOLID, false, "BotPeek");
        return !hit.startsolid && hit.fraction == 1;
    };
    intent.motion = motion.Advance(
        model, query, frame, m_combat.aimSeed, BotLearn::CheckRoute(*controlledEnt, movement, basis), sight
    );
    if (intent.motion.id) {
        auto& step = intent.motion.step;
        if (g_bot_debug_reaction->integer >= 2) {
            gi.Printf(
                "BOT %d motion gesture %u step %.1f %.1f equipment %d\n",
                controlledEnt->entnum,
                intent.motion.id,
                step.along,
                step.lateral,
                int(intent.motion.equipment)
            );
        }
    }
}

BotCombatIntent BotController::AdvanceCombatStateAndBuildIntent(const BotPerceptionSnapshot& snapshot)
{
    BotCombatIntent intent;
    intent.reset();

    BotLearn::MotionControl control {
        snapshot.attackActive && m_enemy.enemy && m_combat.reaction.Ready(level.inttime),
        snapshot.grenadeActive,
        snapshot.sequenceActive,
        snapshot.overwatchActive,
        IsScriptControlled() || m_scriptControl.reloadRequested,
        controlledEnt->GetLadder() != nullptr
    };
    const bool permit = control.Permitted();
    control.engaged = m_combat.fragUntil && HasFragContact();
    const bool fragPermit = control.Permitted();
    const bool validFocus = snapshot.attackActive && m_enemy.enemy && IsValidEnemy(m_enemy.enemy);
    if (!permit || !validFocus || !m_enemy.visible) {
        m_combat.pendingSwitch = {};
    }
    if (!permit || !validFocus) {
        if (m_combat.search.action != BotTactics::Action::None) {
            intent.moveClearReason = BotMoveClearReason::CombatStop;
            m_combat.search = {};
        }
        m_combat.motion.Interrupt();
    }
    if (snapshot.attackActive) {
        bool    bMelee     = false;
        bool    bCanSee    = false;
        bool    bCanAttack = false;
        float   fDistanceSquared = 0.0f;
        Weapon *pWeap            = controlledEnt->GetActiveWeapon(WEAPON_MAIN);
        bool    bNoMove          = false;
        bool    posture          = false;

        intent.attackLeft = intent.attackRight = BotButtonAction::Clear;
        intent.mode        = BotEngagementMode::Attack;
        intent.stuckPolicy = BotStuckPolicy::Ignore;

        // A queued return can leave the grenade in hand until the next server frame.
        if (m_combat.issuedSwitch && pWeap && (pWeap->GetWeaponClass() & WEAPON_CLASS_GRENADE)) {
            return intent;
        }
        // A frag decision releases the current gun before the engine holsters
        // it. Keep the requested variant while the active hand is empty.
        if (m_combat.fragUntil && !m_combat.fragPressed
            && !fragPermit) {
            m_combat.fragUntil = -1;
        }
        if (m_combat.fragUntil && (!pWeap || !(pWeap->GetWeaponClass() & WEAPON_CLASS_GRENADE))) {
            if (m_combat.fragUntil > level.inttime && fragPermit) {
                intent.moveClearReason = BotMoveClearReason::CombatStop;
                if (m_enemy.visible) {
                    intent.aimType = BotAimDirective::AimAtPoint;
                    intent.aimTarget = m_enemy.lastAim;
                }
            }
            return intent;
        }
        // WEAPON_READY can precede the end of the torso raise animation.
        // Keep requesting the press until charging starts, then release.
        if (m_combat.fragUntil && pWeap && (pWeap->GetWeaponClass() & WEAPON_CLASS_GRENADE)) {
            m_combat.motion.Interrupt();
            Vector angles;
            if (fragPermit && level.inttime < m_combat.fragUntil
                && BotCapture::PrimaryFrag(pWeap->PrimaryProjectile()) && FragAngles(angles)) {
                intent.visibleEnemy    = m_enemy.visible;
                intent.moveClearReason = BotMoveClearReason::CombatStop;
                intent.aimType         = BotAimDirective::TrackAngles;
                intent.aimAngles       = angles;
                const bool requesting  = !m_combat.fragPressed
                                     || (level.inttime - m_combat.fragPressed < 500
                                         && controlledEnt->client->ps.iViewModelAnim != VM_ANIM_CHARGE);
                if (requesting && pWeap->GetState() == WEAPON_READY && pWeap->ReadyToFire(FIRE_PRIMARY, false)
                    && !controlledEnt->GetNewActiveWeapon() && controlledEnt->velocity.lengthXY() < 40) {
                    Vector view = controlledEnt->GetViewAngles();
                    if (BotLearn::Aligned(view[YAW] - angles[YAW], view[PITCH] - angles[PITCH], 2, 2, 1)) {
                        intent.attackLeft = BotButtonAction::Hold;
                    }
                }
            } else if (g_bot_debug_reaction->integer >= 3) {
                gi.Printf(
                    "BOT %d frag wait focus %d permit %d visible %d head %d\n",
                    controlledEnt->entnum,
                    int(validFocus),
                    int(permit),
                    int(m_enemy.visible),
                    int(m_enemy.headOnly)
                );
            }
            return intent;
        }
        if (!validFocus) {
            if (level.inttime < m_combat.attackStopAimTime && m_enemy.lastPos != vec_zero) {
                intent.aimType      = BotAimDirective::AimAtPoint;
                intent.aimTarget    = m_enemy.lastAim;
                intent.attackLeft   = BotButtonAction::Clear;
                intent.attackRight  = BotButtonAction::Clear;
                m_combat.attackTime = level.inttime + 200 + (int)BotRandom(300.0f);
                return intent;
            }

            m_combat.attackTime = 0;
            intent.mode         = BotEngagementMode::None;
            return intent;
        }

        fDistanceSquared = (m_enemy.lastPos - controlledEnt->origin).lengthSquared();
        bCanSee          = m_enemy.visible;
        const bool allowMotion = permit && pWeap && !controlledEnt->GetNewActiveWeapon()
                              && (pWeap->GetState() == WEAPON_READY || pWeap->GetState() == WEAPON_FIRING)
                              && (pWeap->GetWeaponClass()
                                  & (WEAPON_CLASS_PISTOL | WEAPON_CLASS_RIFLE | WEAPON_CLASS_SMG | WEAPON_CLASS_MG))
                              && pWeap->GetMaxFireMovement() >= 1 && pWeap->HasAmmo(FIRE_PRIMARY)
                              && !BotLearn::Active().buckets.empty();
        if (!allowMotion) {
            m_combat.motion.Interrupt();
        } else if (!bCanSee && m_combat.motion.Active()) {
            AdvanceCombatAim(intent, pWeap, m_enemy.lastAim, true);
        }
        if (bCanSee) {
            intent.visibleEnemy = true;
            // Reloads and weapon changes do not end a lean.
            posture = !m_scriptControl.reloadRequested && !m_combat.motion.Active()
                   && AdvancePosture(
                          m_iLastFireTime && level.inttime - m_iLastFireTime <= 600 ? BotLearn::Phase::Engage
                                                                                    : BotLearn::Phase::Exposure
                   );
            intent.leanDir = posture ? m_posture.Lean() : 0;
            if (!pWeap || (pWeap->GetState() != WEAPON_READY && pWeap->GetState() != WEAPON_FIRING)
                || controlledEnt->GetNewActiveWeapon() || m_scriptControl.reloadRequested) {
                m_combat.pendingSwitch = {};
                m_combat.aim.Interrupt();
                if (level.inttime >= m_combat.reaction.turnAt) {
                    intent.aimType   = BotAimDirective::AimAtPoint;
                    intent.aimTarget = m_enemy.lastAim;
                }
                return intent;
            }
            // Equipment is independent of route clearance, leaning and fire movement limits.
            if (permit) {
                intent.switchTo = AdvanceWeaponSwitch(pWeap);
            }
            if (intent.switchTo) {
                m_combat.motion.Interrupt();
            }
            AdvanceCombatAim(intent, pWeap, m_enemy.lastAim, allowMotion && !intent.switchTo);
            // Coarse facing for movement and melee. Validate bullet alignment
            // against the final view in ExecuteResolvedCommand.
            bCanAttack = m_combat.reaction.Ready(level.inttime) && !m_scriptControl.hasLookTarget
                      && GetHorizontalViewOffset(m_enemy.lastAim) < 30;

            if (bCanAttack && !intent.switchTo) {
                float     fSecondaryBulletRange        = pWeap->GetBulletRange(FIRE_SECONDARY);
                float     fSecondaryBulletRangeSquared = fSecondaryBulletRange * fSecondaryBulletRange;
                if (pWeap->GetMaxFireMovement() < 1 && pWeap->HasAmmoInClip(FIRE_PRIMARY)) {
                    float length = controlledEnt->velocity.length();
                    if ((length / sv_runspeed->value) > pWeap->GetMaxFireMovementMult()) {
                        bNoMove                = true;
                        intent.moveClearReason = BotMoveClearReason::CombatStop;
                    }
                }

                if (controlledEnt->client->ps.stats[STAT_AMMO] <= 0
                    && controlledEnt->client->ps.stats[STAT_CLIPAMMO] <= 0) {
                    if (g_bot_debug_state->integer >= 2) {
                        gi.Printf("BOT %s: Attack - no ammo, switching weapon\n", controlledEnt->client->pers.netname);
                    }
                    intent.attackLeft  = BotButtonAction::Clear;
                    intent.attackRight = BotButtonAction::Clear;
                    controlledEnt->ZoomOff();

                    if (level.inttime > m_combat.lastWeaponSwitchTime + 500) {
                        intent.switchEmpty = true;
                    }
                } else {
                    // Fire at visible targets regardless of the weapon's configured range.
                    // The user-facing request is to keep engaging once the bot has line of sight.
                    if (pWeap->IsSemiAuto()) {
                        if (controlledEnt->client->ps.iViewModelAnim != VM_ANIM_IDLE
                            && (controlledEnt->client->ps.iViewModelAnim < VM_ANIM_IDLE_0
                                || controlledEnt->client->ps.iViewModelAnim > VM_ANIM_IDLE_2)) {
                            if (g_bot_debug_state->integer >= 2) {
                                gi.Printf(
                                    "BOT %s: Attack - waiting for weapon idle (anim=%d)\n",
                                    controlledEnt->client->pers.netname,
                                    controlledEnt->client->ps.iViewModelAnim
                                );
                            }
                            intent.attackLeft  = BotButtonAction::Clear;
                            intent.attackRight = BotButtonAction::Clear;
                            controlledEnt->ZoomOff();
                        } else {
                            intent.attackLeft = BotButtonAction::Toggle;
                            if (pWeap->GetZoom()) {
                                intent.attackRight =
                                    controlledEnt->IsZoomed() ? BotButtonAction::Clear : BotButtonAction::Hold;
                            }
                        }
                    } else {
                        intent.attackLeft = BotButtonAction::Hold;
                    }
                }

                if (pWeap->GetFireType(FIRE_SECONDARY) == FT_MELEE) {
                    if (controlledEnt->client->ps.stats[STAT_AMMO] <= 0
                        && controlledEnt->client->ps.stats[STAT_CLIPAMMO] <= 0) {
                        bMelee = true;
                    } else if (fDistanceSquared <= fSecondaryBulletRangeSquared) {
                        bMelee = true;
                    }
                }

                if (bMelee) {
                    intent.attackLeft  = BotButtonAction::Clear;
                    intent.attackRight = (fDistanceSquared <= fSecondaryBulletRangeSquared) ? BotButtonAction::Toggle
                                                                                            : BotButtonAction::Clear;
                }

                if (intent.attackLeft == BotButtonAction::Toggle || intent.attackLeft == BotButtonAction::Hold
                    || intent.attackRight == BotButtonAction::Toggle || intent.attackRight == BotButtonAction::Hold) {
                    intent.updatedLastFireTime = true;
                }
            }
        }

        if (BotProfileScatter(bCanSee, intent.aimType)) {
            Vector      vTarget   = intent.aimTarget;
            const float eyeHeight = Q_max(m_enemy.enemy->viewheight, 16.f);
            if (level.inttime >= m_combat.lastAimTime + 300 + (int)BotRandom(300.0f)) {
                m_combat.lastAimTime = level.inttime;
                float halfW     = (m_enemy.enemy->maxs.x - m_enemy.enemy->mins.x) * 0.5f;
                float halfD     = (m_enemy.enemy->maxs.y - m_enemy.enemy->mins.y) * 0.5f;
                float fDist     = sqrtf(fDistanceSquared);
                float distScale = Q_clamp_float((fDist - 256) / 768, 0.15, 1.0);

                m_combat.aimOffsetTarget[0] = G_CRandom(halfW) * distScale;
                m_combat.aimOffsetTarget[1] = G_CRandom(halfD) * distScale;
                m_combat.aimOffsetTarget[2] = G_CRandom(eyeHeight * BOT_AIM_VERTICAL_SPREAD) * distScale;
                m_combat.aimRaiseTarget =
                    BotRandomPercent(m_profile.headshotChance) ? eyeHeight * (1.0f - BOT_AIM_CHEST_FRACTION) : 0.0f;
            }

            if (m_enemy.headOnly) {
                m_combat.aimRaise = m_combat.aimRaiseTarget = 0;
                m_combat.aimOffset[2] = m_combat.aimOffsetTarget[2] = 0;
            }

            float dt       = level.frametime * m_profile.aimLerpSpeed;
            float lerpFrac = Q_clamp_float(dt, 0.0, 1.0);

            m_combat.aimOffset[0] += (m_combat.aimOffsetTarget[0] - m_combat.aimOffset[0]) * lerpFrac;
            m_combat.aimOffset[1] += (m_combat.aimOffsetTarget[1] - m_combat.aimOffset[1]) * lerpFrac;
            m_combat.aimOffset[2] += (m_combat.aimOffsetTarget[2] - m_combat.aimOffset[2]) * lerpFrac;
            m_combat.aimRaise += (m_combat.aimRaiseTarget - m_combat.aimRaise) * lerpFrac;

            vTarget[2] += m_combat.aimRaise;

            intent.aimType   = BotAimDirective::AimAtPoint;
            intent.aimTarget = vTarget + m_combat.aimOffset * m_profile.aimSpreadMult;
        } else if (!bCanSee) {
            if (level.inttime >= m_combat.reaction.turnAt) {
                intent.aimType = BotAimDirective::AimAtPoint;
                intent.aimTarget = m_enemy.lastAim;
            }
        }

        if (intent.motion.id || intent.motion.equipment != BotLearn::Action::None) {
            if (bMelee || bNoMove) {
                m_combat.motion.Interrupt();
                intent.motion = {};
            } else {
                if (intent.motion.pauseFire) {
                    intent.attackLeft = intent.attackRight = BotButtonAction::Clear;
                    intent.updatedLastFireTime             = false;
                }
                if (intent.motion.id) {
                    m_combat.standingStill  = false;
                    intent.moveClearReason  = BotMoveClearReason::CombatStop;
                    return intent;
                }
            }
        }

        if (bNoMove) {
            m_combat.standingStill = true;
            intent.run             = false;
            return intent;
        }

        if (!bCanSee) {
            m_combat.standingStill = m_combat.crouching = m_combat.crouchDecided = false;
            m_idle.leanDir = 0;
            if (AdvancePosture(BotLearn::Phase::Lost)) {
                intent.leanDir = m_posture.Lean();
            }
            if (permit) {
                AdvanceSearch(intent);
            }
            return intent;
        }

        const float longRangeThreshold = 800 * 800;
        const float midRangeThreshold  = 400 * 400;

        if (bCanAttack && fDistanceSquared > longRangeThreshold) {
            m_combat.standingStill = true;
            intent.moveClearReason = BotMoveClearReason::CombatStop;
        } else if (bCanAttack && fDistanceSquared > midRangeThreshold) {
            if (BotRandomPercent(30.0f)) {
                m_combat.standingStill = true;
                intent.moveClearReason = BotMoveClearReason::CombatStop;
            } else {
                m_combat.standingStill = false;
            }
        } else {
            m_combat.standingStill = false;
        }

        posture = posture && !bMelee;
        if (posture) {
            m_idle.leanDir = 0;
        } else if (m_combat.standingStill) {
            if (level.inttime >= m_idle.leanTime) {
                m_idle.leanTime = level.inttime + 1500 + (int)BotRandom(2000.0f);
                int roll        = BotRandomInt(5);
                if (roll < 2) {
                    m_idle.leanDir = -1;
                } else if (roll < 4) {
                    m_idle.leanDir = 1;
                } else {
                    m_idle.leanDir = 0;
                }
            }
        } else {
            m_idle.leanDir = 0;
        }

        if (m_combat.standingStill) {
            if (!m_combat.crouching && !m_combat.crouchDecided) {
                m_combat.crouchDecided = true;
                if (BotRandomPercent(m_profile.crouchChance)) {
                    m_combat.crouching = true;
                }
            }
        } else {
            m_combat.crouching     = false;
            m_combat.crouchDecided = false;
        }

        intent.upmove  = m_combat.crouching ? -127 : 0;
        intent.leanDir = posture ? m_posture.Lean() : m_idle.leanDir;
        intent.run     = !m_combat.standingStill;

        if (posture) {
            intent.rightmove = m_posture.Strafe() * 127;
        } else if (!bMelee) {
            if (m_combat.standingStill && m_profile.longRangeStrafeChance <= 0.0f) {
                m_combat.strafeDir  = 0;
                m_combat.strafeTime = level.inttime + 250;
            } else {
                if (level.inttime >= m_combat.strafeTime) {
                    const bool allowRangeStrafe =
                        !m_combat.standingStill || BotRandomPercent(m_profile.longRangeStrafeChance);

                    if (!allowRangeStrafe) {
                        m_combat.strafeTime = level.inttime + 300 + (int)BotRandom(700.0f);
                        m_combat.strafeDir  = 0;
                    } else {
                        int roll = BotRandomInt(10);

                        if (roll < 2) {
                            m_combat.strafeTime = level.inttime + 150 + (int)BotRandom(250.0f);
                            m_combat.strafeDir  = BotRandomInt(2) ? 127 : -127;
                        } else if (roll < 4) {
                            m_combat.strafeTime = level.inttime + 600 + (int)BotRandom(1200.0f);
                            m_combat.strafeDir  = BotRandomInt(2) ? 127 : -127;
                        } else if (roll < 8) {
                            m_combat.strafeTime = level.inttime + 300 + (int)BotRandom(700.0f);
                            m_combat.strafeDir  = 0;
                        } else {
                            m_combat.strafeTime = level.inttime + 100 + (int)BotRandom(200.0f);
                            m_combat.strafeDir  = m_combat.strafeDir > 0 ? -127 : 127;
                        }
                    }
                }
            }

            intent.rightmove = m_combat.strafeDir;
        }

        if (m_combat.standingStill) {
            return intent;
        }

        if (bCanAttack && !bMelee) {
            intent.moveClearReason = BotMoveClearReason::CombatStop;
        } else if (bMelee) {
            intent.moveType    = BotMoveRequestType::MoveTo;
            intent.stuckPolicy = BotStuckPolicy::TrackAndRecover;
            intent.moveTarget  = m_enemy.lastPos;
        }

        if (movement.IsMoving() || intent.moveType == BotMoveRequestType::MoveTo) {
            m_combat.attackTime = level.inttime + 500 + (int)BotRandom(1000.0f);
        }

        return intent;
    }

    if (snapshot.curiousActive) {
        intent.mode        = BotEngagementMode::Curious;
        intent.stuckPolicy = BotStuckPolicy::TrackAndRecover;

        if (m_curious.phase == BotCuriousPhase::Run && CheckWindows()) {
            intent.attackLeft          = BotButtonAction::Toggle;
            intent.updatedLastFireTime = true;
        } else {
            intent.attackLeft  = BotButtonAction::Clear;
            intent.attackRight = BotButtonAction::Clear;
        }

        if (snapshot.overwatchActive || snapshot.grenadeActive) {
            // Another layer owns movement for now. Reissue the approach once it is done.
            m_curious.moveIssued = false;
            SetInvestigationAim(intent, false);
        } else {
            AdvanceInvestigation(intent);
        }

        return intent;
    }

    return intent;
}

// Added in OPM
//  Sound investigation: run toward the area, stop once to listen, walk the
//  rest, look around, then leave.

bool BotController::IsMovementScripted(void) const
{
    return m_scriptControl.holdPosition || m_scriptControl.moveType != BotScriptMoveType::None;
}

bool BotController::IsInvestigating(void) const
{
    if (!controlledEnt || controlledEnt->IsDead() || controlledEnt->IsSpectator()) {
        return false;
    }

    // Combat, scripts and an overwatch anchor own movement, the bot is not going to the sound then
    return m_curious.time > level.inttime && m_combat.attackTime <= level.inttime && !IsMovementScripted()
        && !m_overwatch.dwellUntil;
}

bool BotController::IsInvestigatingNear(const Vector& vPos, float radius) const
{
    return IsInvestigating() && Vector::DistanceSquared(m_curious.heardPos, vPos) <= Square(radius);
}

bool BotController::CanInvestigate(const Vector& vPos, int iType) const
{
    if (controlledEnt->IsDead() || controlledEnt->IsSpectator() || controlledEnt->GetTeam() == TEAM_NONE
        || controlledEnt->GetTeam() == TEAM_SPECTATOR) {
        return false;
    }

    if (m_combat.attackTime > level.inttime || m_grenade.avoidTime > level.inttime || m_overwatch.dwellUntil
        || IsMovementScripted() || m_sequence.IsActive()) {
        return false;
    }

    if (m_curious.ignoreUntil > level.inttime
        && Vector::DistanceSquared(m_curious.ignorePos, vPos) <= Square(BOT_SOUND_SAME_DIST)) {
        return false;
    }

    if (m_curious.time) {
        if (m_curious.time <= level.inttime) {
            // Just ran out, let the next frame end it so the place is remembered as checked
            return false;
        }

        if (level.inttime > m_curious.startTime + BOT_INVESTIGATE_CHAIN_MS - BOT_INVESTIGATE_MIN_REMAIN_MS) {
            return false;
        }

        // Already curious about a closer sound? Don't switch target. This compares the heard positions
        // because the hearing error could otherwise make two sounds replace each other repeatedly.
        const float newDistSq     = Vector::DistanceSquared(vPos, controlledEnt->origin);
        const float currentDistSq = Vector::DistanceSquared(m_curious.heardPos, controlledEnt->origin);
        if (newDistSq > currentDistSq) {
            return false;
        }

        // Changed in OPM
        //  A sound near the current one is the same player moving, the bot follows it. Elsewhere, the bot
        //  keeps going unless the new sound is much closer, or is a fight while it was following steps.
        const bool sameSource = Vector::DistanceSquared(vPos, m_curious.heardPos) <= Square(BOT_SOUND_FOLLOW_DIST);
        const bool fightOverSteps =
            m_curious.stimulusType == AI_EVENT_FOOTSTEP
            && (iType == AI_EVENT_WEAPON_FIRE || iType == AI_EVENT_EXPLOSION || iType == AI_EVENT_GRENADE);
        if (!sameSource && !fightOverSteps && newDistSq > currentDistSq * Square(BOT_SOUND_SWITCH_FRACTION)) {
            return false;
        }
    }

    return true;
}

Vector BotController::ApproximateSoundPos(const Vector& vPos, float distance)
{
    const float maxError = Q_min(distance * BOT_SOUND_ERROR_FRACTION, BOT_SOUND_ERROR_MAX);
    const float error    = maxError * (0.5f + BotRandom(0.5f));
    const float yaw      = DEG2RAD(BotRandom(360.0f));

    return vPos + Vector(cosf(yaw) * error, sinf(yaw) * error, 0);
}

void BotController::BeginInvestigation(
    const Vector& heardPos, const Vector& approxPos, int iType, float fDistanceSquared, int durationMs
)
{
    // Closer sounds may replace the target, but the whole chain has one time limit
    const int startTime = m_curious.time > level.inttime ? m_curious.startTime : level.inttime;

    m_curious.clearInvestigation();
    m_curious.startTime          = startTime;
    m_curious.time               = Q_min(level.inttime + durationMs, startTime + BOT_INVESTIGATE_CHAIN_MS);
    m_curious.stimulusType       = iType;
    m_curious.stimulusDistanceSq = fDistanceSquared;
    m_curious.heardPos           = heardPos;
    m_curious.targetPos          = approxPos;

    if (g_bot_debug_state->integer) {
        gi.Printf(
            "BOT %s: Investigating sound type %d, dist=%.0f, going to (%.0f, %.0f, %.0f)\n",
            controlledEnt->client->pers.netname,
            iType,
            sqrtf(fDistanceSquared),
            approxPos.x,
            approxPos.y,
            approxPos.z
        );
    }
}

void BotController::EndInvestigation(const char *reason, bool placeChecked)
{
    if (!m_curious.time) {
        return;
    }

    if (g_bot_debug_state->integer) {
        gi.Printf("BOT %s: Investigation ended (%s)\n", controlledEnt->client->pers.netname, reason);
    }

    if (placeChecked) {
        beliefMap.ClearZone(m_curious.targetPos);
        m_curious.ignorePos = m_curious.heardPos;
        m_curious.ignoreUntil =
            level.inttime + BOT_INVESTIGATE_IGNORE_MIN_MS + BotRandomInt(BOT_INVESTIGATE_IGNORE_RANDOM_MS);
    }

    m_curious.clearInvestigation();
}

// Move the approximate target onto reachable ground. The hearing error may have put it
// inside a wall, so fall back toward the place the sound really came from.
void BotController::ResolveInvestigationTarget(void)
{
    static constexpr float kErrorScales[] = {1.0f, 0.5f, 0.0f};

    const int    traceMask = (MASK_PLAYERSOLID | CONTENTS_BOTCLIP) & ~CONTENTS_BODY;
    const Vector error     = m_curious.targetPos - m_curious.heardPos;

    m_curious.targetResolved = true;

    for (float scale : kErrorScales) {
        const Vector start = m_curious.heardPos + error * scale + Vector(0, 0, STEPSIZE);
        const Vector end   = start - Vector(0, 0, BOT_INVESTIGATE_GROUND_DIST);

        const trace_t trace = G_Trace(
            start, vec_zero, vec_zero, end, controlledEnt, traceMask, false, "BotController::ResolveInvestigationTarget"
        );

        if (trace.startsolid || trace.fraction == 1.0f || trace.plane.normal[2] < MIN_WALK_NORMAL) {
            continue;
        }

        if (movement.CanMoveTo(trace.endpos)) {
            m_curious.targetPos  = trace.endpos;
            m_curious.moveRadius = 0.0f;
            return;
        }
    }

    m_curious.moveRadius = BOT_INVESTIGATE_NEAR_RADIUS;
}

void BotController::SetInvestigationAim(BotCombatIntent& intent, bool lookAtSound)
{
    // targetPos may be on the ground, look at the height of the sound instead
    const Vector lookPos(m_curious.targetPos.x, m_curious.targetPos.y, m_curious.heardPos.z);
    const bool   moving = movement.IsMoving() || intent.moveType != BotMoveRequestType::None;

    if (moving && !lookAtSound) {
        const Vector delta = lookPos - controlledEnt->origin;

        if (delta.lengthXYSquared() < Square(BOT_INVESTIGATE_MIN_AIM_DIST)
            || !controlledEnt->CanSee(lookPos, m_profile.spotPeripheralFov, 2048, false)) {
            intent.aimType = BotAimDirective::AimAlongPath;
            return;
        }
    }

    intent.aimType   = BotAimDirective::AimAtPoint;
    intent.aimTarget = lookPos;
}

void BotController::AdvanceInvestigation(BotCombatIntent& intent)
{
    if (!m_curious.targetResolved) {
        ResolveInvestigationTarget();
    }

    if (m_curious.phase == BotCuriousPhase::LookAround) {
        if (!AdvanceLookAround(intent)) {
            EndInvestigation("area checked", true);
        }
        return;
    }

    if (m_curious.phase == BotCuriousPhase::Listen) {
        if (level.inttime < m_curious.phaseUntil) {
            intent.run = false;
            SetInvestigationAim(intent, true);
            return;
        }
        m_curious.phase      = BotCuriousPhase::Walk;
        m_curious.phaseUntil = level.inttime + BOT_INVESTIGATE_WALK_MAX_MS;
    }

    const float distToTarget = (m_curious.targetPos - controlledEnt->origin).length();

    if (m_curious.moveIssued && !movement.IsMoving()) {
        const bool completed = movement.CompletedMove();
        // MoveNear stops anywhere around its radius. MoveTo ends on the target, unless only part
        // of the way is reachable, which the retry confirms.
        float arriveDist = BOT_INVESTIGATE_ARRIVE_DIST;
        if (m_curious.moveRadius > 0.0f || m_curious.moveRetried) {
            arriveDist = BOT_INVESTIGATE_ARRIVE_NEAR_DIST + m_curious.moveRadius;
        }

        if (completed && distToTarget <= arriveDist) {
            m_curious.phase      = BotCuriousPhase::LookAround;
            m_curious.phaseUntil = 0;
            AdvanceLookAround(intent);
            return;
        }

        if (!completed || m_curious.moveRetried) {
            EndInvestigation("cannot get there", true);
            return;
        }

        // Stuck recovery replaces the path with a short detour, so try once more from here
        m_curious.moveRetried = true;
        m_curious.moveIssued  = false;
    }

    if (m_curious.phase == BotCuriousPhase::Run && distToTarget <= BOT_INVESTIGATE_LISTEN_DIST) {
        const bool onGround = controlledEnt->groundentity || controlledEnt->client->ps.walking;

        if (distToTarget <= BOT_INVESTIGATE_LISTEN_SKIP_DIST) {
            m_curious.phase      = BotCuriousPhase::Walk;
            m_curious.phaseUntil = level.inttime + BOT_INVESTIGATE_WALK_MAX_MS;
        } else if (onGround && !controlledEnt->GetLadder()) {
            m_curious.phase = BotCuriousPhase::Listen;
            m_curious.phaseUntil =
                level.inttime + BOT_INVESTIGATE_LISTEN_MIN_MS + BotRandomInt(BOT_INVESTIGATE_LISTEN_RANDOM_MS);
            // Stopping drops the path, it is issued again for the walk
            m_curious.moveIssued   = false;
            intent.moveClearReason = BotMoveClearReason::InvestigateListen;
            intent.run             = false;
            SetInvestigationAim(intent, true);

            if (g_bot_debug_state->integer) {
                gi.Printf(
                    "BOT %s: Investigation listening for %.1fs, dist=%.0f\n",
                    controlledEnt->client->pers.netname,
                    (m_curious.phaseUntil - level.inttime) / 1000.0f,
                    distToTarget
                );
            }
            return;
        }
    }

    if (!m_curious.moveIssued) {
        m_curious.moveIssued = true;
        intent.moveType      = m_curious.moveRadius > 0.0f ? BotMoveRequestType::MoveNear : BotMoveRequestType::MoveTo;
        intent.moveTarget    = m_curious.targetPos;
        intent.radius        = m_curious.moveRadius;
    }

    intent.run = BotTactics::RunToSound(
        m_curious.phase == BotCuriousPhase::Walk, level.inttime >= m_curious.phaseUntil, distToTarget
    );
    SetInvestigationAim(intent, false);
}

// Look around the direction of the sound, like a recorded clip or with the scripted sweep.
// Returns false when the look-around is over.
bool BotController::AdvanceLookAround(BotCombatIntent& intent)
{
    static constexpr float kYawOffsets[]  = {10.0f, 55.0f, -35.0f, -80.0f};
    static constexpr float kYawJitter     = 10.0f;
    static constexpr float kPitchJitter   = 5.0f;
    static constexpr int   kStepMinMs     = 650;
    static constexpr int   kStepRandomMs  = 350;
    static constexpr int   kNumSteps      = ARRAY_LEN(kYawOffsets);
    static constexpr int   kMaxDurationMs = (kNumSteps + 1) * (kStepMinMs + kStepRandomMs);
    // A clip starts once the view faces the sound, or after this long
    static constexpr int   kFaceSoundMaxMs = 600;
    static constexpr float kFaceSoundYaw   = 10.0f;
    // Clips play this much faster or slower
    static constexpr float kClipSpeedJitter = 0.15f;

    if (!m_curious.lookStarted) {
        const Vector delta = m_curious.targetPos - controlledEnt->origin;

        m_curious.lookStarted = true;
        // Standing on the spot: look around the direction the bot came in with
        m_curious.lookBaseYaw =
            delta.lengthXYSquared() < Square(BOT_INVESTIGATE_MIN_AIM_DIST) ? controlledEnt->angles.y : delta.toYaw();
        m_curious.lookSide = BotRandomOneIn(2) ? 1.0f : -1.0f;
        m_curious.lookWantsClip =
            g_bot_look_clips->integer && botManager.GetLookClips().CanPickClip(BotLookKind::Investigation);
        m_curious.phaseUntil = m_curious.lookWantsClip ? level.inttime + kFaceSoundMaxMs : 0;
        // Let the look-around finish even when the approach used up its time
        m_curious.time = level.inttime + kMaxDurationMs;

        if (g_bot_debug_state->integer) {
            gi.Printf("BOT %s: Investigation looking around\n", controlledEnt->client->pers.netname);
        }
    }

    if (m_curious.lookWantsClip) {
        const Vector viewAngles(controlledEnt->client->ps.viewangles);

        if (fabsf(AngleSubtract(viewAngles[YAW], m_curious.lookBaseYaw)) > kFaceSoundYaw
            && level.inttime < m_curious.phaseUntil) {
            intent.aimType   = BotAimDirective::SetAngles;
            intent.aimAngles = Vector(0, m_curious.lookBaseYaw, 0);
            intent.run       = false;
            return true;
        }

        m_curious.lookWantsClip = false;
        m_curious.phaseUntil    = 0;

        const BotLookClip *clip = botManager.GetLookClips().PickClip(BotLookKind::Investigation);
        BotLookFan         fan;
        BuildLookFan(fan);

        if (clip
            && m_curious.lookClip.Start(
                *clip,
                level.inttime,
                AngleNormalize180(viewAngles[PITCH]),
                viewAngles[YAW],
                fan,
                BotRandomOneIn(2),
                1.0f + BotCRandom() * kClipSpeedJitter,
                kMaxDurationMs
            )) {
            m_curious.time = level.inttime + m_curious.lookClip.Duration() + 100;

            if (g_bot_debug_state->integer) {
                gi.Printf(
                    "BOT %s: Playing look-around clip from %s, %.1fs\n",
                    controlledEnt->client->pers.netname,
                    clip->source.c_str(),
                    m_curious.lookClip.Duration() / 1000.0f
                );
            }
        }
    }

    if (m_curious.lookClip.IsActive()) {
        const std::optional<BotLookPoint> view = m_curious.lookClip.Sample(level.inttime);
        if (!view) {
            return false;
        }

        intent.aimType   = BotAimDirective::PlayAngles;
        intent.aimAngles = Vector(view->pitch, AngleMod(view->yaw), 0);
        intent.run       = false;
        return true;
    }

    if (level.inttime >= m_curious.phaseUntil) {
        if (m_curious.lookStep >= kNumSteps) {
            return false;
        }

        const float yawOffset = kYawOffsets[m_curious.lookStep] * m_curious.lookSide + BotCRandom() * kYawJitter;

        m_curious.lookAngles = Vector(BotCRandom() * kPitchJitter, AngleMod(m_curious.lookBaseYaw + yawOffset), 0);
        m_curious.phaseUntil = level.inttime + kStepMinMs + BotRandomInt(kStepRandomMs);
        m_curious.lookStep++;
    }

    intent.aimType   = BotAimDirective::SetAngles;
    intent.aimAngles = m_curious.lookAngles;
    intent.run       = false;
    return true;
}

// How far the view goes all around the bot, and where an enemy is most likely
void BotController::BuildLookFan(BotLookFan& fan)
{
    const Vector eyes      = controlledEnt->EyePosition();
    const Vector beliefPos = beliefMap.GetHighestBeliefPos(controlledEnt->origin);

    fan.baseYaw = 0.0f;
    for (int i = 0; i < BOT_LOOK_FAN_SIZE; i++) {
        Vector forward;
        AngleVectors(Vector(0, fan.YawOf(i), 0), forward, NULL, NULL);

        const Vector  end = eyes + forward * 1024.0f;
        const trace_t trace =
            G_Trace(eyes, vec_zero, vec_zero, end, controlledEnt, MASK_SOLID, false, "BotController::BuildLookFan");

        fan.distance[i] = trace.startsolid ? 0.0f : trace.fraction * 1024.0f;
        fan.interest[i] = 0.0f;
    }

    if (beliefPos != vec_zero) {
        const int index = fan.IndexOf((beliefPos - controlledEnt->origin).toYaw());

        fan.interest[index]                                               = 1.0f;
        fan.interest[(index + 1) % BOT_LOOK_FAN_SIZE]                     = 0.5f;
        fan.interest[(index + BOT_LOOK_FAN_SIZE - 1) % BOT_LOOK_FAN_SIZE] = 0.5f;
    }
}

// Look around like a recorded clip for at most maxMs, starting where the bot already looks:
// along the path it arrived with. Returns false when the bot should use its scripted looks.
bool BotController::StartIdleLookClip(int maxMs)
{
    static constexpr float kClipSpeedJitter = 0.15f;
    // The pause is short: the first turn comes after this long, as the clip's first hold would be cut anyway
    static constexpr int kLeadMinMs    = 300;
    static constexpr int kLeadRandomMs = 700;

    if (!g_bot_look_clips->integer) {
        return false;
    }

    const BotLookClip *clip = botManager.GetLookClips().PickClip(BotLookKind::IdlePause);
    if (!clip) {
        return false;
    }

    const float *viewAngles = controlledEnt->client->ps.viewangles;
    BotLookFan   fan;
    BuildLookFan(fan);

    if (!m_idle.lookClip.Start(
            *clip,
            level.inttime,
            AngleNormalize180(viewAngles[PITCH]),
            viewAngles[YAW],
            fan,
            BotRandomOneIn(2),
            1.0f + BotCRandom() * kClipSpeedJitter,
            maxMs,
            kLeadMinMs + BotRandomInt(kLeadRandomMs)
        )) {
        if (g_bot_debug_state->integer) {
            gi.Printf(
                "BOT %s: Look-around clip from %s does not fit here\n",
                controlledEnt->client->pers.netname,
                clip->source.c_str()
            );
        }
        return false;
    }

    if (g_bot_debug_state->integer) {
        gi.Printf(
            "BOT %s: Pausing with look-around clip from %s, %.1fs\n",
            controlledEnt->client->pers.netname,
            clip->source.c_str(),
            m_idle.lookClip.Duration() / 1000.0f
        );
    }
    return true;
}

// Added in OPM
//  Follow the view during each look-around, and hand it over to be measured when it ends
void BotController::TraceLookAround()
{
    std::optional<BotLookKind> kind;

    if (controlledEnt && !controlledEnt->IsDead() && !controlledEnt->IsSpectator() && !m_enemy.enemy
        && !m_sequence.IsActive()) {
        if (IsInvestigating() && m_curious.phase == BotCuriousPhase::LookAround) {
            kind = BotLookKind::Investigation;
        } else if (m_idle.pausing && !m_idle.atCorner && !IsInvestigating()) {
            kind = BotLookKind::IdlePause;
        }
    }

    if (m_lookTrace.kind && kind != m_lookTrace.kind) {
        botManager.GetLookClips().AddBotLookAround(*m_lookTrace.kind, m_lookTrace.points);
        m_lookTrace.kind.reset();
        m_lookTrace.points.clear();
    }

    TraceRun();

    if (!kind) {
        return;
    }

    const float *angles = controlledEnt->client->ps.viewangles;
    BotLookPoint point;

    point.time  = level.inttime;
    point.pitch = AngleNormalize180(angles[PITCH]);
    point.yaw   = m_lookTrace.points.empty()
                    ? angles[YAW]
                    : m_lookTrace.points.back().yaw + AngleSubtract(angles[YAW], m_lookTrace.points.back().yaw);

    m_lookTrace.kind = kind;
    m_lookTrace.points.push_back(point);
}

// Added in OPM
//  Follow the view and the feet while running on patrol or to a sound, to compare with players running
void BotController::TraceRun()
{
    // Long runs are measured in pieces, so that the trace does not grow without end
    static constexpr size_t kMaxPoints = 1200;

    const bool running = controlledEnt && !controlledEnt->IsDead() && !controlledEnt->IsSpectator() && !m_enemy.enemy
                      && m_combat.attackTime <= level.inttime && !m_sequence.IsActive() && !controlledEnt->GetLadder()
                      && movement.IsMoving()
                      && (IsInvestigating() ? m_curious.phase != BotCuriousPhase::LookAround : !m_idle.pausing);

    if (!running || m_lookTrace.run.size() >= kMaxPoints) {
        botManager.GetLookClips().AddBotRun(m_lookTrace.run);
        m_lookTrace.run.clear();
    }

    if (!running) {
        return;
    }

    BotRunPoint point;
    point.time = level.inttime;
    point.x    = controlledEnt->origin.x;
    point.y    = controlledEnt->origin.y;
    point.yaw  = controlledEnt->client->ps.viewangles[YAW];
    m_lookTrace.run.push_back(point);
}

// Short look toward a sound without changing movement. ResolveIntents decides whether it is applied.
void BotController::GlanceToward(const Vector& lookPos)
{
    if (level.inttime < m_reaction.nextGlanceTime || m_reaction.lookUntil > level.inttime || IsInvestigating()
        || m_combat.attackTime > level.inttime || m_sequence.IsActive()) {
        return;
    }

    const int duration =
        m_overwatch.committedSince ? BOT_OVERWATCH_GLANCE_MS : BOT_GLANCE_MIN_MS + BotRandomInt(BOT_GLANCE_RANDOM_MS);

    m_reaction.lookPos         = lookPos;
    m_reaction.lookUntil       = level.inttime + duration;
    m_reaction.moveClearReason = BotMoveClearReason::None;
    m_reaction.nextGlanceTime =
        m_reaction.lookUntil + BOT_GLANCE_COOLDOWN_MIN_MS + BotRandomInt(BOT_GLANCE_COOLDOWN_RANDOM_MS);

    if (g_bot_debug_reaction->integer) {
        gi.Printf(
            "BOT %s: Glancing at sound near (%.0f, %.0f, %.0f) for %dms\n",
            controlledEnt->client->pers.netname,
            lookPos.x,
            lookPos.y,
            lookPos.z,
            duration
        );
    }
}

// Added in OPM
//  Recorded sequences

bool BotController::IsScriptControlled(void) const
{
    return IsMovementScripted() || m_scriptControl.posture != BotScriptPosture::None || m_scriptControl.hasLookTarget
        || m_scriptControl.hasWatchTarget || m_scriptControl.primaryFire || m_scriptControl.secondaryFire
        || m_scriptControl.useButton;
}

bool BotController::IsPlayingSequence(void) const
{
    return m_sequence.IsActive();
}

bool BotController::PlaySequence(
    std::shared_ptr<const BotSequence> sequence,
    bool                               live,
    const BotSequenceCaller&           caller,
    str&                               error,
    size_t                             startIndex
)
{
    if (!sequence || startIndex >= sequence->samples.size()) {
        error = "invalid sequence start";
        return false;
    }

    if (!controlledEnt || controlledEnt->IsDead() || controlledEnt->IsSpectator()
        || controlledEnt->GetTeam() == TEAM_NONE || controlledEnt->GetTeam() == TEAM_SPECTATOR) {
        error = "the bot is not alive";
        return false;
    }

    if (IsScriptControlled()) {
        error = "the bot is controlled by a script";
        return false;
    }

    StopSequence("replaced by another sequence");

    // Drop the current activity, including anything that would interrupt the sequence later
    ClearEnemy();
    m_combat.fragContact = nullptr;
    EndInvestigation("playing a sequence", false);
    ClearOverwatchAnchor("playing a sequence", false);
    m_grenade.reset();
    m_idle.reset();
    m_reaction.clearLook();
    m_clearSequencePath = false;

    m_travel.Interrupt();
    m_sequence.Start(std::move(sequence), live, caller, controlledEnt, startIndex);
    caller.Print(
        "%s plays '%s'%s: walking to the start point, %.0f units away",
        controlledEnt->client->pers.netname,
        m_sequence.GetSequence()->name.c_str(),
        live ? " (live)" : "",
        (m_sequence.GetSequence()->samples[startIndex].origin - controlledEnt->origin).length()
    );
    return true;
}

void BotController::StopSequence(const char *reason)
{
    AbandonPatrolTakeResume(reason);
    EndSequence(BotSequenceResult::Aborted, reason, true);
}

void BotController::CheckSequenceInterruption(void)
{
    if (IsScriptControlled()) {
        StopSequence("script control");
    } else if (m_sequence.IsLive()) {
        if (m_combat.attackTime > level.inttime) {
            InterruptPatrolTake("enemy spotted");
        } else if (m_grenade.grenade || m_grenade.avoidTime > level.inttime) {
            InterruptPatrolTake("grenade nearby");
        }
    }
}

// Report the result and leave nothing of the sequence behind. Every way out comes through here.
void BotController::EndSequence(BotSequenceResult result, const char *reason, bool interrupted)
{
    if (!m_sequence.IsActive()) {
        return;
    }

    if (m_patrolTake.playing && m_patrolTake.resumePending) {
        // Still claimed, the bot may rejoin it after the fight
        m_patrolTake.playing = false;
    } else if (m_patrolTake.playing) {
        BotPatrolTakeOutcome outcome = BotPatrolTakeOutcome::Completed;
        if (interrupted) {
            outcome = BotPatrolTakeOutcome::Interrupted;
        } else if (result != BotSequenceResult::Completed) {
            outcome = BotPatrolTakeOutcome::Failed;
        }

        botManager.GetPatrolTakes().Release(controlledEnt ? controlledEnt->entnum : -1, outcome);
        m_patrolTake.playing = false;
        m_patrolTake.take.reset();
    }

    const BotSequenceFidelity& fidelity = m_sequence.GetFidelity();
    const BotSequence         *sequence = m_sequence.GetSequence();
    const bool                 finished = result == BotSequenceResult::Completed;
    const char                *botName  = controlledEnt ? controlledEnt->client->pers.netname : "bot";

    if (fidelity.frames) {
        m_sequence.GetCaller().Print(
            "%s %s '%s'%s%s: position error mean %.1f max %.1f, yaw error mean %.1f max %.1f, stance mismatch %d ms, "
            "played %.1f s of %.1f s recorded",
            botName,
            finished ? "completed" : "aborted",
            sequence->name.c_str(),
            finished ? "" : ", ",
            finished ? "" : reason,
            fidelity.errorSum / fidelity.frames,
            fidelity.errorMax,
            fidelity.yawErrorSum / fidelity.frames,
            fidelity.yawErrorMax,
            fidelity.stanceMismatchMs,
            fidelity.playedMs / 1000.0f,
            sequence->Duration() / 1000.0f
        );
    } else {
        m_sequence.GetCaller().Print("%s aborted '%s' before the start: %s", botName, sequence->name.c_str(), reason);
    }

    m_sequence.Stop();

    m_botCmd.forwardmove = 0;
    m_botCmd.rightmove   = 0;
    m_botCmd.upmove      = 0;
    m_botCmd.buttons &= ~(BUTTON_LEAN_LEFT | BUTTON_LEAN_RIGHT | BUTTON_USE);
    m_botCmd.buttons |= BUTTON_RUN;

    m_clearSequencePath = true;
}

// Fixed in OPM
//  The crouch key toggles the stance: a bot that held it to crouch, in a fight, a sequence or under an obstacle,
//  stayed crouched once it let go. Press it again when nothing asks for crouching anymore.
void BotController::RestoreStance(void)
{
    if (controlledEnt->maxs.z > CROUCH_RUN_MAXS_Z || m_botCmd.upmove != 0 || !controlledEnt->groundentity
        || m_scriptControl.posture != BotScriptPosture::None) {
        return;
    }

    if (level.inttime >= m_stance.nextStandPress) {
        m_stance.nextStandPress = level.inttime + BOT_STAND_RETRY_MS;
        m_botCmd.upmove         = -127;
    }
}

bool BotController::TryStartPatrolTake()
{
    static constexpr int BOT_PATROL_TAKE_PATH_TESTS = 3;
    BotPatrolTakes&  takes = botManager.GetPatrolTakes();
    std::vector<int> candidates;

    takes.FindCandidates(controlledEnt->origin, PatrolTeam(controlledEnt), g_bot_patrol_take_distance->value, candidates);

    for (int test = 0; test < BOT_PATROL_TAKE_PATH_TESTS && !candidates.empty(); test++) {
        const size_t pick  = BotRandomInt((int)candidates.size());
        const int    index = candidates[pick];

        candidates.erase(candidates.begin() + pick);

        std::shared_ptr<const BotSequence> take = takes.GetTake(index);
        if (!movement.CanMoveTo(take->samples.front().origin)) {
            continue;
        }

        str error;
        if (!PlaySequence(std::move(take), true, BotSequenceCaller::Quiet(), error)) {
            return false;
        }

        m_patrolTake.committed = BotRandomOneIn(2);
        takes.Claim(index, controlledEnt->entnum);
        m_patrolTake.playing = true;
        m_patrolTake.take    = takes.GetTake(index);
        return true;
    }

    return false;
}

// Added in OPM
//  A fight on the way stops a patrol take, as a player would stop too. Remember where, to rejoin it after.
void BotController::InterruptPatrolTake(const char *reason)
{
    static constexpr int kResumeWithinMs = 20000;

    if (m_patrolTake.playing && m_patrolTake.take && m_sequence.IsLive() && g_bot_patrol_take_resume->integer) {
        m_patrolTake.resumePending = true;
        m_patrolTake.resumeCursor  = m_sequence.GetCursor();
        m_patrolTake.resumeUntil   = level.inttime + kResumeWithinMs;
        m_patrolTake.nextResumeTry = 0;
    }

    EndSequence(BotSequenceResult::Aborted, reason, true);
}

// Give up rejoining the interrupted take, so that other bots may play it
void BotController::AbandonPatrolTakeResume(const char *reason)
{
    if (!m_patrolTake.resumePending) {
        return;
    }

    if (g_bot_debug_state->integer && controlledEnt) {
        gi.Printf("BOT %s: Not rejoining its patrol take (%s)\n", controlledEnt->client->pers.netname, reason);
    }

    m_patrolTake.resumePending = false;
    m_patrolTake.take.reset();
    botManager.GetPatrolTakes().Release(controlledEnt ? controlledEnt->entnum : -1, BotPatrolTakeOutcome::Interrupted);
}

// Once the fight is over, walk back to the interrupted take and play it on from the nearest point ahead
bool BotController::TryResumePatrolTake()
{
    static constexpr float kMaxRejoinDist = 512.0f;
    // The bot may have been pushed back along the track during the fight
    static constexpr float kLookbackMs = 3000.0f;
    static constexpr int   kRetryMs    = 1000;
    // Rejoining for the last seconds of a take is not worth the walk
    static constexpr int kMinRemainingMs = 3000;

    if (!m_patrolTake.resumePending) {
        return false;
    }

    if (level.inttime >= m_patrolTake.resumeUntil || !m_patrolTake.take) {
        AbandonPatrolTakeResume("the fight lasted too long");
        return false;
    }

    if (level.inttime < m_patrolTake.nextResumeTry) {
        return false;
    }
    m_patrolTake.nextResumeTry = level.inttime + kRetryMs;

    const std::vector<BotSequenceSample>& samples = m_patrolTake.take->samples;
    const float                           from    = m_patrolTake.resumeCursor - kLookbackMs;

    std::optional<size_t> nearest;
    float                 nearestDistSq = Square(kMaxRejoinDist);
    for (size_t i = 0; i < samples.size(); i++) {
        if (samples[i].time < from) {
            continue;
        }

        const float distSq = (samples[i].origin - controlledEnt->origin).lengthSquared();
        if (distSq <= nearestDistSq) {
            nearest       = i;
            nearestDistSq = distSq;
        }
    }

    if (!nearest || m_patrolTake.take->Duration() - samples[*nearest].time < kMinRemainingMs) {
        AbandonPatrolTakeResume(nearest ? "too little of it left" : "too far from it");
        return false;
    }

    if (!movement.CanMoveTo(samples[*nearest].origin)) {
        return false;
    }

    std::shared_ptr<const BotSequence> take = m_patrolTake.take;
    str                                error;

    m_patrolTake.resumePending = false;
    if (!PlaySequence(take, true, BotSequenceCaller::Quiet(), error, *nearest)) {
        m_patrolTake.resumePending = true;
        AbandonPatrolTakeResume(error.c_str());
        return false;
    }

    m_patrolTake.playing = true;
    m_patrolTake.take    = take;
    botManager.GetPatrolTakes().NoteResumed(controlledEnt->entnum);

    if (g_bot_debug_state->integer) {
        gi.Printf(
            "BOT %s: Rejoining its patrol take at %.1f s\n",
            controlledEnt->client->pers.netname,
            samples[*nearest].time / 1000.0f
        );
    }
    return true;
}

BotTacticalIntent BotController::AdvanceSequenceAndBuildIntent(void)
{
    BotTacticalIntent intent;
    intent.reset();

    const char             *reason = "";
    const BotSequenceResult result = m_sequence.Advance(controlledEnt, movement.IsMoving(), intent.sequence, reason);

    if (result != BotSequenceResult::Running) {
        EndSequence(result, reason);
        m_clearSequencePath = false;
        intent.reset();
        intent.moveClearReason = BotMoveClearReason::Sequence;
        return intent;
    }

    intent.mode        = BotTacticalMode::Sequence;
    intent.attackLeft  = BotButtonAction::Clear;
    intent.attackRight = BotButtonAction::Clear;

    if (intent.sequence.direct) {
        intent.run             = intent.sequence.run;
        intent.moveClearReason = BotMoveClearReason::Sequence;
    } else {
        intent.aimType = BotAimDirective::AimAlongPath;
        if (intent.sequence.moveToStart) {
            intent.moveType    = BotMoveRequestType::MoveTo;
            intent.stuckPolicy = BotStuckPolicy::TrackAndRecover;
            intent.moveTarget  = intent.sequence.startPos;
        }
    }

    return intent;
}

BotHazardIntent BotController::BuildHazardIntent(const BotPerceptionSnapshot& snapshot)
{
    BotHazardIntent intent;
    intent.reset();

    if (!snapshot.grenadeActive || !m_grenade.grenade) {
        return intent;
    }

    intent.mode         = BotHazardMode::Grenade;
    intent.moveType     = BotMoveRequestType::AvoidPath;
    intent.stuckPolicy  = BotStuckPolicy::Ignore;
    intent.moveTarget   = m_grenade.grenade->origin;
    intent.preferredDir = controlledEnt->origin - m_grenade.grenade->origin;
    VectorNormalizeFast(intent.preferredDir);
    intent.preferredDir *= 512.0f;
    intent.radius = g_bot_grenade_avoid_radius->value;
    return intent;
}

std::optional<Vector> BotController::PatrolWaypoint(const Vector& belief)
{
    const auto& places = BotLearn::Active().places;
    if ((places.empty() && g_bot_debug_reaction->integer < 2) || level.inttime < m_patrol.nextChoice
        || IsScriptControlled() || m_hazardMode != BotHazardMode::None || movement.WasGivenUp()) {
        return {};
    }
    m_patrol.nextChoice                     = level.inttime + 3000;
    auto                           checksum = gi.Cvar_Find("sv_mapChecksum");
    auto                           map      = BotLearn::MapKey(level.mapname.c_str(), checksum ? checksum->integer : 0);
    const Vector                   from     = controlledEnt->origin;
    std::optional<BotLearn::Point> goal;
    if (belief != vec_zero) {
        goal = BotLearn::Point {belief.x, belief.y, belief.z};
    }
    auto penalty = [&](BotLearn::Point p)
    {
        Vector to(p.x, p.y, p.z);
        return .35f * beliefMap.GetBeliefAtPos(to) + beliefMap.PatrolCost(from, to);
    };
    auto reachable = [&](BotLearn::Point p)
    {
        Vector delta  = Vector(p.x, p.y, p.z) - from;
        float  length = delta.lengthXY();
        auto clear = BotLearn::CheckRoute(*controlledEnt, movement, delta.toYaw());
        if (!clear) {
            return false;
        }
        BotLearn::Step prev;
        int            count = int(ceilf(length / 64));
        for (int i = 1; i <= count; ++i) {
            BotLearn::Step step;
            step.along  = length * i / count;
            step.height = delta.z * i / count;
            if (!clear(prev, step, i == count)) {
                return false;
            }
            prev = step;
        }
        return true;
    };
    auto point = m_patrol.Choose(places, map, {from.x, from.y, from.z}, goal, penalty, reachable, STEPSIZE);
    if (g_bot_debug_reaction->integer >= 2) {
        gi.Printf(
            "BOT %d waypoint eligible=%u rejected=%u %s from %.0f %.0f %.0f\n",
            controlledEnt->entnum,
            m_patrol.eligible,
            m_patrol.rejected,
            point ? "chosen" : "fallback",
            from.x,
            from.y,
            from.z
        );
        if (point) {
            m_debugWaypoint = Vector(point->x, point->y, point->z);
        }
    }
    if (point) {
        return Vector(point->x, point->y, point->z);
    }
    return {};
}

BotLearn::Phase BotController::TravelPhase(bool investigate) const
{
    return investigate                                            ? BotLearn::Phase::Investigate
         : fabsf(movement.GetCurrentPathDirection().z) > .1f      ? BotLearn::Phase::Stairs
         : movement.GetDistanceToNextCorner().value_or(999) > 96 ? BotLearn::Phase::Travel
                                                                  : BotLearn::Phase::Check;
}

BotLearn::MotionRequest BotController::AdvanceTravel(bool investigate)
{
    const auto& model  = BotLearn::Active();
    auto        weapon = controlledEnt->GetActiveWeapon(WEAPON_MAIN);
    Vector      dir    = movement.GetCurrentPathDirection();
    if (!model.gestures.Count() || !weapon || controlledEnt->GetNewActiveWeapon() || !dir.lengthXYSquared()
        || controlledEnt->GetLadder() || IsScriptControlled() || m_scriptControl.reloadRequested) {
        m_travel.Interrupt();
        return {};
    }
    BotLearn::Query q;
    q.rules           = model.rules;
    q.key.family      = weapon->GetWeaponClass();
    q.weapon          = BotCapture::WeaponVariant(weapon);
    q.minimumMs       = 400;
    q.stance          = controlledEnt->maxs.z <= PRONE_MAXS_Z ? 2 : controlledEnt->maxs.z <= CROUCH_RUN_MAXS_Z ? 1 : 0;
    q.features.known  = BotLearn::Features::Health;
    q.features.health = controlledEnt->health;
    q.key.phase       = TravelPhase(investigate);
    Vector                pos = controlledEnt->origin;
    BotLearn::TravelFrame frame {
        level.inttime, level.intframetime, {pos.x, pos.y, pos.z},
          dir.toYaw(), sv_runspeed->value, m_posture.Current(level.inttime), m_posture.Busy(level.inttime)
    };
    if (g_bot_debug_reaction->integer >= 2 && level.inttime >= m_debugTravelTime) {
        gi.Printf("BOT %d travel variant=%u phase=%d\n", controlledEnt->entnum, q.weapon, int(q.key.phase));
        m_debugTravelTime = level.inttime + 3000;
    }
    return m_travel.Advance(
        model, q, frame, m_combat.aimSeed, BotLearn::CheckRoute(*controlledEnt, movement, m_travel.Basis(frame.tangent))
    );
}

// Choose how to stand between gestures from the recorded player. False when there is too little evidence.
bool BotController::AdvancePosture(BotLearn::Phase phase, bool travelling)
{
    const auto& model  = BotLearn::Active();
    auto       *weapon = controlledEnt->GetActiveWeapon(WEAPON_MAIN);
    if (!model.gestures.Count() || !weapon) {
        return false;
    }
    BotLearn::Key key;
    key.family   = weapon->GetWeaponClass();
    key.weapon   = BotCapture::WeaponVariant(weapon);
    key.phase    = phase;
    key.pressure = 1;
    if (!m_posture.Advance(model, key, level.inttime, m_combat.aimSeed, travelling)) {
        return false;
    }
    if (m_posture.Lean()) {
        // Only the head moves sideways. Players lean beside low cover, so do not ask for room for the whole body.
        Vector right;
        Vector(0, controlledEnt->GetViewAngles()[YAW], 0).AngleVectors(nullptr, &right);
        const Vector  eye = controlledEnt->EyePosition();
        const Vector  box(4, 4, 4);
        const trace_t hit = G_Trace(
            eye, vec_zero - box, box, eye + right * (24.f * m_posture.Lean()), controlledEnt, MASK_SOLID, false, "BotLean"
        );
        if (hit.startsolid || hit.fraction < 1) {
            m_posture.Straighten();
        }
    }
    if (m_posture.Glide()) {
        // Look where there is something to see, such as into the next corner. Never run along staring at a wall.
        const Vector eye  = controlledEnt->EyePosition();
        const float  path = movement.GetCurrentPathDirection().toYaw();
        auto         open = [&](float angle)
        {
            Vector ahead;
            Vector(0, path + angle, 0).AngleVectors(&ahead);
            return 256.f
                 * G_Trace(eye, vec_zero, vec_zero, eye + ahead * 256.f, controlledEnt, MASK_SOLID, false, "BotGlide")
                       .fraction;
        };
        float seen = open(m_posture.Glide());
        if (m_posture.Fresh(level.inttime)) {
            const float other = open(-m_posture.Glide());
            if (other > 1.5f * seen) {
                m_posture.MirrorGlide();
                seen = other;
            }
            if (seen < 128) {
                m_posture.EndGlide();
            }
        } else if (seen < 64) {
            m_posture.EndGlide();
        }
    }
    return true;
}

BotTacticalIntent BotController::AdvanceTacticalStateAndBuildIntent(const BotPerceptionSnapshot& snapshot)
{
    if (snapshot.sequenceActive) {
        return AdvanceSequenceAndBuildIntent();
    }
    if (snapshot.objectiveActive) {
        return ObjectiveIntent();
    }

    BotTacticalIntent intent;
    intent.reset();

    if (snapshot.overwatchActive) {
        if (movement.IsPositionBanned(m_overwatch.standPos)) {
            ClearOverwatchAnchor("stand pos banned", true);
            intent.reset();
            return intent;
        }

        intent.mode         = BotTacticalMode::Overwatch;
        intent.stuckPolicy  = BotStuckPolicy::Ignore;
        intent.lockPosition = true;

        const bool  returning         = snapshot.anchorDistSq > Square(16.0f);
        const float combatLeashSq     = Square(1024.0f);
        const int   approachTimeoutMs = 15000;
        const int   returnTimeoutMs   = 4000;
        const int   maxPathFailures   = 2;

        if (snapshot.grenadeActive) {
            if (!m_overwatch.travelPauseSince) {
                m_overwatch.travelPauseSince = level.inttime;
            }
            m_overwatch.pathFailCount = 0;
            return intent;
        } else {
            if (m_overwatch.travelPauseSince) {
                if (m_overwatch.displacedSince) {
                    m_overwatch.displacedSince += level.inttime - m_overwatch.travelPauseSince;
                }
                m_overwatch.travelPauseSince = 0;
            }

            if (returning) {
                if (!movement.CanMoveTo(m_overwatch.standPos)) {
                    m_overwatch.pathFailCount++;
                    if (m_overwatch.pathFailCount >= maxPathFailures) {
                        ClearOverwatchAnchor("path failure", true);
                        intent.reset();
                        return intent;
                    }
                } else {
                    m_overwatch.pathFailCount = 0;
                }

                if (!m_overwatch.displacedSince) {
                    m_overwatch.displacedSince = level.inttime;
                } else {
                    const int travelTimeoutMs = m_overwatch.committedSince ? returnTimeoutMs : approachTimeoutMs;
                    if (level.inttime >= m_overwatch.displacedSince + travelTimeoutMs) {
                        ClearOverwatchAnchor(m_overwatch.committedSince ? "return timeout" : "approach timeout", true);
                        intent.reset();
                        return intent;
                    }
                }

                if (snapshot.attackActive && snapshot.enemyAnchorDistSq > combatLeashSq) {
                    ClearOverwatchAnchor("combat leash", true);
                    intent.reset();
                    return intent;
                }

                intent.moveType   = BotMoveRequestType::MoveTo;
                intent.moveTarget = m_overwatch.standPos;
                intent.aimType    = BotAimDirective::AimAlongPath;
            } else {
                intent.moveClearReason     = BotMoveClearReason::OverwatchAnchor;
                m_overwatch.displacedSince = 0;
                m_overwatch.pathFailCount  = 0;

                if (m_overwatch.committedSince == 0) {
                    m_overwatch.committedSince = level.inttime;
                    if (m_overwatch.spotIndex >= 0) {
                        m_overwatch.dwellUntil = level.inttime + 5000 + (int)BotRandom(5000.0f);
                    } else {
                        m_overwatch.dwellUntil = level.inttime + 3000 + (int)BotRandom(4000.0f);
                    }
                    botManager.GetTacticalMemory().TryRecordSpot(
                        m_overwatch.standPos, m_overwatch.lookDir, (int)controlledEnt->GetTeam(), controlledEnt
                    );
                }

                // Keep combat and curiosity from replacing the anchor hold with
                // pursuit or strafing. Hazard movement still has higher priority.
            }
        }

        if (!returning && !snapshot.attackActive && level.inttime >= m_overwatch.scanTime) {
            m_overwatch.scanTime = level.inttime + 800 + (int)BotRandom(700.0f);

            Vector baseDir = m_overwatch.lookDir;
            if (m_overwatch.anchorPos != vec_zero) {
                baseDir = m_overwatch.anchorPos - m_overwatch.standPos;
            }
            if (baseDir.lengthSquared() < Square(1.0f)) {
                baseDir = m_overwatch.lookDir;
            }
            VectorNormalizeFast(baseDir);

            Vector lookAngles;
            vectoangles(baseDir, lookAngles);
            lookAngles.y += G_CRandom(20.0f);
            lookAngles.x += G_CRandom(5.0f);

            Vector perturbedDir;
            AngleVectors(lookAngles, perturbedDir, NULL, NULL);

            Vector aimOrigin = m_overwatch.standPos + Vector(0, 0, controlledEnt->viewheight);
            intent.aimType   = BotAimDirective::AimAtPoint;
            intent.aimTarget = aimOrigin + perturbedDir * 1024.0f;
        }

        if (!snapshot.attackActive) {
            intent.attackLeft  = BotButtonAction::Clear;
            intent.attackRight = BotButtonAction::Clear;
            intent.reload      = true;
        }
        return intent;
    }

    if (!snapshot.idleActive) {
        return intent;
    }

    intent.mode = BotTacticalMode::Idle;

    if (CheckWindows()) {
        intent.attackLeft          = BotButtonAction::Toggle;
        intent.updatedLastFireTime = true;
    } else {
        intent.attackLeft  = BotButtonAction::Clear;
        intent.attackRight = BotButtonAction::Clear;
        intent.reload      = true;
    }

    if (m_idle.pausing) {
        if (level.inttime >= m_idle.pauseTime) {
            m_idle.pausing = false;
            if (BotRandomOneIn(4)) {
                m_idle.walkTime = level.inttime + 2000 + (int)BotRandom(3000.0f);
            }
        } else {
            intent.moveClearReason = BotMoveClearReason::IdlePause;
            intent.run       = false;

            if (m_idle.lookClip.IsActive()) {
                const std::optional<BotLookPoint> view = m_idle.lookClip.Sample(level.inttime);
                if (view) {
                    intent.aimType   = BotAimDirective::PlayAngles;
                    intent.aimAngles = Vector(view->pitch, AngleMod(view->yaw), 0);
                    return intent;
                }

                // Over, or interrupted: the pause ends with it
                m_idle.pauseTime = level.inttime;
                return intent;
            }

            if (level.inttime >= m_idle.lookTime) {
                m_idle.lookTime = level.inttime + 800 + (int)BotRandom(1200.0f);

                Vector beliefPos = beliefMap.GetHighestBeliefPos(controlledEnt->origin);
                if (m_idle.pauseLookDir != vec_zero) {
                    // At a corner, look where the path goes first
                    intent.aimType      = BotAimDirective::AimAtPoint;
                    intent.aimTarget    = controlledEnt->EyePosition() + m_idle.pauseLookDir * 512.0f;
                    m_idle.pauseLookDir = vec_zero;
                } else if (beliefPos != vec_zero) {
                    intent.aimType   = BotAimDirective::AimAtPoint;
                    intent.aimTarget = beliefPos;
                } else {
                    Vector lookAngles = controlledEnt->angles;
                    lookAngles.y += G_CRandom(90);
                    lookAngles.x     = G_CRandom(15);
                    intent.aimType   = BotAimDirective::SetAngles;
                    intent.aimAngles = lookAngles;
                }
            }

            return intent;
        }
    } else {
        // Changed in OPM
        //  Pause on arrival or at a sharp corner of the path, rather than at a random moment
        Vector pathDir = vec_zero;
        bool   corner = false;

        if (movement.IsMoving()) {
            pathDir   = movement.GetCurrentPathDirection();
            pathDir.z = 0;
            if (pathDir.normalize() > 0) {
                corner =
                    m_idle.lastPathDir != vec_zero && DotProduct(pathDir, m_idle.lastPathDir) < BOT_IDLE_CORNER_COS;
            }
        }
        m_idle.lastPathDir = pathDir;

        const bool arrived = !movement.IsMoving() && movement.CompletedMove();

        if (level.inttime >= m_idle.nextPauseTime
            && ((arrived && BotRandomOneIn(BOT_IDLE_ARRIVAL_PAUSE_ONE_IN))
                || (corner && BotRandomOneIn(BOT_IDLE_CORNER_PAUSE_ONE_IN)))) {
            const int duration = corner ? 800 + (int)BotRandom(1200.0f) : 1500 + (int)BotRandom(2500.0f);

            m_idle.lookClip.Stop();
            const bool clip = !corner && StartIdleLookClip(duration);
            m_idle.pausing         = true;
            m_idle.atCorner        = corner;
            m_idle.pauseTime       = level.inttime + (clip ? m_idle.lookClip.Duration() : duration);
            m_idle.lookTime        = level.inttime + (corner ? 0 : 500);
            m_idle.pauseLookDir    = corner ? pathDir : vec_zero;
            m_idle.nextPauseTime   = m_idle.pauseTime + BOT_IDLE_PAUSE_GAP_MS + (int)BotRandom(BOT_IDLE_PAUSE_GAP_MS);
            m_idle.lastPathDir     = vec_zero;
            intent.moveClearReason = BotMoveClearReason::IdlePause;
            intent.run             = false;
            return intent;
        }
    }

    Vector beliefPos = beliefMap.GetHighestBeliefPos(controlledEnt->origin);
    if (beliefPos != vec_zero && controlledEnt->CanSee(beliefPos, m_profile.spotPeripheralFov, 2048, false)) {
        intent.aimType   = BotAimDirective::AimAtPoint;
        intent.aimTarget = beliefPos;
    } else {
        intent.aimType = BotAimDirective::AimAlongPath;
    }

    if (movement.WasGivenUp()) {
        // The movement layer gave up after repeated blocks on the previous
        // target. Discard it so the next intent picks somewhere different.
        if (ai_debugpath->integer) {
            gi.Printf(
                "BOT[%d] WasGivenUp — clearing beliefPos=%s\n", controlledEnt->entnum, beliefPos != vec_zero ? "yes" : "no"
            );
        }
        if (beliefPos != vec_zero) {
            beliefMap.ClearZone(beliefPos);
        }
    }

    if (!movement.IsMoving()) {
        if (auto waypoint = PatrolWaypoint(beliefPos)) {
            intent.moveType   = BotMoveRequestType::MoveTo;
            intent.moveTarget = *waypoint;
            return intent;
        }
        if (beliefPos != vec_zero) {
            intent.moveType   = BotMoveRequestType::MoveNear;
            intent.moveTarget = beliefPos;
            intent.radius     = 512.0f;

            if (movement.MoveDone() && (beliefPos - controlledEnt->origin).lengthSquared() <= Square(256)) {
                beliefMap.ClearZone(beliefPos);
            }
        } else {
            Vector randomDir(G_CRandom(16), G_CRandom(16), G_CRandom(16));
            Vector preferredDir;
            preferredDir += Vector(controlledEnt->orientation[0]) * (BotRandomInt(5) ? 1024 : -1024);
            preferredDir += Vector(controlledEnt->orientation[2]) * (BotRandomInt(5) ? 1024 : -1024);

            intent.moveType     = BotMoveRequestType::AvoidPath;
            intent.moveTarget   = controlledEnt->origin + randomDir;
            intent.preferredDir = preferredDir;
            intent.radius       = 512 + BotRandom(2048.0f);
        }
    }

    return intent;
}

BotResolvedCommand BotController::ResolveIntents(
    const BotCombatIntent&         combat,
    const BotHazardIntent&         hazard,
    const BotTacticalIntent&       tactical,
    const BotLearn::MotionRequest& travel,
    BotMoveClearReason             perceptionClearReason,
    BotMoveClearReason             transitionClearReason
)
{
    BotResolvedCommand resolved;
    resolved.reset();

    resolved.engagementMode = combat.mode;
    resolved.tacticalMode   = tactical.mode;
    resolved.hazardMode     = hazard.mode;
    resolved.attackLeft     = BotButtonAction::Clear;
    resolved.attackRight    = BotButtonAction::Clear;
    resolved.run            = !(m_idle.pausing || m_combat.standingStill || level.inttime < m_idle.walkTime);
    resolved.leanDir        = m_idle.leanDir;
    BotSetMoveClearReason(resolved.moveClearReason, perceptionClearReason);
    BotSetMoveClearReason(resolved.moveClearReason, transitionClearReason);

    if (hazard.mode != BotHazardMode::None) {
        resolved.hazardMode   = hazard.mode;
        resolved.moveType     = hazard.moveType;
        resolved.stuckPolicy  = hazard.stuckPolicy;
        resolved.moveTarget   = hazard.moveTarget;
        resolved.preferredDir = hazard.preferredDir;
        resolved.radius       = hazard.radius;
        BotSetMoveClearReason(resolved.moveClearReason, hazard.moveClearReason);
    }

    if (tactical.mode != BotTacticalMode::None) {
        if (tactical.useObjective && hazard.mode == BotHazardMode::None && combat.mode == BotEngagementMode::None) {
            resolved.useButton = BotButtonAction::Hold;
        }
        resolved.tacticalMode        = tactical.mode;
        resolved.reload              = tactical.reload;
        resolved.run                 = tactical.run && resolved.run;
        resolved.updatedLastFireTime = tactical.updatedLastFireTime;
        resolved.attackLeft          = tactical.attackLeft;
        resolved.attackRight         = tactical.attackRight;

        if (tactical.sequence.direct) {
            resolved.sequence  = tactical.sequence;
            resolved.rightmove = tactical.sequence.rightmove;
            resolved.upmove    = tactical.sequence.upmove;
            resolved.leanDir   = tactical.sequence.lean;
        }

        if (resolved.moveType == BotMoveRequestType::None && tactical.moveType != BotMoveRequestType::None) {
            resolved.moveType     = tactical.moveType;
            resolved.stuckPolicy  = tactical.stuckPolicy;
            resolved.moveTarget   = tactical.moveTarget;
            resolved.preferredDir = tactical.preferredDir;
            resolved.radius       = tactical.radius;
        }
        BotSetMoveClearReason(resolved.moveClearReason, tactical.moveClearReason);
        if (tactical.aimType != BotAimDirective::None) {
            resolved.aimType   = tactical.aimType;
            resolved.aimTarget = tactical.aimTarget;
            resolved.aimAngles = tactical.aimAngles;
        }
    }

    if (combat.mode != BotEngagementMode::None) {
        resolved.switchEmpty = combat.switchEmpty;
        if (hazard.mode == BotHazardMode::None && !tactical.sequence.direct && !tactical.lockPosition) {
            resolved.switchTo = combat.switchTo;
        }
        if ((combat.motion.id || combat.motion.equipment != BotLearn::Action::None)
            && hazard.mode == BotHazardMode::None && !tactical.lockPosition && !tactical.sequence.direct
            && tactical.moveType == BotMoveRequestType::None) {
            resolved.motion = combat.motion;
        }
        resolved.engagementMode      = combat.mode;
        resolved.attackLeft          = combat.attackLeft;
        resolved.attackRight         = combat.attackRight;
        resolved.rightmove           = tactical.lockPosition ? 0 : combat.rightmove;
        resolved.upmove              = combat.upmove;
        resolved.leanDir             = combat.leanDir;
        resolved.run                 = combat.run && resolved.run;
        resolved.visibleEnemy        = combat.visibleEnemy;
        resolved.updatedLastFireTime = resolved.updatedLastFireTime || combat.updatedLastFireTime;

        if (combat.moveType != BotMoveRequestType::None && !tactical.lockPosition) {
            resolved.moveType     = combat.moveType;
            resolved.stuckPolicy  = combat.stuckPolicy;
            resolved.moveTarget   = combat.moveTarget;
            resolved.preferredDir = combat.preferredDir;
            resolved.radius       = combat.radius;
        }
        BotSetMoveClearReason(resolved.moveClearReason, combat.moveClearReason);
        if (combat.aimType != BotAimDirective::None) {
            resolved.aimType   = combat.aimType;
            resolved.aimTarget = combat.aimTarget;
            resolved.aimAngles = combat.aimAngles;
        }
    }

    if (resolved.motion.id) {
        auto& step       = resolved.motion.step;
        resolved.run     = step.held & BUTTON_RUN;
        resolved.leanDir = step.held & BUTTON_LEAN_LEFT ? -1 : step.held & BUTTON_LEAN_RIGHT ? 1 : 0;
        resolved.upmove  = step.stance ? -127 : 0;
        resolved.reload  = false;
    } else if (combat.motion.id) {
        m_combat.motion.Interrupt();
    }

    // Idle patrol always has an aim, so a short look has to replace it to be visible at all.
    // Any other layer keeps its own aim. Ladders need the view along the path.
    const bool idleOnly = tactical.mode == BotTacticalMode::Idle && combat.mode == BotEngagementMode::None
                       && m_hazardMode == BotHazardMode::None && !controlledEnt->GetLadder();

    const bool surprise =
        !combat.visibleEnemy && !tactical.sequence.direct && m_reaction.moveClearReason == BotMoveClearReason::Reaction;
    if ((surprise || resolved.aimType == BotAimDirective::None
         || (idleOnly && resolved.aimType != BotAimDirective::PlayAngles))
        && m_reaction.lookUntil > level.inttime && m_reaction.lookPos != vec_zero) {
        resolved.aimType   = BotAimDirective::AimAtPoint;
        resolved.aimTarget = m_reaction.lookPos;
        BotSetMoveClearReason(resolved.moveClearReason, m_reaction.moveClearReason);
    }

    const bool investigating = combat.mode == BotEngagementMode::Curious;
    const bool ordinaryPath  = resolved.moveType == BotMoveRequestType::None
                           && resolved.moveClearReason == BotMoveClearReason::None && !resolved.updatedLastFireTime
                           && m_reaction.lookUntil <= level.inttime && hazard.mode == BotHazardMode::None
                           && (idleOnly || investigating);
    if (ordinaryPath && movement.IsMoving() && !tactical.sequence.direct && !tactical.lockPosition
        && !IsScriptControlled() && !m_scriptControl.reloadRequested && !controlledEnt->GetLadder() && !m_idle.pausing
        && !resolved.upmove && (!investigating || (m_curious.phase == BotCuriousPhase::Run && combat.run))
        && controlledEnt->maxs.z > CROUCH_RUN_MAXS_Z && controlledEnt->groundentity) {
        if (m_pace.Due(level.inttime, investigating)) {
            const auto& stats = BotLearn::Active().pace[investigating];
            const float gate  = stats.sessions ? BotRandom(1.f) : 1.f;
            const float draw  = stats.sessions ? BotRandom(1.f) : 0.f;
            m_pace.Choose(level.inttime, investigating, stats, m_style.caution, gate, draw);
            if (g_bot_debug_reaction->integer >= 2 && stats.sessions) {
                gi.Printf(
                    "BOT %d pace %d investigating %d confidence %.2f\n",
                    controlledEnt->entnum,
                    int(m_pace.value),
                    int(investigating),
                    stats.Confidence()
                );
            }
        }
        resolved.pace = m_pace.value;
    } else {
        m_pace = {};
    }

    // Keep path execution when a gesture would contradict a sustained pace.
    if (travel.id && ordinaryPath
        && (resolved.pace == BotLearn::Pace::Generic
            || (!travel.step.stance && bool(travel.step.held & BUTTON_RUN) == (resolved.pace == BotLearn::Pace::Run))
        )) {
        resolved.travel = travel;
    } else if (travel.id || m_travel.Active()) {
        m_travel.Interrupt();
    }

    if (ordinaryPath && movement.IsMoving() && !resolved.travel.id && !tactical.lockPosition && !m_idle.pausing
        && !IsScriptControlled() && !controlledEnt->GetLadder()) {
        const bool posture = AdvancePosture(TravelPhase(investigating), true);
        if (posture) {
            resolved.leanDir = m_posture.Lean();
        }
        if (g_bot_run_gaze->integer && resolved.aimType == BotAimDirective::AimAlongPath) {
            resolved.glide = m_glide.Advance(
                posture ? m_posture.Glide() : 0, movement.GetCurrentPathDirection().toYaw(), level.inttime
            );
        }
    }

    const bool gaze = ordinaryPath && movement.IsMoving() && g_bot_run_gaze->integer
                   && !controlledEnt->GetLadder() && !IsScriptControlled() && !tactical.lockPosition;
    resolved.aimType = BotTravelView(resolved.aimType, gaze, resolved.travel.id != 0);
    return resolved;
}

void BotController::BeginLatchedHold(BotResolvedCommand& command)
{
    m_scriptControl.holdPosition  = true;
    m_scriptControl.holdAfterMove = false;
    // A zero duration means hold indefinitely, matching bot_holdposition 1.
    if (m_scriptControl.holdDuration > 0.0f) {
        m_scriptControl.holdUntil = level.inttime + (int)(m_scriptControl.holdDuration * 1000.0f);
    } else {
        m_scriptControl.holdUntil = 0;
    }
    m_scriptControl.holdDuration = 0.0f;

    // Runs inside the frame pipeline, so suppress movement through the command like the
    // neighbouring ScriptMoveComplete path rather than touching movement directly.
    command.moveClearReason = BotMoveClearReason::ScriptHold;
    command.moveType        = BotMoveRequestType::None;
    command.rightmove       = 0;
    command.run             = false;
}

void BotController::ApplyScriptControl(BotResolvedCommand& command)
{
    if (m_scriptControl.holdPosition && m_scriptControl.holdUntil
        && level.inttime >= m_scriptControl.holdUntil) {
        // A timed hold expired, so release the bot back to its normal AI.
        m_scriptControl.holdPosition = false;
        m_scriptControl.holdUntil    = 0;
        m_scriptControl.holdDuration = 0.0f;
    }

    if (m_scriptControl.holdPosition) {
        // Script hold is authoritative and must override lower-priority move clears.
        command.moveClearReason = BotMoveClearReason::ScriptHold;
        command.moveType        = BotMoveRequestType::None;
        command.rightmove       = 0;
        command.run             = false;
    } else if (m_scriptControl.moveType != BotScriptMoveType::None) {
        if (m_scriptControl.moveStarted && (movement.ReachedMoveGoal() || movement.CompletedMove())) {
            m_scriptControl.moveType    = BotScriptMoveType::None;
            m_scriptControl.moveStarted = false;
            command.moveClearReason     = BotMoveClearReason::ScriptMoveComplete;
            command.moveType            = BotMoveRequestType::None;
            command.rightmove           = 0;
            // Arrived: latch the hold and only now start the duration clock.
            if (m_scriptControl.holdAfterMove) {
                BeginLatchedHold(command);
            }
            FinishActiveScriptCommand(BotScriptCommandStatus::Reached);
        } else {
            command.moveClearReason = BotMoveClearReason::None;
            command.moveType        = BotMoveRequestType::None;
            command.rightmove       = 0;

            if (m_scriptControl.moveStarted && !movement.IsMoving()) {
                // The path vanished without reaching the goal, so treat the scripted move as failed instead of
                // retrying a path search every frame.
                m_scriptControl.moveType    = BotScriptMoveType::None;
                m_scriptControl.moveStarted = false;
                // The point is unreachable, so guard where the bot actually stopped rather
                // than silently handing it back to the combat AI mid-order.
                if (m_scriptControl.holdAfterMove) {
                    BeginLatchedHold(command);
                }
                FinishActiveScriptCommand(BotScriptCommandStatus::Failed);
            } else if (!m_scriptControl.moveStarted) {
                switch (m_scriptControl.moveType) {
                case BotScriptMoveType::MoveTo:
                    command.moveType    = BotMoveRequestType::MoveTo;
                    command.stuckPolicy = BotStuckPolicy::Ignore;
                    command.moveTarget  = m_scriptControl.moveTarget;
                    break;
                case BotScriptMoveType::MoveNear:
                    command.moveType   = BotMoveRequestType::MoveNear;
                    command.stuckPolicy = BotStuckPolicy::Ignore;
                    command.moveTarget = m_scriptControl.moveTarget;
                    command.radius     = m_scriptControl.moveRadius;
                    break;
                case BotScriptMoveType::None:
                default:
                    break;
                }

                m_scriptControl.moveStarted = command.moveType != BotMoveRequestType::None;
            }
        }
    }

    if (m_scriptControl.hasLookTarget) {
        command.aimType   = BotAimDirective::AimAtPoint;
        command.aimTarget = m_scriptControl.lookTarget;
    } else if (m_scriptControl.hasWatchTarget && !command.visibleEnemy) {
        command.aimType   = BotAimDirective::AimAtPoint;
        command.aimTarget = m_scriptControl.watchTarget;
    }

    switch (m_scriptControl.posture) {
    case BotScriptPosture::Stand:
    case BotScriptPosture::Prone:
        command.upmove = 0;
        break;
    case BotScriptPosture::Crouch:
        command.upmove = -127;
        break;
    case BotScriptPosture::None:
    default:
        break;
    }

    if (m_scriptControl.primaryFire) {
        command.attackLeft = BotButtonAction::Hold;
    }
    if (m_scriptControl.secondaryFire) {
        command.attackRight = BotButtonAction::Hold;
    }
    if (m_scriptControl.useButton) {
        command.useButton = BotButtonAction::Hold;
    }
    if (m_scriptControl.reloadRequested) {
        command.reload                    = true;
        m_scriptControl.reloadRequested = false;
    }
}

void BotController::DebugResolvedCommand(const BotResolvedCommand& command) const
{
    const bool anchorActive =
        m_overwatch.dwellUntil && (!m_overwatch.committedSince || m_overwatch.dwellUntil > level.inttime);
    float anchorDist = -1.0f;
    if (anchorActive) {
        Vector flatOffset = controlledEnt->origin - m_overwatch.standPos;
        flatOffset.z      = 0;
        anchorDist        = sqrtf(flatOffset.lengthSquared());
    }

    gi.Printf(
        "BOT %s: resolved engagement=%s tactical=%s hazard=%s move=%d aim=%d rm=%d um=%d clear=%s anchor=%d "
        "dist=%.0f returning=%d\n",
        controlledEnt->client->pers.netname,
        GetEngagementModeName(command.engagementMode),
        GetTacticalModeName(command.tacticalMode),
        GetHazardModeName(command.hazardMode),
        (int)command.moveType,
        (int)command.aimType,
        command.rightmove,
        command.upmove,
        GetMoveClearReasonName(command.moveClearReason),
        anchorActive ? 1 : 0,
        anchorDist,
        (m_overwatch.displacedSince != 0) ? 1 : 0
    );
}

bool BotController::FriendlyInLineOfFire() const
{
    if (g_gametype->integer < GT_TEAM) {
        return false;
    }
    Vector forward;
    Vector(m_botEyes.angles[PITCH], m_botEyes.angles[YAW], 0).AngleVectors(&forward);
    const Vector start = controlledEnt->EyePosition();
    const auto   hit   = G_Trace(
        start,
        vec_zero,
        vec_zero,
        start + forward * 8192.f,
        controlledEnt,
        MASK_SHOT,
        false,
        "BotController::FriendlyInLineOfFire"
    );
    Entity *entity = hit.ent ? hit.ent->entity : nullptr;
    return entity && entity->IsSubclassOfPlayer()
        && static_cast<Player *>(entity)->GetTeam() == controlledEnt->GetTeam();
}

static std::optional<BotLearn::FragPhysics> ReadFragPhysics(Weapon *weapon)
{
    auto tiki = gi.TIKI_RegisterModel(weapon->PrimaryProjectile());
    if (!tiki || !tiki->a) {
        return {};
    }
    BotLearn::FragPhysics physics {};
    float                 dmLife = 0;
    for (int i = 0; i < tiki->a->num_server_initcmds; ++i) {
        const auto& cmd = tiki->a->server_initcmds[i];
        if (!cmd.num_args) {
            continue;
        }
        auto is = [&](const char *name)
        {
            return !Q_stricmp(cmd.args[0], name);
        };
        if (is("chargespeed") || is("chargelife") || is("addownervelocity")) {
            return {};
        }
        if (cmd.num_args < 2) {
            continue;
        }
        if (is("speed")) {
            physics.speed = atof(cmd.args[1]);
        } else if (is("life")) {
            physics.life = atof(cmd.args[1]);
        } else if (is("dmlife")) {
            dmLife = atof(cmd.args[1]);
        } else if (is("gravity")) {
            physics.gravityScale = atof(cmd.args[1]);
        } else if (is("addvelocity")) {
            if (cmd.num_args != 4 || atof(cmd.args[1]) || atof(cmd.args[2])) {
                return {};
            }
            physics.lift = atof(cmd.args[3]);
        }
    }
    if (dmLife) {
        physics.life = dmLife;
    }
    if (!physics.Valid()) {
        return {};
    }
    return physics;
}

static bool FragPath(Player *player, Vector start, Vector forward, const Vector& target, BotLearn::FragPhysics physics)
{
    using BotLearn::FragArc;
    const float speed = forward.lengthXY() * physics.speed;
    if (!physics.Valid() || speed < 1) {
        return false;
    }
    const float duration = (target - start).lengthXY() / speed;
    if (!physics.InFlight(duration) || !FragArc::SafeDistance((target - start).lengthXY())) {
        return false;
    }
    Vector previous = start;
    Vector velocity = forward * physics.speed + Vector(0, 0, physics.lift);
    for (int i = 1; i <= 16; ++i) {
        float  t     = duration * i / 16;
        Vector point = start + velocity * t;
        point.z -= .5f * physics.gravityScale * sv_gravity->value * t * t;
        trace_t hit =
            G_Trace(previous, Vector(-4, -4, -4), Vector(4, 4, 4), point, player, MASK_PROJECTILE, false, "BotFrag");
        if (hit.startsolid || hit.allsolid) {
            return false;
        }
        previous = hit.endpos;
        if (hit.fraction < 1) {
            if (hit.ent && hit.ent->entity && hit.ent->entity->IsSubclassOfPlayer() && g_gametype->integer >= GT_TEAM
                && static_cast<Player *>(hit.ent->entity)->GetTeam() == player->GetTeam()) {
                return false;
            }
            break;
        }
    }
    if ((target - previous).length() > 64 || !FragArc::SafeDistance((start - previous).length())) {
        return false;
    }
    if (g_gametype->integer >= GT_TEAM) {
        for (int i = 0; i < game.maxclients; ++i) {
            auto entity = g_entities[i].entity;
            if (!entity || entity == player || !entity->IsSubclassOfPlayer()) {
                continue;
            }
            auto ally = static_cast<Player *>(entity);
            if (!ally->IsDead() && ally->GetTeam() == player->GetTeam()
                && (!FragArc::SafeDistance((ally->centroid - previous).length())
                    || !FragArc::SafeDistance((ally->centroid + ally->velocity * duration - previous).length()))) {
                return false;
            }
        }
    }
    return true;
}

void BotController::RefreshFragMemory()
{
    auto&     c      = m_combat;
    auto&     memory = c.fragMemory;
    const int now    = level.inttime;
    if (m_enemy.visible && m_enemy.enemy) {
        // Only sample speed and position during actual visual contact.
        const float speed = m_enemy.enemy->velocity.lengthXY();
        c.fragContact     = m_enemy.enemy;
        c.fragPoint       = m_enemy.lastAim;
        c.fragStationary  = speed < 40;
        memory            = {now, -1, c.reaction.fireAt, speed >= 180, c.fragStationary && m_enemy.headOnly};
        return;
    }
    if (!c.fragContact) {
        return;
    }
    if (!IsValidEnemy(c.fragContact) || !memory.Confidence(now)) {
        c.fragContact = nullptr;
        return;
    }

    // Test the remembered area, never the hidden player's current coordinates.
    const Vector eye   = controlledEnt->EyePosition();
    const Vector delta = c.fragPoint - eye;
    const float  limit = GetVisionDistance();
    if ((limit > 0 && delta.lengthXY() > limit)
        || GetHorizontalViewOffset(c.fragPoint) > m_profile.spotLikelyFov * .5f) {
        return;
    }
    auto clear = [&](Vector point)
    {
        return G_SightTrace(
            eye, vec_zero, vec_zero, point, controlledEnt, nullptr, MASK_CANSEE, qfalse, "BotFragMemory"
        );
    };
    const bool center = clear(c.fragPoint);
    const bool low    = clear(c.fragPoint - Vector(0, 0, 24));
    if (c.fragStationary && now - memory.seen <= 250 && !low) {
        memory.covered = true;
    }
    if (g_bot_debug_reaction->integer >= 2 && now - memory.seen >= 2000
        && (now - memory.seen) % 2000 < level.intframetime) {
        gi.Printf(
            "BOT %d frag memory age %d confidence %.2f cover %d heard %d\n",
            controlledEnt->entnum,
            now - memory.seen,
            memory.Confidence(now),
            int(memory.covered),
            int(memory.heard > memory.seen)
        );
    }
    if (center && low) {
        Vector side(-delta.y, delta.x, 0);
        side.normalize();
        if (clear(c.fragPoint + side * 32) && clear(c.fragPoint - side * 32)) {
            c.fragContact = nullptr;
        }
    }
}

void BotController::PrepareFrag(BotPerceptionSnapshot& snapshot)
{
    // A remembered area can start a throw even after the firearm search ended.
    // Only an actual request owns the combat frame. Never recreate m_enemy.
    BotLearn::MotionControl control {
        HasFragContact(),
        snapshot.grenadeActive,
        snapshot.sequenceActive,
        snapshot.overwatchActive,
        IsScriptControlled() || m_scriptControl.reloadRequested,
        controlledEnt->GetLadder() != nullptr
    };
    if (!control.Permitted()) {
        return;
    }
    if (!m_combat.fragUntil && !m_combat.pendingSwitch.to && !snapshot.objectiveActive) {
        ChooseFrag(controlledEnt->GetActiveWeapon(WEAPON_MAIN));
    }
    if (m_combat.fragUntil > level.inttime) {
        snapshot.attackActive  = true;
        snapshot.curiousActive = snapshot.objectiveActive = snapshot.idleActive = false;
    }
}

bool BotController::HasFragContact() const
{
    const auto& c = m_combat;
    return c.fragContact && !(m_enemy.visible && m_enemy.headOnly) && IsValidEnemy(c.fragContact)
        && (!c.fragUntil || c.fragTarget == c.fragContact) && level.inttime >= c.fragMemory.readyAt
        && c.fragMemory.Confidence(level.inttime) > 0;
}

bool BotController::FragAngles(Vector& angles)
{
    if (!HasFragContact()) {
        return false;
    }
    Vector start = controlledEnt->EyePosition();
    Vector delta = m_combat.fragPoint - start;
    auto   arc   = BotLearn::FragArc::Solve(delta.lengthXY(), delta.z, sv_gravity->value, m_combat.fragPhysics);
    if (!arc) {
        return false;
    }
    angles        = delta.toAngles();
    angles[PITCH] = -RAD2DEG(arc->elevation);
    Vector forward;
    angles.AngleVectors(&forward);
    return FragPath(controlledEnt, start, forward, m_combat.fragPoint, m_combat.fragPhysics);
}

// The weapon animation can delay launch after the trigger is released.
bool BotCapture::AllowFrag(Entity *owner, const Vector& start, const Vector& forward)
{
    auto bot = botManager.getControllerManager().findController(owner);
    return !bot || bot->AllowFragLaunch(start, forward);
}

bool BotController::AllowFragLaunch(const Vector& start, const Vector& forward)
{
    if (!m_combat.fragPressed || level.inttime - m_combat.fragPressed > 2000) {
        return true;
    }
    const bool clear = level.inttime < m_combat.fragUntil && HasFragContact()
                    && !IsScriptControlled() && m_hazardMode == BotHazardMode::None
                    && FragPath(controlledEnt, start, forward, m_combat.fragPoint, m_combat.fragPhysics);
    m_combat.fragLaunched = clear;
    m_combat.fragUntil    = -1;
    m_combat.fragPressed  = 0;
    if (g_bot_debug_reaction->integer >= 2) {
        gi.Printf(
            "BOT %d frag launch allowed %d sight age %d ms\n",
            controlledEnt->entnum,
            int(clear),
            level.inttime - m_combat.fragMemory.seen
        );
    }
    return clear;
}

Weapon *BotController::ChooseFrag(Weapon *current)
{
    auto&       combat = m_combat;
    const auto& model  = BotLearn::Active();
    // Give a newly hidden opponent a chance even after a recent visible check.
    int& nextCheck = m_enemy.visible ? combat.nextFrag : combat.nextHiddenFrag;
    if (level.inttime < nextCheck || combat.fragUntil || model.equipment.empty() || !HasFragContact() || !current
        || (current->GetState() != WEAPON_READY && current->GetState() != WEAPON_FIRING)
        || controlledEnt->GetNewActiveWeapon()
        || !(
            current->GetWeaponClass() & (WEAPON_CLASS_PISTOL | WEAPON_CLASS_RIFLE | WEAPON_CLASS_SMG | WEAPON_CLASS_MG)
        )
        || controlledEnt->GetLadder() || IsScriptControlled()) {
        return nullptr;
    }
    nextCheck             = level.inttime + 2500;
    const float range     = (m_combat.fragPoint - controlledEnt->EyePosition()).length();
    const auto& inventory = controlledEnt->getInventory();
    for (int i = 1; i <= inventory.NumObjects(); ++i) {
        auto entity = G_GetEntity(inventory.ObjectAt(i));
        if (!entity || !entity->IsSubclassOfWeapon()) {
            continue;
        }
        auto next = static_cast<Weapon *>(entity);
        if (!(next->GetWeaponClass() & WEAPON_CLASS_GRENADE) || next->GetFireType(FIRE_PRIMARY) != FT_PROJECTILE
            || !BotCapture::PrimaryFrag(next->PrimaryProjectile()) || !next->HasAmmo(FIRE_PRIMARY)) {
            continue;
        }
        auto   variant  = BotCapture::WeaponVariant(next);
        float  evidence = model.EquipmentWeight(0, variant, range);
        float  switches = model.EquipmentWeight(BotCapture::WeaponVariant(current), variant, range);
        Vector angles;
        if (evidence < 1
            || BotRandom()
                   >= combat.fragMemory.Confidence(level.inttime) * std::min(.28f, .04f * evidence + .02f * switches)) {
            continue;
        }
        auto physics = ReadFragPhysics(next);
        if (!physics) {
            continue;
        }
        combat.fragPhysics = *physics;
        if (FragAngles(angles)) {
            if (g_bot_debug_reaction->integer >= 2) {
                gi.Printf(
                    "BOT %d frag selected %d range %.1f evidence %.1f sight age %d ms speed %.1f life %.1f firing %d\n",
                    controlledEnt->entnum,
                    variant,
                    range,
                    evidence,
                    level.inttime - combat.fragMemory.seen,
                    physics->speed,
                    physics->life,
                    int(current->GetState() == WEAPON_FIRING)
                );
            }
            combat.fragTarget  = combat.fragContact;
            combat.fragUntil   = level.inttime + 3500;
            combat.fragPressed = 0;
            combat.fragRequest = {uint32_t(BotCapture::WeaponVariant(current)), uint32_t(variant), level.inttime};
            combat.fragIssued = combat.fragLaunched = false;
            combat.pendingSwitch                    = {};
            combat.motion.Interrupt();
            combat.aim.Interrupt();
            return next;
        }
    }
    return nullptr;
}

void BotController::ExecuteResolvedCommand(const BotResolvedCommand& command)
{
    m_botCmd.forwardmove = command.sequence.direct ? command.sequence.forwardmove : 0;
    m_botCmd.rightmove   = command.rightmove;
    m_botCmd.upmove      = command.upmove;

    // Keep movement side effects centralized here; decision code should express intent.
    if (command.moveClearReason != BotMoveClearReason::None) {
        movement.ClearMove();
    }

    switch (command.moveType) {
    case BotMoveRequestType::Clear:
        movement.ClearMove();
        break;
    case BotMoveRequestType::MoveTo:
        movement.MoveTo(command.moveTarget, command.stuckPolicy);
        break;
    case BotMoveRequestType::MoveNear:
        movement.MoveNear(command.moveTarget, command.radius, command.stuckPolicy);
        break;
    case BotMoveRequestType::AvoidPath:
        movement.AvoidPath(command.moveTarget, command.radius, command.preferredDir, command.stuckPolicy);
        break;
    case BotMoveRequestType::None:
    default:
        break;
    }

    switch (command.aimType) {
    case BotAimDirective::AimAtPoint:
        rotation.AimAt(command.aimTarget);
        break;
    case BotAimDirective::TravelAngles:
    case BotAimDirective::AimAlongPath:
        AimAtAimNode(command.glide);
        break;
    case BotAimDirective::SetAngles:
        rotation.SetTargetAngles(command.aimAngles);
        break;
    case BotAimDirective::TrackAngles:
        rotation.TrackAngles(m_botCmd, m_botEyes, command.aimAngles, m_combat.aim.stats);
        break;
    case BotAimDirective::PlayAngles:
        rotation.ApplyAngles(m_botCmd, m_botEyes, command.aimAngles);
        break;
    case BotAimDirective::None:
    default:
        break;
    }

    if (command.sequence.direct) {
        rotation.ApplyAngles(m_botCmd, m_botEyes, command.sequence.angles);
    }

    m_botCmd.buttons &= ~(BUTTON_LEAN_LEFT | BUTTON_LEAN_RIGHT);
    if (command.leanDir < 0) {
        m_botCmd.buttons |= BUTTON_LEAN_LEFT;
    } else if (command.leanDir > 0) {
        m_botCmd.buttons |= BUTTON_LEAN_RIGHT;
    }

    if (command.run) {
        m_botCmd.buttons |= BUTTON_RUN;
    } else {
        m_botCmd.buttons &= ~BUTTON_RUN;
    }

    if (!command.sequence.direct) {
        const bool  ordinary = !command.motion.id && movement.MoveThink(m_botCmd);
        if (!ordinary) {
            m_pace = {};
        } else if (command.pace == BotLearn::Pace::Walk) {
            m_botCmd.buttons &= ~BUTTON_RUN;
        } else if (command.pace == BotLearn::Pace::Run) {
            m_botCmd.buttons |= BUTTON_RUN;
        }
        const auto& travel   = command.travel;
        if (travel.id && !ordinary) {
            m_travel.Interrupt();
        }
        if (ordinary && command.aimType == BotAimDirective::TravelAngles) {
            rotation.SetTargetAngles(Vector(travel.step.pitch, AngleMod(travel.basis + travel.step.yaw), 0));
        }
        if (command.aimType != BotAimDirective::PlayAngles && command.aimType != BotAimDirective::TrackAngles) {
            rotation.TurnThink(m_botCmd, m_botEyes);
        }
        if (ordinary && travel.id) {
            auto step  = travel.step;
            step.yaw   = m_botEyes.angles[YAW] - travel.basis;
            auto clear = BotLearn::CheckRoute(*controlledEnt, movement, travel.basis);
            if (clear && clear({}, step, false)) {
                m_botCmd.buttons &= ~(BUTTON_LEAN_LEFT | BUTTON_LEAN_RIGHT | BUTTON_RUN);
                m_botCmd.buttons |= step.held & (BUTTON_LEAN_LEFT | BUTTON_LEAN_RIGHT);
                if (command.pace == BotLearn::Pace::Run || (command.run && (step.held & BUTTON_RUN))) {
                    m_botCmd.buttons |= BUTTON_RUN;
                }
                if (step.stance && controlledEnt->maxs.z > CROUCH_RUN_MAXS_Z) {
                    m_botCmd.upmove = -127;
                }
                movement.ApplyMotion(m_botCmd, travel, m_botEyes.angles[YAW]);
                if (g_bot_debug_reaction->integer >= 2) {
                    gi.Printf(
                        "BOT %d travel gesture %u step %.1f %.1f\n",
                        controlledEnt->entnum,
                        travel.id,
                        step.along,
                        step.lateral
                    );
                }
            } else {
                m_travel.Interrupt();
            }
        }
        if (ordinary && g_bot_debug_reaction->integer >= 3 && (m_botCmd.forwardmove || m_botCmd.rightmove)) {
            gi.Printf(
                "BOT %d gait time %d pace %d run %d speed %.1f\n",
                controlledEnt->entnum,
                level.inttime,
                int(command.pace),
                int(bool(m_botCmd.buttons & BUTTON_RUN)),
                controlledEnt->velocity.lengthXY()
            );
        }
        if (command.motion.id) {
            // Turning changes the lean hull even if the displacement stays fixed.
            if (command.leanDir) {
                auto check = BotLearn::CheckRoute(*controlledEnt, movement, command.motion.basis);
                auto step  = command.motion.step;
                step.yaw   = m_botEyes.angles[YAW] - command.motion.basis;
                if (!check || !check({}, step, false)) {
                    m_combat.motion.Interrupt();
                    m_botCmd.buttons = 0;
                    m_botCmd.forwardmove = m_botCmd.rightmove = m_botCmd.upmove = 0;
                    return;
                }
            }
            movement.ApplyMotion(m_botCmd, command.motion, m_botEyes.angles[YAW]);
        }
    }

    // Test the final view, including any script override, before passing fire to the engine.
    bool blocked = command.visibleEnemy && command.updatedLastFireTime && FriendlyInLineOfFire();
    auto *weapon  = controlledEnt->GetActiveWeapon(WEAPON_MAIN);
    if (command.motion.id && command.updatedLastFireTime) {
        blocked = !command.motion.AllowsFire(
            command.visibleEnemy, blocked, weapon && weapon->ReadyToFire(FIRE_PRIMARY, false)
        );
    }
    if (!blocked && command.visibleEnemy && m_enemy.enemy && command.updatedLastFireTime && weapon
        && !m_scriptControl.primaryFire
        && (command.attackLeft == BotButtonAction::Hold || command.attackLeft == BotButtonAction::Toggle)) {
        auto& aim   = m_combat.aim;
        auto& burst = aim.burst;
        blocked     = level.inttime < burst.resume;
        if (weapon->GetFireType(FIRE_PRIMARY) == FT_BULLET || weapon->GetFireType(FIRE_PRIMARY) == FT_FAKEBULLET) {
            Vector      delta     = m_enemy.lastAim - controlledEnt->EyePosition();
            Vector      target    = delta.toAngles();
            Vector      size      = m_enemy.enemy->maxs - m_enemy.enemy->mins;
            const float width     = BotLearn::Radius(m_enemy.headOnly ? 7.f : size.x * .5f, delta.lengthXY());
            const float height    = BotLearn::Radius(m_enemy.headOnly ? 7.f : size.z * .42f, delta.length());
            const float tolerance = std::clamp(aim.stats.trigger.Blend(.65f) + .4f, .8f, 1.25f);
            const float yaw       = AngleSubtract(target[YAW], m_botEyes.angles[YAW]);
            const float pitch     = AngleSubtract(target[PITCH], m_botEyes.angles[PITCH]);
            blocked |= !BotLearn::Aligned(yaw, pitch, width, height, tolerance);
            if (g_bot_debug_reaction->integer >= 2) {
                gi.Printf(
                    "BOT %d aim %s target %d error %.2f %.2f allowed %.2f %.2f fire %d\n",
                    controlledEnt->entnum,
                    aim.stats.Ready() ? "tracking" : "profile",
                    m_enemy.enemy->entnum,
                    yaw,
                    pitch,
                    width * tolerance,
                    height * tolerance,
                    int(!blocked)
                );
            }
        }
        if (!blocked) {
            const int delay    = weapon->FireDelay(FIRE_PRIMARY) * 1000;
            int       duration = burst.remaining;
            if (!duration) {
                const float baseline =
                    delay + 1000 * (m_profile.continuousFireMinTime + BotRandom(m_profile.continuousFireRandomTime));
                duration = std::max(delay, int(aim.stats.burst.Blend(baseline, BotRandom(2.f) - 1)));
            }
            int pause = 0;
            if (duration <= level.intframetime) {
                const float baseline = delay + 1000 * (m_profile.burstMinTime + BotRandom(m_profile.burstRandomDelay));
                pause                = int(aim.stats.pause.Blend(baseline, BotRandom(2.f) - 1));
            }
            burst.Fired(level.inttime, level.intframetime, duration, pause);
        }
    }
    ApplyButtonAction(
        BUTTON_ATTACKLEFT, blocked && !m_scriptControl.primaryFire ? BotButtonAction::Clear : command.attackLeft
    );
    ApplyButtonAction(
        BUTTON_ATTACKRIGHT, blocked && !m_scriptControl.secondaryFire ? BotButtonAction::Clear : command.attackRight
    );
    if (command.tacticalMode == BotTacticalMode::Objective && command.useButton == BotButtonAction::Hold
        && !(m_botCmd.buttons & BUTTON_USE) && g_bot_debug_reaction->integer >= 2) {
        gi.Printf("BOT %d objective use\n", controlledEnt->entnum);
    }
    ApplyButtonAction(BUTTON_USE, command.useButton);

    if (command.updatedLastFireTime && !blocked) {
        m_iLastFireTime = level.inttime;
    }

    if (weapon && (weapon->GetWeaponClass() & WEAPON_CLASS_GRENADE) && m_combat.fragUntil > level.inttime
        && !m_combat.fragPressed && command.attackLeft == BotButtonAction::Hold && !m_scriptControl.primaryFire) {
        if (g_bot_debug_reaction->integer >= 2) {
            gi.Printf("BOT %d frag trigger\n", controlledEnt->entnum);
        }
        m_combat.fragPressed = level.inttime;
        m_combat.fragUntil   = level.inttime + 1600;
    }
    if (m_combat.fragUntil > level.inttime && !m_combat.fragIssued && weapon
        && command.engagementMode == BotEngagementMode::Attack && command.hazardMode == BotHazardMode::None
        && !command.sequence.direct && !IsScriptControlled() && !controlledEnt->GetNewActiveWeapon()) {
        auto& request = m_combat.fragRequest;
        if (request.CanIssue(
                BotCapture::WeaponVariant(weapon),
                level.inttime,
                weapon->GetState() == WEAPON_READY,
                weapon->GetState() == WEAPON_FIRING
            )) {
            const auto& inventory = controlledEnt->getInventory();
            for (int i = 1; i <= inventory.NumObjects(); ++i) {
                auto entity = G_GetEntity(inventory.ObjectAt(i));
                if (!entity || !entity->IsSubclassOfWeapon()) {
                    continue;
                }
                auto next = static_cast<Weapon *>(entity);
                if (uint32_t(BotCapture::WeaponVariant(next)) == request.to && next->HasAmmo(FIRE_PRIMARY)
                    && BotCapture::PrimaryFrag(next->PrimaryProjectile())) {
                    m_combat.fragIssued           = true;
                    m_combat.lastWeaponSwitchTime = level.inttime;
                    controlledEnt->useWeapon(next, WEAPON_MAIN);
                    if (g_bot_debug_reaction->integer >= 2) {
                        gi.Printf(
                            "BOT %d frag issued %u -> %u waited %d ms\n",
                            controlledEnt->entnum,
                            request.from,
                            request.to,
                            level.inttime - request.started
                        );
                    }
                    break;
                }
            }
        }
    } else if (command.switchTo) {
        auto& request = m_combat.pendingSwitch;
        if (weapon && !controlledEnt->GetNewActiveWeapon() && !IsScriptControlled()
            && request.CanIssue(
                BotCapture::WeaponVariant(weapon),
                level.inttime,
                weapon->GetState() == WEAPON_READY,
                weapon->GetState() == WEAPON_FIRING
            )
            && command.switchTo->HasAmmo(FIRE_PRIMARY)) {
            if (g_bot_debug_reaction->integer >= 2) {
                gi.Printf(
                    "BOT %d switch issued %u -> %u clip %d waited %d ms\n",
                    controlledEnt->entnum,
                    request.from,
                    request.to,
                    weapon->ClipAmmo(FIRE_PRIMARY),
                    level.inttime - request.started
                );
            }
            m_combat.lastWeaponSwitchTime = level.inttime;
            m_combat.issuedSwitch         = request.to;
            request                       = {};
            controlledEnt->useWeapon(command.switchTo, WEAPON_MAIN);
        }
    } else if (command.switchEmpty && !controlledEnt->GetNewActiveWeapon()) {
        m_combat.lastWeaponSwitchTime = level.inttime;
        Event ev;
        controlledEnt->SelectNextWeapon(&ev);
    } else if (command.motion.equipment == BotLearn::Action::Reload) {
        if (weapon && weapon->GetState() == WEAPON_READY && !controlledEnt->GetNewActiveWeapon()
            && weapon->CheckReload(FIRE_PRIMARY)) {
            SendCommand("reload");
        }
    } else if (command.reload) {
        CheckReload();
    }
}

void BotController::UpdateBotStates(void)
{
    m_botCmd.serverTime = level.svsTime;

    if (g_bot_manualmove->integer || IsScriptControlled() || m_sequence.IsActive() || controlledEnt->IsDead()
        || controlledEnt->IsSpectator() || controlledEnt->GetTeam() == TEAM_NONE
        || controlledEnt->GetTeam() == TEAM_SPECTATOR) {
        botManager.getControllerManager().board.Leave(controlledEnt->entnum);
        m_team = {};
        m_team.lastReport = level.inttime;
        m_attention = {};
        m_pace      = {};
    }
    if (g_bot_manualmove->integer) {
        m_combat.search = {};
        m_combat.motion.Interrupt();
        m_combat.aim.Interrupt();
        m_travel.Interrupt();
        StopSequence("g_bot_manualmove is set");
        m_botCmd.buttons     = 0;
        m_botCmd.forwardmove = m_botCmd.rightmove = m_botCmd.upmove = 0;
        return;
    }

    ApplyProfilePrimaryWeapon();

    if (controlledEnt->GetTeam() == TEAM_NONE || controlledEnt->GetTeam() == TEAM_SPECTATOR) {
        float time;

        ClearEnemy();
        m_combat.fragContact = nullptr;
        m_botCmd.buttons     = 0;
        m_botCmd.forwardmove = m_botCmd.rightmove = m_botCmd.upmove = 0;
        m_travel.Interrupt();
        StopSequence("the bot left its team");

        // Add some delay to avoid telefragging
        time = controlledEnt->entnum / 20.0;

        if (controlledEnt->EventPending(EV_Player_AutoJoinDMTeam)) {
            return;
        }

        //
        // Team
        //
        controlledEnt->PostEvent(EV_Player_AutoJoinDMTeam, time);
        return;
    }

    if (controlledEnt->IsDead() || controlledEnt->IsSpectator()) {
        m_travel.Interrupt();
        StopSequence("the bot died");

        m_combat.motion.Interrupt();
        m_botCmd.forwardmove = m_botCmd.rightmove = m_botCmd.upmove = 0;
        m_botCmd.buttons &= BUTTON_ATTACKLEFT;
        // The bot should respawn
        m_botCmd.buttons ^= BUTTON_ATTACKLEFT;
        return;
    }

    m_botEyes.ofs[0]    = 0;
    m_botEyes.ofs[1]    = 0;
    m_botEyes.ofs[2]    = controlledEnt->viewheight;
    m_botEyes.angles[0] = 0;
    m_botEyes.angles[1] = 0;

    // Added in OPM
    //  Per-frame belief map maintenance
    beliefMap.Decay(level.frametime);
    beliefMap.ClearZonesVisibleFrom(controlledEnt, m_profile.spotPeripheralFov);

    if (g_bot_debug_reaction->integer < 2) {
        m_debugWaypoint.reset();
    } else if (m_debugWaypoint) {
        const bool arrived = (*m_debugWaypoint - controlledEnt->origin).lengthSquared() <= Square(48);
        if (arrived || !movement.IsMoving()) {
            gi.Printf("BOT %d waypoint %s\n", controlledEnt->entnum, arrived ? "arrived" : "ended");
            m_debugWaypoint.reset();
        }
    }
    BotMoveClearReason perceptionClearReason = RefreshPerceptionState();
    if (m_clearSequencePath) {
        m_clearSequencePath = false;
        BotSetMoveClearReason(perceptionClearReason, BotMoveClearReason::Sequence);
    }
    BotPerceptionSnapshot snapshot = BuildPerceptionSnapshot();
    PrepareFrag(snapshot);
    BotMoveClearReason transitionClearReason = UpdateModeTransitions(snapshot);
    BotCombatIntent    combat   = AdvanceCombatStateAndBuildIntent(snapshot);
    BotHazardIntent    hazard   = BuildHazardIntent(snapshot);
    BotTacticalIntent  tactical = AdvanceTacticalStateAndBuildIntent(snapshot);
    BotLearn::MotionRequest travel;
    if (snapshot.moving && !snapshot.attackActive && !snapshot.grenadeActive && !snapshot.overwatchActive
        && !snapshot.sequenceActive && !m_idle.pausing
        && (snapshot.idleActive
            || (snapshot.curiousActive
                && (m_curious.phase == BotCuriousPhase::Run || m_curious.phase == BotCuriousPhase::Walk)))) {
        travel = AdvanceTravel(snapshot.curiousActive);
    }
    BotResolvedCommand command =
        ResolveIntents(combat, hazard, tactical, travel, perceptionClearReason, transitionClearReason);
    ApplyScriptControl(command);
    ReserveRoute(command);
    if (m_debugWaypoint
        && (command.moveType != BotMoveRequestType::None || command.moveClearReason != BotMoveClearReason::None
            || !snapshot.idleActive)) {
        const Vector p = *m_debugWaypoint;
        if (command.moveType == BotMoveRequestType::MoveTo && command.moveTarget == p && snapshot.idleActive) {
            gi.Printf("BOT %d waypoint issued %.0f %.0f %.0f\n", controlledEnt->entnum, p.x, p.y, p.z);
        } else {
            m_debugWaypoint.reset();
        }
    }
    ExecuteResolvedCommand(command);

    if (command.sequence.direct) {
        // The command already holds the exact keys and view of the sequence
        if (command.sequence.openDoor) {
            CheckUse(true);
        } else {
            m_botCmd.buttons &= ~BUTTON_USE;
        }
    } else {
        if (!command.motion.id && !(command.travel.id && command.travel.step.stance)) {
            RestoreStance();
        }
        if (!ScriptControlsUse() && command.useButton != BotButtonAction::Hold) {
            CheckUse();
        }
    }

    CheckValidWeapon();
    TraceLookAround();

    if (g_bot_debug_state->integer >= 2) {
        DebugResolvedCommand(command);
    }

    if (g_bot_debug_state->integer && level.inttime >= m_iLastPosDebugTime + 2000) {
        m_iLastPosDebugTime = level.inttime;

        const Vector& pos = controlledEnt->origin;
        gi.Printf(
            "BOT %s: pos=(%.0f, %.0f, %.0f) moving=%d crouched=%d engagement=%s\n",
            controlledEnt->client->pers.netname,
            pos.x,
            pos.y,
            pos.z,
            movement.IsMoving() ? 1 : 0,
            controlledEnt->maxs.z <= CROUCH_RUN_MAXS_Z ? 1 : 0,
            GetEngagementModeName(m_engagementMode)
        );
    }

    // Added in OPM
    //  Debug visualization of belief zones
    if (g_bot_debug_beliefs->integer) {
        DrawDebugBeliefs();
    }
}

void BotController::ApplyProfilePrimaryWeapon(bool force)
{
    const char *weaponPref =
        (m_profile.preferredWeapon.length() > 0 && Q_stricmp(m_profile.preferredWeapon.c_str(), "auto") != 0)
            ? m_profile.preferredWeapon.c_str()
            : "auto";

    if (!force && controlledEnt->client->pers.dm_primary[0]) {
        return;
    }

    controlledEnt->client->pers.dm_primary[0] = 0;

    Event *event = new Event(EV_Player_PrimaryDMWeapon);
    event->AddString(weaponPref);
    controlledEnt->ProcessEvent(event);

    if (!controlledEnt->client->pers.dm_primary[0] && Q_stricmp(weaponPref, "auto") != 0) {
        Event *fallback = new Event(EV_Player_PrimaryDMWeapon);
        fallback->AddString("auto");
        controlledEnt->ProcessEvent(fallback);
    }
}

void BotController::CheckUse(bool blockedByDoor)
{
    Vector  dir;
    Vector  start;
    Vector  end;
    trace_t trace;

    if (controlledEnt->GetLadder()) {
        return;
    }

    controlledEnt->angles.AngleVectorsLeft(&dir);

    start = controlledEnt->origin + Vector(0, 0, controlledEnt->viewheight);
    end   = controlledEnt->origin + Vector(0, 0, controlledEnt->viewheight) + dir * 64;

    trace = G_Trace(
        start, vec_zero, vec_zero, end, controlledEnt, MASK_USABLE | MASK_LADDER, false, "BotController::CheckUse"
    );

    if (!trace.ent || trace.ent->entity == world) {
        m_botCmd.buttons &= ~BUTTON_USE;
        return;
    }

    if (trace.ent->entity->IsSubclassOfDoor()) {
        Door *door = static_cast<Door *>(trace.ent->entity);
        if (door->isOpen() && !blockedByDoor) {
            // Don't use an open door
            m_botCmd.buttons &= ~BUTTON_USE;
            return;
        }
    } else if (!blockedByDoor && trace.ent->entity->isSubclassOf(FuncLadder)) {
        FuncLadder *ladder = static_cast<FuncLadder *>(trace.ent->entity);
        if (ladder->IsClaimedByOther(controlledEnt)) {
            movement.SetWaitingForLadder(ladder);
            m_botCmd.buttons &= ~BUTTON_USE;
            m_botCmd.forwardmove = 0;
            m_botCmd.rightmove   = 0;
            m_botCmd.upmove      = 0;
            return;
        }

        movement.SetWaitingForLadder(nullptr);
    } else {
        m_botCmd.buttons &= ~BUTTON_USE;
        return;
    }

    //
    // Toggle the use button
    //
    m_botCmd.buttons ^= BUTTON_USE;

#if 0
    Vector  forward;
    Vector  start, end;

    AngleVectors(controlledEnt->GetViewAngles(), forward, NULL, NULL);

    start = (controlledEnt->m_vViewPos - forward * 12.0f);
    end   = (controlledEnt->m_vViewPos + forward * 128.0f);

    trace = G_Trace(start, vec_zero, vec_zero, end, controlledEnt, MASK_LADDER, qfalse, "checkladder");
    if (trace.ent->entity && trace.ent->entity->isSubclassOf(FuncLadder)) {
        return;
    }

    m_botCmd.buttons ^= BUTTON_USE;
#endif
}

void BotController::CheckValidWeapon()
{
    Weapon *weapon = controlledEnt->GetActiveWeapon(WEAPON_MAIN);
    // During holstering there can be a frame with no active gun. Choosing
    // the highest-ranked gun here would overwrite the queued destination.
    if (controlledEnt->GetNewActiveWeapon()
        || (weapon && m_combat.pendingSwitch.to
            && m_combat.pendingSwitch.Active(BotCapture::WeaponVariant(weapon), level.inttime))) {
        return;
    }
    if (m_combat.issuedSwitch && weapon) {
        if (g_bot_debug_reaction->integer >= 2) {
            gi.Printf(
                "BOT %d switch equipped %u expected %u clip %d\n",
                controlledEnt->entnum,
                BotCapture::WeaponVariant(weapon),
                m_combat.issuedSwitch,
                weapon->ClipAmmo(FIRE_PRIMARY)
            );
        }
        m_combat.issuedSwitch = 0;
    }
    if (m_combat.fragUntil) {
        // Keep the launch guard alive even if focus is lost during charging.
        if (m_combat.fragPressed && level.inttime - m_combat.fragPressed <= 2000) {
            return;
        }
        auto&          request = m_combat.fragRequest;
        const uint32_t active  = weapon ? BotCapture::WeaponVariant(weapon) : 0;
        const bool     waiting = m_combat.fragIssued ? (!active || active == request.from || active == request.to)
                                                     : request.Active(active, level.inttime);
        if (waiting && level.inttime < m_combat.fragUntil && !IsScriptControlled() && HasFragContact()) {
            return;
        }
        Weapon *previous = nullptr;
        if ((!weapon || active == request.to) && !IsScriptControlled()) {
            if (weapon && weapon->GetState() != WEAPON_READY && level.inttime < request.started + 5500) {
                return;
            }
            const auto& inventory = controlledEnt->getInventory();
            for (int i = 1; i <= inventory.NumObjects(); ++i) {
                auto entity = G_GetEntity(inventory.ObjectAt(i));
                if (!entity || !entity->IsSubclassOfWeapon()) {
                    continue;
                }
                auto next = static_cast<Weapon *>(entity);
                if (uint32_t(BotCapture::WeaponVariant(next)) == request.from && next->HasAmmo(FIRE_PRIMARY)) {
                    previous = next;
                    break;
                }
            }
            if (previous) {
                m_combat.issuedSwitch = request.from;
                m_combat.lastWeaponSwitchTime = level.inttime;
                controlledEnt->useWeapon(previous, WEAPON_MAIN);
            } else {
                UseWeaponWithAmmo();
            }
        }
        const int delay   = BotLearn::FragArc::Recovery(m_combat.fragLaunched);
        m_combat.nextFrag = m_combat.nextHiddenFrag = level.inttime + delay;
        if (g_bot_debug_reaction->integer >= 2) {
            gi.Printf(
                "BOT %d frag recovery launched %d delay %d return %u\n",
                controlledEnt->entnum,
                int(m_combat.fragLaunched),
                delay,
                previous ? request.from : 0u
            );
        }
        request             = {};
        m_combat.fragIssued = m_combat.fragLaunched = false;
        m_combat.fragUntil = m_combat.fragPressed = 0;
        m_combat.fragTarget                       = nullptr;
        return;
    }
    if (!weapon) {
        // If holstered, use the best weapon available
        UseWeaponWithAmmo();
    } else if (!weapon->HasAmmo(FIRE_PRIMARY) && !controlledEnt->GetNewActiveWeapon()) {
        // In case the current weapon has no ammo, use the best available weapon
        UseWeaponWithAmmo();
    }
}

void BotController::SendCommand(const char *text)
{
    char        *buffer;
    char        *data;
    size_t       len;
    ConsoleEvent ev;

    len = strlen(text) + 1;

    buffer = (char *)gi.Malloc(len);
    data   = buffer;
    Q_strncpyz(data, text, len);

    const char *com_token = COM_Parse(&data);

    if (!com_token) {
        return;
    }

    controlledEnt->m_lastcommand = com_token;

    if (!Event::GetEvent(com_token)) {
        return;
    }

    ev = ConsoleEvent(com_token);

    if (!(ev.GetEventFlags(ev.eventnum) & EV_CONSOLE)) {
        gi.Free(buffer);
        return;
    }

    ev.SetConsoleEdict(controlledEnt->edict);

    while (1) {
        com_token = COM_Parse(&data);

        if (!com_token || !*com_token) {
            break;
        }

        ev.AddString(com_token);
    }

    gi.Free(buffer);

    try {
        controlledEnt->ProcessEvent(ev);
    } catch (ScriptException& exc) {
        gi.DPrintf("*** Bot Command Exception *** %s\n", exc.string.c_str());
    }
}

static void BotApplyModHeight(Player *player, const char *height)
{
    if (!player) {
        return;
    }

    Event event("modheight");
    event.AddString(height);
    player->ProcessEvent(event);
}

BotScriptCommandRecord *BotController::FindScriptCommand(int commandId)
{
    for (BotScriptCommandRecord& command : m_scriptCommands.history) {
        if (command.id == commandId) {
            return &command;
        }
    }

    return nullptr;
}

const BotScriptCommandRecord *BotController::FindScriptCommand(int commandId) const
{
    for (const BotScriptCommandRecord& command : m_scriptCommands.history) {
        if (command.id == commandId) {
            return &command;
        }
    }

    return nullptr;
}

void BotController::FinishActiveScriptCommand(BotScriptCommandStatus status)
{
    if (!m_scriptCommands.activeId) {
        return;
    }

    BotScriptCommandRecord *command = FindScriptCommand(m_scriptCommands.activeId);
    if (command) {
        command->status = status;
    }

    m_scriptCommands.activeId = 0;
    if (controlledEnt) {
        controlledEnt->NotifyBotMoveDone();
    }
}

int BotController::BeginScriptMoveCommand(void)
{
    FinishActiveScriptCommand(BotScriptCommandStatus::Superseded);

    const int commandId = m_scriptCommands.nextId;
    if (m_scriptCommands.nextId == std::numeric_limits<int>::max()) {
        m_scriptCommands.nextId = 1;
    } else {
        m_scriptCommands.nextId++;
    }

    BotScriptCommandRecord& command = m_scriptCommands.history[m_scriptCommands.historyNext];
    command.id                      = commandId;
    command.status                  = BotScriptCommandStatus::Running;
    m_scriptCommands.historyNext    = (m_scriptCommands.historyNext + 1) % BOT_SCRIPT_COMMAND_HISTORY_MAX;
    m_scriptCommands.activeId       = commandId;
    return commandId;
}

const char *BotController::ScriptCommandStatus(int commandId) const
{
    const BotScriptCommandRecord *command = FindScriptCommand(commandId);
    if (!command) {
        return nullptr;
    }

    switch (command->status) {
    case BotScriptCommandStatus::Running:
        return "running";
    case BotScriptCommandStatus::Reached:
        return "reached";
    case BotScriptCommandStatus::Failed:
        return "failed";
    case BotScriptCommandStatus::Cancelled:
        return "cancelled";
    case BotScriptCommandStatus::Superseded:
        return "superseded";
    case BotScriptCommandStatus::Unknown:
    default:
        return nullptr;
    }
}

void BotController::ScriptHoldPosition(bool enabled)
{
    if (enabled) {
        FinishActiveScriptCommand(BotScriptCommandStatus::Cancelled);
        m_scriptControl.moveType    = BotScriptMoveType::None;
        m_scriptControl.moveStarted = false;
    }

    m_scriptControl.holdPosition = enabled;
    // An explicit hold/release supersedes any pending move-then-hold order.
    m_scriptControl.holdAfterMove = false;
    m_scriptControl.holdDuration  = 0.0f;
    m_scriptControl.holdUntil     = 0;
    if (enabled) {
        movement.ClearMove();
        m_botCmd.forwardmove = 0;
        m_botCmd.rightmove   = 0;
        m_botCmd.upmove      = 0;
        m_botCmd.buttons &= ~BUTTON_RUN;
    }
}

int BotController::ScriptHoldPositionAt(const Vector& target, float duration, float radius)
{
    const int commandId = BeginScriptMoveCommand();

    // Phase 1: travel. The hold itself is armed here but only latches on arrival,
    // so holdPosition stays false or the move branch would never run.
    m_scriptControl.holdPosition  = false;
    m_scriptControl.holdAfterMove = true;
    m_scriptControl.holdDuration  = duration < 0.0f ? 0.0f : duration;
    m_scriptControl.holdUntil     = 0;
    // With a radius, several bots ordered to the same point spread out around it instead of
    // fighting over one spot and blocking each other short of the goal.
    m_scriptControl.moveRadius    = radius < 0.0f ? 0.0f : radius;
    m_scriptControl.moveType =
        m_scriptControl.moveRadius > 0.0f ? BotScriptMoveType::MoveNear : BotScriptMoveType::MoveTo;
    m_scriptControl.moveTarget    = target;
    m_scriptControl.moveStarted   = false;
    movement.ClearMove();
    return commandId;
}

void BotController::ScriptStop(void)
{
    StopSequence("script control");
    FinishActiveScriptCommand(BotScriptCommandStatus::Cancelled);
    m_scriptControl.moveType    = BotScriptMoveType::None;
    m_scriptControl.moveStarted = false;
    // Cancelling the move also cancels a hold that had not latched yet, so bot_stop
    // remains a complete abort of a move-then-hold order.
    m_scriptControl.holdAfterMove = false;
    m_scriptControl.holdDuration  = 0.0f;
    movement.ClearMove();
    m_botCmd.forwardmove = 0;
    m_botCmd.rightmove   = 0;
    m_botCmd.upmove      = 0;
}

void BotController::ScriptSetPosture(BotScriptPosture posture, bool enabled)
{
    if (!enabled) {
        if (m_scriptControl.posture == posture) {
            m_scriptControl.posture = BotScriptPosture::None;
            if (posture == BotScriptPosture::Crouch || posture == BotScriptPosture::Prone) {
                BotApplyModHeight(controlledEnt, "stand");
            }
        }
        return;
    }

    if (posture == BotScriptPosture::Prone && g_protocol >= protocol_e::PROTOCOL_MOHTA_MIN) {
        gi.DPrintf("bot_prone is not supported for this protocol\n");
        return;
    }

    m_scriptControl.posture = posture;

    switch (posture) {
    case BotScriptPosture::Stand:
        BotApplyModHeight(controlledEnt, "stand");
        break;
    case BotScriptPosture::Crouch:
        BotApplyModHeight(controlledEnt, "duck");
        break;
    case BotScriptPosture::Prone:
        BotApplyModHeight(controlledEnt, "prone");
        break;
    case BotScriptPosture::None:
    default:
        break;
    }
}

int BotController::ScriptMoveTo(const Vector& target)
{
    const int commandId = BeginScriptMoveCommand();

    m_scriptControl.holdPosition  = false;
    m_scriptControl.holdAfterMove = false;
    m_scriptControl.moveType      = BotScriptMoveType::MoveTo;
    m_scriptControl.moveTarget    = target;
    m_scriptControl.moveRadius    = 0.0f;
    m_scriptControl.moveStarted   = false;
    movement.ClearMove();
    return commandId;
}

int BotController::ScriptMoveNear(const Vector& target, float radius)
{
    const int commandId = BeginScriptMoveCommand();

    m_scriptControl.holdPosition  = false;
    m_scriptControl.holdAfterMove = false;
    m_scriptControl.moveType      = BotScriptMoveType::MoveNear;
    m_scriptControl.moveTarget    = target;
    m_scriptControl.moveRadius    = radius < 0.0f ? 0.0f : radius;
    m_scriptControl.moveStarted   = false;
    movement.ClearMove();
    return commandId;
}

void BotController::ScriptLookAt(const Vector& target)
{
    m_scriptControl.hasLookTarget = true;
    m_scriptControl.lookTarget    = target;
}

void BotController::ScriptClearLook(void)
{
    m_scriptControl.hasLookTarget = false;
    m_scriptControl.lookTarget    = vec_zero;
}

void BotController::ScriptWatchAt(const Vector& target)
{
    m_scriptControl.hasWatchTarget = true;
    m_scriptControl.watchTarget    = target;
}

void BotController::ScriptClearWatch(void)
{
    m_scriptControl.hasWatchTarget = false;
    m_scriptControl.watchTarget    = vec_zero;
}

void BotController::ScriptPrimaryFire(bool enabled)
{
    m_scriptControl.primaryFire = enabled;
}

void BotController::ScriptSecondaryFire(bool enabled)
{
    m_scriptControl.secondaryFire = enabled;
}

void BotController::ScriptUse(bool enabled)
{
    m_scriptControl.useButton = enabled;
    if (!enabled) {
        m_botCmd.buttons &= ~BUTTON_USE;
    }
}

void BotController::ScriptReload(void)
{
    m_scriptControl.reloadRequested = true;
}

void BotController::ScriptReleaseControl(void)
{
    StopSequence("script control");
    FinishActiveScriptCommand(BotScriptCommandStatus::Cancelled);

    if (m_scriptControl.posture == BotScriptPosture::Crouch || m_scriptControl.posture == BotScriptPosture::Prone) {
        BotApplyModHeight(controlledEnt, "stand");
    }

    m_scriptControl.reset();
    m_botCmd.buttons &= ~BUTTON_USE;
    movement.ClearMove();
    m_botCmd.forwardmove = 0;
    m_botCmd.rightmove   = 0;
    m_botCmd.upmove      = 0;
}

bool BotController::ScriptControlsUse(void) const
{
    return m_scriptControl.useButton;
}

/*
====================
AimAtAimNode

Make the bot face toward the current path
====================
*/
void BotController::AimAtAimNode(float offset)
{
    if (!movement.IsMoving()) {
        return;
    }

    if (controlledEnt->GetLadder()) {
        Vector vAngles = movement.GetCurrentPathDirection().toAngles();
        vAngles.x      = Q_clamp_float(vAngles.x, -80, 80);

        rotation.SetTargetAngles(vAngles);
        return;
    } else {
        Vector targetAngles;
        targetAngles   = movement.GetCurrentPathDirection().toAngles();
        targetAngles.x = 0;
        targetAngles.y = AngleMod(targetAngles.y + offset);
        rotation.SetTargetAngles(targetAngles);
    }
}

/*
====================
CheckReload

Make the bot reload if necessary
====================
*/
void BotController::CheckReload(void)
{
    Weapon *weap;

    if (level.inttime < m_iLastFireTime + 2000) {
        // Don't reload while attacking
        return;
    }

    weap = controlledEnt->GetActiveWeapon(WEAPON_MAIN);

    if (weap && weap->CheckReload(FIRE_PRIMARY)) {
        SendCommand("reload");
    }
}

/*
====================
NoticeEvent

Warn the bot of an event.
Returns true if the bot is investigating it.
====================
*/
bool BotController::NoticeEvent(
    Vector vPos, int iType, Entity *pEnt, float fDistanceSquared, float fRadiusSquared, bool bMayInvestigate
)
{
    Sentient *pSentOwner;
    float     fRangeFactor;

    if (m_patrolTake.playing && m_patrolTake.committed) {
        return false;
    }

    fRangeFactor = 1.0 - (fDistanceSquared / fRadiusSquared);
    if (fRangeFactor < 0) {
        fRangeFactor = 0;
    }

    //
    // Resolve the entity that caused the sound
    //
    if (pEnt->IsSubclassOfSentient()) {
        pSentOwner = static_cast<Sentient *>(pEnt);
    } else if (pEnt->IsSubclassOfVehicleTurretGun()) {
        VehicleTurretGun *pVTG = static_cast<VehicleTurretGun *>(pEnt);
        pSentOwner             = pVTG->GetSentientOwner();
    } else if (pEnt->IsSubclassOfItem()) {
        Item *pItem = static_cast<Item *>(pEnt);
        pSentOwner  = pItem->GetOwner();
    } else if (pEnt->IsSubclassOfProjectile()) {
        Projectile *pProj = static_cast<Projectile *>(pEnt);
        pSentOwner        = pProj->GetOwner();
    } else {
        pSentOwner = NULL;
    }

    if (pSentOwner) {
        if (pSentOwner == controlledEnt) {
            // Ignore self
            return false;
        }

        if ((pSentOwner->flags & FL_NOTARGET) || pSentOwner->getSolidType() == SOLID_NOT) {
            return false;
        }

        if (pSentOwner->IsSubclassOfPlayer()) {
            Player *p = static_cast<Player *>(pSentOwner);

            if (g_gametype->integer >= GT_TEAM && p->GetTeam() == controlledEnt->GetTeam()) {
                // A visible ally firing suggests a direction to cover, without revealing their target.
                if (iType == AI_EVENT_WEAPON_FIRE && fDistanceSquared < Square(1024)
                    && level.inttime >= m_team.nextAllyCue && !IsScriptControlled() && !m_sequence.IsActive()) {
                    m_team.nextAllyCue = level.inttime + 1500;
                    if (controlledEnt->CanSee(p, m_profile.spotPeripheralFov, 1024, false)) {
                        beliefMap.UpdateFromReport(p->origin + Vector(p->orientation[0]) * 640.f);
                    }
                }
                return false;
            }
        }
    }

    // Added in OPM
    //  Another shot from the place this bot is already checking. It confirms the
    //  area but must not move the target or restart the approach.
    if (IsInvestigatingNear(vPos, BOT_SOUND_SAME_DIST)) {
        beliefMap.UpdateFromEvent(m_curious.targetPos, iType, fRangeFactor);
        return true;
    }

    const float  distance  = sqrtf(fDistanceSquared);
    const Vector approxPos = ApproximateSoundPos(vPos, distance);

    //
    // Curiosity trigger — probability-gated
    //

    bool isRelevant   = true;
    bool isLoudThreat = false;

    switch (iType) {
    case AI_EVENT_MISC:
    case AI_EVENT_MISC_LOUD:
    case AI_EVENT_WEAPON_IMPACT:
        // Ignore bullet impacts - they indicate where the bullet hit, not where
        // the shooter is. React to WEAPON_FIRE instead which gives shooter position.
        isRelevant = false;
        break;
    case AI_EVENT_WEAPON_FIRE:
    case AI_EVENT_EXPLOSION:
    case AI_EVENT_GRENADE:
        isLoudThreat = true;
        break;
    case AI_EVENT_FOOTSTEP:
        isRelevant = distance <= BOT_SOUND_FOOTSTEP_DIST;
        break;
    default:
        break;
    }

    // Changed in OPM
    //  Nearby weapon fire, explosions and grenades bypass the probability gate.
    const bool isNoticed =
        isRelevant && ((isLoudThreat && distance <= BOT_SOUND_CLOSE_DIST) || fRangeFactor >= BotRandom());

    if (isNoticed && !m_enemy.visible && pSentOwner && pSentOwner == m_combat.fragContact
        && (iType == AI_EVENT_WEAPON_FIRE || iType == AI_EVENT_FOOTSTEP)
        && m_combat.fragMemory.Confidence(level.inttime) > 0
        && (approxPos - m_combat.fragPoint).lengthSquared() <= Square(384)) {
        m_combat.fragPoint        = approxPos;
        m_combat.fragMemory.heard = level.inttime;
        if (iType == AI_EVENT_FOOTSTEP) {
            m_combat.fragStationary = m_combat.fragMemory.covered = false;
        }
    }

    // Added in OPM
    //  A live sequence yields to a fight or steps heard close by, as a patrolling player would
    if (isNoticed && m_sequence.IsLive() && (isLoudThreat || iType == AI_EVENT_FOOTSTEP) && bMayInvestigate
        && distance <= BOT_SOUND_CLOSE_DIST) {
        StopSequence("heard something nearby");
    }

    if (isNoticed && bMayInvestigate && CanInvestigate(vPos, iType)) {
        m_reaction.clearLook();
        BeginInvestigation(vPos, approxPos, iType, fDistanceSquared, BOT_INVESTIGATE_TIME_MS);
        beliefMap.UpdateFromEvent(m_curious.targetPos, iType, fRangeFactor);
        return true;
    }

    // Added in OPM
    //  Looking around after an investigation: the next look goes toward a farther sound
    if (isNoticed && IsInvestigating() && m_curious.lookClip.IsActive()) {
        m_curious.lookClip.Steer((approxPos - controlledEnt->origin).toYaw());
    }

    // Changed in OPM
    //  The belief map accumulates every heard sound. Among those this bot does not
    //  investigate, only a fight may become its next patrol target. Without that,
    //  bots rarely meet once their spawn beliefs have faded.
    if (iType == AI_EVENT_WEAPON_FIRE || iType == AI_EVENT_EXPLOSION) {
        beliefMap.UpdateFromEvent(approxPos, iType, fRangeFactor);
    } else {
        beliefMap.UpdateFromEvent(
            approxPos,
            iType,
            fRangeFactor * BOT_SOUND_IDLE_BELIEF_SCALE,
            g_bot_belief_min_patrol->value * BOT_SOUND_IDLE_BELIEF_CAP
        );
    }

    if (isNoticed && distance <= g_bot_investigate_radius->value) {
        if (m_idle.lookClip.IsActive()) {
            // Looking around during a pause: the next look goes toward the sound
            m_idle.lookClip.Steer((approxPos - controlledEnt->origin).toYaw());
        } else {
            GlanceToward(approxPos);
        }
    }

    return false;
}

/*
====================
ClearEnemy

Clear the bot's enemy
====================
*/
void BotController::ClearEnemy(void)
{
    m_combat.attackTime        = 0;
    m_combat.attackStopAimTime = 0;
    m_combat.reaction          = {};
    m_combat.challenger.target = nullptr;
    m_combat.motion.Interrupt();
    m_combat.aim.Interrupt();
    m_enemy.visible            = false;
    m_enemy.lastAim            = vec_zero;
    m_combat.search = {};
    m_combat.motion.ResetPeeks();
    ResetPassiveSpotAwareness();
    m_enemy.enemy              = NULL;
    m_enemy.oldPos             = vec_zero;
    m_enemy.lastPos            = vec_zero;
}

Weapon *BotController::AdvanceWeaponSwitch(Weapon *current)
{
    using namespace BotLearn;
    constexpr int firearms = WEAPON_CLASS_PISTOL | WEAPON_CLASS_RIFLE | WEAPON_CLASS_SMG | WEAPON_CLASS_MG;
    const auto&   model    = Active();
    const int     now      = level.inttime;
    auto&         request  = m_combat.pendingSwitch;
    if (m_combat.fragUntil || !(current->GetWeaponClass() & firearms)
        || (model.equipment.empty() && model.buckets.empty()) || now < m_combat.lastWeaponSwitchTime + 1500) {
        request = {};
        return nullptr;
    }

    const uint32_t from = BotCapture::WeaponVariant(current);
    if (!request.Active(from, now)) {
        request = {};
        if (!from || now < m_combat.nextSwitchCheck) {
            return nullptr;
        }
        m_combat.nextSwitchCheck = now + 500;
    }

    const int   clip      = current->ClipAmmo(FIRE_PRIMARY);
    const float range     = (m_enemy.lastAim - controlledEnt->EyePosition()).length();
    const bool  hit       = m_reaction.damageTime >= 0 && now - m_reaction.damageTime <= 600;
    Weapon     *chosen    = nullptr;
    Weapon     *fallback  = nullptr;
    float       total     = 0;
    const auto& inventory = controlledEnt->getInventory();
    for (int i = 1; i <= inventory.NumObjects(); ++i) {
        auto entity = G_GetEntity(inventory.ObjectAt(i));
        if (!entity || entity == current || !entity->IsSubclassOfWeapon() || entity->IsSubclassOfInventoryItem()) {
            continue;
        }
        auto next = static_cast<Weapon *>(entity);
        if (!(next->GetWeaponClass() & firearms) || (next->GetWeaponClass() & WEAPON_CLASS_THROWABLE)
            || !next->HasAmmo(FIRE_PRIMARY)) {
            continue;
        }
        const uint32_t to = BotCapture::WeaponVariant(next);
        if (!to || to == from) {
            continue;
        }
        if (request.to) {
            if (to == request.to) {
                return next;
            }
            continue;
        }
        if (!fallback || next->GetRank() > fallback->GetRank()) {
            fallback = next;
        }
        float weight = model.SwitchWeight(from, to, range, clip, hit);
        total += weight;
        if (weight > 0 && BotRandom(total) < weight) {
            chosen = next;
        }
    }
    if (request.to || !fallback) {
        request = {};
        return nullptr;
    }
    const auto phase = hit                                             ? Phase::Evade
                     : m_iLastFireTime && now - m_iLastFireTime <= 600 ? Phase::Engage
                                                                       : Phase::Exposure;
    Key        key {uint32_t(current->GetWeaponClass()), from, phase};
    key.range    = AimContext(from, range).second;
    key.pressure = hit ? 2 : 1;
    // Keep the generic switch rate for legacy models with no equipment pairs.
    if (!chosen && model.equipment.empty()) {
        chosen = fallback;
    }
    if (!chosen || BotRandom() >= model.SwitchChance(key, total)) {
        return nullptr;
    }
    request = {from, uint32_t(BotCapture::WeaponVariant(chosen)), now};
    if (g_bot_debug_reaction->integer >= 2) {
        gi.Printf(
            "BOT %d switch request %u -> %u clip %d pressure %d phase %d\n",
            controlledEnt->entnum,
            from,
            request.to,
            clip,
            int(key.pressure),
            int(phase)
        );
    }
    return chosen;
}

Weapon *BotController::FindWeaponWithAmmo()
{
    Weapon     *best      = nullptr;
    const auto& inventory = controlledEnt->getInventory();
    for (int i = 1; i <= inventory.NumObjects(); ++i) {
        auto entity = G_GetEntity(inventory.ObjectAt(i));
        if (!entity || !entity->IsSubclassOfWeapon() || entity->IsSubclassOfInventoryItem()) {
            continue;
        }
        auto next = static_cast<Weapon *>(entity);
        if (!(next->GetWeaponClass() & WEAPON_CLASS_THROWABLE) && next->HasAmmo(FIRE_PRIMARY)
            && (!best || next->GetRank() >= best->GetRank())) {
            best = next;
        }
    }
    return best;
}

Weapon *BotController::FindMeleeWeapon()
{
    Weapon               *next;
    int                   n;
    int                   j;
    int                   bestrank;
    Weapon               *bestweapon;
    const Container<int>& inventory = controlledEnt->getInventory();

    n = inventory.NumObjects();

    // Search until we find the best weapon with ammo
    bestweapon = NULL;
    bestrank   = -999999;

    for (j = 1; j <= n; j++) {
        next = (Weapon *)G_GetEntity(inventory.ObjectAt(j));

        assert(next);
        if (!next->IsSubclassOfWeapon() || next->IsSubclassOfInventoryItem()) {
            continue;
        }

        if (next->GetRank() < bestrank) {
            continue;
        }

        if (next->GetFireType(FIRE_SECONDARY) != FT_MELEE) {
            continue;
        }

        bestweapon = (Weapon *)next;
        bestrank   = bestweapon->GetRank();
    }

    return bestweapon;
}

void BotController::UseWeaponWithAmmo()
{
    Weapon *bestWeapon = FindWeaponWithAmmo();
    if (!bestWeapon) {
        //
        // If there is no weapon with ammo, fallback to a weapon that can melee
        //
        bestWeapon = FindMeleeWeapon();
    }

    if (!bestWeapon || bestWeapon == controlledEnt->GetActiveWeapon(WEAPON_MAIN)) {
        return;
    }

    controlledEnt->useWeapon(bestWeapon, WEAPON_MAIN);
}

void BotController::Spawned(void)
{
    botManager.getControllerManager().board.Leave(controlledEnt->entnum);
    m_team = {};
    m_team.lastReport = level.inttime;
    m_attention = {};
    m_pace      = {};
    m_travel = {};
    m_posture = {};
    m_patrol = {};
    m_debugWaypoint.reset();
    m_debugTravelTime = 0;
    StopSequence("the bot respawned");
    m_patrolTake.reset();
    m_clearSequencePath = false;
    FinishActiveScriptCommand(BotScriptCommandStatus::Cancelled);
    m_randomSeed = ((controlledEnt ? controlledEnt->entnum : 0) + 1) * 1103515245u ^ level.inttime;
    m_combat.reset();
    m_iLastFireTime  = 0;
    m_combat.aimSeed = uint32_t(m_randomSeed) ^ 0x7f4a7c15u;
    ClearEnemy();
    ClearOverwatchAnchor("spawned", false);
    m_curious.reset();
    m_botCmd.buttons = 0;
    m_grenade.reset();
    movement.ClearMove();
    movement.ClearBannedZones();
    m_overwatch.reset();
    m_idle.reset();
    m_reaction.reset();
    m_scriptControl.reset();
    m_engagementMode = BotEngagementMode::None;
    m_tacticalMode   = BotTacticalMode::None;
    m_hazardMode     = BotHazardMode::None;

    // Added in OPM
    //  Assign a personality profile at first spawn and keep it across deaths.
    //  Profile drives per-bot aim tuning, combat timing, and weapon preference.
    if (m_bFirstSpawn) {
        m_style   = BotLearn::Personality::Build(controlledEnt->client->pers.netname, g_bot_style_seed->integer);
        m_profile = botProfileManager.PickProfile(g_bot_profile_override->string, m_style.profile);
        if (g_bot_debug_reaction->integer) {
            gi.Printf(
                "BOT %d style initiative %.3f caution %.3f concentration %.3f\n",
                controlledEnt->entnum,
                m_style.initiative,
                m_style.caution,
                m_style.concentration
            );
        }
        rotation.SetAimParameters(
            m_profile.turnSpeed, m_profile.aimNoise, m_profile.aimOvershoot, m_profile.aimSettleSpeed
        );
        m_bFirstSpawn = false;

        if (g_bot_debug_state->integer) {
            gi.Printf("BOT %s: assigned profile '%s'\n", controlledEnt->client->pers.netname, m_profile.name.c_str());
        }
    }

    // Added in OPM
    //  Seed belief map with enemy spawn points so bots patrol toward
    //  likely spawn areas on round start.
    beliefMap.SeedFromSpawnPoints(controlledEnt);
}

void BotController::Think()
{
    usercmd_t  ucmd;
    usereyes_t eyeinfo;

    UpdateBotStates();
    GetUsercmd(&ucmd);
    GetEyeInfo(&eyeinfo);

    G_ClientThink(controlledEnt->edict, &ucmd, &eyeinfo);
}

void BotController::Killed(const Event& ev)
{
    botManager.getControllerManager().board.Leave(controlledEnt->entnum);
    m_team = {};
    m_team.lastReport = level.inttime;
    m_attention = {};
    m_pace      = {};
    m_posture = {};
    m_travel.Interrupt();
    m_combat.search = {};

    m_combat.motion.Interrupt();
    m_combat.aim.Interrupt();
    StopSequence("the bot died");
    EndInvestigation("killed", false);
    ClearOverwatchAnchor("killed", false);
    ScriptReleaseControl();

    // send the respawn buttons
    if (!(m_botCmd.buttons & BUTTON_ATTACKLEFT)) {
        m_botCmd.buttons |= BUTTON_ATTACKLEFT;
    } else {
        m_botCmd.buttons &= ~BUTTON_ATTACKLEFT;
    }

    m_botEyes.ofs[0]    = 0;
    m_botEyes.ofs[1]    = 0;
    m_botEyes.ofs[2]    = 0;
    m_botEyes.angles[0] = 0;
    m_botEyes.angles[1] = 0;

    Entity *attacker = ev.GetEntity(1);
    if (attacker && attacker != controlledEnt && attacker->IsSubclassOfSentient()) {
        const Vector here = controlledEnt->origin;
        beliefMap.match.Hurt({here.x, here.y, here.z}, level.inttime, true);
        if (g_bot_debug_reaction->integer >= 2) {
            gi.Printf("BOT %d death risk %.2f\n", controlledEnt->entnum, beliefMap.PatrolRisk(here, here));
        }
    }

    // Re-apply the current profile so the next respawn loadout is profile-driven.
    ApplyProfilePrimaryWeapon(true);

    const char *userinfo = controlledEnt->client->pers.userinfo;
    if (!Info_ValueForKey(userinfo, "dm_playermodel")[0] || !Info_ValueForKey(userinfo, "dm_playergermanmodel")[0]) {
        //
        // This is useful to change nationality in Spearhead and Breakthrough
        // this allows the AI to use more weapons
        //
        Info_SetValueForKey(controlledEnt->client->pers.userinfo, "dm_playermodel", G_GetRandomAlliedPlayerModel());
        Info_SetValueForKey(
            controlledEnt->client->pers.userinfo, "dm_playergermanmodel", G_GetRandomGermanPlayerModel()
        );

        G_ClientUserinfoChanged(controlledEnt->edict, controlledEnt->client->pers.userinfo);
    }
}

// Added in OPM
//  Remember the incoming direction for the next perception pass
void BotController::Damaged(const Event& ev)
{
    Entity *attacker = ev.GetEntity(1);

    if (!attacker || attacker == controlledEnt) {
        return;
    }

    // Check if attacker is a valid enemy
    Sentient *sentAttacker = NULL;
    if (attacker->IsSubclassOfSentient()) {
        sentAttacker = static_cast<Sentient *>(attacker);

        if (!IsValidEnemy(sentAttacker)) {
            return;
        }
    }


    if (m_sequence.IsActive()) {
        if (!m_sequence.IsLive()) {
            return;
        }
        if (m_patrolTake.playing && m_patrolTake.committed) {
            return;
        }
        StopSequence("damaged");
    }

    // Fatal damage has already been handled by Killed.
    if (controlledEnt->health <= 0) {
        return;
    }
    m_attention.Stimulus(level.inttime, .25f);
    if (sentAttacker) {
        const Vector here = controlledEnt->origin;
        beliefMap.match.Hurt({here.x, here.y, here.z}, level.inttime, false);
        if (sentAttacker == m_reaction.damageSource && level.inttime - m_reaction.damageTime < 750) {
            return;
        }
        // Incoming damage conveys direction, not the shooter's location or range.
        Vector direction = ev.GetVector(5);
        if (!direction.lengthSquared() || controlledEnt->IsDead() || m_reaction.damageAt > level.inttime) {
            return;
        }
        VectorNormalize(direction);
        m_reaction.damagePos    = controlledEnt->EyePosition() - direction * 512.f;
        m_reaction.damageSource = sentAttacker;
        m_reaction.damageTime   = level.inttime;
        m_reaction.damageReaction.Begin(
            level.inttime, CombatReactionDelay(!m_enemy.visible, m_enemy.visible && sentAttacker != m_enemy.enemy)
        );
        m_reaction.damageAt = m_reaction.damageReaction.turnAt;
    } else if (attacker->origin != vec_zero && !IsInvestigatingNear(attacker->origin, BOT_SOUND_SAME_DIST)) {
        // Non-sentient attacker (e.g., explosion, trap) - go curious toward the position.
        // The world and some brush entities have no origin, there is nowhere to go for those.
        EndInvestigation("damaged", false);
        BeginInvestigation(
            attacker->origin,
            attacker->origin,
            AI_EVENT_NONE,
            Vector::DistanceSquared(attacker->origin, controlledEnt->origin),
            BOT_INVESTIGATE_DAMAGE_MS
        );
    }
}

void BotController::GotKill(const Event& ev)
{
    //
    // Changed in OPM
    //  Don't fully exit combat state after a kill - just clear the current
    //  enemy so RefreshAttackState can find a new target. Keep m_combat.attackTime
    //  active so the bot stays in combat mode and continues scanning for enemies.
    //
    m_combat.search = {};
    m_enemy.enemy       = NULL;
    m_enemy.visible            = false;
    m_combat.challenger.target = nullptr;
    m_combat.motion.Interrupt();
    m_combat.aim.Interrupt();
    ResetPassiveSpotAwareness();
    EndInvestigation("got a kill", false);

    // Extend attack time briefly to allow scanning for new targets
    if (m_combat.attackTime) {
        m_combat.attackTime = level.inttime + 500 + (int)BotRandom(1000.0f);
    }

    if (g_bot_instamsg_chance->integer && level.inttime >= m_iNextTauntTime
        && BotRandomOneIn(g_bot_instamsg_chance->integer)) {
        //
        // Randomly play a taunt
        //
        Event event("dmmessage");

        event.AddInteger(0);

        if (g_protocol >= protocol_e::PROTOCOL_MOHTA_MIN) {
            event.AddString("*5" + str(1 + BotRandomInt(8)));
        } else {
            event.AddString("*4" + str(1 + BotRandomInt(9)));
        }

        controlledEnt->ProcessEvent(event);

        // Fixed in OPM
        //  The delay is in seconds
        m_iNextTauntTime = level.inttime + (int)(g_bot_instamsg_delay->value * 1000.0f);
    }
}

void BotController::EventStuffText(const str& text)
{
    SendCommand(text);
}

void BotController::setControlledEntity(Player *player)
{
    if (controlledEnt && controlledEnt != player) {
        botManager.GetTacticalMemory().ReleaseOccupant(controlledEnt->entnum);
    }

    controlledEnt = player;
    movement.SetControlledEntity(player);
    rotation.SetControlledEntity(player);
    m_randomSeed = ((player ? player->entnum : 0) + 1) * 1103515245u;

    // Added in OPM
    //  Initialize belief map from spawn point bounds. We use spawn points
    //  rather than world->absmin/absmax because the world entity bounds
    //  don't reflect the actual playable area.
    if (!beliefMap.IsInitialized()) {
        Vector mapMins(999999, 999999, 999999);
        Vector mapMaxs(-999999, -999999, -999999);
        int    totalSpawns = 0;

        DM_Team *teams[] = {dmManager.GetTeamAllies(), dmManager.GetTeamAxis()};
        for (int t = 0; t < 2; t++) {
            for (int i = 1; i <= teams[t]->m_spawnpoints.NumObjects(); i++) {
                PlayerStart *spawn = teams[t]->m_spawnpoints.ObjectAt(i);
                Vector       pos   = spawn->origin;

                if (pos.x < mapMins.x) {
                    mapMins.x = pos.x;
                }
                if (pos.y < mapMins.y) {
                    mapMins.y = pos.y;
                }
                if (pos.z < mapMins.z) {
                    mapMins.z = pos.z;
                }
                if (pos.x > mapMaxs.x) {
                    mapMaxs.x = pos.x;
                }
                if (pos.y > mapMaxs.y) {
                    mapMaxs.y = pos.y;
                }
                if (pos.z > mapMaxs.z) {
                    mapMaxs.z = pos.z;
                }
                totalSpawns++;
            }
        }

        if (totalSpawns > 0) {
            // Pad bounds so edge spawns aren't at grid boundary
            float padding = 512.0f;
            mapMins.x -= padding;
            mapMins.y -= padding;
            mapMaxs.x += padding;
            mapMaxs.y += padding;

            beliefMap.Init(mapMins, mapMaxs, 512.0f);
        }
    }

    delegateHandle_gotKill =
        player->delegate_gotKill.Add(std::bind(&BotController::GotKill, this, std::placeholders::_1));
    delegateHandle_killed = player->delegate_killed.Add(std::bind(&BotController::Killed, this, std::placeholders::_1));
    delegateHandle_damage =
        player->delegate_damage.Add(std::bind(&BotController::Damaged, this, std::placeholders::_1));
    delegateHandle_stufftext =
        player->delegate_stufftext.Add(std::bind(&BotController::EventStuffText, this, std::placeholders::_1));
    delegateHandle_spawned = player->delegate_spawned.Add(std::bind(&BotController::Spawned, this));
}

Player *BotController::getControlledEntity() const
{
    return controlledEnt;
}

BotController *BotControllerManager::createController(Player *player)
{
    BotController *controller = new BotController();
    controller->setControlledEntity(player);

    controllers.AddObject(controller);

    return controller;
}

void BotControllerManager::removeController(BotController *controller)
{
    controllers.RemoveObject(controller);
    delete controller;
}

BotController *BotControllerManager::findController(Entity *ent)
{
    int i;

    for (i = 1; i <= controllers.NumObjects(); i++) {
        BotController *controller = controllers.ObjectAt(i);
        if (controller->getControlledEntity() == ent) {
            return controller;
        }
    }

    return nullptr;
}

const Container<BotController *>& BotControllerManager::getControllers() const
{
    return controllers;
}

BotControllerManager::~BotControllerManager()
{
    Cleanup();
}

void BotControllerManager::Init()
{
    BotController::Init();
}

void BotControllerManager::Cleanup()
{
    board = {};
    objectives = {};
    int i;

    BotController::Init();

    for (i = 1; i <= controllers.NumObjects(); i++) {
        BotController *controller = controllers.ObjectAt(i);
        delete controller;
    }

    controllers.FreeObjectList();
}

void BotControllerManager::ForgetOpponent(int slot, Player *changedTeam)
{
    board.Leave(slot);
    for (int i = 1; i <= controllers.NumObjects(); ++i) {
        auto *controller = controllers.ObjectAt(i);
        controller->GetBeliefMap().match.Forget(slot, changedTeam && controller->getControlledEntity() == changedTeam);
    }
}

void BotControllerManager::EndMatch()
{
    board = {};
    objectives = {};
    if (g_bot_debug_reaction->integer >= 2) {
        gi.Printf("BOT clearing match memory for %d controllers\n", controllers.NumObjects());
    }
    for (int i = 1; i <= controllers.NumObjects(); ++i) {
        controllers.ObjectAt(i)->GetBeliefMap().match.EndMatch();
    }
}

void BotControllerManager::ThinkControllers()
{
    int i;

    // Delete controllers that don't have associated player entity
    // This cannot happen unless some mods remove them
    for (i = controllers.NumObjects(); i > 0; i--) {
        BotController *controller = controllers.ObjectAt(i);
        if (!controller->getControlledEntity()) {
            gi.DPrintf(
                "Bot %d has no associated player entity. This shouldn't happen unless the entity has been removed by a "
                "script. The controller will be removed, please fix.\n",
                i
            );

            // Remove the controller, it will be recreated later to match `sv_numbots`
            delete controller;
            controllers.RemoveObjectAt(i);
        }
    }

    for (i = 1; i <= controllers.NumObjects(); i++) {
        BotController *controller = controllers.ObjectAt(i);
        controller->Think();
    }
}
