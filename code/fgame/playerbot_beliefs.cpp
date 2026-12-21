// playerbot_beliefs.cpp: Spatial belief map for bot decision making.

// Added in OPM
//  Implements a spatial belief map that discretizes the map into zones and
//  tracks the estimated probability of enemy presence in each zone. The map
//  is updated from events (weapon fire, footsteps, explosions) and direct
//  sightings. Beliefs decay over time without
//  reinforcement. Used to drive idle patrol, pre-aiming, and curious state.

#include "playerbot_spatial.h"
#include "g_local.h"
#include "playerbot_beliefs.h"
#include "gamecvars.h"
#include "player.h"
#include "sentient.h"
#include "dm_manager.h"
#include "playerstart.h"

BotBeliefMap::BotBeliefMap()
    : m_bInitialized(false)
    , m_iVisClearIndex(0)
    , m_fCellSize(0)
    , m_iGridWidth(0)
    , m_iGridHeight(0)
    , m_iCurrentTargetZone(-1)
    , m_iTargetLockTime(0)
{}

bool BotBeliefMap::ResolveInvestigatePos(const Vector& centroid, Vector& investigatePos) const
{
    const float traceMargin  = 256.0f;
    const float sampleOffset = m_fCellSize * 0.25f;
    const Vector sampleOffsets[] = {
        Vector(0, 0, 0),
        Vector(sampleOffset, 0, 0),
        Vector(-sampleOffset, 0, 0),
        Vector(0, sampleOffset, 0),
        Vector(0, -sampleOffset, 0)
    };

    for (int i = 0; i < (int)(sizeof(sampleOffsets) / sizeof(sampleOffsets[0])); i++) {
        Vector sample = centroid + sampleOffsets[i];
        sample.x      = Q_clamp_float(sample.x, m_vWorldMins.x, m_vWorldMaxs.x);
        sample.y      = Q_clamp_float(sample.y, m_vWorldMins.y, m_vWorldMaxs.y);

        Vector start(sample.x, sample.y, m_vWorldMaxs.z + traceMargin);
        Vector end(sample.x, sample.y, m_vWorldMins.z - traceMargin);

        trace_t trace = BotSpatial::Trace(
            start,
            vec_zero,
            vec_zero,
            end,
            NULL,
            MASK_PLAYERSOLID,
            false,
            "BotBeliefMap::ResolveInvestigatePos"
        );

        if (!trace.startsolid && !trace.allsolid && trace.fraction < 1.0f && trace.plane.normal[2] >= MIN_WALK_NORMAL) {
            investigatePos = trace.endpos;
            return true;
        }
    }

    investigatePos = vec_zero;
    return false;
}

/*
====================
Init

Discretize the map into a 2D grid of zones. The grid is flat (XY plane)
since vertical variation in MOHAA maps is modest relative to cell size.
Cell size is clamped so the total zone count stays in the ~50-200 range.
====================
*/
void BotBeliefMap::Init(const Vector& worldMins, const Vector& worldMaxs, float cellSize)
{
    m_vWorldMins = worldMins;
    m_vWorldMaxs = worldMaxs;

    float worldWidth  = worldMaxs.x - worldMins.x;
    float worldHeight = worldMaxs.y - worldMins.y;

    // Clamp cell size so we get a reasonable number of zones
    float minCellSize = Q_max(worldWidth, worldHeight) / 14.0f;
    float maxCellSize = Q_max(worldWidth, worldHeight) / 5.0f;
    m_fCellSize       = Q_clamp_float(cellSize, minCellSize, maxCellSize);

    m_iGridWidth  = Q_max(1, (int)ceilf(worldWidth / m_fCellSize));
    m_iGridHeight = Q_max(1, (int)ceilf(worldHeight / m_fCellSize));

    int totalZones = m_iGridWidth * m_iGridHeight;

    m_zones.Resize(totalZones);

    for (int y = 0; y < m_iGridHeight; y++) {
        for (int x = 0; x < m_iGridWidth; x++) {
            BeliefZone zone;
            zone.centroid.x     = worldMins.x + (x + 0.5f) * m_fCellSize;
            zone.centroid.y     = worldMins.y + (y + 0.5f) * m_fCellSize;
            zone.centroid.z     = (worldMins.z + worldMaxs.z) * 0.5f;
            zone.hasInvestigatePos = ResolveInvestigatePos(zone.centroid, zone.investigatePos);
            zone.belief         = 0.0f;
            zone.lastUpdateTime = 0;
            m_zones.AddObject(zone);
        }
    }

    m_bInitialized = true;
}

