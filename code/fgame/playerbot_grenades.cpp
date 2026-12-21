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
#include "../corepp/tiki.h"
#include "playerbot_combat_model.h"
#include "playerbot_learning.h"
#include "playerbot_observation.h"
#include "g_local.h"
#include "actor.h"
#include "playerbot.h"
#include "weaputils.h"
#include "g_bot.h"
#include "gamecvars.h"
#include <algorithm>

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
            BotSpatial::Trace(previous, Vector(-4, -4, -4), Vector(4, 4, 4), point, player, MASK_PROJECTILE, false, "BotFrag");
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
    if (!m_combat.fragUntil && !m_combat.cover.plan.Active() && !m_combat.pendingSwitch.to && !snapshot.objectiveActive) {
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
