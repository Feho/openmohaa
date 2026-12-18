#include "playerbot_travel.h"
#include <cmath>

namespace BotLearn
{
    void Travel::Interrupt()
    {
        plan.reset();
        edges.clear();
        last = Action::None;
    }

    MotionRequest
    Travel::Advance(const Model& model, Query q, const TravelFrame& f, uint32_t& seed, const Clearance& clear)
    {
        if (!clear || q.target || !q.weapon || model.rules != q.rules || !model.gestures.Count() || f.dt <= 0
            || f.dt > 200 || !(f.speed > 0) || !std::isfinite(f.tangent)
            || (plan
                && (plan->gesture.weapon != q.weapon || f.now <= lastFrame || f.now - lastFrame > 200
                    || std::abs(std::remainder(f.tangent - basis, 360.f)) > 25
                    || (plan->gesture.key.phase == Phase::Investigate) != (q.key.phase == Phase::Investigate)))) {
            Interrupt();
            return {};
        }
        if (!plan) {
            if (f.leaning || f.now < nextSearch) {
                return {};
            }
            auto draw = [&]()
            {
                seed = 1664525u * seed + 1013904223u;
                return float(seed >> 8) / 16777216.f;
            };
            nextSearch = f.now + 350 + int(draw() * 100);
            Key key {q.key.family, q.weapon, q.key.phase, last};
            key.pressure = 1;
            float gate   = draw();
            // A plan here must leave the entry point, so a hold or a retreat never qualifies.
            constexpr uint32_t wanted = Mask(Action::Advance, Action::Strafe, Action::Turn, Action::Duck, Action::Lean);
            q.key.action              = model.SampleTransition(key, gate, draw(), wanted, model.gestures.Usable(q));
            // Jump decisions belong to path execution, including the edge and landing probes.
            if (q.key.action == Action::None || q.key.action == Action::Jump || q.key.action >= Action::Fire
                || (f.posture && q.key.action == Action::Lean)) {
                return {};
            }
            q.features.previous = last;
            q.lastId            = previous;
            plan                = model.gestures.Adapt(
                q,
                seed,
                [&](const Step& a, const Step& b, bool end)
                {
                    return b.grounded && !b.jump && !b.reloading && b.stance <= 1 && !(b.held & 3)
                        && std::abs(b.height - a.height) <= 18 && std::abs(b.lateral) <= 48 && b.along >= -4
                        && std::abs(b.pitch) <= 45 && (!end || b.along >= 8) && clear(a, b, end);
                }
            );
            if (!plan) {
                return {};
            }
            basis    = f.tangent;
            entry    = f.origin;
            start    = f.now;
            previous = plan->gesture.id;
            last     = q.key.action;
        }
        lastFrame = f.now;
        auto step = plan->Advance(f.now - start + f.dt, edges);
        if (!step) {
            Interrupt();
            return {};
        }
        // The next sample is cumulative in the entry frame. Correct only small tracking errors.
        float rad = basis * .017453293f;
        float dx = f.origin.x - entry.x, dy = f.origin.y - entry.y;
        step->along -= std::cos(rad) * dx + std::sin(rad) * dy;
        step->lateral -= std::sin(rad) * dx - std::cos(rad) * dy;
        step->height -= f.origin.z - entry.z;
        float distance = std::hypot(step->along, step->lateral);
        float limit    = f.speed * f.dt * .001f;
        if (!(distance <= limit + 24 && step->along >= -2 && std::abs(step->height) <= 18)) {
            Interrupt();
            return {};
        }
        if (distance > limit) {
            step->along *= limit / distance;
            step->lateral *= limit / distance;
        }
        Step here;
        here.stance = q.stance;
        if (!clear(here, *step, true)) {
            Interrupt();
            return {};
        }
        // Only continuous locomotion controls survive. Never replay a crossed attack, use or equipment edge.
        step->held &= 4 | 16 | 32;
        if (plan->next == plan->gesture.steps.size()) {
            plan.reset();
        }
        return {previous, basis, *step};
    }
} // namespace BotLearn
