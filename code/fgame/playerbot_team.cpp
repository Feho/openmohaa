#include "g_local.h"
#include "playerbot.h"
#include "gamecvars.h"
#include "dm_manager.h"
#include "playerbot_spatial.h"

namespace
{
    using namespace BotTeam;
    static_assert(MAX_CLIENTS == 64);

    Mode CurrentMode()
    {
        switch (g_gametype->integer) {
        case GT_TEAM:
            return Mode::Team;
        case GT_TEAM_ROUNDS:
            return Mode::Round;
        case GT_OBJECTIVE:
            return Mode::Objective;
        case GT_TOW:
            return Mode::Tow;
        case GT_LIBERATION:
            return Mode::Liberation;
        default:
            return Mode::Solo;
        }
    }

    Point Position(const Vector& v)
    {
        return {v.x, v.y, v.z};
    }

    bool ValidPoint(const Vector& v)
    {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    }

    // Only the marker for this player's compass. No fallback to a live entity.
    Vector Compass(int team)
    {
        if (g_gametype->integer >= GT_TOW || level.m_bForceTeamObjectiveLocation) {
            return team == TEAM_ALLIES ? level.m_vAlliedObjectiveLocation : level.m_vAxisObjectiveLocation;
        }
        return level.m_vObjectiveLocation;
    }
} // namespace

void BotControllerManager::LeaveTeam(int slot)
{
    board.Leave(slot);
    roles.Leave(slot);
    if (unsigned(slot) < nextWoundCue.size()) {
        assignments[slot] = {};
        nextWoundCue[slot] = 0;
    }
}

void BotControllerManager::AllyWounded(Player *ally)
{
    const int slot = ally->entnum;
    const int team = ally->GetTeam();
    if (CurrentMode() == BotTeam::Mode::Solo || level.intermissiontime || unsigned(slot) >= nextWoundCue.size()
        || level.inttime < nextWoundCue[slot] || (team != TEAM_ALLIES && team != TEAM_AXIS) || ally->IsSpectator()
        || ally->IsDead() || (ally->flags & FL_NOTARGET)) {
        return;
    }
    nextWoundCue[slot] = level.inttime + 750;
    // Witnesses receive only the visible teammate. Neither damage data nor
    // the attacker's identity is passed to the bot.
    for (int i = 1; i <= controllers.NumObjects(); ++i) {
        auto *controller = controllers.ObjectAt(i);
        auto *observer   = controller->getControlledEntity();
        if (!observer || observer == ally || observer->GetTeam() != team || observer->IsDead()
            || observer->IsSpectator() || (observer->origin - ally->origin).lengthSquared() > Square(768.f)) {
            continue;
        }
        if (!BotSpatial::TryReserve(1)) {
            break;
        }
        if (observer->CanSee(ally, 90, 768, false)) {
            controller->NoticeWoundedAlly(ally);
        }
    }
}

void BotController::ReleaseObjective(int retry)
{
    if (m_team.goal.task != BotTeam::Task::None) {
        botManager.getControllerManager().board.Release(controlledEnt->entnum);
        m_team.goal      = {};
        m_team.issued    = false;
        m_team.holdUntil = 0;
        m_team.retryAt   = level.inttime + retry;
    }
}

