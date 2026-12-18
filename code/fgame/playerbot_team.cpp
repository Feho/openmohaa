#include "g_local.h"
#include "playerbot.h"
#include "gamecvars.h"
#include "dm_manager.h"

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
        || IsScriptControlled() || m_scriptControl.reloadRequested || m_sequence.IsActive()) {
        manager.board.Leave(slot);
        m_team            = {};
        m_team.lastReport = now;
        beliefMap.caution = 1;
        return;
    }

    if (m_team.side != team) {
        m_team            = {};
        m_team.side       = team;
        m_team.lastReport = now;
    }
    const auto&  order     = manager.objectives[team];
    const bool   authored  = order.task != Task::None;
    const Vector marker    = authored ? order.stand : Compass(team);
    const bool   available = authored ? (!order.requiresUse || order.usable) : marker != vec_zero;
    if (m_team.goal.task != Task::None) {
        if (!available || authored != m_team.authored || marker != m_team.goal.stand
            || (authored
                && (order.task != m_team.goal.task || order.look != m_team.goal.look
                    || order.usable != m_team.goal.usable))
            || m_combat.attackTime > now || m_grenade.avoidTime > now || (!m_team.urgent && m_curious.time > now)) {
            ReleaseObjective(500);
        } else if (now >= m_team.deadline || (m_team.holdUntil && now >= m_team.holdUntil)
                   || (m_team.issued && !movement.IsMoving()
                       && (marker - controlledEnt->origin).lengthSquared() > Square(authored ? 24.f : 256.f))) {
            ReleaseObjective(7000);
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
        const auto p = report->area;
        beliefMap.UpdateFromReport(Vector(p.x, p.y, p.z));
        if (g_bot_debug_reaction->integer >= 2) {
            gi.Printf("BOT %d team report received\n", slot);
        }
    }
    m_team.lastReport = now;

    bool assigned = false;
    manager.board.Routes(
        slot,
        team,
        now,
        [&](const Member& member)
        {
            beliefMap.ReserveZone(Vector(member.goal.x, member.goal.y, member.goal.z));
            assigned |= member.objective;
        }
    );
    const bool   allies = team == TEAM_ALLIES;
    auto        *us     = allies ? dmManager.GetTeamAllies() : dmManager.GetTeamAxis();
    auto        *them   = allies ? dmManager.GetTeamAxis() : dmManager.GetTeamAllies();
    const auto   side   = dmManager.GetBombPlantTeam();
    const bool   late   = level.svsEndTime > 0 && level.svsEndTime - level.svsTime <= 45000;
    const Policy policy = Decide(
        mode,
        us->m_teamwins < them->m_teamwins,
        late,
        us->NumLivePlayers(),
        available,
        side == STRING_ALLIES || side == STRING_AXIS,
        side == (allies ? STRING_ALLIES : STRING_AXIS),
        dmManager.GetBombsPlanted() > 0,
        order.task
    );
    beliefMap.caution = policy.caution;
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
    manager.board.Reserve(slot, team, Position(marker), true, now);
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
        intent.useObjective =
            !controlledEnt->GetVehicle() && !controlledEnt->GetTurret() && controlledEnt->canUse(goal.usable, true);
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
    if (command.tacticalMode != BotTacticalMode::Idle || command.hazardMode != BotHazardMode::None
        || IsScriptControlled()) {
        board.Release(slot);
    } else if (command.moveType == BotMoveRequestType::MoveTo || command.moveType == BotMoveRequestType::MoveNear) {
        board.Reserve(slot, controlledEnt->GetTeam(), Position(command.moveTarget), false, level.inttime);
    } else if (!movement.IsMoving() || command.moveClearReason != BotMoveClearReason::None) {
        board.Release(slot);
    } else {
        board.Renew(slot, level.inttime);
    }
}
