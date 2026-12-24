#include "playerbot_spatial.h"
#include "playerbot_observation.h"
#include "playerbot_learning.h"
#include "g_local.h"
#include "g_phys.h"
#include "g_bot.h"
#include "gamecvars.h"
#include "player.h"
#include "weapon.h"
#include "weaputils.h"
#include "playerbot_recording.h"
#include "playerbot.h"
#include "trigger.h"
#include <algorithm>
#include <cmath>
#include <bit>

namespace BotCapture
{
    static void Release(size_t slot);

    namespace
    {
        static_assert(MAX_CLIENTS <= MaxActors);

        struct Observer {
            Player  *player   = nullptr;
            int      team     = 0;
            int      teleport = 0;
            int      last = -1, nextSight = 0, candidate = 0, exit = 0;
            uint32_t buttons = 0;
            State    previous;
            Actor    visible;
            int      sightTime = 0, exposure = 0;
        };

        Recorder                        recorder;
        std::array<Observer, MaxActors> observers;
        Shot                            direct;
        uint64_t                        traces = 0, samples = 0;
        int                             first      = 0;
        bool                            collecting = false;

        bool Enabled()
        {
            return !BotLearn::Frozen() && g_gametype && g_gametype->integer != GT_SINGLE_PLAYER && g_bot_autorecord
                && g_bot_autorecord->integer >= 1 && g_bot_autorecord->integer <= 3;
        }

        constexpr uint64_t Basis       = 14695981039346656037ull;
        uint64_t           definitions = 0;
        bool               logEvents   = false;

        uint64_t Hash(uint64_t hash, std::string_view bytes)
        {
            for (unsigned char c : bytes) {
                hash = (hash ^ c) * 1099511628211ull;
            }
            return hash * 1099511628211ull;
        }

        // Item indices depend on precache order. Keep variant IDs stable across maps.
        int Variant(Weapon *weapon)
        {
            const char *model = weapon->getModel();
            return model && *model ? int(Hash(Basis, model) & 0x7fffffff) : 0;
        }

        uint64_t Definitions()
        {
            std::vector<std::string> paths;
            for (auto directory : {"models/weapons", "models/projectiles", "models/ammo", "models/items"}) {
                int  count = 0;
                auto files = gi.FS_ListFiles(directory, ".tik", qfalse, &count);
                for (int i = 0; i < count; ++i) {
                    paths.push_back(std::string(directory) + "/" + files[i]);
                }
                if (files) {
                    gi.FS_FreeFileList(files);
                }
            }
            std::sort(paths.begin(), paths.end());
            uint64_t hash = Basis;
            for (const auto& path : paths) {
                void *data   = nullptr;
                long  length = gi.FS_ReadFile(path.c_str(), &data, qtrue);
                if (data) {
                    if (length > 0) {
                        hash = Hash(Hash(hash, path), {static_cast<char *>(data), size_t(length)});
                    }
                    gi.FS_FreeFile(data);
                }
            }
            return hash;
        }

        Context CurrentContext()
        {
            const auto checksum = gi.Cvar_Find("sv_mapChecksum");
            if (!definitions) {
                definitions = Definitions();
            }
            uint64_t rules = (definitions ^ uint64_t(g_target_game)) * 1099511628211ull;
            for (const auto *value :
                 {sv_runspeed, sv_gravity, g_realismmode, g_teamdamage, dmflags, g_forcerespawn, g_gametype, sv_fps}) {
                rules ^= value == dmflags ? uint32_t(value->integer) : std::bit_cast<uint32_t>(value->value);
                rules *= 1099511628211ull;
            }
            return {
                level.mapname.c_str(), checksum ? checksum->integer : 0, g_gametype->integer, sv_fps->integer, rules
            };
        }

        Point Position(const Vector& value)
        {
            return {value.x, value.y, value.z};
        }

