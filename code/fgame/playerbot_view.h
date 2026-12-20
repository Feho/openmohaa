#pragma once

enum class BotAimDirective {
    None,
    AimAtPoint,
    AimAlongPath,
    SetAngles,
    TrackAngles,
    PlayAngles,
    TravelAngles
};

// A sound can guide the route. Only look at its source when stopped.
constexpr bool BotCanGlanceAtSound(bool moving, bool startingMove)
{
    return !moving && !startingMove;
}

// Only refine an unclaimed path view. MoveThink can still veto the travel step.
constexpr BotAimDirective BotTravelView(BotAimDirective aim, bool gaze, bool travel)
{
    return gaze && travel && aim == BotAimDirective::AimAlongPath ? BotAimDirective::TravelAngles : aim;
}

constexpr bool BotProfileScatter(bool visible, BotAimDirective aim)
{
    return visible && aim == BotAimDirective::AimAtPoint;
}
