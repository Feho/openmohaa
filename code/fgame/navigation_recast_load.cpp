/*
===========================================================================
Copyright (C) 2025 the OpenMoHAA team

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

/**
 * @file navigation_recast_load.cpp
 * @brief Modern navigation system using Recast and Detour.
 *
 * Parse BSP file, get surface triangles and rasterize them to create a navigation mesh.
 */

#include "g_local.h"
#include "navigation_recast_load.h"
#include "navigation_recast_load_ext.h"
#include "navigation_recast_obstacle.h"
#include "navigation_recast_path.h"
#include "navigation_recast_config.h"
#include "navigation_recast_helpers.h"
#include "navigation_recast_debug.h"
#include "../script/scriptexception.h"
#include "navigate.h"
#include "debuglines.h"
#include "level.h"

#include "Recast.h"
#include "DetourNavMesh.h"
#include "DetourNavMeshBuilder.h"
#include "DetourNavMeshQuery.h"
#include "DetourNode.h"

// Added in OPM
//  Recast navmesh disk cache (see issue #9)
#include "gamecvars.h"

static const unsigned int NAVMESH_CACHE_MAGIC   = 0x564E4D4F; // 'OMNV'
static const unsigned int NAVMESH_CACHE_VERSION = 4; // 2: walkable submodels, 3-4: brush entity areas

struct NavMeshCacheHeader {
    unsigned int    magic;
    unsigned int    version;
    int             numTiles;
    unsigned int    brushEntitiesHash;
    dtNavMeshParams params;
};

struct NavMeshCacheTileHeader {
    dtTileRef tileRef;
    int       dataSize;
};

NavigationMap navigationMap;

/// Recast build context.
class RecastBuildContext : public rcContext
{
protected:
    virtual void doResetLog() override {}

    virtual void doLog(const rcLogCategory category, const char *msg, const int len) override
    {
        gi.DPrintf("Recast (category %d): %s\n", (int)category, msg);
    }
};

/*
============
MarkBrushEntityAreas

Added in OPM
The world mesh doesn't include brush entities. Give the floor they occupy a different
area, so that polygons are split along their walls instead of going through them.
============
*/
static void MarkBrushEntityAreas(rcCompactHeightfield& chf)
{
    for (gentity_t *ent = active_edicts.next; ent != &active_edicts; ent = ent->next) {
        if (!G_IsNavigationBrushEntity(ent)) {
            continue;
        }

        // Game Y is the opposite of Recast Z
        const int minX = Q_max(0, (int)floorf((ent->r.absmin[0] + MINS_X - chf.bmin[0]) / chf.cs));
        const int maxX = Q_min(chf.width - 1, (int)ceilf((ent->r.absmax[0] + MAXS_X - chf.bmin[0]) / chf.cs));
        const int minZ = Q_max(0, (int)floorf((-ent->r.absmax[1] + MINS_Y - chf.bmin[2]) / chf.cs));
        const int maxZ = Q_min(chf.height - 1, (int)ceilf((-ent->r.absmin[1] + MAXS_Y - chf.bmin[2]) / chf.cs));

        for (int z = minZ; z <= maxZ; z++) {
            for (int x = minX; x <= maxX; x++) {
                const rcCompactCell& cell = chf.cells[x + z * chf.width];

                for (unsigned int i = cell.index; i < cell.index + cell.count; i++) {
                    if (chf.areas[i] != RC_WALKABLE_AREA) {
                        continue;
                    }

                    const Vector recastPos(
                        chf.bmin[0] + (x + 0.5f) * chf.cs,
                        chf.bmin[1] + chf.spans[i].y * chf.ch,
                        chf.bmin[2] + (z + 0.5f) * chf.cs
                    );
                    Vector position;
                    ConvertRecastToGameCoord(recastPos, position);

                    if (position[2] > ent->r.absmax[2] || position[2] + MAXS_Z < ent->r.absmin[2]) {
                        continue;
                    }

                    if (G_NavigationBrushEntityBlocks(ent, position)) {
                        chf.areas[i] = RECAST_AREA_BRUSH_ENTITY;
                    }
                }
            }
        }
    }
}

