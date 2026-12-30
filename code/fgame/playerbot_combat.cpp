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
#include "playerbot_roles.h"
#include "playerbot_tactical_map.h"
#include "playerbot_cover_query.h"
#include "playerbot_combat_model.h"
#include "playerbot_learning.h"
#include "playerbot_observation.h"
#include "g_local.h"
#include "actor.h"
#include "playerbot.h"
#include "weaputils.h"
#include "g_bot.h"
#include "gamecvars.h"
#include <float.h>
#include <algorithm>

// Height of the chest aim point as a fraction of the eye height, and vertical aim spread around it
static constexpr float BOT_AIM_CHEST_FRACTION  = 0.7f;
static constexpr float BOT_AIM_VERTICAL_SPREAD = 0.2f;

// Spotting speed for an enemy that only shows its head, relative to a full body
static constexpr float BOT_HEAD_ONLY_SPOT_SCALE = 0.4f;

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
    if (current && m_enemy.visible && current->IsDead()) {
        // Somebody else killed it. GotKill handles the bot's own kills.
        BeginFireThrough(BotLearn::RefocusDelay(m_profile.reactionMinDelay, m_style.concentration, BotRandom()));
    }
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
            m_combat.repeek        = {};
            m_combat.pendingSwitch = {};
            m_combat.motion.Interrupt();
            m_combat.aim.Interrupt();
            m_combat.aimOffset = m_combat.aimOffsetTarget = vec_zero;
            m_combat.aimRaise = m_combat.aimRaiseTarget = 0;
            m_combat.motion.ResetPeeks();
            if (now < m_combat.refocusAt) {
                if (g_bot_debug_reaction->integer) {
                    gi.Printf(
                        "BOT %d refocus after a kill, turn in %d ms instead of %d\n",
                        controlledEnt->entnum,
                        Q_max(m_combat.refocusAt, m_combat.reaction.turnAt) - now,
                        Q_max(0, m_combat.reaction.turnAt - now)
                    );
                }
                m_combat.reaction.NotBefore(m_combat.refocusAt);
            }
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
        const bool stopSearch = m_combat.search.action != BotTactics::Action::None || m_combat.repeek.Active();
        m_combat.search = {};
        m_combat.repeek.Seen();
        // A leaning bot may only see the enemy from beside this place
        if (controlledEnt->groundentity && fabs(controlledEnt->client->ps.fLeanAngle) < 1) {
            const Vector& at = controlledEnt->origin;
            m_combat.repeek.Stand(now, at.x, at.y, at.z);
        }
        m_enemy.enemy = best;
        if (m_reaction.moveClearReason == BotMoveClearReason::Reaction) {
            m_reaction.clearLook();
        }
        m_enemy.headOnly = visibility == BotEnemyVisibility::HeadOnly;
        m_enemy.oldPos   = m_enemy.lastPos;
        m_enemy.lastPos  = best->origin;
        m_enemy.lastAim  = best->EyePosition();
        // Keep the last observed firing height when the aim point moves down to the torso.
        m_combat.cover.threat = m_enemy.lastAim;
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
            botManager.getControllerManager().roles.Leave(controlledEnt->entnum);
            return BotMoveClearReason::CombatStop;
        }
    } else {
        m_combat.aim.Interrupt();
        if (m_combat.attackTime && now >= m_combat.attackTime) {
            if (m_combat.search.action != BotTactics::Action::None) {
                FightEnded(false);
            }
            ClearEnemy();
            return BotMoveClearReason::AttackExpired;
        }
    }
    return BotMoveClearReason::None;
}

