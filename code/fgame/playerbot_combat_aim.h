#pragma once
#include "playerbot_combat_model.h"

namespace BotLearn
{

    // One clock per perceived threat. Time spent spotting counts toward both deadlines.
    struct Reaction {
        int  turnAt = 0, fireAt = 0;
        void Begin(int noticed, int delay);

        // Hold the turn back until then, and the shot by as much
        void NotBefore(int at);

        bool Ready(int now) const { return now >= fireAt; }

        static bool Recognized(int now, int lastSeen)
        {
            return lastSeen >= 0 && now >= lastSeen && now - lastSeen <= 350;
        }
    };

    // Time to see that an enemy went down before turning to another one, in milliseconds.
    // minDelay is the reaction time of the profile in seconds, random01 goes from 0 to 1.
    int RefocusDelay(float minDelay, float concentration, float random01);

    // How long an automatic weapon keeps firing at an enemy that just died, in milliseconds.
    // It ends before the turn to another enemy. random01 goes from 0 to 1.
    int FireThroughTime(int refocusDelay, float random01);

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
        float Advance(float current, float target, float dt, float limit, float acceleration);
    };

    // Angular radii of the visible target, in degrees.
    float Radius(float extent, float range);
    bool  Aligned(float yawError, float pitchError, float width, float height, float tolerance);

    struct Burst {
        int  remaining = 0, resume = 0;
        void Fired(int now, int dt, int duration, int pause);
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
        int                    nextDrift = 0;
        float                  yaw = 0, pitch = 0, toYaw = 0, toPitch = 0;
        uint32_t               weapon = 0;

    public:
        AimStats                stats;
        Burst                   burst;
        void                    Interrupt();
        void                    Configure(const Model& model, uint32_t variant, float range);
        BotCapture::Point       Observe(int now, BotCapture::Point point, bool headOnly, int lag);
        std::pair<float, float> Drift(int now, float dt, uint32_t& seed);
    };
} // namespace BotLearn