/*
====================
FindZoneForPos

Map a world position to the zone index that contains it.
Returns -1 if outside the grid.
====================
*/
int BotBeliefMap::FindZoneForPos(const Vector& pos) const
{
    if (!m_bInitialized) {
        return -1;
    }

    int x = (int)((pos.x - m_vWorldMins.x) / m_fCellSize);
    int y = (int)((pos.y - m_vWorldMins.y) / m_fCellSize);

    x = Q_clamp(x, 0, m_iGridWidth - 1);
    y = Q_clamp(y, 0, m_iGridHeight - 1);

    return y * m_iGridWidth + x;
}

/*
====================
AddBelief

Add belief to a zone, clamping to [0.0, maxBelief].
A zone that is already at or above maxBelief is left alone.
====================
*/
void BotBeliefMap::AddBelief(int zoneIndex, float amount, float maxBelief)
{
    if (zoneIndex < 0 || zoneIndex >= m_zones.NumObjects()) {
        return;
    }

    BeliefZone& zone = m_zones.ObjectAt(zoneIndex + 1);
    if (maxBelief < 1.0f && zone.belief >= maxBelief) {
        return;
    }

    zone.belief         = Q_clamp_float(zone.belief + amount, 0.0f, maxBelief);
    zone.lastUpdateTime = level.inttime;
}

/*
====================
Decay

Per-frame exponential decay of all zone beliefs.
belief *= decayRate ^ dt
====================
*/
void BotBeliefMap::Decay(float dt)
{
    if (!m_bInitialized) {
        return;
    }

    float decayRate = g_bot_belief_decay->value;
    float factor    = powf(decayRate, dt);

    for (int i = 1; i <= m_zones.NumObjects(); i++) {
        BeliefZone& zone = m_zones.ObjectAt(i);
        zone.belief *= factor;

        // Snap to zero to avoid lingering tiny values
        if (zone.belief < 0.01f) {
            zone.belief = 0.0f;
        }
    }
}