Vector BotController::ProbeLOSPosition(BotTactics::Search& search)
{
    using BotTactics::Action;
    const Vector origin  = controlledEnt->origin;
    Vector       forward = m_enemy.lastPos - origin;
    forward.z            = 0;
    if (forward.lengthSquared() < 1) {
        return vec_zero;
    }
    VectorNormalizeFast(forward);
    const Vector lateral(-forward.y, forward.x, 0);
    if (search.action == Action::Feint) {
        const Vector   goal  = origin - forward * 96;
        auto           clear = BotLearn::CheckRoute(*controlledEnt, movement, (-forward).toYaw());
        BotLearn::Step end;
        end.along = 96;
        return clear && clear({}, end, true) ? goal : vec_zero;
    }

    struct Option {
        Vector goal;
        float  cost;
        int    side;
        bool   low;
    };

    Option options[8];
    int    count = 0;
    auto   offer = [&](Vector goal, int side, bool shelter, bool low = false)
    {
        const float risk = beliefMap.RouteRisk(origin, goal);
        const float cost = BotTactics::ApproachCost((goal - origin).length(), risk, beliefMap.caution, shelter);
        int         i    = count++;
        while (i && options[i - 1].cost > cost) {
            options[i] = options[i - 1];
            --i;
        }
        options[i] = {goal, cost, side, low};
    };
    const bool flank = search.action == Action::Flank;
    for (int side : {search.side, -search.side}) {
        for (float radius : {192.f, 320.f, 448.f}) {
            offer(origin + lateral * (side * radius) + forward * (flank ? radius * .6f : -64.f), side, false);
        }
        // Bias retreats toward a surveyed obstacle on this side. Verify
        // actual protection before awarding the bonus.
        Vector shelter;
        bool   crouch;
        if (!flank
            && BotTacticalMap::Cover(
                origin + lateral * (side * 224.f) - forward * 96, m_combat.cover.threat, 144, shelter, crouch
            )
            && BotCover::Recheck(*controlledEnt, m_combat.cover.threat, shelter, crouch) == BotCover::Result::Found) {
            offer(shelter, side, true, crouch);
        }
        if (search.alternate) {
            break;
        }
    }

    for (int i = 0; i < count; ++i) {
        Vector goal = options[i].goal;
        if (movement.IsPositionBanned(goal) || !BotSpatial::TryReserve(flank ? 2 : 1)) {
            continue;
        }
        const auto ground = BotSpatial::Trace(
            goal + Vector(0, 0, STEPSIZE),
            Vector(MINS_X, MINS_Y, MINS_Z),
            Vector(MAXS_X, MAXS_Y, MAXS_Z),
            goal - Vector(0, 0, 48),
            controlledEnt,
            (MASK_PLAYERSOLID | CONTENTS_BOTCLIP) & ~CONTENTS_BODY,
            qtrue,
            "BotSearchGround"
        );
        if (ground.startsolid || ground.allsolid || ground.fraction == 1 || ground.plane.normal[2] < MIN_WALK_NORMAL) {
            continue;
        }
        goal = ground.endpos;
        if (flank) {
            const Vector eye = goal + Vector(0, 0, DEFAULT_VIEWHEIGHT);
            // The route depends on static visibility to the remembered point.
            // A hidden player crossing that ray must not influence the choice.
            const auto hit = BotSpatial::Trace(
                eye, vec_zero, vec_zero, m_enemy.lastAim, controlledEnt, MASK_SOLID & ~CONTENTS_BODY, qfalse, "BotFlank"
            );
            if (hit.startsolid || hit.fraction < 1) {
                continue;
            }
        }
        if (!movement.IsPositionBanned(goal) && movement.CanMoveTo(goal)) {
            search.side     = options[i].side;
            search.lowCover = options[i].low;
            return goal;
        }
    }
    // Both sides have already been exhausted.
    search.alternate = true;
    return vec_zero;
}

