// playerbot_beliefs.h: Spatial belief map for bot decision making.

#pragma once

#include "../corepp/vector.h"
#include "../corepp/container.h"
#include "playerbot_match_memory.h"

#include <vector>

class Event;
class Player;
class DM_Team;

// Added in OPM
//  Spatial belief map: a per-bot probability grid estimating where enemies
//  are likely to be. Each zone stores a belief value (0.0-1.0) representing
//  the estimated probability of enemy presence. Events and sightings
//  reinforce suspicion. Personal danger decays independently.

struct BeliefZone {
    Vector centroid;
    Vector investigatePos;
    bool   hasInvestigatePos;
    float  belief;
    int    lastUpdateTime;
    int    reservedUntil = 0;
};

class BotBeliefMap
{
public:
    BotBeliefMap();

    void Init(const Vector& worldMins, const Vector& worldMaxs, float cellSize);
    void Decay(float dt);

    // maxBelief caps how far the event can raise a zone; it never lowers one that is already higher.
    void UpdateFromEvent(Vector pos, int iType, float fRangeFactor, float maxBelief = 1.0f);
    void UpdateFromSighting(Vector pos);
    void UpdateFromReport(Vector pos);
    void SeedFromSpawnPoints(Player *player);
    void TrackSpawnPoints(Player *player);
    void ClearZone(Vector pos);
    void ClearZonesVisibleFrom(Player *player, float fov);

    // Changed in OPM
    //  Zone selection now considers distance from bot position and uses
    //  hysteresis to prevent flip-flopping between zones.
    int    GetBestZone(Vector myPos);
    float  GetBeliefAtPos(Vector pos) const;
    Vector GetHighestBeliefDir(Vector myPos);
    Vector GetHighestBeliefPos(Vector myPos);

    BotBeliefs::MatchMemory match;
    float                   caution = 1;
    void                    ReserveZone(Vector pos);
    float                   PatrolCost(Vector from, Vector to) const;
    float                   PatrolRisk(Vector from, Vector to) const;
    float                   RouteRisk(const Vector& from, const Vector& to) const;
    void                    RecordDamage(const Vector& here, const Event& ev, bool fatal);

    int                          GetZoneCount() const;
    const Container<BeliefZone>& GetZones() const;

    bool IsInitialized() const;

private:
    int   FindZoneForPos(const Vector& pos) const;
    bool  ResolveInvestigatePos(const Vector& centroid, Vector& investigatePos) const;
    void  AddBelief(int zoneIndex, float amount, float maxBelief = 1.0f);

    std::vector<int> FindSpawnZones(Player *player) const;
    void             SetSpawnZones(std::vector<int> zones, bool reseed);

    Container<BeliefZone> m_zones;
    bool                  m_bInitialized;
    int                   m_iVisClearIndex;

    // Grid parameters
    Vector m_vWorldMins;
    Vector m_vWorldMaxs;
    float  m_fCellSize;
    int    m_iGridWidth;
    int    m_iGridHeight;

    // Hysteresis - prevent flip-flopping between zones
    int m_iCurrentTargetZone;
    int m_iTargetLockTime;

    // Zones of the enemy spawn points in use, one entry per spawn point, sorted
    std::vector<int> m_spawnZones;
    int              m_iNextSpawnCheck;
};
