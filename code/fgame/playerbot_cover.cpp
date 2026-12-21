#include "g_local.h"
#include "playerbot.h"
#include "playerbot_cover_query.h"
#include "playerbot_spatial.h"
#include "gamecvars.h"
#include <cmath>

void BotController::ApplyCoverLean()
{
    const int   side  = m_combat.cover.lean;
    const float angle = controlledEnt->client->ps.fLeanAngle;
    if (!side || side * angle <= 0 || !(m_botCmd.buttons & (side < 0 ? BUTTON_LEAN_LEFT : BUTTON_LEAN_RIGHT))) {
        return;
    }

    // Match cg_view.c's 28.7-unit pivot and camera box. Use the actual lean
    // from player movement and test the integer offsets sent to G_ClientThink.
    Vector right;
    Vector(0, m_botEyes.angles[YAW], 0).AngleVectors(nullptr, &right);
    const float  radians = DEG2RAD(angle);
    const Vector lateral = right * (28.7f * std::sin(radians));
    const int    drop    = int(28.7f * (1.f - std::cos(radians)));
    const Vector start   = controlledEnt->origin + Vector(0, 0, controlledEnt->viewheight);
    const Vector lower   = start - Vector(0, 0, drop);
    const Vector end     = lower + Vector(int(lateral.x), int(lateral.y), 0);
    const Vector box(6, 6, 6);
    auto         clear = [&](const Vector& from, const Vector& to)
    {
        const auto hit =
            BotSpatial::Trace(from, vec_zero - box, box, to, controlledEnt, MASK_PLAYERSOLID, qfalse, "BotCoverLean");
        return !hit.startsolid && !hit.allsolid && hit.fraction == 1;
    };
    if (BotSpatial::TryReserve(2) && clear(start, lower) && clear(lower, end)) {
        m_botEyes.ofs[0] = int(lateral.x);
        m_botEyes.ofs[1] = int(lateral.y);
        m_botEyes.ofs[2] -= drop;
    }
}

