#include "playerbot_posture.h"
#include <algorithm>
#include <cmath>

namespace BotLearn
{
    namespace
    {
        constexpr uint32_t LeanLeft = 1u << 4, LeanRight = 1u << 5;
        // Gestures near the two-second extraction limit were still going on.
        constexpr int    Cut = 1900, LongestPosture = 8000, SameSide = 4000;
        constexpr size_t Enough = 4;

        using Examples = std::vector<std::shared_ptr<const Gesture>>;

        float Mean(const Examples& examples)
        {
            float total = 0, ended = 0;
            for (const auto& g : examples) {
                total += g->steps.back().ms;
                ended += g->steps.back().ms < Cut;
            }
            return total / std::max(1.f, ended);
        }

        int LeanSide(const Gesture& g)
        {
            int sum = 0;
            for (size_t i = 1; i < g.steps.size(); ++i) {
                const auto held = g.steps[i - 1].held;
                sum += (g.steps[i].ms - g.steps[i - 1].ms) * (bool(held & LeanRight) - bool(held & LeanLeft));
            }
            return (sum > 0) - (sum < 0);
        }

        // Sideways travel relative to the view at entry. The recorded basis can follow the movement instead.
        int Drift(const Gesture& g)
        {
            const auto& end   = g.steps.back();
            const float yaw   = g.steps.front().yaw * .01745329252f;
            const float right = end.along * std::sin(yaw) + end.lateral * std::cos(yaw);
            return std::abs(right) * 1000 < 40.f * end.ms ? 0 : right > 0 ? 1 : -1;
        }

        // Mean angle from the direction of movement to the view while moving diagonally or sideways.
        float ViewAngle(const Gesture& g)
        {
            float sum[2] {}, time[2] {};
            for (size_t i = 1; i < g.steps.size(); ++i) {
                const auto& a  = g.steps[i - 1];
                const auto& b  = g.steps[i];
                const float dt = b.ms - a.ms, along = b.along - a.along, right = b.lateral - a.lateral;
                if (dt <= 0 || std::hypot(along, right) * 1000 < 60 * dt) {
                    continue;
                }
                const float view  = a.yaw + std::remainder(b.yaw - a.yaw, 360.f) / 2;
                const float angle = std::remainder(view + std::atan2(right, along) / .01745329252f, 360.f);
                if (std::abs(angle) >= 20 && std::abs(angle) <= 115) {
                    sum[angle > 0] += angle * dt;
                    time[angle > 0] += dt;
                }
            }
            const int side = time[1] > time[0];
            return time[side] >= 300 ? std::clamp(sum[side] / time[side], -90.f, 90.f) : 0;
        }
    } // namespace

    bool Posture::Advance(const Model& model, const Key& key, int now, uint32_t& seed, bool travelling)
    {
        // A lean carries over between travel and combat. Sidesteps mean something different in each.
        const bool lapsed = !Current(now) || family != key.family || (!lean && travel != travelling);
        if (!lapsed && now < until) {
            last = now;
            return true;
        }
        if (lean) {
            side     = lean;
            leanedAt = lapsed ? last : now;
        }
        lean = strafe = 0;
        angle         = 0;
        last          = -1;

        const auto estimate = model.Query(key);
        if (estimate.confidence < .2f) {
            return false;
        }
        // A targeted example ends when the target leaves sight, so it says little about how long a lean lasts.
        // Leaning is a personal habit. Borrow it from other weapons when this class has few examples.
        auto leans = model.gestures.Examples(Action::Lean, key.family, true);
        if (leans.size() < Enough) {
            leans = model.gestures.Examples(Action::Lean, 0, true);
        }
        auto  strafes = model.gestures.Examples(Action::Strafe, key.family, travelling);
        float lasting = 1;
        if (travelling) {
            // Turning the view for a brief tap of a strafe key would shake it.
            auto keep = [&]()
            {
                float all = 0, kept = 0;
                for (const auto& g : strafes) {
                    all += g->steps.back().ms;
                }
                std::erase_if(strafes, [](const auto& g) { return g->steps.back().ms < 600 || !ViewAngle(*g); });
                for (const auto& g : strafes) {
                    kept += g->steps.back().ms;
                }
                lasting = all > 0 ? kept / all : 0;
            };
            keep();
            if (strafes.size() < Enough) {
                strafes = model.gestures.Examples(Action::Strafe, 0, true);
                keep();
            }
        }
        const auto holds   = model.gestures.Examples(Action::Hold, key.family, false);
        if (leans.size() < Enough || strafes.size() < Enough || holds.size() < Enough) {
            return false;
        }

        auto draw = [&]()
        {
            seed = 1664525u * seed + 1013904223u;
            return float(seed >> 8) / 16777216.f;
        };
        // Shares of time divided by duration tell how often each posture begins. After a break, join in the middle of
        // one, so the shares apply directly. Otherwise short encounters would hardly ever show a long lean.
        const auto&     p      = estimate.probability;
        auto            share  = [&](Action action) { return p[size_t(action)]; };
        const Examples *pool[] = {&leans, &strafes, &holds};
        const float     rate[] = {
            share(Action::Lean) / (lapsed ? 1 : Mean(leans)),
            lasting * share(Action::Strafe) / (lapsed ? 1 : Mean(strafes)),
            (share(Action::Hold) + share(Action::Advance) + share(Action::Retreat) + share(Action::Turn)
             + share(Action::Duck))
                / (lapsed ? 1 : Mean(holds))
        };
        const float total = rate[0] + rate[1] + rate[2];
        if (!(total > 0)) {
            return false;
        }
        const float roll   = draw() * total;
        const int   kind   = roll < rate[0] ? 0 : roll < rate[0] + rate[1] ? 1 : 2;
        auto        sample = [&]() -> const Gesture&
        {
            const auto& from = *pool[kind];
            return *from[std::min(from.size() - 1, size_t(draw() * from.size()))];
        };
        const Gesture *example = &sample();
        if (kind == 0) {
            lean = LeanSide(*example);
            // Only change sides after standing upright for a while.
            if (side && leanedAt >= 0 && now - leanedAt < SameSide) {
                lean = side;
            }
            strafe = Drift(*example);
        } else if (kind == 1 && travelling) {
            angle = ViewAngle(*example);
        } else if (kind == 1) {
            strafe = Drift(*example);
        }
        int length = example->steps.back().ms;
        while (example->steps.back().ms >= Cut && length < LongestPosture) {
            example = &sample();
            length += example->steps.back().ms;
        }
        until  = now + std::min(length, LongestPosture);
        family = key.family;
        last   = now;
        since  = now;
        travel = travelling;
        return true;
    }

    float GlideView::Advance(float wanted, float pathYaw, int now)
    {
        const int dt = now - last;
        if (last < 0 || dt < 0 || dt > 200) {
            offset = spent = 0;
            goal           = 0;
            path           = pathYaw;
        }
        if (wanted != goal) {
            goal  = wanted;
            spent = 0;
        }
        const float turn = std::remainder(pathYaw - path, 360.f);
        path             = pathYaw;
        if (turn * offset > 0) {
            const float used = std::copysign(std::min(std::abs(turn), std::abs(offset)), offset);
            offset -= used;
            spent += turn * goal > 0 ? used : 0;
        }
        const float aim   = std::abs(spent) < std::abs(goal) ? goal - spent : 0;
        const float limit = last < 0 || dt < 0 || dt > 200 ? 0 : .15f * dt;
        offset += std::clamp(aim - offset, -limit, limit);
        last = now;
        return offset;
    }
} // namespace BotLearn
