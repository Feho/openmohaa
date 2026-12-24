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
#include "playerbot_patrol.h"
#include "g_bot.h"
#include "gamecvars.h"
#include "windows.h"
#include <float.h>
#include <algorithm>

// Idle pauses: at a turn of the path sharper than 60 degrees or on arrival, then not for 6 to 12 s
static constexpr float BOT_IDLE_CORNER_COS           = 0.5f;
static constexpr int   BOT_IDLE_CORNER_PAUSE_ONE_IN  = 3;
static constexpr int   BOT_IDLE_ARRIVAL_PAUSE_ONE_IN = 2;
static constexpr int   BOT_IDLE_PAUSE_GAP_MS         = 6000;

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

// Whether nothing more important keeps the bot from starting a patrol activity
bool BotController::CanChoosePatrol() const
{
    return m_combat.attackTime <= level.inttime && m_curious.time <= level.inttime
        && m_grenade.avoidTime <= level.inttime && !m_grenade.grenade && !IsScriptControlled()
        && !m_scriptControl.reloadRequested && !level.intermissiontime;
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

    if (!CanChoosePatrol()) {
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
        trace      = BotSpatial::Trace(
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

        trace_t standTrace = BotSpatial::Trace(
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

    if (g_gametype->integer >= GT_TEAM
        && botManager.getControllerManager().board.SectorTaken(
            controlledEnt->entnum, controlledEnt->GetTeam(), level.inttime,
            {standPos.x, standPos.y, standPos.z}, {lookDir.x, lookDir.y, lookDir.z}
        )) {
        if (g_bot_debug_tactical_spots->integer >= 2) {
            gi.Printf("BOT %d window sector already covered\n", controlledEnt->entnum);
        }
        return;
    }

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

bool BotController::CheckWindows(Vector *outWindowPos, Vector *outLookDir)
{
    trace_t trace;
    Vector  start, end;
    Vector  dir;

    controlledEnt->angles.AngleVectorsLeft(&dir);
    start = controlledEnt->origin + Vector(0, 0, controlledEnt->viewheight);
    end   = start + dir * 128.0f;

    trace = BotSpatial::Trace(start, vec_zero, vec_zero, end, controlledEnt, MASK_PLAYERSOLID, false, "BotController::CheckWindows");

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
    const int team = g_gametype->integer >= GT_TEAM ? int(controlledEnt->GetTeam()) : 0;
    const auto& board = botManager.getControllerManager().board;
    int crowded = 0;
    auto penalty = [&](BotLearn::Point p)
    {
        Vector to(p.x, p.y, p.z);
        const float spacing = board.Spacing(controlledEnt->entnum, team, level.inttime, {p.x, p.y, p.z});
        const float cost = beliefMap.PatrolCost(from, to);
        crowded += spacing > cost;
        // The coarse belief zone may already include this teammate's reservation.
        return .35f * beliefMap.GetBeliefAtPos(to) + std::max(cost, spacing);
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
        if (crowded) {
            gi.Printf("BOT %d patrol spacing penalized %d waypoints\n", controlledEnt->entnum, crowded);
        }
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
          dir.toYaw(), sv_runspeed->value, m_posture.Current(level.inttime), m_posture.Leaning(level.inttime)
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
        const trace_t hit = BotSpatial::Trace(
            eye, vec_zero - box, box, eye + right * (24.f * m_posture.Lean()), controlledEnt, MASK_SOLID, false, "BotLean"
        );
        if (hit.startsolid || hit.fraction < 1) {
            m_posture.Straighten();
        }
    }
    return true;
}

BotTacticalIntent BotController::AdvanceTacticalStateAndBuildIntent(const BotPerceptionSnapshot& snapshot)
{
    BotTacticalIntent intent;
    intent.reset();
    if (m_team.support.ally >= 0 && AdvanceSupport(intent, snapshot)) {
        return intent;
    }
    if (snapshot.sequenceActive) {
        return AdvanceSequenceAndBuildIntent();
    }
    if (snapshot.objectiveActive) {
        return ObjectiveIntent();
    }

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
                // Keep following a matching path between probes. A lost route or a
                // previous failure needs an immediate check, even during the interval.
                const bool refresh = m_overwatch.pathFailCount || !movement.HasRecentPathTo(m_overwatch.standPos, 500);
                if (refresh && !movement.CanMoveTo(m_overwatch.standPos)) {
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

                if (refresh && !m_overwatch.pathFailCount) {
                    intent.moveType   = BotMoveRequestType::MoveTo;
                    intent.moveTarget = m_overwatch.standPos;
                }
                intent.aimType = BotAimDirective::AimAlongPath;
            } else {
                intent.moveClearReason     = BotMoveClearReason::OverwatchAnchor;
                m_overwatch.displacedSince = 0;
                m_overwatch.pathFailCount  = 0;

                if (m_overwatch.committedSince == 0) {
                    m_overwatch.committedSince = level.inttime;
                    if (m_overwatch.spotIndex >= 0) {
                        if (g_bot_debug_tactical_spots->integer) {
                            gi.Printf("BOT tactical: arrived team=%d slot=%d\n", int(controlledEnt->GetTeam()), m_overwatch.spotIndex);
                        }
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

    // Memory chooses patrol destinations without pulling the view off the path.
    intent.aimType = BotAimDirective::AimAlongPath;
    const Vector beliefPos = beliefMap.GetHighestBeliefPos(controlledEnt->origin);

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
