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

// Only refine an unclaimed path view. MoveThink can still veto the travel step.
constexpr BotAimDirective BotTravelView(BotAimDirective aim, bool gaze, bool travel)
{
    return gaze && travel && aim == BotAimDirective::AimAlongPath ? BotAimDirective::TravelAngles : aim;
}

constexpr bool BotProfileScatter(bool visible, BotAimDirective aim)
{
    return visible && aim == BotAimDirective::AimAtPoint;
}
