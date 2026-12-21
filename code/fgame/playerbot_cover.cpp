#include "g_local.h"
#include "playerbot.h"
#include "playerbot_cover_query.h"
#include "gamecvars.h"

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
        if (!plan.Wants(now, health, ammo, weapon->GetClipSize(FIRE_PRIMARY), range, shortRange, pressure)) {
            return false;
        }
        const auto result =
            BotCover::Find(*controlledEnt, cover.threat, cover.goal, cover.crouch, controlledEnt->entnum + cover.side);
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
    const bool holding = plan.Holding();
    if (!plan.Advance(now, arrived, active && !arrived && !movement.IsMoving())) {
        intent.moveClearReason = BotMoveClearReason::CombatStop;
        return false;
    }
    const bool inStance = !cover.crouch || controlledEnt->viewheight <= CROUCH_VIEWHEIGHT;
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
    // Let the player movement code finish ducking before treating a low wall as cover.
    if (!inStance) {
        return true;
    }
    if (!cover.sheltered) {
        cover.sheltered = true;
        if (g_bot_debug_tactical_spots->integer) {
            gi.Printf("BOT %d cover sheltered crouch %d\n", controlledEnt->entnum, int(cover.crouch));
        }
    }
    if (weapon->GetState() == WEAPON_RELOADING && !cover.reloading) {
        cover.reloading = true;
        if (g_bot_debug_tactical_spots->integer) {
            gi.Printf("BOT %d cover reloading requested %d\n", controlledEnt->entnum, int(cover.reloadRequested));
        }
    }
    if (!cover.reloadRequested && !cover.reloading && weapon->GetState() == WEAPON_READY
        && weapon->CheckReload(FIRE_PRIMARY)) {
        intent.motion.equipment = BotLearn::Action::Reload;
        cover.reloadRequested   = true;
    }
    return true;
}