/*
============
HashBrushEntities

Added in OPM
Scripts can add brush entities, so the cached mesh is only valid for the same ones.
============
*/
static unsigned int HashBrushEntities()
{
    // The order of entities doesn't matter
    unsigned int total = 0;

    for (gentity_t *ent = active_edicts.next; ent != &active_edicts; ent = ent->next) {
        if (!G_IsNavigationBrushEntity(ent)) {
            continue;
        }

        const int values[7] = {
            ent->s.modelindex,
            (int)floorf(ent->s.origin[0] + 0.5f),
            (int)floorf(ent->s.origin[1] + 0.5f),
            (int)floorf(ent->s.origin[2] + 0.5f),
            (int)floorf(ent->r.currentAngles[0] + 0.5f),
            (int)floorf(ent->r.currentAngles[1] + 0.5f),
            (int)floorf(ent->r.currentAngles[2] + 0.5f),
        };

        unsigned int hash = 2166136261u;
        for (const int value : values) {
            hash = (hash ^ (unsigned int)value) * 16777619u;
        }
        total += hash;
    }

    return total;
}

/*
============
NavigationMap::GatherOffMeshPoints
============
*/
void NavigationMap::GatherOffMeshPoints(Container<offMeshNavigationPoint>& points, const rcPolyMesh *polyMesh)
{
    size_t i;

    //
    // Look for extensions and extend the navigation map
    //

    for (i = 1; i <= extensions.NumObjects(); i++) {
        INavigationMapExtension *navExtension = extensions.ObjectAt(i);
        navExtension->Handle(points, polyMesh);
    }
}

/*
============
NavigationMap::InitializeNavMesh
============
*/
void NavigationMap::InitializeNavMesh(RecastBuildContext& buildContext, const navMap_t& navMap)
{
    dtNavMeshParams params;
    dtStatus        status;

    params.orig[0]    = MIN_MAP_BOUNDS;
    params.orig[1]    = MIN_MAP_BOUNDS;
    params.orig[2]    = MIN_MAP_BOUNDS;
    params.tileWidth  = MAP_SIZE * NavigationMapConfiguration::recastCellSize;
    params.tileHeight = MAP_SIZE * NavigationMapConfiguration::recastCellSize;
    params.maxTiles   = 32;
    params.maxPolys   = 32768;

    navMeshDt = dtAllocNavMesh();
    status    = navMeshDt->init(&params);

    if (dtStatusFailed(status)) {
        buildContext.log(RC_LOG_ERROR, "Failed to initialize the navigation mesh");
        return;
    }

    //
    // Create the nav mesh query
    //
    navMeshQuery = dtAllocNavMeshQuery();
    status       = navMeshQuery->init(navMeshDt, MAX_PATHNODES);

    if (dtStatusFailed(status)) {
        buildContext.log(RC_LOG_ERROR, "Could not init Detour navmesh query");
        return;
    }
}

/*
============
NavigationMap::InitializeFilter
============
*/
void NavigationMap::InitializeFilter()
{
    size_t i, j;

    queryFilter = new dtQueryFilter();
    queryFilter->setExcludeFlags(RECAST_POLYFLAG_BUSY);

    for (i = 1; i <= extensions.NumObjects(); i++) {
        INavigationMapExtension *navExtension = extensions.ObjectAt(i);

        Container<ExtensionArea> areas = navExtension->GetSupportedAreas();
        for (j = 1; j <= areas.NumObjects(); j++) {
            const ExtensionArea& area = areas.ObjectAt(j);

            queryFilter->setAreaCost(area.number, area.cost);
        }
    }
}

/*
============
NavigationMap::InitializeExtensions
============
*/
void NavigationMap::InitializeExtensions()
{
    for (const ClassDef *c = ClassDef::classlist; c; c = c->next) {
        if (c != INavigationMapExtension::classinfostatic()
            && checkInheritance(INavigationMapExtension::classinfostatic(), c)) {
            extensions.AddObject(static_cast<INavigationMapExtension *>(c->newInstance()));
        }
    }
}

/*
============
NavigationMap::ClearExtensions
============
*/
void NavigationMap::ClearExtensions()
{
    size_t i;

    for (i = 1; i <= extensions.NumObjects(); i++) {
        delete extensions.ObjectAt(i);
    }

    extensions.FreeObjectList();
}