void BotController::RefreshTeam()
{
    using namespace BotTeam;
    const int  now     = level.inttime;
    const int  slot    = controlledEnt->entnum;
    const int  team    = controlledEnt->GetTeam();
    auto&      manager = botManager.getControllerManager();
    const auto mode    = CurrentMode();
    if (mode == Mode::Solo || (team != TEAM_ALLIES && team != TEAM_AXIS) || level.intermissiontime
        || IsScriptControlled() || m_scriptControl.reloadRequested
        || (m_sequence.IsActive() && !m_aftermath.playing)) {
        manager.LeaveTeam(slot);
        m_team            = {};
        m_team.lastReport = now;
        beliefMap.caution = 1;
        return;
    }

    if (m_team.side != team) {
        manager.LeaveTeam(slot);
        m_team            = {};
        m_team.side       = team;
        m_team.lastReport = now;
    }
    if (m_grenade.avoidTime > now) {
        manager.roles.Leave(slot);
    }
    const bool   personal  = manager.assignments[slot].expiresAt > now;
    const auto&  order     = personal ? manager.assignments[slot] : manager.objectives[team];
    const bool   authored  = order.task != Task::None;
    const Vector marker    = authored ? order.stand : Compass(team);
    const bool   available = authored ? (!order.requiresUse || order.usable) : marker != vec_zero;
    if (m_team.goal.task != Task::None) {
        if (!available || authored != m_team.authored || marker != m_team.goal.stand
            || (authored
                && (order.task != m_team.goal.task || order.look != m_team.goal.look
                    || order.usable != m_team.goal.usable))
            || m_combat.attackTime > now || m_grenade.avoidTime > now || (!m_team.urgent && m_curious.time > now)) {
            ReleaseObjective(personal ? 0 : 500);
        } else if (now >= m_team.deadline || (m_team.holdUntil && now >= m_team.holdUntil)
                   || (m_team.issued && !movement.IsMoving()
                       && (marker - controlledEnt->origin).lengthSquared() > Square(authored ? 24.f : 256.f))) {
            // The script chooses the replacement for a personal assignment.
            // Keep path failure backoff, but allow a renewed guard to stay.
            const bool held = m_team.holdUntil && now >= m_team.holdUntil;
            ReleaseObjective(personal && held ? 0 : 7000);
        }
    }
    if (m_team.goal.task != Task::None && m_team.urgent) {
        EndInvestigation("urgent objective", false);
    }
    if (now < m_team.nextUpdate) {
        return;
    }
    m_team.nextUpdate = now + 450 + slot % 7 * 15;
    if (m_enemy.visible && manager.board.Share(slot, team, Position(m_enemy.lastPos), now)
        && g_bot_debug_reaction->integer >= 2) {
        gi.Printf("BOT %d team report queued\n", slot);
    }
    if (auto report = manager.board.Hear(slot, team, m_team.lastReport, now)) {
        m_team.heard.Receive(*report);
        const auto p = report->area;
        beliefMap.UpdateFromReport(Vector(p.x, p.y, p.z));
        if (g_bot_debug_reaction->integer >= 2) {
            gi.Printf("BOT %d team report received\n", slot);
        }
    }
    m_team.lastReport = now;

    // A stationary shooter can cover the area it has already announced.
    // Wait for delivery and use only the same approximate cell as listeners.
    if (m_enemy.visible && m_grenade.avoidTime <= now && !m_combat.cover.plan.Active() && m_iLastFireTime > 0
        && now - m_iLastFireTime < 500 && controlledEnt->velocity.lengthXY() < 40) {
        manager.roles.ClaimSearch(slot, team, manager.board.Sent(slot), Position(m_enemy.lastPos), now, false);
    }

    bool assigned = false;
    manager.board.Routes(
        slot,
        team,
        now,
        [&](const Member& member)
        {
            beliefMap.ReserveZone(Vector(member.goal.x, member.goal.y, member.goal.z));
            assigned |= !personal && member.objective;
        }
    );
    const bool allies     = team == TEAM_ALLIES;
    auto      *us         = allies ? dmManager.GetTeamAllies() : dmManager.GetTeamAxis();
    auto      *them       = allies ? dmManager.GetTeamAxis() : dmManager.GetTeamAllies();
    const auto side       = dmManager.GetBombPlantTeam();
    const bool late       = level.svsEndTime > 0 && level.svsEndTime - level.svsTime <= 45000;
    const int  survivors  = us->NumLivePlayers();
    const bool round      = mode == Mode::Round || mode == Mode::Objective;
    const int  opposition = round ? them->NumLivePlayers() : survivors;
    m_team.outnumbered    = survivors < opposition;
    const Policy policy   = Decide(
        mode,
        us->m_teamwins < them->m_teamwins,
        late,
        survivors,
        available,
        side == STRING_ALLIES || side == STRING_AXIS,
        side == (allies ? STRING_ALLIES : STRING_AXIS),
        dmManager.GetBombsPlanted() > 0,
        order.task
    );
    beliefMap.caution = StrengthCaution(policy, survivors, opposition);
    if (m_team.goal.task != Task::None && (assigned || policy.task != m_team.goal.task)) {
        ReleaseObjective(0);
    }
    m_team.urgent = policy.urgent;
    if (policy.task == Task::None || assigned || now < m_team.retryAt || m_combat.attackTime > now
        || m_grenade.avoidTime > now || (!policy.urgent && m_curious.time > now)) {
        return;
    }
    if (m_team.goal.task == Task::None) {
        if (controlledEnt->GetLadder() || !ValidPoint(marker) || !ValidPoint(order.look)
            || movement.IsPositionBanned(marker) || !movement.CanMoveTo(marker)) {
            m_team.retryAt = now + 7000;
            return;
        }
        m_team.authored   = authored;
        m_team.goal       = order;
        m_team.goal.stand = marker;
        m_team.goal.task  = policy.task;
        m_team.deadline   = now + 25000;
        m_idle.reset();
        ClearOverwatchAnchor("objective", false);
        if (g_bot_debug_reaction->integer >= 2) {
            gi.Printf(
                "BOT %d objective task %d authored %d urgent %d\n", slot, int(policy.task), authored, policy.urgent
            );
        }
    }
    if (policy.urgent) {
        EndInvestigation("urgent objective", false);
    }
    manager.board.Reserve(slot, team, Position(marker), !personal, now);
}

