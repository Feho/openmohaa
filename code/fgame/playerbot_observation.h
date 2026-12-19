#pragma once
#include "playerbot_combat_record.h"

class Player;
class Entity;
class Weapon;
class Vector;

namespace BotCapture
{
    bool PrimaryFrag(const char *model);
    bool AllowFrag(Entity *owner, const Vector& start, const Vector& forward);
    int  WeaponVariant(Weapon *weapon);
    void Frame();
    void Reset();
    void Shutdown();
    void Command(Player *player);
    void Disconnect(Player *player);
    void Boundary(Player *player);
    void Sound(Entity *emitter, const Vector& origin, int type, float radius);
    void Objective(int targets, int bombs);
    void Damage(Entity *victim, Entity *attacker, Entity *inflictor, float damage, int cause);
    void Death(Player *victim, Entity *attacker, Entity *inflictor, int cause);
    Shot Fire(Entity *owner, Weapon *weapon, bool projectile, bool fragLaunch = false);
    void Impact(const Shot& shot, const Vector& position);
    void Events(bool enabled);
    void Inspect(const Window& window);
    void PrintStats();

    // Scope direct hits to their synchronous attack, including every pellet.
    class DirectAttack
    {
    public:
        DirectAttack(Entity *owner, Weapon *weapon);
        ~DirectAttack();
        DirectAttack(const DirectAttack&)            = delete;
        DirectAttack& operator=(const DirectAttack&) = delete;

    private:
        Shot previous;
    };

    void BulletImpact(const Vector& position);
} // namespace BotCapture
