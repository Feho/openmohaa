#pragma once

namespace BotSpatial
{
    // One allowance shared by all optional map analysis in a simulation frame.
    inline constexpr unsigned TraceBudget = 128;

    struct Stats {
        unsigned long long traces = 0, paths = 0;
        unsigned long long reserved = 0, deferred = 0;
        unsigned           peakTraces = 0, peakPaths = 0;
    };

    class QueryBudget
    {
        Stats    totals;
        int      frame  = -1;
        unsigned traces = 0, paths = 0, reserved = 0;

        void BeginFrame(int now)
        {
            if (frame != now) {
                frame  = now;
                traces = paths = reserved = 0;
            }
        }

    public:
        // Admit the complete sample or defer it. Required movement and visibility
        // checks are measured independently and always run.
        bool TryReserve(int now, unsigned count)
        {
            BeginFrame(now);
            if (count > TraceBudget - reserved) {
                ++totals.deferred;
                return false;
            }
            reserved += count;
            totals.reserved += count;
            return true;
        }

        void RecordTrace(int now)
        {
            BeginFrame(now);
            ++totals.traces;
            if (++traces > totals.peakTraces) {
                totals.peakTraces = traces;
            }
        }

        void RecordPath(int now)
        {
            BeginFrame(now);
            ++totals.paths;
            if (++paths > totals.peakPaths) {
                totals.peakPaths = paths;
            }
        }

        Stats GetStats() const { return totals; }
    };
} // namespace BotSpatial
