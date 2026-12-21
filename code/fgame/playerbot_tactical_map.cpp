#include "playerbot_tactical_map.h"
#include "g_local.h"
#include "gamecvars.h"
#include "navigation_recast_config.h"
#include "navigation_recast_helpers.h"
#include "navigation_recast_load.h"
#include "playerbot_spatial.h"
#include "DetourNavMeshQuery.h"

namespace BotTacticalMap
{
    static Cache cache;
    static int   tileIndex, polyIndex;
    static bool  complete;

    void Reset()
    {
        cache.Clear();
        tileIndex = polyIndex = 0;
        complete              = false;
    }

    bool Complete()
    {
        return complete;
    }

    int Count()
    {
        return cache.Count();
    }

    static Vector Direction(unsigned index)
    {
        constexpr float diagonal              = 0.70710678f;
        constexpr float component[Directions] = {1, diagonal, 0, -diagonal, -1, -diagonal, 0, diagonal};
        return Vector(component[index], component[(index + 6) % Directions], 0);
    }

    static void Sample(const Vector& center)
    {
        const int     mask   = (MASK_PLAYERSOLID | CONTENTS_BOTCLIP) & ~CONTENTS_BODY;
        const trace_t ground = BotSpatial::Trace(
            center + Vector(0, 0, 4),
            Vector(MINS_X, MINS_Y, MINS_Z),
            Vector(MAXS_X, MAXS_Y, MAXS_Z),
            center - Vector(0, 0, STEPSIZE),
            nullptr,
            mask,
            qfalse,
            "BotMapGround"
        );
        if (ground.startsolid || ground.allsolid || ground.fraction == 1 || ground.plane.normal[2] < MIN_WALK_NORMAL) {
            return;
        }

        const Vector stand(ground.endpos);
        const Vector eye    = stand + Vector(0, 0, DEFAULT_VIEWHEIGHT);
        const Vector crouch = stand + Vector(0, 0, CROUCH_VIEWHEIGHT);
        Survey       survey;
        for (unsigned d = 0; d < Directions; ++d) {
            const Vector dir = Direction(d);
            survey.reach[d]  = 4096 * BotSpatial::Sight(eye, eye + dir * 4096, nullptr, "BotMapSight").fraction;
            if (survey.reach[d] >= 256) {
                survey.low[d] = BotSpatial::Sight(crouch, crouch + dir * 96, nullptr, "BotMapCover").fraction < 1;
            }
        }
        cache.Offer(survey.Best({stand.x, stand.y, stand.z}));
    }

    void Advance()
    {
        if (complete || g_navigation_legacy->integer || !navigationMap.IsValid()) {
            return;
        }
        const dtNavMesh      *mesh  = navigationMap.GetNavMesh();
        const dtNavMeshQuery *query = navigationMap.GetNavMeshQuery();
        if (!mesh || !query) {
            return;
        }
        // Also bound time spent skipping empty tiles and non-ground polygons.
        int samples = 0;
        for (int work = 0; work < 64 && samples < 4 && tileIndex < mesh->getMaxTiles(); ++work) {
            const dtMeshTile *tile = mesh->getTile(tileIndex);
            if (!tile->header || polyIndex >= tile->header->polyCount) {
                ++tileIndex;
                polyIndex = 0;
                continue;
            }
            const int     index = SurveyIndex(polyIndex, tile->header->polyCount);
            const dtPoly& poly  = tile->polys[index];
            if (poly.getType() != DT_POLYTYPE_GROUND || !(poly.flags & RECAST_POLYFLAG_WALKABLE)
                || poly.vertCount < 3) {
                ++polyIndex;
                continue;
            }
            // Detour ground polygons are convex. Project their center onto the detail mesh.
            float p[3] {};
            for (int v = 0; v < poly.vertCount; ++v) {
                for (int j = 0; j < 3; ++j) {
                    p[j] += tile->verts[3 * poly.verts[v] + j] / poly.vertCount;
                }
            }
            float height;
            if (dtStatusSucceed(query->getPolyHeight(mesh->getPolyRefBase(tile) | index, p, &height))) {
                if (!BotSpatial::TryReserve(1 + 2 * Directions)) {
                    return;
                }
                p[1] = height;
                Vector center;
                ConvertRecastToGameCoord(p, center);
                Sample(center);
                ++samples;
            }
            ++polyIndex;
        }
        complete = tileIndex == mesh->getMaxTiles();
    }

    bool Cover(const Vector& origin, const Vector& threat, float radius, Vector& stand, bool& crouch)
    {
        const auto *spot = cache.Cover({origin.x, origin.y, origin.z}, {threat.x, threat.y, threat.z}, radius, crouch);
        if (!spot) {
            return false;
        }
        stand = Vector(spot->stand.x, spot->stand.y, spot->stand.z);
        return true;
    }

    bool Nearby(const Vector& origin, float radius, Vector& stand, Vector& look)
    {
        const auto *spot = cache.Next({origin.x, origin.y, origin.z}, radius);
        if (!spot) {
            return false;
        }
        stand = Vector(spot->stand.x, spot->stand.y, spot->stand.z);
        look  = Direction(spot->direction);
        return true;
    }
} // namespace BotTacticalMap
