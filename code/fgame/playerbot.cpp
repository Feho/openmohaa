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

#include "playerbot_spatial.h"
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
#include "weaputils.h"
#include "g_bot.h"
#include "gamecvars.h"
#include <float.h>
#include <algorithm>

// We assume that we have limited access to the server-side
// and that most logic come from the playerstate_s structure

CLASS_DECLARATION(Listener, BotController, NULL) {
    {NULL, NULL}
};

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
        controlledEnt->delegate_damage.Remove(delegateHandle_damage);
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
            if (m_aftermath.playing) {
                RefreshTeam();
            }
        }
        CheckSequenceInterruption();
        return BotMoveClearReason::None;
    }

    BotMoveClearReason moveClearReason = RefreshAttackState();
    RefreshFragMemory();
    BotSetMoveClearReason(moveClearReason, RefreshCuriousState());
    RefreshGrenadeState();
    RefreshTeam();
    RefreshAftermath();
    if (m_team.goal.task == BotTeam::Task::None && !m_aftermath.pendingAt && !m_sequence.IsActive()) {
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
        // Surveyed posts can be directly above or below the bot.
        snapshot.anchorDistSq = (controlledEnt->origin - m_overwatch.standPos).lengthSquared();

        if (m_enemy.lastPos != vec_zero) {
            Vector enemyOffset         = m_enemy.lastPos - m_overwatch.standPos;
            enemyOffset.z              = 0;
            snapshot.enemyAnchorDistSq = enemyOffset.lengthSquared();
        }
    }

    return snapshot;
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

// Added in OPM
//  Recorded sequences

bool BotController::IsPlayingSequence(void) const
{
    return m_sequence.IsActive();
}

