# Bot settings

## Global settings

### `g_bot_initial_spawn_delay`

- **Default**: 0
- **Type**: float (seconds)

#### Description

This sets how long the game should wait before spawning bots after loading a new map.

#### Usage

- `0`: Bots spawn instantly at map start (default).
- `5`: Bots spawn 5 seconds after the map begins.

#### Notes

- Applies only once when a new map has finished loading. It is not triggered on restarts or between rounds.
- Doesn't affect individual bot respawns during gameplay.

## Altering behavior

There is no skill system yet, however some settings can be modified to alter bot difficulty:

### `g_bot_attack_burst_min_time`

- **Default**: 0.1
- **Type**: float (seconds)

#### Description

Minimum time to pause firing (burst).

### `g_bot_attack_burst_random_delay`

- **Default**: 0.5
- **Type**: float (seconds)

#### Description

Random time added to pause firing (burst).

### `g_bot_attack_continuousfire_min_firetime`

- **Default**: 0.5
- **Type**: float (seconds)

#### Description

Minimum duration of continuous firing.

### `g_bot_attack_continuousfire_random_firetime`

- **Default**: 1.5
- **Type**: float (seconds)

#### Description

Random time added to the continuous firing duration.

### `g_bot_attack_react_min_delay`

- **Default**: 0.2
- **Type**: float (seconds)

#### Description

The minimum delay before shooting the enemy.

### `g_bot_attack_react_random_delay`

- **Default**: 1.0
- **Type**: float (seconds)

#### Description

Random delay added before shooting the enemy.

### `g_bot_attack_spreadmult`

- **Default**: 1.0
- **Type**: float

#### Description

Controls how accurate bots are when shooting.

#### Usage

- Lower values (< 1.0): More accurate, more likely to land headshots.
- Higher values (> 1.0): Less accurate, more likely to miss their target.

### `g_bot_turn_speed`

- **Default**: 15
- **Type**: float (degrees)

#### Description

The rate of degrees per second when turning.

### `g_bot_investigate_max`

- **Default**: 2
- **Type**: integer

#### Description

The maximum number of bots that investigate sounds coming from the same area at the same time. The nearest bots are picked first.

#### Usage

- `0`: Bots never investigate sounds.
- Higher values: More bots go and check the same area.

### `g_bot_investigate_radius`

- **Default**: 2048
- **Type**: float (units)

#### Description

The maximum distance at which a bot investigates a sound. Other bots within this distance only glance toward it.

### `g_bot_instamsg_chance`

- **Default**: 5
- **Type**: integer

#### Description

The chance at which the bot sends an instant message when shooting.

#### Usage

- 0: Disable.
- higher values: Less frequent messages.

### `g_bot_instamsg_delay`

- **Default**: 5.0
- **Type**: float (seconds)

#### Description

The minimum delay between instant messages.

## Recorded sequences

### `botseq`

#### Description

Records how a player moves (walking, crouching, jumping, leaning, looking around) and makes a bot reproduce it. Shooting and using things are not recorded.

#### Usage

- `botseq record [name] [player]`: Starts recording. The same command stops and saves. Without a name, the take is called `take_001`, `take_002` and so on. An existing take is never overwritten.
- `botseq cancel [player]`: Stops recording without saving.
- `botseq list`: Lists the takes of the current map.
- `botseq play <name|last> [bot] [live]`: A bot walks to the start point, then plays the take. Without a bot name or client number, the nearest one is used. The bot ignores enemies, unless `live` is given: it then stops playing when it sees an enemy, gets hurt or is near a grenade.
- `botseq stop [bot]`: Stops the playback.

To record with a single key:

```
bind F5 "botseq record"
```

#### Notes

- Players can only use the command when cheats are enabled on the server (loading the map with `devmap` does it). It is always available from the server console.
- From the server console, the player to record must be named when there are several of them.
- A take lasts up to 60 seconds. Recording is cancelled when the player dies, changes team, teleports, or uses a ladder, a vehicle or a turret.
- Players are obstacles for the bot: step away from the recorded path before watching the playback.
- When the playback ends, the distance between the bot and the recorded path is printed.
- Takes are text files in `main/bots/sequences/<map>/<name>.seq`, in the home directory of the server.