        Actor Identify(Entity *entity)
        {
            if (!entity || !entity->IsSubclassOfPlayer() || !entity->client || entity->entnum < 0
                || entity->entnum >= game.maxclients || !entity->edict->inuse || entity->edict->entity != entity) {
                return {};
            }
            auto         player   = static_cast<Player *>(entity);
            const int    slot     = player->entnum;
            auto&        observer = observers[slot];
            const Source source =
                (player->edict->r.svFlags & SVF_BOT) || !G_IsPlayer(player->edict) ? Source::Bot : Source::Human;
            if (observer.player != player || recorder.Current(slot).source != source) {
                if (observer.player) {
                    Release(slot);
                }
                recorder.Bind(slot, source);
                observer          = {};
                observer.player   = player;
                observer.team     = player->GetTeam();
                observer.teleport = player->edict->s.eFlags & EF_TELEPORT_BIT;
            }
            return recorder.Current(slot);
        }

        bool Playing(Player *player)
        {
            return player && !player->IsDead() && !player->IsSpectator() && player->GetTeam() != TEAM_NONE
                && player->GetTeam() != TEAM_SPECTATOR && player->getMoveType() != MOVETYPE_NOCLIP;
        }

        bool Controlled(Player *player)
        {
            return Playing(player) && !(player->client->ps.pm_flags & (PMF_FROZEN | PMF_NO_MOVE))
                && !(player->flags & (FL_IMMOBILE | FL_PARTIAL_IMMOBILE));
        }

        Relation Relationship(Actor a, Actor b)
        {
            if (!recorder.Live(a) || !recorder.Live(b)) {
                return Relation::Unknown;
            }
            if (a == b) {
                return Relation::Self;
            }
            if (g_gametype->integer >= GT_TEAM
                && observers[a.key % MaxActors].team == observers[b.key % MaxActors].team) {
                return Relation::Ally;
            }
            return Relation::Enemy;
        }

        State Snapshot(Player *p)
        {
            State       state;
            const auto& cmd   = p->GetLastUsercmd();
            state.origin      = Position(p->origin);
            state.velocity    = Position(p->velocity);
            const Vector view = p->GetViewAngles();
            state.yaw         = view[YAW];
            state.pitch       = view[PITCH];
            state.lean        = p->client->ps.fLeanAngle;
            state.stance      = p->maxs.z <= PRONE_MAXS_Z ? 2 : p->maxs.z <= CROUCH_RUN_MAXS_Z ? 1 : 0;
            state.grounded    = p->groundentity || p->client->ps.walking;
            state.health      = p->health;
            state.buttons     = cmd.buttons;
            state.forward     = cmd.forwardmove;
            state.right       = cmd.rightmove;
            state.up          = cmd.upmove;
            if (auto w = p->GetActiveWeapon(WEAPON_MAIN)) {
                static_assert(BUTTON_RUN == 4 && BUTTON_ATTACKLEFT == 1 && BUTTON_ATTACKRIGHT == 2);
                if (!p->GetLadder() && !p->IsZoomed() && !p->GetNewActiveWeapon() && Controlled(p)) {
                    const float gait  = cmd.buttons & BUTTON_RUN ? 1.f : sv_walkspeedmult->value;
                    const float speed = sv_runspeed->value * gait * w->GetMovementSpeed() * sv_dmspeedmult->value;
                    if (p->client->ps.speed >= speed - 3 && p->client->ps.speed <= speed + 3) {
                        state.expectedSpeed = speed;
                    }
                }
                state.weapon      = Variant(w);
                state.weaponClass = w->GetWeaponClass();
                state.clip        = w->ClipAmmo(FIRE_PRIMARY);
                state.reserve     = w->AmmoAvailable(FIRE_PRIMARY);
                state.reloading   = w->GetState() == WEAPON_RELOADING;
            }
            return state;
        }

        void Direction(Cue& cue, Player *p, const Vector& pos)
        {
            const Vector delta  = pos - p->EyePosition();
            const Vector angles = delta.toAngles();
            cue.range           = delta.length();
            cue.bearing         = AngleSubtract(angles[YAW], p->GetViewAngles()[YAW]);
            cue.elevation       = AngleSubtract(angles[PITCH], p->GetViewAngles()[PITCH]);
        }