bool BotController::CanSuppress(Weapon *weapon, float clipFraction) const
{
    // Bullets may stop at the cover the enemy went behind, not at an obstacle closer to the bot
    static constexpr float BOT_SUPPRESS_MISS_DIST  = 128.0f;
    static constexpr float BOT_SUPPRESS_MISS_RANGE = 0.4f;
    // Room around the line of fire for the spread, and for an ally that moves
    static constexpr float BOT_SUPPRESS_ALLY_DIST   = 48.0f;
    static constexpr float BOT_SUPPRESS_ALLY_SPREAD = 0.06f;

    if (!weapon || weapon->IsSemiAuto() || !(weapon->GetWeaponClass() & (WEAPON_CLASS_SMG | WEAPON_CLASS_MG))
        || (weapon->GetState() != WEAPON_READY && weapon->GetState() != WEAPON_FIRING)
        || controlledEnt->GetNewActiveWeapon() || controlledEnt->GetLadder() || !controlledEnt->groundentity
        || m_scriptControl.reloadRequested || !weapon->HasAmmoInClip(FIRE_PRIMARY)
        || weapon->ClipAmmo(FIRE_PRIMARY) < weapon->GetClipSize(FIRE_PRIMARY) * clipFraction) {
        return false;
    }

    const Vector eye   = controlledEnt->EyePosition();
    Vector       dir   = m_enemy.lastAim - eye;
    const float  range = VectorNormalize(dir);
    if (range < BotTactics::Suppression::MinRange || range > BotTactics::Suppression::MaxRange) {
        return false;
    }

    if (g_gametype->integer >= GT_TEAM) {
        for (int i = 1; i <= SentientList.NumObjects(); i++) {
            Sentient *sent = SentientList.ObjectAt(i);
            if (sent == controlledEnt || !sent->IsSubclassOfPlayer() || sent->IsDead()
                || static_cast<Player *>(sent)->IsSpectator()
                || static_cast<Player *>(sent)->GetTeam() != controlledEnt->GetTeam()) {
                continue;
            }
            const Vector offset = sent->centroid - eye;
            const float  along  = DotProduct(offset, dir);
            if (along > 0 && (offset - dir * along).length() < BOT_SUPPRESS_ALLY_DIST + along * BOT_SUPPRESS_ALLY_SPREAD) {
                return false;
            }
        }
    }

    // Static geometry only. A hidden player on the line must not influence the choice.
    const auto hit = BotSpatial::Trace(
        eye, vec_zero, vec_zero, m_enemy.lastAim, controlledEnt, MASK_SOLID & ~CONTENTS_BODY, qfalse, "BotSuppress"
    );
    return !hit.startsolid && (1.0f - hit.fraction) * range <= Q_max(BOT_SUPPRESS_MISS_DIST, range * BOT_SUPPRESS_MISS_RANGE);
}

// Fire bursts where the enemy went out of sight, in place, before searching for it. Returns whether the bot does.
bool BotController::AdvanceSuppression(BotCombatIntent& intent, Weapon *weapon)
{
    using BotTactics::Suppression;
    static constexpr float BOT_SUPPRESS_SPREAD    = 24.0f;
    static constexpr float BOT_SUPPRESS_MAX_ANGLE = 4.0f;

    auto&     suppression = m_combat.suppression;
    const int now         = level.inttime;

    if (!suppression.Active()) {
        if (!suppression.ShouldDecide(now, m_combat.lastSeenTime)) {
            return false;
        }
        suppression.Decide(m_combat.lastSeenTime);

        const bool machineGun = weapon && (weapon->GetWeaponClass() & WEAPON_CLASS_MG);
        if (BotRandom() >= Suppression::Chance(g_bot_suppress_chance->value, m_style.caution, machineGun)
            || m_combat.repeek.Active() || m_combat.search.viaCover || m_combat.search.action == BotTactics::Action::Relocate
            || !CanSuppress(weapon, Suppression::StartClip)) {
            return false;
        }

        suppression.Begin(now, BotRandom());
        // The search starts over afterwards
        botManager.getControllerManager().roles.Leave(controlledEnt->entnum);
        m_combat.search = {};
        if (g_bot_debug_reaction->integer) {
            gi.Printf(
                "BOT %d suppresses for %d ms, range %.0f, clip %d\n",
                controlledEnt->entnum,
                suppression.until - now,
                (m_enemy.lastAim - controlledEnt->EyePosition()).length(),
                weapon->ClipAmmo(FIRE_PRIMARY)
            );
        }
    }

    const bool hurt = m_reaction.damageTime >= suppression.startAt;
    if (now >= suppression.until || hurt || !CanSuppress(weapon, Suppression::KeepClip)) {
        if (g_bot_debug_reaction->integer) {
            gi.Printf(
                "BOT %d ends suppression after %d ms%s, clip %d\n",
                controlledEnt->entnum,
                now - suppression.startAt,
                now >= suppression.until ? "" : hurt ? ", hurt" : ", blocked or low on ammo",
                weapon ? weapon->ClipAmmo(FIRE_PRIMARY) : 0
            );
        }
        suppression.End(now);
        return false;
    }

    const bool wasFiring = suppression.firing;
    const bool firing    = suppression.Advance(now, BotRandom());
    if (firing && !wasFiring) {
        // Each burst goes to a slightly different place
        m_combat.suppressionOffset =
            Vector(G_CRandom(BOT_SUPPRESS_SPREAD), G_CRandom(BOT_SUPPRESS_SPREAD), G_CRandom(BOT_SUPPRESS_SPREAD * 0.5f));
    }

    m_combat.attackTime    = now + 500;
    intent.moveClearReason = BotMoveClearReason::CombatStop;
    intent.run             = false;
    intent.aimType         = BotAimDirective::AimAtPoint;
    intent.aimTarget       = m_enemy.lastAim + m_combat.suppressionOffset;

    const Vector angles = (intent.aimTarget - controlledEnt->EyePosition()).toAngles();
    const Vector view   = controlledEnt->GetViewAngles();
    if (firing && weapon->GetMaxFireMovement() < 1
        && controlledEnt->velocity.length() / sv_runspeed->value > weapon->GetMaxFireMovementMult()) {
        return true; // Still slowing down
    }
    if (firing && !m_scriptControl.hasLookTarget
        && BotLearn::Aligned(
            view[YAW] - angles[YAW], view[PITCH] - angles[PITCH], BOT_SUPPRESS_MAX_ANGLE, BOT_SUPPRESS_MAX_ANGLE, 1
        )) {
        intent.attackLeft          = BotButtonAction::Hold;
        intent.updatedLastFireTime = true;
    }
    return true;
}

