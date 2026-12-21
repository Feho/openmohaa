#include "playerbot_cover_query.h"
#include "g_local.h"
#include "player.h"
#include "playerbot_spatial.h"
#include "playerbot_tactical_map.h"
#include <cmath>

namespace BotCover
{
    namespace
    {
        constexpr float Radius = 144.f;

        struct Probe {
            Player&       player;
            const Vector& threat;
            Vector        spot;

            bool Reserve(unsigned traces) const { return BotSpatial::TryReserve(traces); }

            bool Reachable()
            {
                const Vector origin = player.origin;
                const Vector delta  = spot - origin;
                if (delta.lengthSquared() > Radius * Radius || std::fabs(delta.z) > STEPSIZE) {
                    return false;
                }

                // Keep a standing hull clear during the approach, even if the
                // bot will duck at the destination. Reject jumps and drop-offs.
                auto hull = [&](const Vector& from, const Vector& to)
                {
                    return BotSpatial::Trace(
                        from,
                        player.mins,
                        Vector(MAXS_X, MAXS_Y, MAXS_Z),
                        to,
                        &player,
                        MASK_PLAYERSOLID | CONTENTS_BOTCLIP,
                        qtrue,
                        "BotCoverApproach"
                    );
                };
                const auto move = hull(origin, spot);
                if (move.startsolid || move.allsolid || move.fraction < 1) {
                    return false;
                }
                for (int step = 1; step <= 3; ++step) {
                    const Vector at     = origin + delta * (step / 3.f);
                    const auto   ground = hull(at, at - Vector(0, 0, STEPSIZE));
                    if (ground.startsolid || ground.allsolid || ground.fraction == 1
                        || ground.plane.normal[2] < MIN_WALK_NORMAL || (ground.contents & CONTENTS_BODY)) {
                        return false;
                    }
                    if (step == 3) {
                        spot = ground.endpos;
                    }
                }
                return true;
            }

            bool CanStand() const
            {
                const auto hit = BotSpatial::Trace(
                    spot,
                    player.mins,
                    Vector(MAXS_X, MAXS_Y, MAXS_Z),
                    spot,
                    &player,
                    MASK_PLAYERSOLID | CONTENTS_BOTCLIP,
                    qtrue,
                    "BotPeekStand"
                );
                return !hit.startsolid && !hit.allsolid && hit.fraction == 1;
            }

            bool CanLook(int side) const
            {
                Vector eye = spot + Vector(0, 0, DEFAULT_VIEWHEIGHT);
                if (side) {
                    Vector right;
                    Vector(0, player.GetViewAngles()[YAW], 0).AngleVectors(nullptr, &right);
                    const Vector box(6, 6, 6);
                    // A 40 degree lean about the camera pivot moves the eye 18 units across and 6 down.
                    const Vector end = eye + right * (18.f * side) - Vector(0, 0, 6);
                    const auto   sweep =
                        BotSpatial::Trace(eye, vec_zero - box, box, end, &player, MASK_SOLID, qfalse, "BotPeekHead");
                    if (sweep.startsolid || sweep.allsolid || sweep.fraction < 1) {
                        return false;
                    }
                    eye = end;
                }
                // A clear line to the remembered point says nothing about an
                // enemy still being there. Only perception can reacquire it.
                const auto ray = BotSpatial::Trace(
                    eye, vec_zero, vec_zero, threat, &player, MASK_SOLID & ~CONTENTS_BODY, qfalse, "BotPeekSight"
                );
                return !ray.startsolid && !ray.allsolid && ray.fraction == 1;
            }

            bool Hidden(bool crouch, bool head) const
            {
                const float  height = crouch ? CROUCH_VIEWHEIGHT : DEFAULT_VIEWHEIGHT;
                const Vector start  = spot + Vector(0, 0, head ? height : height * .65f);
                const auto   hit    = BotSpatial::Trace(
                    start,
                    vec_zero,
                    vec_zero,
                    threat,
                    &player,
                    MASK_SOLID & ~(CONTENTS_BODY | CONTENTS_FENCE),
                    qfalse,
                    "BotCoverSight"
                );
                // A distant wall near the remembered contact is not local protection.
                return !hit.startsolid && !hit.allsolid && hit.fraction < 1
                    && (Vector(hit.endpos) - start).lengthSquared() <= 96.f * 96.f;
            }
        };
    } // namespace

    Result Find(Player& player, const Vector& threat, Vector& goal, bool& crouch, unsigned offset)
    {
        Vector forward    = threat - player.origin;
        forward.z         = 0;
        const float range = forward.lengthXY();
        if (range < 1) {
            return Result::None;
        }
        forward           = forward * (1.f / range);
        const Vector side = Vector(-forward.y, forward.x, 0) * (offset % 2 ? -1.f : 1.f);
        Probe        probe {player, threat, player.origin};
        auto         test = [&](const Vector& spot)
        {
            probe.spot          = spot;
            const Result result = Evaluate(probe, crouch);
            if (result == Result::Found) {
                goal = probe.spot;
            }
            return result;
        };

        // Duck in place before crossing open ground. Cached and local points
        // pass the same checks against the current doors and obstacles.
        Result result = test(player.origin);
        // A visible target and a blocked eye ray can coexist at a railing.
        // Standing still here would just suppress the bot's own fire.
        if (result == Result::Deferred
            || (result == Result::Found && crouch && player.viewheight > CROUCH_VIEWHEIGHT)) {
            return result;
        }
        Vector candidate;
        bool   low;
        if (BotTacticalMap::Cover(player.origin, threat, Radius, candidate, low)) {
            result = test(candidate);
            if (result != Result::None) {
                return result;
            }
        }
        for (const Vector& delta :
             {side * 48, side * -48, side * 96 - forward * 48, side * -96 - forward * 48, forward * -96}) {
            result = test(player.origin + delta);
            if (result != Result::None) {
                return result;
            }
        }
        return Result::None;
    }

    Result Peek(Player& player, const Vector& threat, bool crouch, int& lean)
    {
        Probe probe {player, threat, player.origin};
        return EvaluatePeek(probe, crouch, lean);
    }

    Result Recheck(Player& player, const Vector& threat, const Vector& goal, bool crouch)
    {
        Probe probe {player, threat, goal};
        if (!probe.Reserve(2)) {
            return Result::Deferred;
        }
        return Protected(probe, crouch) ? Result::Found : Result::None;
    }
} // namespace BotCover
