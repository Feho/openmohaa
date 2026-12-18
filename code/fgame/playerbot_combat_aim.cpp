#include "playerbot_combat_aim.h"
#include "playerbot_combat_model.h"
#include <algorithm>
#include <cmath>

namespace BotLearn
{
    void Reaction::Begin(int noticed, int delay)
    {
        triggerSampled = false;
        turnAt         = noticed + std::min(150, delay / 2);
        fireAt         = noticed + delay;
    }

    float Axis::Advance(float current, float target, float dt, float turnSpeed)
    {
        if (!(dt > 0)) {
            return current;
        }
        dt                       = std::min(dt, .1f);
        const float error        = std::remainder(target - current, 360.f);
        const float limit        = std::clamp(turnSpeed * 45.f, 180.f, 540.f);
        const float acceleration = limit * 10;
        const float brake        = std::sqrt(2 * acceleration * std::abs(error));
        float       desired      = std::clamp(error / dt, -std::min(limit, brake), std::min(limit, brake));
        speed += std::clamp(desired - speed, -acceleration * dt, acceleration * dt);
        return std::remainder(current + speed * dt, 360.f);
    }

    void Aim::Interrupt()
    {
        plan.reset();
        count  = 0;
        weapon = 0;
        edges.clear();
    }

    BotCapture::Point Aim::Observe(int now, BotCapture::Point point, bool headOnly, int lag)
    {
        if (headOnly != head || (count && now - history[count - 1].time > 200)) {
            Interrupt();
        }
        head = headOnly;
        if (count == history.size()) {
            std::move(history.begin() + 1, history.end(), history.begin());
            --count;
        }
        history[count++] = {now, point};
        size_t i         = count - 1;
        while (i && history[i].time > now - lag) {
            --i;
        }
        return history[i].point;
    }

    std::optional<Correction> Aim::Advance(const Model& model, Query q, int now, uint32_t& seed, Reaction& reaction)
    {
        if (!count || history[count - 1].time != now || !q.target || !q.weapon || model.rules != q.rules) {
            Interrupt();
            return {};
        }
        if (weapon != q.weapon || (plan && q.stance != plan->gesture.steps.front().stance)) {
            plan.reset();
            weapon = q.weapon;
        }
        if (!plan && now >= nextQuery && model.gestures.Count()) {
            nextQuery = now + 150;
            auto draw = [&]()
            {
                seed = 1664525u * seed + 1013904223u;
                return float(seed >> 8) / 16777216.f;
            };
            Key key;
            key.family = q.key.family;
            key.weapon = q.weapon;
            key.phase  = q.key.phase;
            key.range  = q.features.range < 256 ? 1 : q.features.range < 1024 ? 2 : 3;
            float gate = draw();
            // Only view angles are used, so any action with a fitting example will do.
            q.key.action = model.SampleTransition(key, gate, draw(), ~0u, model.gestures.Usable(q));
            if (q.key.action == Action::None) {
                return {};
            }
            q.lastId = previous;
            // Only consume angles and relative timing. No recorded route, stance or button is executed.
            plan = model.gestures.Adapt(
                q,
                seed,
                [&](const Step& a, const Step& b, bool)
                {
                    return std::abs(std::remainder(a.yaw + q.features.bearing, 360.f)) <= 30 && std::abs(b.pitch) <= 25
                        && std::abs(a.pitch) <= 25 && std::abs(b.yaw) <= 45;
                }
            );
            if (!plan) {
                return {};
            }
            started  = now;
            previous = plan->gesture.id;
            // A measured trigger edge can extend the initial gate, never restart an elapsed one.
            if (!reaction.Ready(now) && !reaction.triggerSampled) {
                reaction.triggerSampled = true;
                for (const auto& step : plan->gesture.steps) {
                    if (step.pressed & 1u) {
                        reaction.fireAt = std::max(reaction.fireAt, reaction.turnAt + std::min(400, int(step.ms)));
                        break;
                    }
                }
            }
        }
        if (!plan) {
            return {};
        }
        auto step = plan->Advance(now - started, edges);
        if (!step) {
            plan.reset();
            return {};
        }
        Correction result {step->yaw, head ? 0.f : step->pitch, previous};
        if (plan->next == plan->gesture.steps.size()) {
            plan.reset();
        }
        return result;
    }
} // namespace BotLearn