/*
====================
UpdateFromEvent

Update beliefs from a NoticeEvent (weapon fire, footstep, explosion, etc).
The weight depends on the event type, scaled by range falloff and the
global event weight cvar.
====================
*/
void BotBeliefMap::UpdateFromEvent(Vector pos, int iType, float fRangeFactor, float maxBelief)
{
    if (!m_bInitialized) {
        return;
    }

    float weight = 0.0f;

    switch (iType) {
    case AI_EVENT_WEAPON_FIRE:
        weight = 0.6f;
        break;
    case AI_EVENT_WEAPON_IMPACT:
        // Ignore bullet impacts - they indicate where the bullet hit, not where
        // the shooter is. This would cause bots to investigate walls.
        return;
    case AI_EVENT_EXPLOSION:
        weight = 0.4f;
        break;
    case AI_EVENT_FOOTSTEP:
        weight = 0.2f;
        break;
    case AI_EVENT_AMERICAN_VOICE:
    case AI_EVENT_GERMAN_VOICE:
    case AI_EVENT_AMERICAN_URGENT:
    case AI_EVENT_GERMAN_URGENT:
        weight = 0.3f;
        break;
    case AI_EVENT_GRENADE:
        weight = 0.5f;
        break;
    case AI_EVENT_MISC:
    case AI_EVENT_MISC_LOUD:
    default:
        weight = 0.15f;
        break;
    }

    weight *= fRangeFactor * g_bot_belief_event_weight->value;

    int zoneIndex = FindZoneForPos(pos);
    AddBelief(zoneIndex, weight, maxBelief);

    // Spread 10% of the weight to each of the 4 direct neighbors so that events
    // near a zone boundary influence adjacent zones too, reducing "teleporty" patrol.
    // Neighbors use raw grid index math — FindZoneForPos would clamp and could
    // map an off-edge neighbor back to a valid edge cell.
    if (zoneIndex >= 0) {
        const float spread = weight * 0.1f;
        int         x      = zoneIndex % m_iGridWidth;
        int         y      = zoneIndex / m_iGridWidth;

        const int dx[] = {-1, 1, 0, 0};
        const int dy[] = {0, 0, -1, 1};
        for (int i = 0; i < 4; i++) {
            int nx = x + dx[i];
            int ny = y + dy[i];
            if (nx >= 0 && nx < m_iGridWidth && ny >= 0 && ny < m_iGridHeight) {
                AddBelief(ny * m_iGridWidth + nx, spread, maxBelief);
            }
        }
    }
}

/*
====================
UpdateFromSighting

Direct visual contact with an enemy: set belief to 1.0 (certainty).
====================
*/
void BotBeliefMap::UpdateFromSighting(Vector pos)
{
    if (!m_bInitialized) {
        return;
    }

    int zoneIndex = FindZoneForPos(pos);
    if (zoneIndex < 0 || zoneIndex >= m_zones.NumObjects()) {
        return;
    }

    BeliefZone& zone    = m_zones.ObjectAt(zoneIndex + 1);
    zone.belief         = 1.0f;
    zone.lastUpdateTime = level.inttime;
}

void BotBeliefMap::UpdateFromReport(Vector pos)
{
    AddBelief(FindZoneForPos(pos), .35f, .35f);
}

void BotBeliefMap::ReserveZone(Vector pos)
{
    const int index = FindZoneForPos(pos);
    if (index >= 0) {
        m_zones.ObjectAt(index + 1).reservedUntil = level.inttime + 600;
    }
}

float BotBeliefMap::PatrolCost(Vector from, Vector to) const
{
    const int index = FindZoneForPos(to);
    const bool reserved = index >= 0 && m_zones.ObjectAt(index + 1).reservedUntil > level.inttime;
    return std::min(.95f, caution * PatrolRisk(from, to) + (reserved ? .42f : 0.f));
}

float BotBeliefMap::PatrolRisk(Vector from, Vector to) const
{
    return RouteRisk(from, to);
}

void BotBeliefMap::RecordDamage(const Vector& here, const Event& ev, bool fatal)
{
    BotBeliefs::Point incoming {};
    if (ev.NumArgs() >= 9 && ev.GetFloat(2) > 0) {
        const int cause = ev.GetInteger(9);
        if (cause == MOD_BULLET || cause == MOD_FAST_BULLET || cause == MOD_SHOTGUN) {
            const Vector direction = ev.GetVector(5);
            incoming = {direction.x, direction.y, 0};
        }
    }
    match.Hurt({here.x, here.y, here.z}, level.inttime, fatal, incoming);
}

float BotBeliefMap::RouteRisk(const Vector& from, const Vector& to) const
{
    return match.Risk({from.x, from.y, from.z}, {to.x, to.y, to.z}, level.inttime);
}