        void Contact(Player *p, Actor self, Observer& observer, int& budget)
        {
            if (observer.nextSight > level.inttime || budget < 4) {
                return;
            }
            observer.nextSight = level.inttime + 100;
            const Vector eyes  = p->EyePosition();
            for (int i = 0; i < game.maxclients; ++i) {
                observer.candidate = (observer.candidate + 1) % game.maxclients;
                Entity *entity     = g_entities[observer.candidate].entity;
                if (!entity || entity == p || !entity->IsSubclassOfPlayer()) {
                    continue;
                }
                auto other = static_cast<Player *>(entity);
                if (!other->client || !Playing(other)) {
                    continue;
                }
                Record record = recorder.New(level.inttime, Kind::Contact);
                Direction(record.cue, p, other->centroid);
                const float fov = p->client->ps.fov;
                if (fov <= 0 || record.cue.range > 4096 || std::abs(record.cue.bearing) > fov * .5f
                    || std::abs(record.cue.elevation) > fov * .5f) {
                    continue;
                }
                for (int bit = 1; bit <= 2; bit *= 2) {
                    const auto trace = BotSpatial::Trace(
                        eyes,
                        vec_zero,
                        vec_zero,
                        bit == 1 ? other->EyePosition() : other->centroid,
                        p,
                        MASK_SHOT,
                        false,
                        "BotCapture::Contact"
                    );
                    ++traces;
                    --budget;
                    record.cue.checked |= bit;
                    if (trace.ent == other->edict || trace.fraction == 1.f) {
                        record.cue.visible |= bit;
                    }
                }
                // Never publish the location or movement of an occluded player.
                if (!record.cue.visible) {
                    observer.visible = {};
                    return;
                }
                const Actor target = Identify(other);
                if (!target.key) {
                    return;
                }
                // Only accumulate consecutive positive checks of the same subject.
                const int elapsed = level.inttime - observer.sightTime;
                observer.exposure =
                    observer.visible == target && elapsed >= 0 && elapsed <= 150 ? observer.exposure + elapsed : 0;
                observer.visible            = target;
                observer.sightTime          = level.inttime;
                record.cue.exposureMs       = observer.exposure;
                record.relation             = Relationship(self, target);
                record.cue.relativeVelocity = Position(other->velocity - p->velocity);
                const int side              = observer.exit++ % 4;
                Vector    dir;
                Vector(0, p->GetViewAngles()[YAW] + 90 * side, 0).AngleVectors(&dir);
                const auto exitTrace = BotSpatial::Trace(
                    p->origin, p->mins, p->maxs, p->origin + dir * 64, p, MASK_PLAYERSOLID, false, "BotCapture::Exit"
                );
                ++traces;
                --budget;
                record.cue.testedExits = 1 << side;
                if (exitTrace.fraction == 1.f) {
                    record.cue.clearExits = 1 << side;
                }
                // Test a nearby lateral position for solid cover from this specific contact.
                Vector right;
                Vector(0, p->GetViewAngles()[YAW], 0).AngleVectors(nullptr, &right);
                const Vector sideEye = eyes + right * (side % 2 ? 48.f : -48.f);
                const auto   cover   = BotSpatial::Trace(
                    sideEye, vec_zero, vec_zero, other->EyePosition(), p, MASK_SOLID, false, "BotCapture::Cover"
                );
                ++traces;
                --budget;
                record.cue.coverRight   = side % 2 != 0;
                record.cue.coverChecked = !cover.startsolid;
                record.cue.cover        = record.cue.coverChecked && cover.fraction < 1.f;
                recorder.Observe(self, record, self, target, record.relation == Relation::Enemy);
                return;
            }
        }

        void Outcome(Entity *victim, Entity *attacker, Entity *inflictor, float damage, int cause, Kind kind)
        {
            if (!Enabled() || !victim->IsSubclassOfPlayer()) {
                return;
            }
            Actor target = Identify(victim), source = Identify(attacker);
            Shot  shot;
            if (inflictor && inflictor->inheritsFrom(&TriggerLandmine::ClassInfo)) {
                shot   = static_cast<TriggerLandmine *>(inflictor)->captureShot;
                source = shot.owner;
            } else if (cause == MOD_LANDMINE) {
                // Script damage without the trigger cannot establish the placing connection.
                source = {};
            } else if (inflictor && inflictor->IsSubclassOfProjectile()) {
                shot = static_cast<Projectile *>(inflictor)->captureShot;
                if (!shot.id) {
                    source = {};
                }
            } else if (direct.id && direct.owner == source && (inflictor == world || inflictor == attacker)) {
                shot = direct;
            }
            recorder.Outcome(level.inttime, kind, source, target, Relationship(source, target), shot, damage, cause);
        }
    } // namespace

