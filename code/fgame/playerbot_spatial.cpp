#include "playerbot_spatial.h"
#include "g_local.h"
#include "entity.h"
#include "level.h"
#include "navigation_path.h"

namespace BotSpatial
{
    static QueryBudget budget;

    void Reset()
    {
        budget = {};
    }

    Stats GetStats()
    {
        return budget.GetStats();
    }

    bool TryReserve(unsigned traces)
    {
        return budget.TryReserve(level.framenum, traces);
    }

    trace_t Trace(
        const Vector& start,
        const Vector& mins,
        const Vector& maxs,
        const Vector& end,
        const Entity *pass,
        int           mask,
        qboolean      cylindrical,
        const char   *reason,
        qboolean      deep
    )
    {
        budget.RecordTrace(level.framenum);
        return G_Trace(start, mins, maxs, end, pass, mask, cylindrical, reason, deep);
    }

    trace_t Sight(const Vector& from, const Vector& to, const Entity *pass, const char *reason)
    {
        return Trace(from, vec_zero, vec_zero, to, pass, MASK_SOLID, qfalse, reason);
    }

    bool CanReach(
        IPather&                   pather,
        const Vector&              from,
        const Vector&              to,
        const PathSearchParameter& parameters,
        float                     *length
    )
    {
        budget.RecordPath(level.framenum);
        return pather.TestPath(from, to, parameters, length);
    }
} // namespace BotSpatial