/*
====================
SeedFromSpawnPoints

// Added in OPM
//  Seed the belief map with low belief at enemy spawn points so bots
//  patrol toward likely spawn areas even before hearing anything.
//  In team games, seeds only opposing team spawns.
//  In FFA, seeds all deathmatch spawns (everyone is an enemy).
====================
*/
void BotBeliefMap::SeedFromSpawnPoints(Player *player)
{
    if (!m_bInitialized || !player) {
        return;
    }

    // Score the next patrol from the new spawn, including any recent danger.
    m_iCurrentTargetZone = -1;
    const float spawnBelief = 0.8f;

    teamtype_t botTeam = player->GetTeam();

    if (g_gametype->integer >= GT_TEAM && botTeam >= TEAM_ALLIES) {
        // Team game: seed enemy team spawn points
        DM_Team *enemyTeam;
        if (botTeam == TEAM_ALLIES) {
            enemyTeam = dmManager.GetTeamAxis();
        } else {
            enemyTeam = dmManager.GetTeamAllies();
        }

        for (int i = 1; i <= enemyTeam->m_spawnpoints.NumObjects(); i++) {
            PlayerStart *spawn    = enemyTeam->m_spawnpoints.ObjectAt(i);
            int          zoneIndex = FindZoneForPos(spawn->origin);
            // Seed all spawn points regardless of m_bForbidSpawns — disabled
            // spawns may be enabled later (objective mode) and still represent
            // likely enemy positions the bot should be aware of.
            AddBelief(zoneIndex, spawnBelief);
        }
    } else {
        // FFA: seed all deathmatch spawns except our own zone
        DM_Team *freeForAll = dmManager.GetTeamAllies();
        int      myZone     = FindZoneForPos(player->origin);

        for (int i = 1; i <= freeForAll->m_spawnpoints.NumObjects(); i++) {
            PlayerStart *spawn    = freeForAll->m_spawnpoints.ObjectAt(i);
            int          zoneIndex = FindZoneForPos(spawn->origin);
            // Skip the zone the bot is currently in
            if (zoneIndex != myZone) {
                AddBelief(zoneIndex, spawnBelief);
            }
        }
    }
}

/*
====================
ClearZone

Mark a zone as visually confirmed empty.
====================
*/
void BotBeliefMap::ClearZone(Vector pos)
{
    if (!m_bInitialized) {
        return;
    }

    int zoneIndex = FindZoneForPos(pos);
    if (zoneIndex < 0 || zoneIndex >= m_zones.NumObjects()) {
        return;
    }

    BeliefZone& zone    = m_zones.ObjectAt(zoneIndex + 1);
    zone.belief         = 0.0f;
    zone.lastUpdateTime = level.inttime;
}

/*
====================
ClearZonesVisibleFrom

Periodic visibility sweep: clear belief for zones the bot can currently see
are empty. Only checks a subset of zones per call to avoid per-frame cost.
====================
*/
void BotBeliefMap::ClearZonesVisibleFrom(Player *player, float fov)
{
    if (!m_bInitialized || !player) {
        return;
    }

    // Check a rolling window of zones each frame to spread cost
    int count = Q_min(8, m_zones.NumObjects());

    for (int n = 0; n < count; n++) {
        int i = ((m_iVisClearIndex + n) % m_zones.NumObjects());

        BeliefZone& zone = m_zones.ObjectAt(i + 1);
        if (zone.belief <= 0.0f || !zone.hasInvestigatePos) {
            continue;
        }

        if (player->CanSee(zone.investigatePos, fov, 2048, false)) {
            zone.belief         = 0.0f;
            zone.lastUpdateTime = level.inttime;
        }
    }

    m_iVisClearIndex = (m_iVisClearIndex + count) % Q_max(1, m_zones.NumObjects());
}