// Where the bot stood when it last saw the enemy, if a wall hides that point only because the bot moved.
bool BotController::FindRepeekSpot(Vector& goal)
{
    using BotTactics::Repeek;
    const auto& repeek = m_combat.repeek;
    // Static geometry and the last seen point only. A hidden enemy that moved must not influence the choice.
    auto clear = [&](const Vector& eye)
    {
        const auto hit = BotSpatial::Trace(
            eye, vec_zero, vec_zero, m_enemy.lastAim, controlledEnt, MASK_SOLID & ~CONTENTS_BODY, qfalse, "BotRepeek"
        );
        return !hit.startsolid && hit.fraction == 1;
    };
    if (clear(controlledEnt->EyePosition())) {
        return false;
    }

    const bool ducked = controlledEnt->viewheight <= int(CROUCH_VIEWHEIGHT);
    // The older place is further out of the corner
    for (const auto *spot : {&repeek.previous, &repeek.recent}) {
        if (!Repeek::Usable(*spot, m_combat.lastSeenTime)) {
            continue;
        }
        const Vector at(spot->x, spot->y, spot->z);
        const float  distance = (at - controlledEnt->origin).length();
        // Standing up is enough for a bot that ducked behind a low wall
        if (distance > Repeek::MaxDistance || (distance < Repeek::MinDistance && !ducked)
            || !clear(at + Vector(0, 0, DEFAULT_VIEWHEIGHT))) {
            continue;
        }
        if (distance >= Repeek::MinDistance
            && (movement.IsPositionBanned(at) || !movement.CanMoveTo(at, Repeek::MaxDistance * 1.25f))) {
            continue;
        }
        goal = at;
        return true;
    }
    return false;
}