/*
============
NavigationMap::BuildDetourData
============
*/
void NavigationMap::BuildDetourData(
    RecastBuildContext&                      buildContext,
    rcPolyMesh                              *polyMesh,
    rcPolyMeshDetail                        *polyMeshDetail,
    int                                      index,
    const Container<offMeshNavigationPoint>& points
)
{
    unsigned char *navData     = NULL;
    int            navDataSize = 0;
    dtStatus       status;

    if (polyMesh->npolys < 2) {
        // Useless mesh
        return;
    }

    dtNavMeshCreateParams dtParams {0};

    dtParams.verts            = polyMesh->verts;
    dtParams.vertCount        = polyMesh->nverts;
    dtParams.polys            = polyMesh->polys;
    dtParams.polyAreas        = polyMesh->areas;
    dtParams.polyFlags        = polyMesh->flags;
    dtParams.polyCount        = polyMesh->npolys;
    dtParams.nvp              = polyMesh->nvp;
    dtParams.detailMeshes     = polyMeshDetail->meshes;
    dtParams.detailVerts      = polyMeshDetail->verts;
    dtParams.detailVertsCount = polyMeshDetail->nverts;
    dtParams.detailTris       = polyMeshDetail->tris;
    dtParams.detailTriCount   = polyMeshDetail->ntris;
    dtParams.walkableHeight   = NavigationMapConfiguration::agentHeight;
    dtParams.walkableRadius   = NavigationMapConfiguration::agentRadius;
    dtParams.walkableClimb    = NavigationMapConfiguration::agentMaxClimb;
    rcVcopy(dtParams.bmin, polyMesh->bmin);
    rcVcopy(dtParams.bmax, polyMesh->bmax);
    dtParams.cs          = NavigationMapConfiguration::recastCellSize;
    dtParams.ch          = NavigationMapConfiguration::recastCellHeight;
    dtParams.tileX       = 0;
    dtParams.tileY       = 0;
    dtParams.tileLayer   = index;
    dtParams.buildBvTree = true;

    if (points.NumObjects()) {
        dtParams.offMeshConCount = offMeshConCount = points.NumObjects();

        offMeshConVerts  = new float[6 * dtParams.offMeshConCount];
        offMeshConRad    = new float[dtParams.offMeshConCount];
        offMeshConFlags  = new unsigned short[dtParams.offMeshConCount];
        offMeshConAreas  = new unsigned char[dtParams.offMeshConCount];
        offMeshConDir    = new unsigned char[dtParams.offMeshConCount];
        offMeshConUserID = new unsigned int[dtParams.offMeshConCount];

        for (int i = 0; i < dtParams.offMeshConCount; i++) {
            const offMeshNavigationPoint& point = points.ObjectAt(i + 1);

            ConvertGameToRecastCoord(point.start, &offMeshConVerts[i * 6]);
            ConvertGameToRecastCoord(point.end, &offMeshConVerts[i * 6 + 3]);

            offMeshConRad[i]    = point.radius;
            offMeshConFlags[i]  = point.flags;
            offMeshConAreas[i]  = point.area;
            offMeshConDir[i]    = point.bidirectional ? DT_OFFMESH_CON_BIDIR : 0;
            offMeshConUserID[i] = i;
        }

        dtParams.offMeshConVerts  = offMeshConVerts;
        dtParams.offMeshConRad    = offMeshConRad;
        dtParams.offMeshConFlags  = offMeshConFlags;
        dtParams.offMeshConAreas  = offMeshConAreas;
        dtParams.offMeshConDir    = offMeshConDir;
        dtParams.offMeshConUserID = offMeshConUserID;
    }

    dtCreateNavMeshData(&dtParams, &navData, &navDataSize);

    if (points.NumObjects()) {
        delete[] offMeshConVerts;
        delete[] offMeshConRad;
        delete[] offMeshConFlags;
        delete[] offMeshConAreas;
        delete[] offMeshConDir;
        delete[] offMeshConUserID;
    }

    status = navMeshDt->addTile(navData, navDataSize, DT_TILE_FREE_DATA, 0, NULL);
    if (!dtStatusSucceed(status)) {
        buildContext.log(RC_LOG_ERROR, "Failed to create tile for navigation mesh");
    }
}

