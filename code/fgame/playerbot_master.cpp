#include "playerbot_spatial.h"
#include "playerbot_tactical_map.h"
#include "playerbot_observation.h"
#include "playerbot.h"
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
// playerbot_master.cpp: Multiplayer bot system.

#include "g_local.h"
#include "actor.h"
#include "playerbot.h"
#include "playerbot_profile.h"
#include "consoleevent.h"
#include "debuglines.h"
#include "scriptexception.h"
#include "vehicleturret.h"
#include "weaputils.h"
#include "gamecvars.h"
#include <algorithm>
#include <vector>

// Investigations of sounds heard within this distance of each other share the same slots
static constexpr float BOT_INVESTIGATE_AREA_RADIUS = 1024.0f;

struct BotSoundListener {
    BotController *controller;
    int            entnum;
    float          distSq;
};

BotManager botManager;

CLASS_DECLARATION(Listener, BotControllerManager, NULL) {
    {NULL, NULL}
};

CLASS_DECLARATION(Listener, BotManager, NULL) {
    {NULL, NULL}
};

void BotManager::Init()
{
    botProfileManager.LoadProfiles("bots/profiles");
    botControllerManager.Init();
    BotSpatial::Reset();
    BotTacticalMap::Reset();
    m_tacticalMemory.Init();
    m_patrolTakes.Cleanup();
    m_nextTacticalRevalidateTime = level.inttime + 30000;
}

void BotManager::Cleanup()
{
    m_sequenceManager.Cleanup();
    botControllerManager.Cleanup();
    m_tacticalMemory.Cleanup();
    m_patrolTakes.Cleanup();
    m_lookClips.Cleanup();
    m_aftermathMoments.Cleanup();
    m_nextTacticalRevalidateTime = 0;
}

void BotManager::Frame()
{
    // Before the bots move, so that everybody is recorded after the last command and its result
    m_sequenceManager.Frame();
    botControllerManager.ThinkControllers();

    // Give live combat checks first use of the optional trace budget.
    if (g_gametype->integer >= GT_TEAM && botControllerManager.getControllers().NumObjects()) {
        BotTacticalMap::Advance();
    }

    if (level.inttime >= m_nextTacticalRevalidateTime) {
        m_tacticalMemory.RevalidateSpots(NULL);
        m_nextTacticalRevalidateTime = level.inttime + 30000;
    }
}

void BotManager::BroadcastEvent(Entity *originator, Vector origin, int iType, float radius)
{
    Sentient      *ent;
    Actor         *act;
    Vector         delta;
    str            name;
    float          r2;
    float          dist2;
    int            i;
    int            iNumSentients;
    int            iAreaNum;
    BotController *controller;

    // Fixed in OPM
    //  Bad place updates come without an originator and are no sound, nothing a bot can hear
    if (!originator || iType == AI_EVENT_BADPLACE) {
        return;
    }

    if (radius <= 0.0f) {
        radius = G_AIEventRadius(iType);
    }

    BotCapture::Sound(originator, origin, iType, radius);

    // Changed in OPM
    //  Bots have extended hearing range compared to AI actors.
    //  Gunfire and explosions are audible across most of the map,
    //  footsteps and other sounds from a moderate distance.
    float botRadius;
    switch (iType) {
    case AI_EVENT_WEAPON_FIRE:
    case AI_EVENT_EXPLOSION:
        botRadius = Q_max(radius, 8192.0f);
        break;
    case AI_EVENT_GRENADE:
        botRadius = Q_max(radius, 4096.0f);
        break;
    case AI_EVENT_WEAPON_IMPACT:
        // Ignore bullet impacts - they indicate where bullets hit, not shooter position
        return;
    case AI_EVENT_FOOTSTEP:
        botRadius = Q_max(radius, 1500.0f);
        break;
    default:
        botRadius = Q_max(radius, 2048.0f);
        break;
    }

    r2 = Square(botRadius);

    std::vector<BotSoundListener> listeners;
    int                           numInvestigators = 0;

    const Container<BotController *>& controllers = getControllerManager().getControllers();
    for (i = 1; i <= controllers.NumObjects(); i++) {
        controller = controllers.ObjectAt(i);
        if (controller->IsInvestigatingNear(origin, BOT_INVESTIGATE_AREA_RADIUS)) {
            numInvestigators++;
        }

        ent = controller->getControlledEntity();
        if (!ent || ent == originator || ent->deadflag) {
            continue;
        }

        delta = origin - ent->centroid;

        // dot product returns length squared
        dist2 = Square(delta);

        if (originator) {
            iAreaNum = originator->edict->r.areanum;
        } else {
            iAreaNum = gi.AreaForPoint(origin);
        }

        if (dist2 > r2) {
            continue;
        }

        if (iAreaNum != ent->edict->r.areanum && !gi.AreasConnected(iAreaNum, ent->edict->r.areanum)) {
            continue;
        }

        listeners.push_back({controller, ent->entnum, dist2});
    }

    // Nearest bots get the free slots; the entity number keeps equidistant bots in a fixed order
    std::sort(
        listeners.begin(),
        listeners.end(),
        [](const BotSoundListener& a, const BotSoundListener& b)
        { return a.distSq != b.distSq ? a.distSq < b.distSq : a.entnum < b.entnum; }
    );

    const int   maxInvestigators    = g_bot_investigate_max->integer;
    const float investigateRadiusSq = Square(Q_max(0.0f, g_bot_investigate_radius->value));

    for (const BotSoundListener& listener : listeners) {
        // Already counted, so it neither needs nor takes another slot
        const bool hasSlot = listener.controller->IsInvestigatingNear(origin, BOT_INVESTIGATE_AREA_RADIUS);
        const bool mayInvestigate =
            maxInvestigators > 0
            && (hasSlot || (numInvestigators < maxInvestigators && listener.distSq <= investigateRadiusSq));

        if (listener.controller->NoticeEvent(origin, iType, originator, listener.distSq, r2, mayInvestigate)
            && !hasSlot) {
            numInvestigators++;
        }
    }
}

BotControllerManager& BotManager::getControllerManager()
{
    return botControllerManager;
}

BotTacticalMemory& BotManager::GetTacticalMemory()
{
    return m_tacticalMemory;
}

BotSequenceManager& BotManager::GetSequenceManager()
{
    return m_sequenceManager;
}

BotPatrolTakes& BotManager::GetPatrolTakes()
{
    return m_patrolTakes;
}

BotAftermathMoments& BotManager::GetAftermathMoments()
{
    return m_aftermathMoments;
}

BotLookClips& BotManager::GetLookClips()
{
    return m_lookClips;
}
