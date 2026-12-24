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

#include "playerbot_spatial.h"
#include "playerbot_combat_model.h"
#include "playerbot_learning.h"
#include "playerbot_observation.h"
#include "g_local.h"
#include "actor.h"
#include "playerbot.h"
#include "vehicleturret.h"
#include "weaputils.h"
#include "g_bot.h"
#include "gamecvars.h"
#include <algorithm>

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

// Added in OPM
//  Sound investigation: run toward the area, stop once to listen, walk the
//  rest, look around, then leave.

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

        const trace_t trace = BotSpatial::Trace(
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
    if (!lookAtSound && !BotCanGlanceAtSound(movement.IsMoving(), intent.moveType != BotMoveRequestType::None)) {
        intent.aimType = BotAimDirective::AimAlongPath;
        return;
    }

    // The listening stop uses the height of the sound, even when the target is on the ground.
    intent.aimType   = BotAimDirective::AimAtPoint;
    intent.aimTarget = Vector(m_curious.targetPos.x, m_curious.targetPos.y, m_curious.heardPos.z);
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
            BotSpatial::Trace(eyes, vec_zero, vec_zero, end, controlledEnt, MASK_SOLID, false, "BotController::BuildLookFan");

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

// Only start a sound glance at rest. ResolveIntents ends it when a new path starts.
void BotController::GlanceToward(const Vector& lookPos)
{
    if (level.inttime < m_reaction.nextGlanceTime || m_reaction.lookUntil > level.inttime || IsInvestigating()
        || m_combat.attackTime > level.inttime || m_sequence.IsActive() || movement.IsMoving()) {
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

static bool CanSupportFrom(const Vector& origin, const Vector& ally, const Vector& forward)
{
    const Vector delta = origin - ally;
    return BotSupport::CanHold(DotProduct(delta, forward), delta.y * forward.x - delta.x * forward.y, delta.z);
}

void BotController::NoticeWoundedAlly(Player *ally)
{
    // The damage observer checks team, range and visibility. No attacker
    // information crosses this boundary.
    OfferSupport(ally, true);
}

void BotController::OfferSupport(Player *ally, bool wounded)
{
    const int now  = level.inttime;
    const int team = controlledEnt->GetTeam();
    if (g_gametype->integer < GT_TEAM || (team != TEAM_AXIS && team != TEAM_ALLIES) || m_team.side != team || !ally
        || ally == controlledEnt || ally->GetTeam() != team || now < m_team.support.next
        || m_team.goal.task != BotTeam::Task::None || m_overwatch.dwellUntil || m_combat.attackTime > now
        || m_curious.time > now || m_grenade.avoidTime > now || m_sequence.IsActive() || IsScriptControlled()) {
        return;
    }

    Vector forward = ally->orientation[0];
    forward.z      = 0;
    if (forward.lengthSquared() < .01f) {
        return;
    }
    VectorNormalizeFast(forward);
    if (!CanSupportFrom(controlledEnt->origin, ally->origin, forward)) {
        return;
    }
    const bool  advancing   = DotProduct(ally->velocity, forward) > 80.f;
    bool        taken       = false;
    const auto& controllers = botManager.getControllerManager().getControllers();
    for (int i = 1; i <= controllers.NumObjects(); ++i) {
        const auto& peer = controllers.ObjectAt(i)->m_team;
        if (peer.side == team && peer.support.Claimed(now, ally->entnum)) {
            taken = true;
            break;
        }
    }
    const int delay = 150 + (controlledEnt->entnum % 7) * 30;
    if (m_team.support.Offer(now, ally->entnum, advancing, wounded, movement.IsMoving(), taken, delay)) {
        m_team.supportOrigin  = ally->origin;
        m_team.supportForward = forward;
    }
}

bool BotController::AdvanceSupport(BotTacticalIntent& intent, const BotPerceptionSnapshot& snapshot)
{
    const int  now      = level.inttime;
    auto&      watch    = m_team.support;
    const bool eligible = snapshot.idleActive && !snapshot.grenadeActive && !IsScriptControlled()
                       && !m_scriptControl.reloadRequested && !controlledEnt->GetLadder() && controlledEnt->groundentity
                       && !controlledEnt->GetVehicle() && !controlledEnt->GetTurret() && !m_combat.fragUntil
                       && m_reaction.damageAt < 0 && m_reaction.lookUntil <= now && !m_idle.lookClip.IsActive()
                       && CanSupportFrom(controlledEnt->origin, m_team.supportOrigin, m_team.supportForward);
    if (!watch.Advance(now, eligible)) {
        return false;
    }
    // Keep the observed bearing fixed. The ally may have left or turned
    // since the cue. The normal perception pass owns any actual engagement.
    intent.mode            = BotTacticalMode::Idle;
    intent.moveClearReason = BotMoveClearReason::IdlePause;
    intent.run             = false;
    intent.attackLeft = intent.attackRight = BotButtonAction::Clear;
    intent.aimType                         = BotAimDirective::AimAtPoint;
    intent.aimTarget = m_team.supportOrigin + m_team.supportForward * 640.f + Vector(0, 0, DEFAULT_VIEWHEIGHT);
    if (g_bot_debug_reaction->integer >= 2 && now - watch.ready < level.intframetime) {
        gi.Printf(
            "BOT %d support watch ally %d advancing %d wounded %d\n",
            controlledEnt->entnum,
            watch.ally,
            int(watch.advancing),
            int(watch.wounded)
        );
    }
    return true;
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
                        OfferSupport(p, false);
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
    //  Right after a fight the bot is on its guard, and does not miss steps either.
    const bool alert     = m_aftermath.playing && (isLoudThreat || iType == AI_EVENT_FOOTSTEP);
    const bool isNoticed = isRelevant
                        && (((isLoudThreat || alert) && distance <= BOT_SOUND_CLOSE_DIST)
                            || fRangeFactor >= BotRandom());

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
    if (isNoticed && m_sequence.IsLive() && (isLoudThreat || iType == AI_EVENT_FOOTSTEP)
        && (bMayInvestigate || alert) && distance <= BOT_SOUND_CLOSE_DIST) {
        InterruptSequence("heard something nearby");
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
        InterruptSequence("damaged");
    }

    // Fatal damage has already been handled by Killed.
    if (controlledEnt->health <= 0) {
        return;
    }
    m_attention.Stimulus(level.inttime, .25f);
    if (sentAttacker) {
        const Vector here = controlledEnt->origin;
        beliefMap.RecordDamage(here, ev, false);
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