/*
============
NavigationMap::GeneratePolyMesh
============
*/
void NavigationMap::GeneratePolyMesh(
    RecastBuildContext& buildContext,
    float              *vertsBuffer,
    int                 numVertices,
    int                *indexesBuffer,
    int                 numIndexes,
    rcPolyMesh       *&       outPolyMesh,
    rcPolyMeshDetail *& outPolyMeshDetail
)
{
    Vector             minBounds, maxBounds;
    int                gridSizeX, gridSizeZ;
    const unsigned int walkableHeight =
        (int)ceilf(NavigationMapConfiguration::agentHeight / NavigationMapConfiguration::recastCellHeight);
    const unsigned int walkableClimb =
        (int)floorf(NavigationMapConfiguration::agentMaxClimb / NavigationMapConfiguration::recastCellHeight);
    const unsigned int walkableRadius =
        (int)ceilf(NavigationMapConfiguration::agentRadius / NavigationMapConfiguration::recastCellSize);
    const unsigned int maxEdgeLen =
        (int)(NavigationMapConfiguration::edgeMaxLen / NavigationMapConfiguration::recastCellSize);
    const unsigned int numTris = numIndexes / 3;

    //
    // Calculate the grid size
    //
    rcCalcBounds(vertsBuffer, numVertices, minBounds, maxBounds);
    rcCalcGridSize(minBounds, maxBounds, NavigationMapConfiguration::recastCellSize, &gridSizeX, &gridSizeZ);

    rcHeightfield *heightfield = rcAllocHeightfield();

    //
    // Rasterize polygons
    //

    rcCreateHeightfield(
        &buildContext,
        *heightfield,
        gridSizeX,
        gridSizeZ,
        minBounds,
        maxBounds,
        NavigationMapConfiguration::recastCellSize,
        NavigationMapConfiguration::recastCellHeight
    );

    unsigned char *triAreas = new unsigned char[numTris];
    memset(triAreas, 0, sizeof(unsigned char) * numTris);

    rcMarkWalkableTriangles(
        &buildContext,
        NavigationMapConfiguration::agentMaxSlope,
        vertsBuffer,
        numVertices,
        indexesBuffer,
        numTris,
        triAreas
    );
    rcRasterizeTriangles(
        &buildContext, vertsBuffer, numVertices, indexesBuffer, triAreas, numTris, *heightfield, walkableClimb
    );

    delete[] triAreas;

    //
    // Filter walkable surfaces
    //

    rcFilterLowHangingWalkableObstacles(&buildContext, walkableClimb, *heightfield);

    //rcFilterLedgeSpans(&buildContext, walkableHeight, walkableClimb, *heightfield);
    rcFilterWalkableLowHeightSpans(&buildContext, walkableHeight, *heightfield);

    // Partition walkable surfaces

    rcCompactHeightfield *compactedHeightfield = rcAllocCompactHeightfield();

    rcBuildCompactHeightfield(&buildContext, walkableHeight, walkableClimb, *heightfield, *compactedHeightfield);

    // The heightfield is not needed anymore
    rcFreeHeightField(heightfield);

    rcErodeWalkableArea(&buildContext, walkableRadius, *compactedHeightfield);

    // Added in OPM
    MarkBrushEntityAreas(*compactedHeightfield);

    rcBuildDistanceField(&buildContext, *compactedHeightfield);
    rcBuildRegions(
        &buildContext,
        *compactedHeightfield,
        0,
        Square(NavigationMapConfiguration::regionMinSize),
        Square(NavigationMapConfiguration::regionMergeSize)
    );

    //rcBuildRegionsMonotone(&buildContext, *compactedHeightfield, 0, Square(NavigationMapConfiguration::regionMinSize), Square(NavigationMapConfiguration::regionMergeSize));

    //
    // Simplify region contours
    //

    rcContourSet *contourSet = rcAllocContourSet();

    rcBuildContours(
        &buildContext, *compactedHeightfield, NavigationMapConfiguration::edgeMaxError, maxEdgeLen, *contourSet
    );

    //
    // Build polygon mesh from contours
    //

    rcPolyMesh *polyMesh = rcAllocPolyMesh();

    rcBuildPolyMesh(&buildContext, *contourSet, NavigationMapConfiguration::vertsPerPoly, *polyMesh);

    //
    // Create detail mesh to access approximate height for each polygon
    //

    rcPolyMeshDetail *polyMeshDetail = rcAllocPolyMeshDetail();

    rcBuildPolyMeshDetail(
        &buildContext,
        *polyMesh,
        *compactedHeightfield,
        NavigationMapConfiguration::recastCellSize * NavigationMapConfiguration::detailSampleDist,
        NavigationMapConfiguration::detailSampleMaxError,
        *polyMeshDetail
    );

    rcFreeCompactHeightfield(compactedHeightfield);
    rcFreeContourSet(contourSet);

    outPolyMesh       = polyMesh;
    outPolyMeshDetail = polyMeshDetail;
}

