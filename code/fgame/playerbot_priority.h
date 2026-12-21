#pragma once

enum class BotEngagementMode {
    None,
    Attack,
    Curious
};

enum class BotTacticalMode {
    None,
    Idle,
    Objective,
    Overwatch,
    Sequence // Following a recorded sequence
};

enum class BotHazardMode {
    None,
    Grenade
};

enum class BotMoveRequestType {
    None,
    Clear,
    MoveTo,
    MoveNear,
    AvoidPath
};

enum class BotMoveClearReason {
    None,
    ModeTransition,
    AttackExpired,
    CuriousExpired,
    CombatStop,
    InvestigateListen,
    OverwatchAnchor,
    IdlePause,
    Reaction,
    ScriptHold,
    ScriptMoveComplete,
    Sequence
};

// Shared channel constraints for ResolveIntents. Script control still runs last.
struct BotPriority {
    BotEngagementMode  engagement;
    BotHazardMode      hazard;
    bool               lockPosition;
    bool               directSequence;
    BotMoveRequestType tacticalMove;

    constexpr bool CanUseObjective() const
    {
        return hazard == BotHazardMode::None && engagement == BotEngagementMode::None;
    }

    constexpr bool CanSwitch() const { return hazard == BotHazardMode::None && !directSequence && !lockPosition; }

    constexpr bool CanApplyMotion() const { return CanSwitch() && tacticalMove == BotMoveRequestType::None; }

    constexpr bool CanMoveInCombat(BotMoveRequestType move) const
    {
        return hazard == BotHazardMode::None && !lockPosition && move != BotMoveRequestType::None;
    }
};