BotTacticalIntent BotController::ObjectiveIntent()
{
    BotTacticalIntent intent;
    intent.reset();
    intent.mode          = BotTacticalMode::Objective;
    const auto& goal     = m_team.goal;
    const bool  authored = m_team.authored;
    const float radius   = authored ? 24.f : 256.f;
    if ((goal.stand - controlledEnt->origin).lengthSquared() > Square(radius)) {
        if (!m_team.issued) {
            intent.moveType   = authored ? BotMoveRequestType::MoveTo : BotMoveRequestType::MoveNear;
            intent.moveTarget = goal.stand;
            intent.radius     = radius * .75f;
            m_team.issued     = true;
        }
        intent.aimType = BotAimDirective::AimAlongPath;
        return intent;
    }
    if (!m_team.holdUntil) {
        if (g_bot_debug_reaction->integer >= 2) {
            gi.Printf("BOT %d objective arrived\n", controlledEnt->entnum);
        }
        m_team.holdUntil = level.inttime + (goal.requiresUse ? 10000 : goal.task == BotTeam::Task::Guard ? 7000 : 3500);
    }
    intent.moveClearReason = BotMoveClearReason::IdlePause;
    intent.aimType         = BotAimDirective::AimAtPoint;
    intent.aimTarget       = authored ? goal.look : goal.stand + Vector(0, 0, 48);
    if (goal.requiresUse && goal.usable && !controlledEnt->GetLadder() && m_reaction.lookUntil <= level.inttime) {
        // Use the same view-dependent candidate set as Player::DoUse, including trigger_use volumes.
        // Use fires on the rising edge. A wide trigger can enter the use box
        // before the bot faces the narrower target checked by the script.
        const Vector delta = goal.look - controlledEnt->EyePosition();
        const float  yaw   = RAD2DEG(atan2f(delta.y, delta.x));
        const bool aligned =
            delta.lengthXY() < 1.f || fabsf(AngleSubtract(yaw, controlledEnt->GetViewAngles()[YAW])) < 8.f;
        intent.useObjective = aligned && !controlledEnt->GetVehicle() && !controlledEnt->GetTurret()
                           && controlledEnt->canUse(goal.usable, true);
    }
    return intent;
}

void BotController::ReserveRoute(const BotResolvedCommand& command)
{
    if (CurrentMode() == BotTeam::Mode::Solo || command.tacticalMode == BotTacticalMode::Objective) {
        return;
    }
    auto&     board = botManager.getControllerManager().board;
    const int slot  = controlledEnt->entnum;
    if (command.hazardMode != BotHazardMode::None || IsScriptControlled()) {
        board.Release(slot);
    } else if (command.tacticalMode == BotTacticalMode::Overwatch && m_overwatch.dwellUntil) {
        board.Reserve(
            slot,
            controlledEnt->GetTeam(),
            Position(m_overwatch.standPos),
            false,
            level.inttime,
            Position(m_overwatch.lookDir)
        );
    } else if (command.tacticalMode != BotTacticalMode::Idle) {
        board.Release(slot);
    } else if (command.moveType == BotMoveRequestType::MoveTo || command.moveType == BotMoveRequestType::MoveNear) {
        board.Reserve(slot, controlledEnt->GetTeam(), Position(command.moveTarget), false, level.inttime);
    } else if (!movement.IsMoving() || command.moveClearReason != BotMoveClearReason::None) {
        board.Release(slot);
    } else {
        board.Renew(slot, level.inttime);
    }
}