// Step back out from behind a wall to shoot, before searching for the enemy. Returns whether the bot does.
bool BotController::AdvanceRepeek(BotCombatIntent& intent, Weapon *weapon, bool mayStart)
{
    using BotTactics::Repeek;
    auto&     repeek = m_combat.repeek;
    const int now    = level.inttime;
    const bool armed = weapon && !(weapon->GetWeaponClass() & WEAPON_CLASS_GRENADE) && weapon->HasAmmo(FIRE_PRIMARY)
                    && !controlledEnt->GetLadder() && !controlledEnt->GetTurret() && !controlledEnt->GetVehicle();
    const int capacity = weapon ? weapon->GetClipSize(FIRE_PRIMARY) : 0;
    const int ammo     = weapon ? weapon->ClipAmmo(FIRE_PRIMARY) : 0;

    if (!repeek.Active()) {
        if (!mayStart || !armed || !repeek.ShouldCheck(now, m_combat.lastSeenTime) || !BotSpatial::TryReserve(3)) {
            return false;
        }
        repeek.Checked(now);
        if (!FindRepeekSpot(m_combat.repeekGoal)) {
            return false;
        }

        const float health = controlledEnt->health * 100.f / Q_max(1.f, controlledEnt->max_health);
        const bool  weak   = health <= 35 || (capacity > 0 && ammo >= 0 && ammo <= 1 + (capacity - 1) / 5);
        const int   pause  = Repeek::Pause(m_style.caution, weak, BotRandom());
        repeek.Begin(now, pause, controlledEnt->viewheight <= int(CROUCH_VIEWHEIGHT));
        // The search starts over afterwards
        botManager.getControllerManager().roles.Leave(controlledEnt->entnum);
        m_combat.search = {};
        if (g_bot_debug_reaction->integer) {
            gi.Printf(
                "BOT %d repeek in %d ms, distance %.0f, weak %d, attempt %d\n",
                controlledEnt->entnum,
                pause,
                (m_combat.repeekGoal - controlledEnt->origin).length(),
                int(weak),
                repeek.attempts
            );
        }
    }

    const float distance = (m_combat.repeekGoal - controlledEnt->origin).lengthXY();
    const bool  hurt     = m_reaction.damageTime >= repeek.startedAt;
    const bool  there    = distance <= Repeek::MinDistance;
    // The path can end a little short of the place. Before the move, that distance still hides the enemy.
    const bool arrived = there || (repeek.stage == Repeek::Stage::Move && !movement.IsMoving() && distance <= 40);
    if (hurt || !armed || !repeek.Advance(now, arrived, !movement.IsMoving(), BotRandom())) {
        if (g_bot_debug_reaction->integer) {
            gi.Printf(
                "BOT %d ends repeek after %d ms%s, distance %.0f\n",
                controlledEnt->entnum,
                now - repeek.startedAt,
                hurt                                   ? ", hurt"
                : repeek.stage == Repeek::Stage::Watch ? ", nobody there"
                                                       : ", blocked",
                distance
            );
        }
        repeek.End(now, hurt);
        intent.moveClearReason = BotMoveClearReason::CombatStop;
        return false;
    }

    m_combat.attackTime = now + 500;
    intent.aimType      = BotAimDirective::AimAtPoint;
    intent.aimTarget    = m_enemy.lastAim;
    intent.leanDir      = 0;
    intent.run          = false;
    if (repeek.stage == Repeek::Stage::Wait) {
        intent.moveClearReason = BotMoveClearReason::CombatStop;
        intent.upmove          = repeek.ducked ? -127 : 0;
        if (!repeek.reloadRequested && weapon->GetState() == WEAPON_READY && capacity > 0 && ammo >= 0
            && ammo <= capacity / 2 && weapon->CheckReload(FIRE_PRIMARY)) {
            intent.motion.equipment = BotLearn::Action::Reload;
            repeek.reloadRequested  = true;
            return true;
        }
        if (!repeek.Leave(now, weapon->GetState() == WEAPON_RELOADING)) {
            return true;
        }
        intent.upmove = 0;
        if (repeek.ducked) {
            // Release the crouch toggle for a frame before RestoreStance presses it again.
            m_stance.nextStandPress = now + 1;
        }
        if (!there) {
            intent.moveType    = BotMoveRequestType::MoveTo;
            intent.stuckPolicy = BotStuckPolicy::TrackAndRecover;
            intent.moveTarget  = m_combat.repeekGoal;
            intent.run         = true;
        }
    } else if (repeek.stage == Repeek::Stage::Watch) {
        intent.moveClearReason = BotMoveClearReason::CombatStop;
    } else {
        intent.stuckPolicy = BotStuckPolicy::TrackAndRecover;
        intent.run         = true;
    }
    return true;
}