    bool PrimaryFrag(const char *model)
    {
        return !Q_stricmp(model, "models/projectiles/M2FGrenade_primary.tik")
            || !Q_stricmp(model, "models/projectiles/steilhandgranate_primary.tik");
    }

    int WeaponVariant(Weapon *weapon)
    {
        return weapon ? Variant(weapon) : 0;
    }

    void Reset()
    {
        // A policy pause invalidates evidence, but is still the same connection.
        recorder.Reset(true);
        for (auto& observer : observers) {
            Observer fresh;
            fresh.player   = observer.player;
            fresh.team     = observer.team;
            fresh.teleport = observer.teleport;
            observer       = fresh;
        }
        direct     = {};
        collecting = false;
        traces = samples = 0;
        first            = 0;
    }

    static void Drain(size_t limit = MaxWindows)
    {
        while (limit-- && !recorder.Ready().empty()) {
            const auto& window = recorder.Ready().front();
            Inspect(window);
            BotLearn::Observe(window);
            recorder.Pop();
        }
    }

    static void Release(size_t slot)
    {
        auto actor = recorder.Current(slot);
        recorder.Disconnect(slot);
        if (actor.source == Source::Human) {
            Drain();
            BotLearn::Disconnect(actor.key);
        }
        observers[slot] = {};
    }

    void Shutdown()
    {
        if (collecting && Enabled()) {
            Drain();
            for (size_t i = 0; i < MaxActors; ++i) {
                Release(i);
            }
        }
        BotLearn::Shutdown();
        Reset();
        recorder.Reset();
        observers   = {};
        definitions = 0;
        logEvents   = false;
    }

    void Disconnect(Player *p)
    {
        if (p->entnum < 0 || p->entnum >= MAX_CLIENTS || observers[p->entnum].player != p) {
            return;
        }
        Release(p->entnum);
    }

    void Boundary(Player *p)
    {
        if (p->entnum < 0 || p->entnum >= MAX_CLIENTS || observers[p->entnum].player != p) {
            return;
        }
        recorder.Finish(recorder.Current(p->entnum), End::Discontinuity);
        auto& observer    = observers[p->entnum];
        observer          = {};
        observer.player   = p;
        observer.team     = p->GetTeam();
        observer.teleport = p->edict->s.eFlags & EF_TELEPORT_BIT;
    }

    void Frame()
    {
        if (!g_gametype || g_gametype->integer == GT_SINGLE_PLAYER) {
            return;
        }
        auto context = CurrentContext();
        if (collecting && Enabled() && BotLearn::Rules() != context.rules) {
            recorder.SetContext(context);
            Drain();
        }
        BotLearn::Frame(context.rules, level.inttime, Enabled());
        if (!Enabled()) {
            if (collecting) {
                Reset();
            }
            return;
        }
        recorder.SetContext(context);
        collecting = true;

        recorder.Advance(level.inttime);
        Drain(2);
        int budget = 24;
        for (int i = 0; i < game.maxclients; i++) {
            const int slot   = (first + i) % game.maxclients;
            auto     *entity = g_entities[slot].entity;
            if (!entity || !entity->IsSubclassOfPlayer() || !entity->client) {
                if (observers[slot].player) {
                    Release(slot);
                }
                continue;
            }
            auto  p    = static_cast<Player *>(entity);
            Actor self = Identify(p);
            if (self.source != Source::Human) {
                continue;
            }
            auto& observer = observers[slot];
            if (!Controlled(p)) {
                if (observer.last >= 0) {
                    Boundary(p);
                }
                continue;
            }
            const int now = level.inttime;
            if (observer.last == now) {
                continue;
            }
            State       state = Snapshot(p);
            const auto& pos   = observer.previous.origin;
            const int   dt    = now - observer.last;
            if (observer.team != p->GetTeam() || observer.teleport != (p->edict->s.eFlags & EF_TELEPORT_BIT)
                || (observer.last >= 0
                    && (dt < 0 || dt > BotRecording::MaxGap
                        || (p->origin - Vector(pos.x, pos.y, pos.z)).length() > BotRecording::MaxStep(dt)))) {
                Boundary(p);
            }
            auto emit = [&](Kind kind)
            {
                auto record  = recorder.New(now, kind);
                record.state = state;
                recorder.Observe(self, record, self);
            };
            if (observer.last >= 0) {
                if (observer.previous.weapon != state.weapon) {
                    emit(Kind::Switch);
                }
                if (observer.previous.reloading != state.reloading) {
                    emit(Kind::Reload);
                }
            }
            emit(Kind::Sample);
            ++samples;
            observer.last     = now;
            observer.previous = state;
            Contact(p, self, observer, budget);
        }
        if (game.maxclients) {
            first = (first + 1) % game.maxclients;
        }
    }