bool BotController::PlaySequence(
    std::shared_ptr<const BotSequence> sequence,
    bool                               live,
    const BotSequenceCaller&           caller,
    str&                               error,
    size_t                             startIndex,
    bool                               flow,
    bool                               keepPatrolTake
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

    if (!keepPatrolTake) {
        AbandonPatrolTakeResume("replaced by another sequence");
    }
    EndSequence(BotSequenceResult::Aborted, "replaced by another sequence", true);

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
    m_sequence.Start(std::move(sequence), live, caller, controlledEnt, startIndex, flow);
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
        } else if (m_aftermath.playing && m_team.goal.task != BotTeam::Task::None) {
            EndSequence(BotSequenceResult::Aborted, "team objective", true);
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

    if (m_aftermath.playing) {
        EndAftermath(result, reason, interrupted);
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
    m_botCmd.buttons &= ~(BUTTON_LEAN_LEFT | BUTTON_LEAN_RIGHT | BUTTON_USE | BUTTON_ATTACKLEFT | BUTTON_ATTACKRIGHT);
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

// Whether playing this take from there would run into a teammate that plays another one
bool BotController::MeetsAllyTake(const BotSequence& take, const BotPatrol::EntryPoint& entry) const
{
    if (g_gametype->integer < GT_TEAM) {
        return false;
    }

    const float delay = (Vector(entry.x, entry.y, entry.z) - controlledEnt->origin).length() * 1000.0f / BotPatrol::MEET_APPROACH;
    const BotPatrol::TrackPositions track       = BotPatrol::TrackFrom(take.samples, entry.time);
    const Container<BotController *>& controllers = botManager.getControllerManager().getControllers();

    for (int i = 1; i <= controllers.NumObjects(); i++) {
        const BotController *other = controllers.ObjectAt(i);
        if (other == this || !other->controlledEnt || other->controlledEnt->GetTeam() != controlledEnt->GetTeam()
            || !other->m_sequence.IsActive()) {
            continue;
        }
        if (BotPatrol::TracksMeet(
                track,
                delay,
                BotPatrol::TrackFrom(other->m_sequence.GetSequence()->samples, other->m_sequence.GetCursor())
            )) {
            return true;
        }
    }
    return false;
}

bool BotController::TryStartPatrolTake(bool chained)
{
    static constexpr int BOT_PATROL_TAKE_PATH_TESTS = 3;
    // Farther than this, the walk between two takes would show more than the takes
    static constexpr float BOT_PATROL_TAKE_CHAIN_DISTANCE = 384.0f;

    BotPatrolTakes& takes    = botManager.GetPatrolTakes();
    const Vector&   origin   = controlledEnt->origin;
    const Vector&   velocity = controlledEnt->velocity;

    BotPatrol::EntryPose pose;
    pose.x        = origin.x;
    pose.y        = origin.y;
    pose.z        = origin.z;
    pose.moveYaw  = BotPatrol::YawOf(velocity.x, velocity.y);
    pose.viewYaw  = controlledEnt->GetViewAngles()[YAW];
    pose.speed    = velocity.lengthXY();
    pose.crouched = controlledEnt->maxs.z <= CROUCH_RUN_MAXS_Z;

    float maxDist = g_bot_patrol_take_distance->value;
    if (chained) {
        maxDist = Q_min(maxDist, BOT_PATROL_TAKE_CHAIN_DISTANCE);
    }

    for (const BotPatrolTakeChoice& choice : takes.FindChoices(
             pose,
             PatrolTeam(controlledEnt),
             maxDist,
             m_patrolTake.recent,
             !chained,
             BOT_PATROL_TAKE_PATH_TESTS,
             [this]() { return BotRandom(); }
         )) {
        std::shared_ptr<const BotSequence> take = takes.GetTake(choice.index);
        if (MeetsAllyTake(*take, choice.entry)) {
            continue;
        }
        // An entry close by may still be a long way around, on the other side of a wall or on another floor
        if (!movement.CanMoveTo(take->samples[choice.entry.sample].origin, chained ? maxDist * 1.25f : 0)) {
            continue;
        }

        str error;
        if (!PlaySequence(take, true, BotSequenceCaller::Quiet(), error, choice.entry.sample, true)) {
            return false;
        }

        if (chained && g_bot_debug_state->integer) {
            const float dx = choice.entry.x - pose.x;
            const float dy = choice.entry.y - pose.y;
            gi.Printf(
                "BOT %s: Chains '%s' at %.1f s, %.0f units away, turn %.0f\n",
                controlledEnt->client->pers.netname,
                take->name.c_str(),
                choice.entry.time / 1000.0f,
                hypotf(dx, dy),
                BotPatrol::YawBetween(pose.moveYaw, choice.entry.moveYaw)
            );
        }

        m_patrolTake.committed = BotRandomOneIn(2);
        takes.Claim(choice, controlledEnt->entnum, chained);
        m_patrolTake.playing = true;
        m_patrolTake.take    = std::move(take);
        std::rotate(m_patrolTake.recent.begin(), m_patrolTake.recent.end() - 1, m_patrolTake.recent.end());
        m_patrolTake.recent.front() = takes.GetSource(choice.index);
        return true;
    }

    return false;
}

// Added in OPM
//  Go from a completed patrol take straight into another one, unless something else needs the bot
bool BotController::TryChainPatrolTake()
{
    // Starting a take forgets an enemy that is about to be noticed
    if (g_bot_patrol_take_chance->value <= 0 || BotRandom() >= g_bot_patrol_take_chain->value || !CanChoosePatrol()
        || m_combat.spotAwarenessEnemy) {
        return false;
    }

    // Team tasks are not followed during a take, so look for one before starting another
    RefreshTeam();
    return m_team.goal.task == BotTeam::Task::None && m_team.support.ally < 0 && TryStartPatrolTake(true);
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
    if (!PlaySequence(take, true, BotSequenceCaller::Quiet(), error, *nearest, true)) {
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

    const char       *reason = "";
    BotSequenceResult result = m_sequence.Advance(controlledEnt, movement.IsMoving(), intent.sequence, reason);

    if (result == BotSequenceResult::Completed && m_patrolTake.playing) {
        EndSequence(result, reason);
        if (TryChainPatrolTake()) {
            // Fill this frame too, so that the bot does not pause between the takes
            result = m_sequence.Advance(controlledEnt, movement.IsMoving(), intent.sequence, reason);
        }
    } else if (result == BotSequenceResult::Completed && m_aftermath.playing) {
        EndSequence(result, reason);
        if (ContinueAfterAftermath()) {
            result = m_sequence.Advance(controlledEnt, movement.IsMoving(), intent.sequence, reason);
        }
    }

    if (result != BotSequenceResult::Running) {
        EndSequence(result, reason);
        m_clearSequencePath = false;
        intent.reset();
        intent.moveClearReason = BotMoveClearReason::Sequence;
        return intent;
    }

    intent.mode        = BotTacticalMode::Sequence;
    intent.reload      = AdvanceAftermathReload();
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

    const BotPriority priority {
        combat.mode, hazard.mode, tactical.lockPosition, tactical.sequence.direct, tactical.moveType
    };
    const auto applyMove = [&](const auto& intent)
    {
        resolved.moveType     = intent.moveType;
        resolved.stuckPolicy  = intent.stuckPolicy;
        resolved.moveTarget   = intent.moveTarget;
        resolved.preferredDir = intent.preferredDir;
        resolved.radius       = intent.radius;
    };
    if (hazard.mode != BotHazardMode::None) {
        applyMove(hazard);
        BotSetMoveClearReason(resolved.moveClearReason, hazard.moveClearReason);
    }

    if (tactical.mode != BotTacticalMode::None) {
        if (tactical.useObjective && priority.CanUseObjective()) {
            resolved.useButton = BotButtonAction::Hold;
        }
        resolved.tacticalMode        = tactical.mode;
        resolved.reload              = tactical.reload;
        resolved.run                 = tactical.run && resolved.run;
        resolved.updatedLastFireTime = tactical.updatedLastFireTime;
        resolved.attackLeft          = tactical.attackLeft;
        resolved.attackRight         = tactical.attackRight;

        if (tactical.sequence.direct) {
            resolved.sequence = tactical.sequence;
            if (hazard.mode != BotHazardMode::None || combat.mode != BotEngagementMode::None) {
                resolved.sequence.equip   = nullptr;
                resolved.sequence.grenade = BotThrow::None;
            } else {
                if (tactical.sequence.use) {
                    resolved.useButton = BotButtonAction::Hold;
                }
                if (tactical.sequence.grenade == BotThrow::Primary) {
                    resolved.attackLeft = BotButtonAction::Hold;
                } else if (tactical.sequence.grenade == BotThrow::Secondary) {
                    resolved.attackRight = BotButtonAction::Hold;
                }
            }
            resolved.rightmove = tactical.sequence.rightmove;
            resolved.upmove    = tactical.sequence.upmove;
            resolved.leanDir   = tactical.sequence.lean;
        }

        if (resolved.moveType == BotMoveRequestType::None && tactical.moveType != BotMoveRequestType::None) {
            applyMove(tactical);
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
        if (priority.CanSwitch()) {
            resolved.switchTo = combat.switchTo;
        }
        if ((combat.motion.id || combat.motion.equipment != BotLearn::Action::None) && priority.CanApplyMotion()) {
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

        if (priority.CanMoveInCombat(combat.moveType)) {
            applyMove(combat);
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

    // Drop a pending sound glance before it can override the path or interrupt a travel gesture.
    // Damage reactions stop movement and retain their own aim.
    if (m_reaction.lookUntil > level.inttime && m_reaction.moveClearReason == BotMoveClearReason::None
        && !BotCanGlanceAtSound(movement.IsMoving(), resolved.moveType != BotMoveRequestType::None)) {
        m_reaction.clearLook();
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
        // Between travel gestures, keep the learned lean without turning the view for a sidestep.
        if (AdvancePosture(TravelPhase(investigating), true)) {
            resolved.leanDir = m_posture.Lean();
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
        if (!m_aftermath.playing) {
            m_aftermath.reset(); // Waiting for one holds reloads back
        }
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
    const auto   hit   = BotSpatial::Trace(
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

// The enemy just died. With an automatic weapon the bot only notices it after a few more rounds.
void BotController::BeginFireThrough(int refocusDelay)
{
    static constexpr int BOT_FIRE_THROUGH_RECENT_MS = 150;

    Weapon *weapon = controlledEnt->GetActiveWeapon(WEAPON_MAIN);
    if (!weapon || weapon->IsSemiAuto() || !(weapon->GetWeaponClass() & (WEAPON_CLASS_SMG | WEAPON_CLASS_MG))
        || !m_iLastFireTime || level.inttime - m_iLastFireTime > BOT_FIRE_THROUGH_RECENT_MS) {
        return;
    }

    const int duration         = BotLearn::FireThroughTime(refocusDelay, BotRandom());
    m_combat.fireThroughUntil  = level.inttime + duration;
    m_combat.fireThroughAngles = m_botEyes.angles;
    m_combat.fireThroughWeapon = weapon;
    // Keep looking where the enemy fell meanwhile
    m_combat.attackStopAimTime = Q_max(m_combat.attackStopAimTime, m_combat.fireThroughUntil);

    if (g_bot_debug_reaction->integer) {
        gi.Printf(
            "BOT %d keeps firing for %d ms at a dead enemy, clip %d\n",
            controlledEnt->entnum,
            duration,
            weapon->ClipAmmo(FIRE_PRIMARY)
        );
    }
}

bool BotController::IsFiringThrough(const BotResolvedCommand& command, Weapon *weapon) const
{
    static constexpr float BOT_FIRE_THROUGH_MAX_TURN = 15.0f;

    if (level.inttime >= m_combat.fireThroughUntil || !weapon || weapon != m_combat.fireThroughWeapon
        || controlledEnt->GetNewActiveWeapon() || !weapon->HasAmmoInClip(FIRE_PRIMARY) || command.reload
        || command.switchTo || command.sequence.direct || command.hazardMode != BotHazardMode::None) {
        return false;
    }

    // Anything that turns the view away also ends the burst
    const Vector& from = m_combat.fireThroughAngles;
    return fabs(AngleSubtract(m_botEyes.angles[YAW], from[YAW])) <= BOT_FIRE_THROUGH_MAX_TURN
        && fabs(AngleSubtract(m_botEyes.angles[PITCH], from[PITCH])) <= BOT_FIRE_THROUGH_MAX_TURN
        && !FriendlyInLineOfFire();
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
        // Added in OPM
        //  A patrol has nothing to gain from a zone it can't go to: forget it, or the bot
        //  would stand still until the belief fades
        if (!movement.MoveNear(command.moveTarget, command.radius, command.stuckPolicy)
            && command.tacticalMode == BotTacticalMode::Idle) {
            beliefMap.ClearZone(command.moveTarget);
        }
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
        AimAtAimNode();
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
    if (command.sequence.direct && (command.sequence.equip || command.sequence.grenade != BotThrow::None)) {
        auto       grenade   = command.sequence.equip;
        const bool available = grenade && !controlledEnt->GetNewActiveWeapon() && !controlledEnt->GetLadder()
                            && !IsScriptControlled() && !m_combat.fragUntil;
        if (available) {
            // Let the throw animation finish before restoring the previous weapon.
            m_sequenceGrenadeUntil = level.inttime + 1000;
            if (weapon != grenade) {
                m_beforeSequenceGrenade = weapon;
                controlledEnt->useWeapon(grenade, WEAPON_MAIN);
            }
        }
        // Never pass a recorded attack to a gun, even during a weapon transition.
        blocked |= !available || weapon != grenade;
    }
    if (IsFiringThrough(command, weapon)) {
        if (g_bot_debug_reaction->integer >= 2) {
            gi.Printf(
                "BOT %d firing through, %d ms left, clip %d\n",
                controlledEnt->entnum,
                m_combat.fireThroughUntil - level.inttime,
                weapon->ClipAmmo(FIRE_PRIMARY)
            );
        }
        ApplyButtonAction(BUTTON_ATTACKLEFT, BotButtonAction::Hold);
    } else {
        ApplyButtonAction(
            BUTTON_ATTACKLEFT, blocked && !m_scriptControl.primaryFire ? BotButtonAction::Clear : command.attackLeft
        );
    }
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

    if (g_bot_manualmove->integer || IsScriptControlled()
        || (m_sequence.IsActive() && !m_aftermath.playing) || controlledEnt->IsDead()
        || controlledEnt->IsSpectator() || controlledEnt->GetTeam() == TEAM_NONE
        || controlledEnt->GetTeam() == TEAM_SPECTATOR) {
        botManager.getControllerManager().LeaveTeam(controlledEnt->entnum);
        m_team = {};
        m_team.lastReport = level.inttime;
        m_attention = {};
        m_pace      = {};
    }
    if (g_bot_manualmove->integer) {
        m_combat.cover = {};
        m_combat.search = {};
        m_combat.repeek = {};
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
    beliefMap.TrackSpawnPoints(controlledEnt);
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
    m_history.Record(
        level.inttime,
        BotHistory::Decision {
            command.engagementMode,
            command.tacticalMode,
            command.hazardMode,
            command.moveClearReason,
            command.moveType,
            command.aimType,
            IsScriptControlled(),
            command.visibleEnemy
        }
    );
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
    if (m_combat.cover.plan.Exposing() && command.leanDir) {
        ApplyCoverLean();
    }

    if (command.sequence.direct) {
        // The command already holds the exact keys and view of the sequence
        if (command.useButton != BotButtonAction::Hold) {
            if (command.sequence.openDoor) {
                CheckUse(true);
            } else {
                m_botCmd.buttons &= ~BUTTON_USE;
            }
        }
    } else {
        if (!command.motion.id && !(command.travel.id && command.travel.step.stance)) {
            RestoreStance();
        }
        if (!ScriptControlsUse() && command.useButton != BotButtonAction::Hold) {
            CheckUse(movement.ShouldUseOpenDoor());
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

    trace = BotSpatial::Trace(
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

    trace = BotSpatial::Trace(start, vec_zero, vec_zero, end, controlledEnt, MASK_LADDER, qfalse, "checkladder");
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
    if (m_beforeSequenceGrenade) {
        Weapon *previous = m_beforeSequenceGrenade;
        if (IsScriptControlled() || previous->GetOwner() != controlledEnt || !weapon
            || !(weapon->GetWeaponClass() & WEAPON_CLASS_GRENADE)) {
            m_beforeSequenceGrenade = nullptr;
        } else if ((m_sequence.IsActive() && level.inttime < m_sequenceGrenadeUntil)
                   || (weapon->GetState() != WEAPON_READY && level.inttime < m_sequenceGrenadeUntil + 1500)) {
            return;
        } else {
            m_beforeSequenceGrenade = nullptr;
            if (previous->HasAmmo(FIRE_PRIMARY)) {
                controlledEnt->useWeapon(previous, WEAPON_MAIN);
                return;
            }
        }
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

/*
====================
AimAtAimNode

Make the bot face toward the current path
====================
*/
void BotController::AimAtAimNode()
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
        targetAngles   = movement.GetViewDirection().toAngles();
        targetAngles.x = 0;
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

    if (m_aftermath.pendingAt || (level.inttime < m_iLastFireTime + 2000 && !m_aftermath.playing)) {
        // Don't reload while attacking. An aftermath has its own rule.
        return;
    }

    weap = controlledEnt->GetActiveWeapon(WEAPON_MAIN);

    if (weap && weap->CheckReload(FIRE_PRIMARY)) {
        SendCommand("reload");
    }
}

/*
====================
ClearEnemy

Clear the bot's enemy
====================
*/
void BotController::ClearEnemy(void)
{
    if (controlledEnt) {
        botManager.getControllerManager().roles.Leave(controlledEnt->entnum);
    }
    m_combat.cover = {};
    m_combat.attackTime        = 0;
    m_combat.attackStopAimTime = 0;
    m_combat.reaction          = {};
    m_combat.challenger.target = nullptr;
    m_combat.motion.Interrupt();
    m_combat.aim.Interrupt();
    m_enemy.visible            = false;
    m_enemy.lastAim            = vec_zero;
    m_combat.search = {};
    m_combat.repeek = {};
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
    botManager.getControllerManager().LeaveTeam(controlledEnt->entnum);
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
    m_aftermath.reset();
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
    botManager.getControllerManager().LeaveTeam(controlledEnt->entnum);
    m_team = {};
    m_team.lastReport = level.inttime;
    m_attention = {};
    m_pace      = {};
    m_posture = {};
    m_travel.Interrupt();
    m_combat.cover = {};
    m_combat.search = {};
    m_combat.repeek = {};

    m_combat.motion.Interrupt();
    m_combat.aim.Interrupt();
    StopSequence("the bot died");
    m_aftermath.reset();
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
        if (IsValidEnemy(static_cast<Sentient *>(attacker))) {
            beliefMap.RecordDamage(here, ev, true);
        } else {
            beliefMap.match.Hurt({here.x, here.y, here.z}, level.inttime, true);
        }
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

void BotController::GotKill(const Event& ev)
{
    botManager.getControllerManager().roles.Leave(controlledEnt->entnum);
    //
    // Changed in OPM
    //  Don't fully exit combat state after a kill - just clear the current
    //  enemy so RefreshAttackState can find a new target. Keep m_combat.attackTime
    //  active so the bot stays in combat mode and continues scanning for enemies.
    //
    m_combat.search = {};
    m_combat.repeek = {};
    if (m_enemy.enemy && ev.NumArgs() && ev.GetEntity(1) == m_enemy.enemy) {
        const int delay = BotLearn::RefocusDelay(m_profile.reactionMinDelay, m_style.concentration, BotRandom());

        m_combat.refocusAt = level.inttime + delay;
        BeginFireThrough(delay);
    }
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
        Entity *victim = ev.NumArgs() ? ev.GetEntity(1) : NULL;
        // Breaking an object also comes here
        if (victim && victim != controlledEnt && victim->IsSubclassOfPlayer()
            && (g_gametype->integer < GT_TEAM
                || static_cast<Player *>(victim)->GetTeam() != controlledEnt->GetTeam())) {
            FightEnded(true);
        }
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
    if (controlledEnt != player) {
        m_history = {};
    }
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
    roles = {};
    nextWoundCue = {};
    objectives = {};
    assignments = {};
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
    LeaveTeam(slot);
    for (int i = 1; i <= controllers.NumObjects(); ++i) {
        auto *controller = controllers.ObjectAt(i);
        controller->GetBeliefMap().match.Forget(slot, changedTeam && controller->getControlledEntity() == changedTeam);
    }
}

void BotControllerManager::EndMatch()
{
    board = {};
    roles = {};
    nextWoundCue = {};
    objectives = {};
    assignments = {};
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
