#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace BotCapture
{
    constexpr int    PreMs = 2000, TailMs = 3000, SplitMs = 10000;
    // Analyzed play kept ahead of the next window. Covers a two-second action and the pose before it.
    constexpr int    HistoryMs = PreMs + 200;
    constexpr size_t MaxRecords = 512, MaxWindows = 16, MaxActors = 64;
    enum class Source : uint8_t {
        Unknown,
        Human,
        Bot
    };
    enum class Relation : uint8_t {
        Unknown,
        Self,
        Ally,
        Enemy
    };
    enum class Kind : uint8_t {
        Sample,
        Command,
        Contact,
        Sound,
        Switch,
        Reload,
        Shot,
        Projectile,
        Impact,
        Damage,
        Death,
        Objective,
    };
    enum class End : uint8_t {
        Routine,
        Quiet,
        Split,
        Death,
        Disconnect,
        Discontinuity
    };

    struct Actor {
        uint64_t key                            = 0;
        Source   source                         = Source::Unknown;
        bool     operator==(const Actor&) const = default;
    };

    struct Point {
        float x = 0, y = 0, z = 0;
    };

    struct Shot {
        Actor    owner;
        uint64_t id     = 0;
        int      weapon = 0;
    };

    struct State {
        Point    origin, velocity;
        float    pitch = 0, yaw = 0, lean = 0, health = 0;
        int      weapon = 0, weaponClass = 0, clip = -1, reserve = -1;
        int      forward = 0, right = 0, up = 0, stance = 0;
        float    expectedSpeed = 0; // Unimpeded standing speed for the requested gait.
        bool     grounded = false, reloading = false;
        uint32_t buttons = 0, pressed = 0, released = 0;
    };

    struct Cue {
        float bearing = 0, elevation = 0, range = 0;
        Point relativeVelocity;
        // Bit 0 head, bit 1 torso. Unchecked regions are unknown.
        uint8_t checked = 0, visible = 0;
        int     exposureMs   = 0;
        bool    coverChecked = false, cover = false, coverRight = false;
        int     sound       = 0;
        uint8_t testedExits = 0, clearExits = 0;
    };

    struct Record {
        int      time  = 0;
        uint32_t order = 0;
        Kind     kind  = Kind::Sample;
        State    state;
        Cue      cue;
        uint64_t attack  = 0;
        int      cause   = 0;
        int      targets = 0, bombs = 0;
        float    damage   = 0;
        Relation relation = Relation::Unknown;
        // Local IDs start at 1 for the human observer. Zero means unknown.
        uint16_t source = 0, target = 0;
        bool     fragLaunch = false;
        bool     owned             = true;
        float    interactionWeight = 0;
    };

    struct Context {
        std::string map;
        int         geometry = 0, mode = 0, tickRate = 0;
        uint64_t    rules                            = 0;
        bool        operator==(const Context&) const = default;
    };

    struct Window {
        Actor               session; // Transient only. Never encoded.
        Context             context;
        End                 end        = End::Routine;
        bool                incomplete = false;
        std::vector<Source> actors;
        std::vector<Record> records;
    };

    struct Stats {
        uint64_t windows = 0, evicted = 0, overflows = 0, skipped = 0, shots = 0, damage = 0, deaths = 0;
    };

    float Weight(Source source, Source target, Relation relation);

    class Recorder
    {
    public:
        Actor Bind(size_t slot, Source source);
        Actor Current(size_t slot) const;

        bool Live(Actor actor) const { return actor.key && Current(actor.key % MaxActors) == actor; }

        void   Disconnect(size_t slot);
        Record New(int time, Kind kind);
        void   Observe(Actor observer, Record record, Actor source, Actor target = {}, bool trigger = false);
        Shot   Fire(int time, Actor source, int weapon, bool projectile, bool fragLaunch = false);
        void   Outcome(
              int         time,
              Kind        kind,
              Actor       source,
              Actor       target,
              Relation    relation,
              const Shot& shot,
              float       damage,
              int         cause
          );
        void Finish(Actor observer, End reason);
        void Advance(int time);

        void Pop() { ready.pop_front(); }

        const std::deque<Window>& Ready() const { return ready; }

        const Stats& Counters() const { return stats; }

        void SetContext(const Context& context);
        void Reset(bool keepBindings = false);

    private:
        struct Entry {
            Record record;
            Actor  source, target;
        };

        struct Track {
            Actor             actor;
            std::deque<Entry> entries;
            int               until = -1, nextRoutine = -1;
            size_t            history    = 0;
            bool              incomplete = false;
        };

        void                         Close(Track& track, End reason, bool retain);
        void                         Tick(Track& track, int time);
        std::array<Track, MaxActors> tracks;
        std::deque<Window>           ready;
        Stats                        stats;
        Context                      context;
        int                          tick       = -1;
        uint32_t                     order      = 0;
        uint64_t                     generation = 0, nextAttack = 0;
    };
} // namespace BotCapture
