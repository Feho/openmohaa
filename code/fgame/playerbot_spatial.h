#pragma once

#include "../qcommon/q_shared.h"
#include "playerbot_spatial_budget.h"

class Vector;
class Entity;
class IPather;
struct PathSearchParameter;

namespace BotSpatial
{
    void  Reset();
    Stats GetStats();

    // Reserve a batch before optional probes. On failure retry next frame.
    bool TryReserve(unsigned traces);

    trace_t Trace(
        const Vector& start,
        const Vector& mins,
        const Vector& maxs,
        const Vector& end,
        const Entity *pass,
        int           mask,
        qboolean      cylindrical,
        const char   *reason,
        qboolean      deep = qfalse
    );

    // Solid geometry only. Enemy visibility still requires perception checks.
    trace_t Sight(const Vector& from, const Vector& to, const Entity *pass, const char *reason);
    bool    CanReach(
           IPather&                   pather,
           const Vector&              from,
           const Vector&              to,
           const PathSearchParameter& parameters,
           float                     *length = nullptr
       );
} // namespace BotSpatial