/*
============
NavigationMap::BuildRecastMesh
============
*/
void NavigationMap::BuildRecastMesh(
    RecastBuildContext& buildContext,
    const navModel_t&   model,
    const Vector&       origin,
    const Vector&       angles,
    rcPolyMesh       *&       outPolyMesh,
    rcPolyMeshDetail *& outPolyMeshDetail
)
{
    int numIndexes  = 0;
    int numVertices = 0;
    int baseVertice, baseIndice;
    int i, j;

    for (i = 1; i <= model.surfaces.NumObjects(); i++) {
        const navSurface_t& surface = model.surfaces.ObjectAt(i);

        numIndexes += surface.indices.NumObjects();
        numVertices += surface.vertices.NumObjects();
    }

    //
    // Recreate the vertice buffer so it's compatible
    // with Recast's right-handed Y-up coordinate system
    float *vertsBuffer = new float[numVertices * 3];

    baseIndice  = 0;
    baseVertice = 0;

    if (angles != vec_zero) {
        float axis[3][3];

        AnglesToAxis(angles, axis);
        for (i = 1; i <= model.surfaces.NumObjects(); i++) {
            const navSurface_t& surface = model.surfaces.ObjectAt(i);

            for (j = 0; j < surface.vertices.NumObjects(); j++) {
                const navVertice_t& inVertice = surface.vertices.ObjectAt(j + 1);
                Vector              offset;

                MatrixTransformVector(inVertice.xyz, axis, offset);
                offset += origin;

                ConvertGameToRecastCoord(offset, &vertsBuffer[baseVertice * 3 + j * 3]);
            }

            baseVertice += surface.vertices.NumObjects();
        }
    } else {
        for (i = 1; i <= model.surfaces.NumObjects(); i++) {
            const navSurface_t& surface = model.surfaces.ObjectAt(i);

            for (j = 0; j < surface.vertices.NumObjects(); j++) {
                const navVertice_t& inVertice = surface.vertices.ObjectAt(j + 1);
                const Vector        offset    = inVertice.xyz + origin;

                ConvertGameToRecastCoord(offset, &vertsBuffer[baseVertice * 3 + j * 3]);
            }

            baseVertice += surface.vertices.NumObjects();
        }
    }

    baseIndice  = 0;
    baseVertice = 0;

    int *indexesBuffer = new int[numIndexes];
    for (i = 1; i <= model.surfaces.NumObjects(); i++) {
        const navSurface_t& surface = model.surfaces.ObjectAt(i);

        const int numTris = surface.indices.NumObjects() / 3;

        for (j = 0; j < numTris; j++) {
            indexesBuffer[baseIndice + j * 3 + 0] = baseVertice + surface.indices[j * 3 + 2].indice;
            indexesBuffer[baseIndice + j * 3 + 1] = baseVertice + surface.indices[j * 3 + 1].indice;
            indexesBuffer[baseIndice + j * 3 + 2] = baseVertice + surface.indices[j * 3 + 0].indice;
        }

        baseIndice += surface.indices.NumObjects();
        baseVertice += surface.vertices.NumObjects();
    }

    //
    // Generate the mesh
    //

    rcPolyMesh       *polyMesh;
    rcPolyMeshDetail *polyMeshDetail;

    GeneratePolyMesh(buildContext, vertsBuffer, numVertices, indexesBuffer, numIndexes, polyMesh, polyMeshDetail);

    // Update poly flags from areas.
    for (int i = 0; i < polyMesh->npolys; ++i) {
        if (polyMesh->areas[i] == RC_WALKABLE_AREA || polyMesh->areas[i] == RECAST_AREA_BRUSH_ENTITY) {
            polyMesh->flags[i] = RECAST_POLYFLAG_WALKABLE;
        }
    }

    delete[] indexesBuffer;
    delete[] vertsBuffer;

    outPolyMesh       = polyMesh;
    outPolyMeshDetail = polyMeshDetail;
}