bool BotController::AdvanceCover(BotCombatIntent& intent, Weapon *weapon, bool permitted)
{
    using BotCover::Result;
    auto&      cover  = m_combat.cover;
    auto&      plan   = cover.plan;
    const int  now    = level.inttime;
    const bool active = plan.Active();
    if (!active && (!permitted || !m_enemy.visible || now < cover.nextProbe)) {
        return false;
    }

    auto cancel = [&]()
    {
        if (plan.Active()) {
            plan.Cancel(now);
            intent.moveClearReason = BotMoveClearReason::CombatStop;
        }
        return false;
    };
    if (!permitted || !weapon || m_combat.fragUntil || m_combat.issuedSwitch || controlledEnt->GetNewActiveWeapon()
        || controlledEnt->GetTurret() || controlledEnt->GetVehicle() || !controlledEnt->groundentity
        || (weapon->GetState() != WEAPON_READY && weapon->GetState() != WEAPON_FIRING
            && weapon->GetState() != WEAPON_RELOADING)
        || (active && (cover.contact != m_enemy.enemy || cover.weapon != weapon))
        || (m_reaction.damageAt < 0 && m_reaction.lookUntil > now
            && m_reaction.moveClearReason == BotMoveClearReason::Reaction)) {
        return cancel();
    }

    const float range = (m_enemy.lastPos - controlledEnt->origin).length();
    if (range < 128 || (active && movement.IsPositionBanned(cover.goal))) {
        return cancel();
    }
    if (!active) {
        const int  family  = weapon->GetWeaponClass();
        const bool shotgun = weapon->GetMeansOfDeath(FIRE_PRIMARY) == MOD_SHOTGUN;
        if ((!shotgun && !(family & (WEAPON_CLASS_PISTOL | WEAPON_CLASS_RIFLE | WEAPON_CLASS_SMG | WEAPON_CLASS_MG)))
            || !weapon->HasAmmo(FIRE_PRIMARY)) {
            return false;
        }
        const float health = controlledEnt->health * 100.f / Q_max(1.f, controlledEnt->max_health);
        const int   ammo   = weapon->ClipAmmo(FIRE_PRIMARY);
        const bool  pressure =
            m_reaction.damageTime >= 0 && m_reaction.damageAt < 0 && now - m_reaction.damageTime < 1000;
        const bool shortRange = shotgun || (family & (WEAPON_CLASS_PISTOL | WEAPON_CLASS_SMG));
        Result     result;
        if (plan.Wants(now, health, ammo, weapon->GetClipSize(FIRE_PRIMARY), range, shortRange, pressure)) {
            result = BotCover::Find(
                *controlledEnt, cover.threat, cover.goal, cover.crouch, controlledEnt->entnum + cover.side
            );
        } else {
            // Between bursts only interrupt ordinary combat for an immediate,
            // reversible duck. A failed look does not consume the retreat cooldown.
            if (!plan.CanDuck(now, m_iLastFireTime, range, ammo) || controlledEnt->viewheight <= int(CROUCH_VIEWHEIGHT)
                || weapon->GetState() != WEAPON_READY || controlledEnt->velocity.lengthXY() > 40) {
                return false;
            }
            int lean = 0;
            result   = BotCover::Peek(*controlledEnt, cover.threat, true, lean);
            if (result == Result::None) {
                cover.nextProbe = now + 150;
                return false;
            }
            cover.goal   = controlledEnt->origin;
            cover.crouch = true;
        }
        if (result == Result::Deferred) {
            cover.nextProbe = now + 50 + controlledEnt->entnum % 5 * 30;
            return false;
        }
        cover.side ^= 1;
        const bool travel = (cover.goal - controlledEnt->origin).lengthSquared() > Square(16.f);
        if (result != Result::Found
            || (travel && (movement.IsPositionBanned(cover.goal) || !movement.CanMoveTo(cover.goal)))) {
            plan.Cancel(now);
            return false;
        }
        plan.Begin(now);
        cover.contact         = m_enemy.enemy;
        cover.weapon          = weapon;
        cover.reloadRequested = false;
        cover.lean            = 0;
        cover.sheltered = cover.reloading = false;
        cover.nextCheck                   = now + 200;
        m_combat.pendingSwitch            = {};
        m_combat.motion.Interrupt();
        m_combat.search        = {};
        m_combat.standingStill = m_combat.crouching = m_combat.crouchDecided = false;
        m_idle.leanDir                                                       = 0;
        if (g_bot_debug_tactical_spots->integer) {
            gi.Printf(
                "BOT %d cover start health %.0f ammo %d range %.0f pressure %d crouch %d distance %.0f\n",
                controlledEnt->entnum,
                health,
                ammo,
                range,
                int(pressure),
                int(cover.crouch),
                (cover.goal - controlledEnt->origin).length()
            );
        }
    }

    const bool arrived = (cover.goal - controlledEnt->origin).lengthSquared() <= Square(16.f);
    const bool holding = plan.Holding() || plan.Exposing();
    if (!plan.Advance(now, arrived, active && !arrived && !movement.IsMoving())) {
        intent.moveClearReason = BotMoveClearReason::CombatStop;
        return false;
    }
    const bool inStance = !cover.crouch || controlledEnt->viewheight <= int(CROUCH_VIEWHEIGHT);
    if ((arrived && (!holding || (!cover.sheltered && inStance))) || now >= cover.nextCheck) {
        const Vector& spot = arrived ? controlledEnt->origin : cover.goal;
        if (BotCover::Recheck(*controlledEnt, cover.threat, spot, cover.crouch) != Result::Found) {
            return cancel();
        }
        cover.nextCheck = now + 200;
    }
    // Keep the focus only through this bounded maneuver. The ordinary search
    // after a loss still uses the original lastSeenTime.
    m_combat.attackTime = Q_max(m_combat.attackTime, now + 250);
    intent.visibleEnemy = m_enemy.visible;
    intent.aimType      = BotAimDirective::AimAtPoint;
    intent.aimTarget    = m_enemy.lastAim;
    if (!arrived) {
        if (!active) {
            intent.moveType   = BotMoveRequestType::MoveTo;
            intent.moveTarget = cover.goal;
        }
        return true;
    }

    intent.moveClearReason = BotMoveClearReason::CombatStop;
    intent.run             = false;
    intent.upmove          = cover.crouch ? -127 : 0;
    const bool loaded      = weapon->HasAmmoInClip(FIRE_PRIMARY) && weapon->GetState() != WEAPON_RELOADING;
    if (plan.Exposing()) {
        int        lean   = cover.lean;
        const bool unsafe = !loaded || BotCover::Peek(*controlledEnt, cover.threat, cover.crouch, lean) != Result::Found
                         || lean != cover.lean;
        if (!plan.Withdraw(now, m_reaction.damageTime, unsafe)) {
            intent.upmove  = 0;
            intent.leanDir = cover.lean;
            return true;
        }
        cover.sheltered = false;
        if (g_bot_debug_tactical_spots->integer) {
            gi.Printf("BOT %d cover return visible %d\n", controlledEnt->entnum, int(m_enemy.visible));
        }
    }
    // Let the player movement code finish ducking before treating a low wall as cover.
    if (!inStance || controlledEnt->client->ps.fLeanAngle != 0.f) {
        return true;
    }
    if (!cover.sheltered) {
        cover.sheltered = true;
        if (g_bot_debug_tactical_spots->integer) {
            gi.Printf("BOT %d cover sheltered crouch %d\n", controlledEnt->entnum, int(cover.crouch));
        }
    }
    if (weapon->GetState() == WEAPON_RELOADING && !cover.reloading) {
        plan.Reload();
        cover.reloading = true;
        if (g_bot_debug_tactical_spots->integer) {
            gi.Printf("BOT %d cover reloading requested %d\n", controlledEnt->entnum, int(cover.reloadRequested));
        }
    }
    const int capacity = weapon->GetClipSize(FIRE_PRIMARY);
    if (!cover.reloadRequested && !cover.reloading && weapon->GetState() == WEAPON_READY && capacity > 0
        && weapon->ClipAmmo(FIRE_PRIMARY) <= capacity / 2 && weapon->CheckReload(FIRE_PRIMARY)) {
        intent.motion.equipment = BotLearn::Action::Reload;
        cover.reloadRequested   = true;
        return true;
    }
    // One verified peek per retreat. A remembered threat guides the direction,
    // never the trigger. Only the normal visible-contact path may request fire.
    if (plan.CanPeek(now) && loaded && weapon->GetState() == WEAPON_READY && now >= cover.nextProbe
        && now - m_combat.lastSeenTime < BotTactics::Search::Lifetime && GetHorizontalViewOffset(cover.threat) < 20) {
        int        lean   = cover.preferredLean ? cover.preferredLean : (BotRandomOneIn(2) ? 1 : -1);
        const auto result = BotCover::Peek(*controlledEnt, cover.threat, cover.crouch, lean);
        cover.nextProbe   = now + (result == Result::Deferred ? 100 : 250);
        if (result == Result::Found) {
            plan.Peek(now);
            if (cover.crouch) {
                // Release the crouch toggle for a frame before RestoreStance presses it again.
                m_stance.nextStandPress = now + 1;
            }
            cover.lean          = lean;
            cover.preferredLean = -lean;
            intent.upmove       = 0;
            intent.leanDir      = lean;
            if (g_bot_debug_tactical_spots->integer) {
                gi.Printf("BOT %d cover peek lean %d\n", controlledEnt->entnum, lean);
            }
        }
    }
    return true;
}
