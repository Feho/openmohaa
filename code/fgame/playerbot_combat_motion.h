#pragma once
#include "playerbot_combat_model.h"

namespace BotLearn
{
    struct MotionControl {
        bool engaged, hazard, sequence, anchored, scripted, ladder;

        bool Permitted() const { return engaged && !hazard && !sequence && !anchored && !scripted && !ladder; }
    };

    struct MotionFrame {
        int   now = 0, dt = 0;
        float x = 0, y = 0, bearing = 0, view = 0, speed = 0;
        bool  visible = false, hit = false;
        bool  posture = false, leaning = false; // A sustained posture decides when to lean.
    };

    struct MotionRequest {
        uint32_t id    = 0;
        float    basis = 0;
        Step     step; // Displacement for this frame, in the entry basis.
        Action   equipment = Action::None;
        bool     pauseFire = false;

        bool AllowsFire(bool visible, bool friendly, bool ready) const
        {
            return visible && !friendly && ready && !pauseFire && equipment == Action::None;
        }
    };

    using Sight = std::function<bool(const Step&)>;

    class Motion
    {
        enum class Stage {
            Entry,
            Expose,
            Aim,
            Return,
            Wait
        };
        Stage               stage = Stage::Entry;
        std::optional<Plan> plan;
        std::vector<Step>   edges;
        uint32_t            previous = 0;
        Action              last     = Action::None;
        int                 started = 0, nextSearch = 0, failures = 0;
        float               x = 0, y = 0, basis = 0;
        int                 lastFrame = 0, progressAt = 0;
        float               progressX = 0, progressY = 0;
        int                 failedPeeks = 0;
        bool                cover       = false;
        MotionRequest       Fail(int now);

    public:
        void Interrupt();

        bool ExhaustedPeeks() const { return failedPeeks >= 2; }

        void ResetPeeks() { failedPeeks = 0; }

        bool Active() const { return plan.has_value(); }

        float Basis(float perceived) const { return plan ? basis : perceived; }

        MotionRequest Advance(const Model&, Query, const MotionFrame&, uint32_t& seed, const Clearance&, const Sight&);
    };
} // namespace BotLearn

namespace BotLearn
{
    // Stock M2F and Steilhandgranate primary projectile TIKs use the same
    // fixed launch speed, vertical impulse and gravity multiplier.
    struct FragArc {
        float elevation, duration;
        static std::optional<FragArc> Solve(float horizontal, float height, float gravity);
        static float Height(float elevation, float t, float gravity);
        static bool SafeDistance(float distance) { return distance > 480.f; }
    };
}