/*
============
G_Navigation_Frame
============
*/
void G_Navigation_Frame()
{
    pathMaster.Update();
    navigationMap.Update();
    navigationObstacleMap.Update();
    G_Navigation_DebugDraw();
}

/*
============
NavigationMap::NavigationMap
============
*/
NavigationMap::NavigationMap()
    : navMeshDt(NULL)
    , navMeshQuery(NULL)
    , queryFilter(NULL)
{
    validNavigation = false;
}

/*
============
NavigationMap::~NavigationMap
============
*/
NavigationMap::~NavigationMap()
{
    ClearNavigation();
}

/*
============
NavigationMap::GetNavMesh
============
*/
dtNavMesh *NavigationMap::GetNavMesh() const
{
    return navMeshDt;
}

/*
============
NavigationMap::GetNavMeshQuery
============
*/
dtNavMeshQuery *NavigationMap::GetNavMeshQuery() const
{
    return navMeshQuery;
}

/*
============
NavigationMap::GetQueryFilter
============
*/
const dtQueryFilter *NavigationMap::GetQueryFilter() const
{
    return queryFilter;
}

/*
============
NavigationMap::GetNavigationData
============
*/
const navMap_t& NavigationMap::GetNavigationData() const
{
    return navigationData.navMap;
}

/*
============
NavigationMap::Update
============
*/
void NavigationMap::Update() {}

/*
============
NavigationMap::ClearNavigation
============
*/
void NavigationMap::ClearNavigation()
{
    size_t i;

    validNavigation = false;

    pathMaster.ClearNavigation();
    navigationObstacleMap.Clear();

    if (navMeshQuery) {
        dtFreeNavMeshQuery(navMeshQuery);
        navMeshQuery = NULL;
    }

    if (navMeshDt) {
        dtFreeNavMesh(navMeshDt);
        navMeshDt = NULL;
    }

    if (queryFilter) {
        delete queryFilter;
        queryFilter = NULL;
    }

    ClearExtensions();
}

bool NavigationMap::IsValid() const
{
    return navMeshDt != NULL;
}

/*
============
NavigationMap::BuildWorldMesh
============
*/
void NavigationMap::BuildWorldMesh(RecastBuildContext& buildContext, const navMap_t& navigationMap)
{
    rcPolyMesh       *polyMesh;
    rcPolyMeshDetail *polyMeshDetail;

    BuildRecastMesh(buildContext, navigationMap.GetWorldMap(), vec_origin, vec_zero, polyMesh, polyMeshDetail);

    //
    // Create detour data
    //

    Container<offMeshNavigationPoint> points;
    GatherOffMeshPoints(points, polyMesh);

    BuildDetourData(buildContext, polyMesh, polyMeshDetail, 0, points);

    rcFreePolyMeshDetail(polyMeshDetail);
    rcFreePolyMesh(polyMesh);
}

/*
============
NavigationMap::BuildMeshesForEntities
============
*/
void NavigationMap::BuildMeshesForEntities(RecastBuildContext& buildContext, const navMap_t& navigationMap)
{
    gentity_t        *edict;
    rcPolyMesh       *polyMesh;
    rcPolyMeshDetail *polyMeshDetail;

    for (edict = active_edicts.next; edict != &active_edicts; edict = edict->next) {
        if (!edict->entity || edict->entity == world) {
            continue;
        }

        switch (edict->solid) {
        case SOLID_TRIGGER:
        default:
            continue;
        case SOLID_BSP:
            break;
        }

        if (edict->s.modelindex < 1 || edict->s.modelindex > navigationMap.GetNumSubmodels()) {
            continue;
        }

        const navModel_t& submodel = navigationMap.GetSubmodel(edict->s.modelindex - 1);
        if (!submodel.surfaces.NumObjects()) {
            // Could be a trigger
            continue;
        }

        BuildRecastMesh(buildContext, submodel, edict->entity->origin, edict->entity->angles, polyMesh, polyMeshDetail);

        BuildDetourData(buildContext, polyMesh, polyMeshDetail, edict->s.modelindex, {});

        rcFreePolyMeshDetail(polyMeshDetail);
        rcFreePolyMesh(polyMesh);
    }
}

