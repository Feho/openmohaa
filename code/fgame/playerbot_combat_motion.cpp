#include "playerbot_combat_motion.h"
#include <algorithm>
#include <cmath>

namespace BotLearn
{
    void Motion::Interrupt()
    {
        plan.reset();
        edges.clear();
        last = Action::None;
    }

    MotionRequest Motion::Fail(int now)
    {
        if (plan && cover) {
            ++failedPeeks;
        }
        Interrupt();
        nextSearch = now + (++failures >= 2 ? 1500 : 350);
        return {};
    }

    MotionRequest Motion::Advance(
        const Model& model, Query q, const MotionFrame& f, uint32_t& seed, const Clearance& clear, const Sight& sight
    )
    {
        if (!clear || !q.target || !q.weapon || model.rules != q.rules || f.dt <= 0 || f.dt > 200 || f.speed <= 0
            || (plan
                && (q.weapon != plan->gesture.weapon || f.now < lastFrame || f.now - lastFrame > 200
                    || (!f.visible && !cover) || (f.hit && plan->gesture.key.phase != Phase::Evade)))) {
            Interrupt();
            return {};
        }
        if (!plan) {
            if (!f.visible || f.leaning || f.now < nextSearch || model.buckets.empty()) {
                return {};
            }
            auto draw = [&]()
            {
                seed = 1664525u * seed + 1013904223u;
                return float(seed >> 8) / 16777216.f;
            };
            nextSearch = f.now + 320 + int(draw() * 60);
            if (f.hit) {
                q.key.phase = Phase::Evade;
            } else if (draw() < .3f) {
                q.key.phase = Phase::Cover;
            }
            Key key {q.key.family, q.weapon, q.key.phase, last};
            key.range    = q.features.range < 256 ? 1 : q.features.range < 1024 ? 2 : 3;
            key.pressure = f.hit ? 2 : 1;
            float gate   = draw();
            // Reloads and switches keep their learned rate. They can run without an example.
            constexpr uint32_t wanted = Mask(
                Action::Hold, Action::Advance, Action::Retreat, Action::Strafe, Action::Duck, Action::Lean, Action::Fire
            );
            q.key.action = model.SampleTransition(key, gate, draw(), wanted, model.gestures.Usable(q));
            if (q.key.action == Action::None || q.key.action == Action::Jump || q.key.action == Action::Turn
                || (f.posture && q.key.action == Action::Lean)) {
                return {};
            }
            q.features.previous = last;
            q.lastId            = previous;
            bool triedRoute     = false;
            plan                = model.gestures.Adapt(
                q,
                seed,
                [&](const Step& a, const Step& b, bool end)
                {
                    triedRoute = true;
                    Step check = b;
                    check.yaw  = f.view - f.bearing;
                    return b.grounded && !b.jump && b.stance <= 1 && std::abs(b.height) <= 8 && clear(a, check, end);
                }
            );
            if (!plan) {
                if (triedRoute) {
                    return Fail(f.now);
                }
                // A reload can outlast the capture window. Use the transition without borrowing any movement.
                if (q.key.action == Action::Reload || q.key.action == Action::Switch) {
                    nextSearch = f.now + 1500;
                    MotionRequest request;
                    request.equipment = q.key.action;
                    request.pauseFire = true;
                    return request;
                }
                return {};
            }
            progressAt  = f.now;
            progressX   = f.x;
            progressY   = f.y;
            started     = f.now;
            x           = f.x;
            y           = f.y;
            basis       = f.bearing;
            stage       = Stage::Entry;
            previous    = plan->gesture.id;
            last        = q.key.action;
            auto& steps = plan->gesture.steps;
            cover       = false;
            if (!ExhaustedPeeks() && sight
                && (last == Action::Strafe || last == Action::Retreat || last == Action::Duck)
                && sight(steps.front())) {
                // Stop a longer move just behind cover, one pose past the first hidden one.
                for (size_t i = 1; i < steps.size(); ++i) {
                    const float away = std::hypot(steps[i].along, steps[i].lateral);
                    if (away > 144) {
                        break;
                    }
                    if (away >= 24 && !sight(steps[i])) {
                        if (i + 1 < steps.size() && !sight(steps[i + 1])
                            && std::hypot(steps[i + 1].along, steps[i + 1].lateral) <= 144) {
                            ++i;
                        }
                        cover = i + 1 == steps.size() || Shorten(plan->gesture, i + 1);
                        break;
                    }
                }
            }
        }

        lastFrame             = f.now;
        const auto&   end     = plan->gesture.steps.back();
        const int     elapsed = f.now - started;
        float         angle   = basis * .01745329252f;
        float         c = std::cos(angle), s = std::sin(angle);
        float         along = (f.x - x) * c + (f.y - y) * s, lateral = (f.x - x) * s - (f.y - y) * c;
        MotionRequest out;
        out.id     = previous;
        out.basis  = basis;
        auto& step = out.step;
        if (stage == Stage::Entry) {
            auto current = plan->Advance(elapsed, edges);
            if (!current) {
                return Fail(f.now);
            }
            step = *current;
            for (auto& edge : edges) {
                if (edge.reloading && last == Action::Reload) {
                    out.equipment = Action::Reload;
                }
            }
            // Switch observations name the entry gun only. Request an inventory choice once.
            if (last == Action::Switch) {
                out.equipment = Action::Switch;
            }
            if (last == Action::Reload || last == Action::Switch) {
                out.pauseFire = true;
            }
            if (plan->next == plan->gesture.steps.size()) {
                if (cover) {
                    stage   = Stage::Expose;
                    started = f.now;
                } else {
                    plan.reset();
                }
            }
        } else {
            // Only reverse a short checked displacement. No recorded edges survive the reversal.
            Step exposed, hidden = end;
            exposed.along   = -along;
            exposed.lateral = -lateral;
            hidden.along -= along;
            hidden.lateral -= lateral;
            if (!sight || !sight(exposed) || sight(hidden) || elapsed > 1200) {
                return Fail(f.now);
            }
            bool peeking  = stage == Stage::Expose || stage == Stage::Aim;
            step          = peeking ? Step {} : end;
            step.held     = 4;
            out.pauseFire = !peeking;
            if (stage == Stage::Aim) {
                if (elapsed >= 200) {
                    stage   = Stage::Return;
                    started = f.now;
                }
            } else if (stage == Stage::Wait) {
                if (elapsed >= 250) {
                    plan.reset();
                    nextSearch = f.now + 500;
                }
            } else if (std::hypot(step.along - along, step.lateral - lateral) < 10) {
                stage   = stage == Stage::Expose ? Stage::Aim : Stage::Wait;
                started = f.now;
            }
        }
        // Never export recorded look angles or trigger states to the controller.
        step.pitch = step.yaw = 0;
        step.held &= ~3u;
        step.pressed &= ~3u;
        step.released &= ~3u;
        step.along -= along;
        step.lateral -= lateral;
        step.height    = 0;
        float distance = std::hypot(step.along, step.lateral);
        if (distance < 8 || std::hypot(f.x - progressX, f.y - progressY) >= 4) {
            progressX  = f.x;
            progressY  = f.y;
            progressAt = f.now;
        }
        if ((distance > 72 && stage == Stage::Entry) || f.now - progressAt > 300) {
            return Fail(f.now);
        }
        float scale = std::min(1.f, f.speed * f.dt * .001f / std::max(distance, 1.f));
        step.along *= scale;
        step.lateral *= scale;
        Step from, check = step;
        from.stance = q.stance;
        check.yaw   = f.view - basis;
        if (!clear(from, check, true)) {
            return Fail(f.now);
        }
        if (out.equipment != Action::None) {
            plan.reset();
            nextSearch = f.now + 1500;
        }
        if (!plan) {
            failures = 0;
        }
        return out;
    }
} // namespace BotLearn

namespace BotLearn
{
    float FragArc::Height(float elevation, float t, float gravity)
    {
        return t * (900.f * std::sin(elevation) + 250.f - .4f * gravity * t);
    }

    std::optional<FragArc> FragArc::Solve(float horizontal, float height, float gravity)
    {
        if (!SafeDistance(horizontal) || horizontal > 1600 || !(gravity > 0) || std::abs(height) > 256) {
            return {};
        }
        // First crossing gives the low arc. Reject unreachable targets and
        // arrivals too close to the stock multiplayer fuse.
        float lo = -.8f, hi = .65f;
        for (int i = 0; i < 16; ++i) {
            float angle = (lo + hi) * .5f;
            float time  = horizontal / (900 * std::cos(angle));
            if (Height(angle, time, gravity) < height) {
                lo = angle;
            } else {
                hi = angle;
            }
        }
        float time = horizontal / (900 * std::cos(hi));
        if (!(time < 2.4f && std::abs(Height(hi, time, gravity) - height) < 1.f)) {
            return {};
        }
        return FragArc {hi, time};
    }
} // namespace BotLearn
