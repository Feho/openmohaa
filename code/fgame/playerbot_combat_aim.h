#pragma once
#include "playerbot_combat_clips.h"

namespace BotLearn
{
    struct Model;

    // One clock per perceived threat. Time spent spotting counts toward both deadlines.
    struct Reaction {
        int  turnAt = 0, fireAt = 0;
        bool triggerSampled = false;
        void Begin(int noticed, int delay);

        bool Ready(int now) const { return now >= fireAt; }

        static bool Recognized(int now, int lastSeen)
        {
            return lastSeen >= 0 && now >= lastSeen && now - lastSeen <= 350;
        }
    };

    // Keep the incumbent while a visible challenger is being recognized.
    // The game uses a SafePtr so a recycled entity slot cannot inherit this timer.
    template<class Handle>
    struct PendingFocus {
        Handle   target {};
        Reaction deadline;

        template<class Candidate, class Sample>
        bool Ready(Candidate candidate, int noticed, int now, Sample sample, Reaction& active)
        {
            if (candidate != target) {
                target = candidate;
                deadline.Begin(noticed, sample());
            }
            if (!deadline.Ready(now)) {
                return false;
            }
            active = deadline;
            target = nullptr;
            return true;
        }
    };

    struct Axis {
        float speed = 0;
        float Advance(float current, float target, float dt, float turnSpeed);
    };

    struct Correction {
        float    yaw = 0, pitch = 0;
        uint32_t id = 0;
    };

    class Aim
    {
        struct Sample {
            int               time;
            BotCapture::Point point;
        };

        std::array<Sample, 12> history {};
        size_t                 count     = 0;
        bool                   head      = false;
        int                    nextQuery = 0, started = 0;
        uint32_t               previous = 0, weapon = 0;
        std::optional<Plan>    plan;
        std::vector<Step>      edges;

    public:
        void                      Interrupt();
        void                      ReleaseCorrection() { plan.reset(); }
        BotCapture::Point         Observe(int now, BotCapture::Point point, bool headOnly, int lag);
        std::optional<Correction> Advance(const Model& model, Query q, int now, uint32_t& seed, Reaction& reaction);
    };
} // namespace BotLearn