/*
============
NavigationMap::LoadWorldMap
============
*/
void NavigationMap::LoadWorldMap(const char *mapname)
{
    RecastBuildContext buildContext;
    int                start, end;

    gi.Printf("---- Recast Navigation ----\n");

    //
    // Free up existing navigation if there is one
    //

    if (currentMap != mapname) {
        currentMap = mapname;
        ClearNavigation();
    }

    if (!sv_maxbots->integer) {
        gi.Printf("No bots, skipping navigation\n");
        return;
    }

    if (validNavigation) {
        return;
    }

    // Added in OPM
    //  Try to load a cached navmesh from disk first.
    const bool forceRebuild = g_navigation_force_rebuild && g_navigation_force_rebuild->integer != 0;
    const bool cacheEnabled = g_navigation_cache && g_navigation_cache->integer != 0;

    if (cacheEnabled && !forceRebuild) {
        start = gi.Milliseconds();
        if (LoadNavigationCache(mapname)) {
            // Extensions are needed even when loading from cache: off-mesh links are
            // already baked into the cached tiles, but the per-area costs they declare
            // are part of the query filter and must be registered again.
            InitializeExtensions();
            InitializeFilter();
            ClearExtensions();

            pathMaster.PostLoadNavigation(*this);
            navigationObstacleMap.Init();
            end = gi.Milliseconds();
            gi.Printf("Navigation mesh loaded from cache in %.03f seconds\n", (float)((end - start) / 1000.0));
            validNavigation = true;
            return;
        }
    }

    //
    // Parse the BSP file into triangles
    //

    try {
        start = gi.Milliseconds();

        navigationData.ProcessBSPForNavigation(mapname);
    } catch (const ScriptException& e) {
        gi.Printf("Failed to load BSP for navigation: %s\n", e.string.c_str());
        ClearNavigation();
        return;
    }

    end = gi.Milliseconds();

    gi.Printf("BSP file loaded and parsed in %.03f seconds\n", (float)((end - start) / 1000.0));

    //
    // Build and create the navigation mesh
    //

    InitializeExtensions();

    InitializeNavMesh(buildContext, navigationData.navMap);
    InitializeFilter();

    gi.Printf("Building the navigation mesh...\n");

    try {
        start = gi.Milliseconds();

        gi.Printf("  Building the world mesh...\n");
        BuildWorldMesh(buildContext, navigationData.navMap);

        gi.Printf("  Building meshes for entities...\n");
        // FIXME: TODO
        //  Split everything into chunks and use a tile-based approach
        //BuildMeshesForEntities(buildContext, navigationData.navMap);

    } catch (const ScriptException& e) {
        gi.Printf("Couldn't build recast navigation mesh: %s\n", e.string.c_str());
        ClearNavigation();
        return;
    }

    pathMaster.PostLoadNavigation(*this);
    navigationObstacleMap.Init();

    // Finished processing the map with extensions
    ClearExtensions();

    end = gi.Milliseconds();

    gi.Printf("Recast navigation mesh(es) generated in %.03f seconds\n", (float)((end - start) / 1000.0));

    validNavigation = true;

    // Added in OPM
    //  Persist the freshly built navmesh to disk so subsequent map loads can skip the rebuild.
    if (cacheEnabled) {
        SaveNavigationCache(mapname);
    }
}

// Added in OPM
//====
//  Recast navmesh disk cache (see issue #9)

/*
============
NavigationMap::GetCacheFileName
============
*/
str NavigationMap::GetCacheFileName(const char *mapname) const
{
    str name = mapname;
    // Strip "maps/" prefix if present
    if (!Q_stricmpn(name.c_str(), "maps/", 5)) {
        name = str(name.c_str() + 5);
    }
    // Strip ".bsp" extension if present
    const int len = name.length();
    if (len > 4 && !Q_stricmp(name.c_str() + len - 4, ".bsp")) {
        name = str(name.c_str(), 0, len - 4);
    }
    return str("navmesh/") + name + ".nav";
}

