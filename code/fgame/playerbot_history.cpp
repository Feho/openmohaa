#include "g_local.h"
#include "playerbot.h"

void BotController::PrintHistory() const
{
    static constexpr const char *moves[] = {"None", "Clear", "MoveTo", "MoveNear", "AvoidPath"};
    static constexpr const char *aims[]  = {
        "None", "AimAtPoint", "AimAlongPath", "SetAngles", "TrackAngles", "PlayAngles", "TravelAngles"
    };
    static_assert(ARRAY_LEN(moves) == int(BotMoveRequestType::AvoidPath) + 1);
    static_assert(ARRAY_LEN(aims) == int(BotAimDirective::TravelAngles) + 1);

    gi.Printf("BOT %d decision changes (level ms, oldest first)\n", controlledEnt->entnum);
    m_history.ForEach(
        [this](int time, const BotHistory::Decision& d)
        {
            gi.Printf(
                "%d engagement=%s tactical=%s hazard=%s clear=%s move=%s aim=%s scripted=%d visible=%d\n",
                time,
                GetEngagementModeName(d.engagement),
                GetTacticalModeName(d.tactical),
                GetHazardModeName(d.hazard),
                GetMoveClearReasonName(d.clear),
                moves[int(d.move)],
                aims[int(d.aim)],
                int(d.scripted),
                int(d.visible)
            );
        }
    );
}
