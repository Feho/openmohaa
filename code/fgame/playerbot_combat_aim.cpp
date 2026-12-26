#include "playerbot_combat_aim.h"
#include <algorithm>
#include <cmath>

namespace BotLearn
{
    void Reaction::Begin(int noticed, int delay)
    {
        turnAt = noticed + std::min(150, delay / 2);
        fireAt = noticed + delay;
    }

    void Reaction::NotBefore(int at)
    {
        const int held = std::max(0, at - turnAt);
        turnAt += held;
        fireAt += held;
    }

    int RefocusDelay(float minDelay, float concentration, float random01)
    {
        return int(220 + 300 * std::clamp(minDelay, 0.f, .5f) + 60 * (1 - concentration) + 220 * random01);
    }

    int FireThroughTime(int refocusDelay, float random01)
    {
        return int(refocusDelay * (.5f + .4f * std::clamp(random01, 0.f, 1.f)));
    }

    float Axis::Advance(float current, float target, float dt, float limit, float acceleration)
    {
        if (!(dt > 0)) {
            return current;
        }
        dt                = std::min(dt, .1f);
        const float error = std::remainder(target - current, 360.f);
        // Discrete braking distance. With n frames to stop, travel is
        // dt * (n * speed - acceleration * dt * n * (n-1) / 2).
        const float step     = acceleration * dt;
        const float distance = std::abs(error) / dt;
        const float n        = std::max(1.f, std::ceil(std::sqrt(.25f + 2 * distance / step) - .5f));
        const float brake    = distance / n + step * (n - 1) * .5f;
        const float desired  = std::copysign(std::min(limit, brake), error);
        speed += std::clamp(desired - speed, -step, step);
        return std::remainder(current + speed * dt, 360.f);
    }

    float Radius(float extent, float range)
    {
        return std::atan2(std::max(1.f, extent), std::max(1.f, range)) * 57.29578f;
    }

    bool Aligned(float yawError, float pitchError, float width, float height, float tolerance)
    {
        return std::abs(std::remainder(yawError, 360.f)) <= width * tolerance
            && std::abs(std::remainder(pitchError, 360.f)) <= height * tolerance;
    }

    void Burst::Fired(int now, int dt, int duration, int pause)
    {
        if (!remaining) {
            remaining = duration;
        }
        remaining = std::max(0, remaining - dt);
        if (!remaining) {
            resume = now + dt + pause;
        }
    }

    void Aim::Interrupt()
    {
        *this = {};
    }

    void Aim::Configure(const Model& model, uint32_t variant, float range)
    {
        if (variant != weapon) {
            Interrupt();
            weapon = variant;
        }
        stats = model.AimFor(variant, range);
    }

    std::pair<float, float> Aim::Drift(int now, float dt, uint32_t& seed)
    {
        // Smooth a small bias in fractions of the apparent target radius.
        if (now >= nextDrift) {
            auto draw = [&]()
            {
                seed = 1664525u * seed + 1013904223u;
                return float(seed >> 8) / 8388608.f - 1.f;
            };
            nextDrift = now + 250;
            toYaw     = draw();
            toPitch   = draw();
        }
        float blend = 1 - std::exp(-10 * dt);
        yaw += (toYaw - yaw) * blend;
        pitch += (toPitch - pitch) * blend;
        float scale = std::clamp(stats.scatter.Blend(.25f) * 2, .1f, 1.15f);
        return {yaw * scale, head ? 0.f : pitch * scale * .6f};
    }

    BotCapture::Point Aim::Observe(int now, BotCapture::Point point, bool headOnly, int lag)
    {
        if (headOnly != head || (count && now - history[count - 1].time > 200)) {
            count = 0;
            burst = {};
            yaw = pitch = 0;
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
        auto pointAtLag = history[i].point;
        if (i + 1 < count && history[i].time < now - lag) {
            const auto& a = history[i];
            const auto& b = history[i + 1];
            float       t = float(now - lag - a.time) / (b.time - a.time);
            pointAtLag    = {
                std::lerp(a.point.x, b.point.x, t),
                std::lerp(a.point.y, b.point.y, t),
                std::lerp(a.point.z, b.point.z, t)
            };
        }
        // Extrapolate only from perceived history. Constant lateral motion is
        // predictable, but direction changes still incur the tracking delay.
        if (stats.Ready() && i && lag > 0) {
            const auto& a  = history[i - 1];
            const auto& b  = history[i];
            float       dt = b.time - a.time;
            float       dx = b.point.x - a.point.x, dy = b.point.y - a.point.y;
            if (dt > 0 && std::hypot(dx, dy) <= .5f * dt) {
                float t = std::min(lag, 150) / dt;
                pointAtLag.x += t * dx;
                pointAtLag.y += t * dy;
            }
        }
        return pointAtLag;
    }
} // namespace BotLearn