/*
============
NavigationMap::LoadNavigationCache
============
*/
bool NavigationMap::LoadNavigationCache(const char *mapname)
{
    const str   cacheFile = GetCacheFileName(mapname);
    fileHandle_t handle    = 0;
    long         length;

    // Invalidate cache if BSP is newer than the cached navmesh.
    if (gi.FS_FileNewer(mapname, cacheFile.c_str()) > 0) {
        return false;
    }

    length = gi.FS_FOpenFile(cacheFile.c_str(), &handle, qtrue, qtrue);
    if (length <= 0 || !handle) {
        if (handle) {
            gi.FS_FCloseFile(handle);
        }
        return false;
    }

    NavMeshCacheHeader header;
    if (length < (long)sizeof(header)) {
        gi.FS_FCloseFile(handle);
        return false;
    }

    gi.FS_Read(&header, sizeof(header), handle);
    if (header.magic != NAVMESH_CACHE_MAGIC || header.version != NAVMESH_CACHE_VERSION
        || header.brushEntitiesHash != HashBrushEntities()) {
        gi.FS_FCloseFile(handle);
        return false;
    }

    dtNavMesh *mesh   = dtAllocNavMesh();
    dtStatus   status = mesh->init(&header.params);
    if (dtStatusFailed(status)) {
        dtFreeNavMesh(mesh);
        gi.FS_FCloseFile(handle);
        return false;
    }

    for (int i = 0; i < header.numTiles; i++) {
        NavMeshCacheTileHeader tileHeader;
        gi.FS_Read(&tileHeader, sizeof(tileHeader), handle);
        if (tileHeader.dataSize <= 0) {
            dtFreeNavMesh(mesh);
            gi.FS_FCloseFile(handle);
            return false;
        }

        unsigned char *data = (unsigned char *)dtAlloc(tileHeader.dataSize, DT_ALLOC_PERM);
        if (!data) {
            dtFreeNavMesh(mesh);
            gi.FS_FCloseFile(handle);
            return false;
        }
        gi.FS_Read(data, tileHeader.dataSize, handle);

        status = mesh->addTile(data, tileHeader.dataSize, DT_TILE_FREE_DATA, tileHeader.tileRef, NULL);
        if (dtStatusFailed(status)) {
            dtFree(data);
            dtFreeNavMesh(mesh);
            gi.FS_FCloseFile(handle);
            return false;
        }
    }

    gi.FS_FCloseFile(handle);

    navMeshDt    = mesh;
    navMeshQuery = dtAllocNavMeshQuery();
    status       = navMeshQuery->init(navMeshDt, MAX_PATHNODES);
    if (dtStatusFailed(status)) {
        ClearNavigation();
        return false;
    }

    gi.Printf("Loaded cached navmesh from %s\n", cacheFile.c_str());
    return true;
}

/*
============
NavigationMap::SaveNavigationCache
============
*/
void NavigationMap::SaveNavigationCache(const char *mapname) const
{
    if (!navMeshDt) {
        return;
    }

    const str    cacheFile = GetCacheFileName(mapname);
    fileHandle_t handle    = gi.FS_FOpenFileWrite(cacheFile.c_str());
    if (!handle) {
        gi.Printf("Failed to open navmesh cache for writing: %s\n", cacheFile.c_str());
        return;
    }

    const dtNavMesh *constMesh = navMeshDt;

    // Count valid tiles
    int numTiles = 0;
    for (int i = 0; i < constMesh->getMaxTiles(); ++i) {
        const dtMeshTile *tile = constMesh->getTile(i);
        if (tile && tile->header && tile->dataSize > 0) {
            numTiles++;
        }
    }

    NavMeshCacheHeader header;
    header.magic    = NAVMESH_CACHE_MAGIC;
    header.version  = NAVMESH_CACHE_VERSION;
    header.numTiles = numTiles;
    header.brushEntitiesHash = HashBrushEntities();
    memcpy(&header.params, navMeshDt->getParams(), sizeof(dtNavMeshParams));
    gi.FS_Write(&header, sizeof(header), handle);

    for (int i = 0; i < constMesh->getMaxTiles(); ++i) {
        const dtMeshTile *tile = constMesh->getTile(i);
        if (!tile || !tile->header || tile->dataSize <= 0) {
            continue;
        }

        NavMeshCacheTileHeader tileHeader;
        tileHeader.tileRef  = constMesh->getTileRef(tile);
        tileHeader.dataSize = tile->dataSize;
        gi.FS_Write(&tileHeader, sizeof(tileHeader), handle);
        gi.FS_Write(tile->data, tile->dataSize, handle);
    }

    gi.FS_FCloseFile(handle);
    gi.Printf("Saved navmesh cache to %s\n", cacheFile.c_str());
}
//====

void NavigationMap::CleanUp(qboolean samemap)
{
    if (!samemap) {
        ClearNavigation();
    }
}
