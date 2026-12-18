#pragma once
#include "playerbot_combat_motion.h"

namespace BotLearn
{
    struct TravelFrame {
        int   now, dt;
        Point origin;
        float tangent, speed;
        bool  posture = false, leaning = false; // A sustained posture decides when to lean.
    };

    class Travel
    {
        std::optional<Plan> plan;
        std::vector<Step>   edges;
        Point               entry;
        float               basis = 0;
        int                 start = 0, nextSearch = 0, lastFrame = 0;
        uint32_t            previous = 0;
        Action              last     = Action::None;

    public:
        void Interrupt();

        bool Active() const { return plan.has_value(); }

        float Basis(float tangent) const { return plan ? basis : tangent; }

        MotionRequest Advance(const Model&, Query, const TravelFrame&, uint32_t& seed, const Clearance&);
    };
} // namespace BotLearn
