#include "playerbot_priority.h"

using Engagement = BotEngagementMode;
using Hazard     = BotHazardMode;
using Move       = BotMoveRequestType;

constexpr BotPriority objective {Engagement::None, Hazard::None, false, false, Move::MoveTo};
constexpr BotPriority investigate {Engagement::Curious, Hazard::None, false, false, Move::None};
constexpr BotPriority attack {Engagement::Attack, Hazard::None, false, false, Move::None};
constexpr BotPriority grenade {Engagement::Attack, Hazard::Grenade, false, false, Move::MoveTo};
constexpr BotPriority locked {Engagement::Attack, Hazard::None, true, false, Move::None};
constexpr BotPriority playback {Engagement::Attack, Hazard::None, false, true, Move::None};
constexpr BotPriority patrol {Engagement::Attack, Hazard::None, false, false, Move::MoveTo};

static_assert(objective.CanUseObjective());
static_assert(!investigate.CanUseObjective() && !attack.CanUseObjective());
static_assert(attack.CanMoveInCombat(Move::MoveNear) && !attack.CanMoveInCombat(Move::None));
static_assert(attack.CanApplyMotion() && attack.CanSwitch());
static_assert(!grenade.CanMoveInCombat(Move::MoveTo) && !grenade.CanMoveInCombat(Move::Clear));
static_assert(!grenade.CanApplyMotion() && !grenade.CanSwitch() && !grenade.CanUseObjective());
static_assert(!locked.CanMoveInCombat(Move::MoveTo) && !locked.CanApplyMotion());
static_assert(!playback.CanSwitch() && !playback.CanApplyMotion());
static_assert(patrol.CanSwitch() && !patrol.CanApplyMotion());

int main() {}