void BotController::AdvanceSearch(BotCombatIntent& intent)
{
    using BotTactics::Action;
    auto&        search       = m_combat.search;
    const int    now          = level.inttime;
    const Vector origin       = controlledEnt->origin;
    // Time spent on suppression or on stepping back out does not shorten the search
    const int    lostAt       = m_combat.repeek.SearchFrom(
        m_combat.lastSeenTime + m_combat.suppression.Spent(m_combat.lastSeenTime)
    );
    const int    age          = now - lostAt;
    m_combat.attackTime       = lostAt + BotTactics::Search::Lifetime;
    intent.aimType            = BotAimDirective::AimAtPoint;
    intent.aimTarget          = m_enemy.lastAim;
    bool         resume       = false;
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
        search.ConsiderRisk(beliefMap.RouteRisk(origin, m_enemy.lastPos), beliefMap.caution);
    } else if (search.viaCover && (m_combat.searchGoal - origin).lengthSquared() <= Square(48.f)) {
        const bool protectedHere = BotCover::Recheck(*controlledEnt, m_combat.cover.threat, origin, search.lowCover)
                                == BotCover::Result::Found;
        if (search.PauseAtCover(now, protectedHere)) {
            intent.moveClearReason = BotMoveClearReason::CombatStop;
            intent.run             = false;
            intent.leanDir         = 0;
            intent.upmove          = search.lowCover ? -127 : 0;
            return;
        }
        search.viaCover = search.lowCover = false;
        resume                            = true;
    } else {
        search.Advance(now, age, (m_combat.searchGoal - origin).length(), movement.IsMoving());
    }

    auto&       roles  = botManager.getControllerManager().roles;
    const int   slot   = controlledEnt->entnum;
    const Vector& seen = m_enemy.lastPos;
    const auto report = m_team.heard.Latest({seen.x, seen.y, seen.z}, now);
    // A report may arrive after a pursuit starts. Do not interrupt a retreat,
    // a staged approach, or a flank already in progress to accept an order.
    if (!resume && m_grenade.avoidTime <= now && m_team.side && report.ready > search.lastReport
        && search.CanCoordinate()
        && (previous == Action::None || (previous == Action::Pursue && search.action == Action::Pursue)
            || (previous == Action::Hold && !search.progressAt && !search.lastReport && !search.alternate))) {
        search.lastReport  = report.ready;
        const auto    role = roles.ClaimSearch(
            slot,
            m_team.side,
            report,
            {seen.x, seen.y, seen.z},
            now,
            search.CanFlankWithSupport((seen - origin).length(), m_team.outnumbered)
        );
        if (role == BotTeam::Role::Hold) {
            search.Hold(now);
        } else if (role == BotTeam::Role::Flank) {
            search.action = Action::Flank;
        }
        if (role != BotTeam::Role::None && g_bot_debug_reaction->integer >= 2) {
            gi.Printf(
                "BOT %d search role=%s reportAge=%d outnumbered=%d\n",
                slot,
                role == BotTeam::Role::Hold ? "hold" : "flank",
                now - report.ready,
                int(m_team.outnumbered)
            );
        }
    }
    search.AvoidUnsupportedFlank(now, m_team.outnumbered);
    if (previous == Action::Flank && search.action != Action::Flank) {
        roles.Leave(slot);
    }

    if (resume || previous == Action::None || search.action != previous || search.side != previousSide) {
        while (search.action != Action::Hold && search.action != Action::Leave) {
            Vector goal = resume                          ? m_combat.searchDestination
                        : search.action == Action::Pursue ? m_enemy.lastPos
                                                          : ProbeLOSPosition(search);
            if (goal != vec_zero && !movement.IsPositionBanned(goal)
                && ((!resume && search.action != Action::Pursue) || movement.CanMoveTo(goal))) {
                search.risk = beliefMap.RouteRisk(origin, goal);
                // One protected intermediate waypoint, with no extension to
                // the search deadline. Revalidate the final leg on arrival.
                if (!resume && (search.action == Action::Flank || search.action == Action::Pursue) && search.risk >= .2f
                    && (goal - origin).lengthSquared() >= Square(288.f)) {
                    Vector via;
                    bool   low;
                    if (BotTacticalMap::Cover((origin + goal) * .5f, m_combat.cover.threat, 128, via, low)
                        && BotTactics::StageApproach(
                            (goal - origin).length(),
                            (via - origin).length(),
                            (goal - via).length(),
                            search.risk,
                            beliefMap.RouteRisk(origin, via)
                        )
                        && !movement.IsPositionBanned(via)
                        && BotCover::Recheck(*controlledEnt, m_combat.cover.threat, via, low) == BotCover::Result::Found
                        && movement.CanMoveTo(via)) {
                        m_combat.searchDestination = goal;
                        goal                       = via;
                        search.viaCover            = true;
                        search.lowCover            = low;
                    }
                }
                m_combat.searchGoal = goal;
                search.Issued(now, (goal - origin).length());
                intent.moveType    = BotMoveRequestType::MoveTo;
                intent.stuckPolicy = BotStuckPolicy::TrackAndRecover;
                intent.moveTarget  = goal;
                break;
            }
            resume = false;
            search.Blocked();
            search.AvoidUnsupportedFlank(now, m_team.outnumbered);
        }
        if (search.action == Action::Leave) {
            roles.Leave(slot);
        }
        if (search.action == Action::Leave && BotLearn::Reaction::Recognized(now, m_combat.lastSeenTime)) {
            search.action = Action::Hold;
            search.until  = m_combat.lastSeenTime + 400;
        }
        if (g_bot_debug_reaction->integer >= 2) {
            static constexpr const char *names[] = {"none", "hold", "pursue", "flank", "relocate", "feint", "leave"};
            gi.Printf(
                "BOT %d search %s side=%d alternate=%d age=%d risk=%.2f via=%d resume=%d\n",
                controlledEnt->entnum,
                names[int(search.action)],
                search.side,
                int(search.alternate),
                age,
                search.risk,
                int(search.viaCover),
                int(resume)
            );
        }
    }
    intent.run = search.Run();
    if (search.action == Action::Hold || search.action == Action::Leave) {
        intent.moveClearReason = BotMoveClearReason::CombatStop;
        if (search.action == Action::Hold && search.lowCover
            && BotCover::Recheck(*controlledEnt, m_combat.cover.threat, origin, true) == BotCover::Result::Found) {
            intent.leanDir = 0;
            intent.upmove  = -127;
        }
        if (search.action == Action::Leave) {
            FightEnded(false);
            ClearEnemy();
        }
    }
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
        auto   hit = BotSpatial::Trace(eye, vec_zero, vec_zero, intent.aimTarget, controlledEnt, MASK_SOLID, false, "BotPeek");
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
    if (!permit || !validFocus || m_enemy.visible) {
        m_combat.suppression.End(level.inttime);
    }
    if (!permit || !validFocus) {
        if (m_combat.search.action != BotTactics::Action::None) {
            intent.moveClearReason = BotMoveClearReason::CombatStop;
            botManager.getControllerManager().roles.Leave(controlledEnt->entnum);
            m_combat.search = {};
        }
        if (m_combat.repeek.Active()) {
            intent.moveClearReason = BotMoveClearReason::CombatStop;
            m_combat.repeek.End(level.inttime, false);
        }
        m_combat.motion.Interrupt();
    }
    Weapon *pWeap = snapshot.attackActive ? controlledEnt->GetActiveWeapon(WEAPON_MAIN) : nullptr;
    // Reacquiring the same opponent may start a fresh reaction clock while
    // already peeking. Keep the stance, but wait for that clock before firing.
    control.engaged = validFocus && (permit || m_combat.cover.plan.Exposing() || m_combat.cover.plan.Holding());
    const bool covering = AdvanceCover(intent, pWeap, control.Permitted() && !snapshot.objectiveActive);
    if (snapshot.attackActive) {
        bool    bMelee     = false;
        bool    bCanSee    = false;
        bool    bCanAttack = false;
        float   fDistanceSquared = 0.0f;
        bool    bNoMove          = false;
        bool    posture          = false;

        intent.attackLeft = intent.attackRight = BotButtonAction::Clear;
        intent.mode        = BotEngagementMode::Attack;
        intent.stuckPolicy = BotStuckPolicy::Ignore;

        // A retreat can still use the ordinary trigger and aim checks with a
        // mobile firearm. Never interrupt the approach to stop for a shot.
        if (covering) {
            const auto& cover = m_combat.cover;
            const bool exposed = cover.lean ? controlledEnt->client->ps.fLeanAngle * cover.lean > 0
                                            : controlledEnt->viewheight > int(CROUCH_VIEWHEIGHT);
            if (!permit || cover.plan.Holding() || !m_enemy.visible
                || (cover.plan.Exposing() ? !exposed : pWeap->GetMaxFireMovement() < 1)
                || !pWeap->HasAmmoInClip(FIRE_PRIMARY) || pWeap->GetState() == WEAPON_RELOADING) {
                return intent;
            }
        }

        // A queued return can leave the grenade in hand until the next server frame.
        if ((m_combat.issuedSwitch || m_beforeSequenceGrenade) && pWeap
            && (pWeap->GetWeaponClass() & WEAPON_CLASS_GRENADE)) {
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
        const bool allowMotion = !covering && permit && pWeap && !controlledEnt->GetNewActiveWeapon()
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
            posture = !covering && !m_scriptControl.reloadRequested && !m_combat.motion.Active()
                   && AdvancePosture(
                          m_iLastFireTime && level.inttime - m_iLastFireTime <= 600 ? BotLearn::Phase::Engage
                                                                                    : BotLearn::Phase::Exposure
                   );
            if (!covering) {
                intent.leanDir = posture ? m_posture.Lean() : 0;
            }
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
            if (permit && !covering) {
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

        if (covering) {
            return intent;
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
            if (permit && !AdvanceSuppression(intent, pWeap)
                && !AdvanceRepeek(intent, pWeap, !snapshot.objectiveActive)) {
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
