#pragma once
#include "playerbot_combat_clips.h"
#include "playerbot_places.h"
#include "playerbot_pace.h"
#include <map>
#include <optional>
#include <tuple>

namespace BotLearn
{
    constexpr size_t MaxBuckets = 4096, MaxStyles = 8;
    enum class Phase : uint8_t {
        Travel,
        Wait,
        Approach,
        Exposure,
        Acquire,
        Engage,
        Evade,
        Lost,
        Cover,
        Reengage,
        Resolve,
        Recovery,
        Investigate,
        Stairs,
        Arrival,
        Check,
        Count
    };
    enum class Action : uint8_t {
        None,
        Hold,
        Advance,
        Retreat,
        Strafe,
        Turn,
        Jump,
        Duck,
        Lean,
        Fire,
        Reload,
        Switch,
        Count
    };
    constexpr size_t Actions = size_t(Action::Count);

    template<typename... T>
    constexpr uint32_t Mask(T... actions)
    {
        return ((1u << unsigned(actions)) | ...);
    }

    using Histogram = std::array<float, Actions>;
    using Traits    = std::array<float, 8>;

    struct Key {
        uint32_t family = 0, weapon = 0;
        Phase    phase    = Phase::Travel;
        Action   previous = Action::None, history = Action::None;
        uint8_t  range = 0, pressure = 0, style = 0;
        bool     operator==(const Key&) const = default;

        bool operator<(const Key& other) const
        {
            return std::tie(family, weapon, phase, previous, history, range, pressure, style) < std::tie(
                       other.family,
                       other.weapon,
                       other.phase,
                       other.previous,
                       other.history,
                       other.range,
                       other.pressure,
                       other.style
                   );
        }
    };

    struct Observation {
        Key    key;
        Action action;
        float  quality;
        bool   versusBot;
        Traits traits;
        size_t record = 0, focus = 0;
        Pace   pace = Pace::Generic;
    };

    std::vector<Observation> ExtractEpisodes(const BotCapture::Window& window);

    struct Bucket {
        Histogram total {}, recent {};
        float     squares = 0, quality = 0, bots = 0;
        uint32_t  sessions = 0;
    };

    struct Cluster {
        Traits   mean {};
        uint32_t sessions = 0;
    };

    struct Estimate {
        Histogram probability {};
        float     support = 0, confidence = 0;
    };

    // Use the same short contact history for human examples and autonomous throws.
    constexpr int FragMemoryMs = 1800;

    inline bool RecentFragContact(int now, int seen)
    {
        return seen >= 0 && now >= seen && now - seen <= FragMemoryMs;
    }

    // Distances use the same bands as combat gestures. Timing is in milliseconds,
    // angular speed and acceleration in degrees/s and degrees/s².
    using AimKey                    = std::pair<uint32_t, uint8_t>;
    constexpr size_t MaxAimContexts = 256;

    inline AimKey AimContext(uint32_t weapon, float range)
    {
        return {weapon, range < 256 ? 1 : range < 1024 ? 2 : 3};
    }

    struct Measurement {
        float mean = 0, weight = 0, variance = 0;
        float Blend(float fallback, float deviation = 0) const;
    };

    struct AimStats {
        Measurement speed, acceleration, response, lag, scatter, trigger, burst, pause;

        auto Fields()
        {
            return std::array {&speed, &acceleration, &response, &lag, &scatter, &trigger, &burst, &pause};
        }

        bool Ready() const { return speed.weight >= 6 || scatter.weight >= 8; }
    };

    // A zero source denotes a checked primary frag launch. Other entries
    // count observed changes from a specific weapon to another variant.
    using EquipmentKey = std::tuple<uint32_t, uint32_t, uint8_t>;
    constexpr size_t MaxEquipment = 512;
    struct Model {
        std::map<EquipmentKey, float> equipment;
        float EquipmentWeight(uint32_t from, uint32_t to, float range) const;

        uint64_t                   rules = 0, generation = 0, elapsed = 0;
        std::map<Key, Bucket>      buckets;
        std::vector<Cluster>       styles;
        std::map<AimKey, AimStats> aiming;
        AimStats                   AimFor(uint32_t weapon, float range) const;
        Library                    gestures;
        Places                     places;
        std::array<PaceStats, 2>   pace {}; // patrol, investigation

        void     Decay(uint64_t ms);
        Estimate Query(Key key) const;
        // Mass of wanted actions without a usable example moves to the wanted actions that have one.
        Action SampleTransition(Key key, float gate, float draw, uint32_t wanted = 0, uint32_t usable = 0) const;
        std::optional<Traits> SampleStyle(float draw) const;
    };

    class Learner
    {
        struct Pending {
            Histogram counts {};
            float     weight = 0, quality = 0, squares = 0, bots = 0;
            float     used         = 0;
            unsigned  observations = 0, gestures = 0;
        };

        struct Session {
            std::map<AimKey, AimStats> aimSamples;
            std::map<EquipmentKey, unsigned> equipmentSamples;
            PlaceSession               places;
            std::array<unsigned, 2>    paceSamples {};
            std::map<Key, Pending>     pending;
            Traits                     traits {};
            float                      weight = 0;
        };

        std::map<uint64_t, Session> sessions;
        std::vector<Cluster>        provisional;
        void                        LearnAim(const BotCapture::Window& window, Session& session);
        void                        Flush(Session& session);

    public:
        Model    candidate;
        uint64_t accepted = 0, skipped = 0;

        void Accumulate(const BotCapture::Window& window);
        bool Disconnect(uint64_t session);
        void Merge(uint64_t ms);
    };

    std::string Encode(const Model& model);
    bool        Decode(std::string_view bytes, uint64_t rules, Model& result);
} // namespace BotLearn