/*
====================
GetBestZone

Return the index of the best zone to investigate, considering both
belief level and distance from the bot. Uses hysteresis to prevent
flip-flopping between zones.

Score = belief * distanceFactor
Where distanceFactor favors closer zones (1.0 at 0 distance, 0.3 at max distance)
====================
*/
int BotBeliefMap::GetBestZone(Vector myPos)
{
    if (!m_bInitialized) {
        return -1;
    }

    // Hysteresis: if we have a current target and it still has belief, stick with it
    // for a minimum time to avoid flip-flopping
    if (m_iCurrentTargetZone >= 0 && m_iCurrentTargetZone < m_zones.NumObjects()) {
        const BeliefZone& currentZone = m_zones.ObjectAt(m_iCurrentTargetZone + 1);
        if (currentZone.hasInvestigatePos && currentZone.belief >= g_bot_belief_min_patrol->value
            && level.inttime < m_iTargetLockTime) {
            return m_iCurrentTargetZone;
        }
    }

    float minBelief = g_bot_belief_min_patrol->value;
    int   bestIndex = -1;
    float bestScore = 0.0f;

    // Calculate max distance for normalization (diagonal of world)
    float worldWidth  = m_vWorldMaxs.x - m_vWorldMins.x;
    float worldHeight = m_vWorldMaxs.y - m_vWorldMins.y;
    float maxDist     = sqrtf(worldWidth * worldWidth + worldHeight * worldHeight);

    for (int i = 1; i <= m_zones.NumObjects(); i++) {
        const BeliefZone& zone = m_zones.ObjectAt(i);
        if (!zone.hasInvestigatePos || zone.belief < minBelief) {
            continue;
        }

        // Calculate distance factor: closer zones score higher
        // Range: 1.0 (at bot position) to 0.3 (at max distance)
        Vector delta     = zone.centroid - myPos;
        delta.z          = 0; // 2D distance
        float dist       = delta.length();
        float distFactor = 1.0f - (dist / maxDist) * 0.7f;

        float score = zone.belief * distFactor * (1 - PatrolCost(myPos, zone.investigatePos));

        if (score > bestScore) {
            bestScore = score;
            bestIndex = i - 1;
        }
    }

    // Update hysteresis state if we found a new target
    if (bestIndex >= 0 && bestIndex != m_iCurrentTargetZone) {
        m_iCurrentTargetZone = bestIndex;
        // Lock to this target for 2-4 seconds
        m_iTargetLockTime = level.inttime + 2000 + (int)G_Random(2000);
    }

    return bestIndex;
}

/*
====================
GetBeliefAtPos

Return the belief value at a given position.
====================
*/
float BotBeliefMap::GetBeliefAtPos(Vector pos) const
{
    if (!m_bInitialized) {
        return 0.0f;
    }

    int zoneIndex = FindZoneForPos(pos);
    if (zoneIndex < 0 || zoneIndex >= m_zones.NumObjects()) {
        return 0.0f;
    }

    return m_zones.ObjectAt(zoneIndex + 1).belief;
}

/*
====================
GetHighestBeliefDir

Return the direction from myPos toward the best zone.
Returns vec_zero if no zone has significant belief.
====================
*/
Vector BotBeliefMap::GetHighestBeliefDir(Vector myPos)
{
    int bestIndex = GetBestZone(myPos);
    if (bestIndex < 0) {
        return vec_zero;
    }

    Vector dir = m_zones.ObjectAt(bestIndex + 1).investigatePos - myPos;
    dir.z      = 0;
    VectorNormalize(dir);
    return dir;
}

/*
====================
GetHighestBeliefPos

Return the grounded investigation point of the best zone.
Returns vec_zero if no zone has significant belief.
====================
*/
Vector BotBeliefMap::GetHighestBeliefPos(Vector myPos)
{
    int bestIndex = GetBestZone(myPos);
    if (bestIndex < 0) {
        return vec_zero;
    }

    return m_zones.ObjectAt(bestIndex + 1).investigatePos;
}

int BotBeliefMap::GetZoneCount() const
{
    return m_zones.NumObjects();
}

const Container<BeliefZone>& BotBeliefMap::GetZones() const
{
    return m_zones;
}

bool BotBeliefMap::IsInitialized() const
{
    return m_bInitialized;
}