    void Command(Player *p)
    {
        if (!Enabled() || !Controlled(p)) {
            return;
        }
        Actor self = Identify(p);
        if (self.source != Source::Human) {
            return;
        }
        auto&      observer = observers[p->entnum];
        const auto buttons  = static_cast<uint32_t>(p->GetLastUsercmd().buttons);
        if (buttons == observer.buttons) {
            return;
        }
        auto event           = recorder.New(level.inttime, Kind::Command);
        event.state          = Snapshot(p);
        event.state.pressed  = buttons & ~observer.buttons;
        event.state.released = observer.buttons & ~buttons;
        observer.buttons     = buttons;
        recorder.Observe(self, event, self, {}, (event.state.pressed & (BUTTON_ATTACKLEFT | BUTTON_ATTACKRIGHT)) != 0);
    }

    Shot Fire(Entity *owner, Weapon *weapon, bool projectile, bool fragLaunch)
    {
        // Manual takes also work when combat learning is disabled.
        if (projectile && weapon && (weapon->GetWeaponClass() & WEAPON_CLASS_GRENADE) && owner
            && owner->IsSubclassOfPlayer()) {
            botManager.GetSequenceManager().NoticeGrenade(static_cast<Player *>(owner), weapon);
        }
        if (weapon && owner && owner->IsSubclassOfPlayer()) {
            botManager.GetSequenceManager().NoticeShot(static_cast<Player *>(owner), weapon);
        }
        if (!Enabled() || !weapon) {
            return {};
        }
        Actor self = Identify(owner);
        if (!self.key) {
            return {};
        }
        if (self.source == Source::Human && !Controlled(static_cast<Player *>(owner))) {
            return {};
        }
        return recorder.Fire(level.inttime, self, Variant(weapon), projectile, fragLaunch);
    }

    DirectAttack::DirectAttack(Entity *owner, Weapon *weapon)
        : previous(direct)
    {
        direct = Fire(owner, weapon, false);
    }

    DirectAttack::~DirectAttack()
    {
        direct = previous;
    }

    void BulletImpact(const Vector& position)
    {
        Impact(direct, position);
    }

    void Impact(const Shot& shot, const Vector& position)
    {
        if (!Enabled() || shot.owner.source != Source::Human || !recorder.Live(shot.owner)) {
            return;
        }
        auto record         = recorder.New(level.inttime, Kind::Impact);
        record.attack       = shot.id;
        record.state.weapon = shot.weapon;
        record.state.origin = Position(position);
        recorder.Observe(shot.owner, record, shot.owner, {}, true);
    }

    void Damage(Entity *victim, Entity *attacker, Entity *inflictor, float damage, int cause)
    {
        if (damage > 0) {
            Outcome(victim, attacker, inflictor, damage, cause, Kind::Damage);
        }
    }

