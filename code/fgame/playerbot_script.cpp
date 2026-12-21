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

#include "g_local.h"
#include "actor.h"
#include "playerbot.h"
#include "scriptexception.h"
#include "gamecvars.h"
#include <limits>

bool BotController::IsMovementScripted(void) const
{
    return m_scriptControl.holdPosition || m_scriptControl.moveType != BotScriptMoveType::None;
}

bool BotController::IsScriptControlled(void) const
{
    return IsMovementScripted() || m_scriptControl.posture != BotScriptPosture::None || m_scriptControl.hasLookTarget
        || m_scriptControl.hasWatchTarget || m_scriptControl.primaryFire || m_scriptControl.secondaryFire
        || m_scriptControl.useButton;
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