    void Death(Player *victim, Entity *attacker, Entity *inflictor, int cause)
    {
        // A mine kills long after the player left it
        if (attacker && attacker != victim && attacker->IsSubclassOfPlayer() && cause != MOD_LANDMINE) {
            Player *killer = static_cast<Player *>(attacker);
            if (g_gametype->integer < GT_TEAM || killer->GetTeam() != victim->GetTeam()) {
                botManager.GetSequenceManager().NoticeKill(killer, victim);
            }
        }
        Outcome(victim, attacker, inflictor, 0, cause, Kind::Death);
    }

    void Sound(Entity *emitter, const Vector& origin, int type, float radius)
    {
        if (!Enabled() || !emitter
            || (type != AI_EVENT_WEAPON_FIRE && type != AI_EVENT_EXPLOSION && type != AI_EVENT_FOOTSTEP
                && type != AI_EVENT_GRENADE)) {
            return;
        }
        Entity *owner  = emitter->IsSubclassOfWeapon() ? static_cast<Weapon *>(emitter)->GetOwner() : emitter;
        Actor   source = Identify(owner);
        for (int i = 0; i < game.maxclients; ++i) {
            Actor self = recorder.Current(i);
            if (self.source != Source::Human || self == source) {
                continue;
            }
            auto p = observers[i].player;
            if (g_entities[i].entity != p || !Controlled(p)
                || (p->centroid - origin).lengthSquared() > radius * radius) {
                continue;
            }
            const int area = emitter->edict->r.areanum;
            if (area != p->edict->r.areanum && !gi.AreasConnected(area, p->edict->r.areanum)) {
                continue;
            }
            auto record      = recorder.New(level.inttime, Kind::Sound);
            record.cue.sound = type;
            Direction(record.cue, p, origin);
            record.relation = Relationship(source, self);
            recorder.Observe(self, record, source, self, true);
        }
    }

    void Objective(int targets, int bombs)
    {
        if (!Enabled()) {
            return;
        }
        auto event    = recorder.New(level.inttime, Kind::Objective);
        event.targets = targets;
        event.bombs   = bombs;
        for (int i = 0; i < game.maxclients; i++) {
            Actor self = recorder.Current(i);
            if (self.source == Source::Human && observers[i].last >= 0) {
                recorder.Observe(self, event, {});
                event.owned = false;
            }
        }
    }

    void Events(bool enabled)
    {
        logEvents = enabled;
        gi.Printf("botseq events %s\n", enabled ? "on" : "off");
    }

    void Inspect(const Window& window)
    {
        if (!logEvents) {
            return;
        }
        static constexpr const char *names[] = {
            "sample",
            "command",
            "contact",
            "sound",
            "switch",
            "reload",
            "shot",
            "projectile",
            "impact",
            "damage",
            "death",
            "objective"
        };
        gi.Printf("capture window end=%d actors=%u\n", int(window.end), unsigned(window.actors.size()));
        for (auto& r : window.records) {
            if (r.kind == Kind::Sample || !r.owned) {
                continue;
            }
            gi.Printf(
                "capture %d.%u %s %u->%u weapon=%d clip=%d reload=%d pressed=%u visible=%u/%u attack=%llu damage=%.1f "
                "cause=%d\n",
                r.time,
                r.order,
                names[int(r.kind)],
                r.source,
                r.target,
                r.state.weapon,
                r.state.clip,
                r.state.reloading,
                r.state.pressed,
                r.cue.visible,
                r.cue.checked,
                (unsigned long long)r.attack,
                r.damage,
                r.cause
            );
        }
    }

    void PrintStats()
    {
        const auto& s = recorder.Counters();
        gi.Printf(
            "botseq capture: %s, samples %llu traces %llu shots %llu damage %llu deaths %llu windows %llu queued %u "
            "evicted %llu overflow %llu skipped %llu\n",
            Enabled() ? "on" : "off",
            (unsigned long long)samples,
            (unsigned long long)traces,
            (unsigned long long)s.shots,
            (unsigned long long)s.damage,
            (unsigned long long)s.deaths,
            (unsigned long long)s.windows,
            (unsigned)recorder.Ready().size(),
            (unsigned long long)s.evicted,
            (unsigned long long)s.overflows,
            (unsigned long long)s.skipped
        );
    }
} // namespace BotCapture
