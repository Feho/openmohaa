# OpenMoHAA development commands.
# Run `just` to list recipes.

build_dir := env_var_or_default("BUILD_DIR", ".cmake")
build_type := env_var_or_default("BUILD_TYPE", "Release")
build_log := env_var_or_default("BUILD_LOG", "build.log")
clang_format := env_var_or_default("CLANG_FORMAT", "clang-format")
mohaa_dir := env_var_or_default("MOHAA_DIR", home_directory() + "/MOHAA")
game_bin := env_var_or_default("GAME_BIN", build_dir + "/" + build_type + "/game.so")
server_home := env_var_or_default("SERVER_HOME", "")
server_bin := env_var_or_default("SERVER_BIN", build_dir + "/" + build_type + "/omohaaded")

# List available recipes.
default:
    @just --list

# Check the local tools and paths used by the recipes.
doctor:
    @command -v cmake >/dev/null && cmake --version | head -n 1
    @command -v ninja >/dev/null && ninja --version | sed 's/^/ninja /'
    @command -v {{clang_format}} >/dev/null && {{clang_format}} --version
    @command -v just >/dev/null && just --version
    @test -d "{{mohaa_dir}}/main" && echo "MOHAA assets: {{mohaa_dir}}" || { echo "Missing MOHAA assets: {{mohaa_dir}} (set MOHAA_DIR)"; exit 1; }

# Configure or refresh the Ninja build. Pass extra CMake options after `--`.
configure +args="":
    cmake -S . -B "{{build_dir}}" -G Ninja -DCMAKE_BUILD_TYPE="{{build_type}}" {{args}}

# Refresh an existing CMake build without changing its cached build type.
reconfigure +args="":
    @test -f "{{build_dir}}/CMakeCache.txt" || { echo "Missing configured build: {{build_dir}} (run 'just configure')"; exit 1; }
    cmake -S . -B "{{build_dir}}" {{args}}

# Quietly build any Ninja target, writing compiler output to BUILD_LOG.
build target="all":
    BUILD_DIR="{{build_dir}}" TARGET="{{target}}" LOG="{{build_log}}" ./misc/check-game-build.sh

# Quietly build the server game module.
game:
    @just build game

# Check the bot movement allowlist, then quietly build the game module.
bots:
    BUILD_DIR="{{build_dir}}" TARGET=game LOG="{{build_log}}" ./misc/check-bot-build.sh

# Refresh CMake's source glob, then quietly build the game module.
game-refresh:
    @just reconfigure
    @just game

# Refresh, build, and atomically publish game.so without restarting the production server.
deploy: game-refresh
    #!/usr/bin/env bash
    set -euo pipefail

    source="{{game_bin}}"
    destination_dir="{{mohaa_dir}}"
    destination="$destination_dir/game.so"
    staged="$destination.new"

    if [[ ! -f "$source" ]]; then
        echo "Missing built game module: $source"
        exit 1
    fi

    if [[ ! -d "$destination_dir/main" ]]; then
        echo "Refusing to deploy outside a MOHAA installation: $destination_dir"
        exit 1
    fi

    trap 'rm -f -- "$staged"' EXIT
    cp --remove-destination -- "$source" "$staged"
    chmod --reference="$source" "$staged"

    if ! cmp --silent -- "$source" "$staged"; then
        echo "Staged game module does not match the build: $staged"
        exit 1
    fi

    mv -fT -- "$staged" "$destination"
    trap - EXIT
    echo "Published $source -> $destination"
    echo "The running server was not restarted. The module will load at the next game-module reload."

# Quietly build the dedicated-server executable.
server-build:
    @just build omohaaded

# Quietly build all configured targets.
all:
    @just build all

# Run CTest, printing details only for failures. Pass extra CTest options after `--`.
test +args="":
    @if grep -q "^BUILD_TESTING:BOOL=ON" "{{build_dir}}/CMakeCache.txt"; then just build bot_tests; fi
    ctest --test-dir "{{build_dir}}" --output-on-failure {{args}}

# Build the game module, run tests, and check the patch for whitespace errors.
check:
    @just game-refresh
    @just test
    @just diff-check

# Run the guarded bot build, tests, and patch whitespace check.
check-bots:
    @just bots
    @just test
    @just diff-check

# Check the current patch for whitespace errors.
diff-check:
    git diff --check

# Format only explicitly named C/C++ files.
format +files:
    {{clang_format}} -i {{files}}

# Verify formatting without modifying explicitly named C/C++ files.
format-check +files:
    {{clang_format}} --dry-run --Werror {{files}}

# Show the tail of the quiet build log.
build-log lines="40":
    @tail -n "{{lines}}" "{{build_log}}"

# List configured Ninja targets.
targets:
    @ninja -C "{{build_dir}}" -t targets | sort

# Show concise repository status.
status:
    @git status --short

# Run a recipe from the MOHAA operational justfile, e.g. `just mohaa logs`.
mohaa +args="":
    @test -f "{{mohaa_dir}}/justfile" || { echo "Missing operational justfile: {{mohaa_dir}}/justfile"; exit 1; }
    just --justfile "{{mohaa_dir}}/justfile" {{args}}

# Run against the normal MOHAA asset tree with an isolated writable home.
# Set SERVER_HOME only for an intentional non-production persistent overlay.
server map="dm/mohdm1" gametype="1" port="12204" gamespy_port="12301" +args="":
    #!/usr/bin/env bash
    set -euo pipefail

    mohaa_dir="{{mohaa_dir}}"
    server_bin="{{server_bin}}"

    if [[ ! -x "$server_bin" ]]; then
        echo "Missing server binary: $server_bin (run 'just server-build')"
        exit 1
    fi

    runtime_root="$(mktemp -d "${TMPDIR:-/tmp}/openmohaa-just.XXXXXX")"
    trap 'rm -rf -- "$runtime_root"' EXIT

    runtime_home="{{server_home}}"
    if [[ -z "$runtime_home" ]]; then
        runtime_home="$runtime_root/home"
    fi

    production_home="${HOME}/.openmohaa"
    if [[ "$(realpath -m -- "$runtime_home")" == "$(realpath -m -- "$production_home")" ]]; then
        echo "Refusing to use the production home: $production_home"
        echo "Choose another SERVER_HOME or leave it unset for a temporary home."
        exit 1
    fi

    mkdir -p "$runtime_home/main"

    echo "Asset base: $mohaa_dir"
    echo "Server home: $runtime_home"
    "$server_bin" \
        +set fs_basepath "$mohaa_dir" \
        +set fs_homepath "$runtime_home" \
        +set fs_homedatapath "$runtime_home" \
        +set com_target_game 0 \
        +set dedicated 2 \
        +set g_gametype "{{gametype}}" \
        +set net_port "{{port}}" \
        +set net_gamespy_port "{{gamespy_port}}" \
        +set logfile 0 \
        +set thereisnomonkey 1 \
        +set cheats 1 \
        +set developer 1 \
        +map "{{map}}" {{args}}

# Run against only the original Pak0-Pak5 archives, isolated from installed mods.
# Set SERVER_HOME to a non-production overlay; otherwise a temporary home is used.
server-clean map="dm/mohdm1" gametype="1" port="12204" gamespy_port="12301" +args="":
    @just _server-assets "" "{{map}}" "{{gametype}}" "{{port}}" "{{gamespy_port}}" {{args}}

_server-assets assets map gametype port gamespy_port +args="":
    #!/usr/bin/env bash
    set -euo pipefail

    mohaa_dir="{{mohaa_dir}}"
    server_bin="{{server_bin}}"

    if [[ ! -x "$server_bin" ]]; then
        echo "Missing server binary: $server_bin (run 'just server-build')"
        exit 1
    fi

    runtime_root="$(mktemp -d "${TMPDIR:-/tmp}/openmohaa-just.XXXXXX")"
    trap 'rm -rf -- "$runtime_root"' EXIT

    clean_base="$runtime_root/base"
    generated_home="$runtime_root/home"
    runtime_home="{{server_home}}"
    if [[ -z "$runtime_home" ]]; then
        runtime_home="$generated_home"
    fi

    production_home="${HOME}/.openmohaa"
    if [[ "$(realpath -m -- "$runtime_home")" == "$(realpath -m -- "$production_home")" ]]; then
        echo "Refusing to use the production home: $production_home"
        echo "Choose another SERVER_HOME or leave it unset for a temporary home."
        exit 1
    fi

    mkdir -p "$clean_base/main" "$runtime_home/main/bots"

    for pak_number in {0..5}; do
        pak="$mohaa_dir/main/Pak${pak_number}.pk3"
        if [[ ! -f "$pak" ]]; then
            echo "Missing original archive: $pak"
            exit 1
        fi
        ln -s "$pak" "$clean_base/main/Pak${pak_number}.pk3"
    done

    profiles="{{justfile_directory()}}/main/bots/profiles"
    assets="{{assets}}"
    if [[ -n "$assets" ]]; then
        echo "Playtest assets: $assets/main"
        for asset in "$assets"/main/*; do
            [[ -e "$clean_base/main/${asset##*/}" ]] || ln -s "$asset" "$clean_base/main/"
        done
        # Older playtests linked the repository profiles over the server profiles.
        if [[ -L "$runtime_home/main/bots/profiles" && "$(readlink "$runtime_home/main/bots/profiles")" == "$profiles" ]]; then
            unlink "$runtime_home/main/bots/profiles"
        fi
    elif [[ -d "$profiles" && ! -e "$runtime_home/main/bots/profiles" ]]; then
        ln -s "$profiles" "$runtime_home/main/bots/profiles"
    fi

    echo "Clean base: $clean_base"
    echo "Server home: $runtime_home"
    "$server_bin" \
        +set fs_basepath "$clean_base" \
        +set fs_homepath "$runtime_home" \
        +set fs_homedatapath "$runtime_home" \
        +set com_target_game 0 \
        +set dedicated 2 \
        +set g_gametype "{{gametype}}" \
        +set net_port "{{port}}" \
        +set net_gamespy_port "{{gamespy_port}}" \
        +set sv_maxbots 4 \
        +set g_bot_initial_spawn_delay 0 \
        +set logfile 0 \
        +set thereisnomonkey 1 \
        +set cheats 1 \
        +set developer 1 \
        +map "{{map}}" {{args}}

# Run a local TDM playtest with PN server assets and persistent human learning.
playtest map="dm/mohdm4" bots="8" port="12214":
    #!/usr/bin/env bash
    set -euo pipefail
    umask 077

    export SERVER_HOME="{{justfile_directory()}}/.playtest"
    PLAYTEST_ASSETS="${PLAYTEST_ASSETS:-$HOME/dev/MOHAA_PN_server}"
    if [[ ! -d "$PLAYTEST_ASSETS/main" ]]; then
        echo "Missing playtest assets: $PLAYTEST_ASSETS/main"
        exit 1
    fi
    PLAYTEST_ASSETS="$(realpath "$PLAYTEST_ASSETS")"
    if [[ -z "${MOHAA_DIR:-}" ]]; then
        export MOHAA_DIR="{{mohaa_dir}}"
        if [[ ! -f "$MOHAA_DIR/main/Pak0.pk3" && -f "$HOME/dev/main/Pak0.pk3" ]]; then
            export MOHAA_DIR="$HOME/dev"
        fi
    fi
    export XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-/tmp}"

    mkdir -p "$SERVER_HOME"
    exec 9>"$SERVER_HOME/server.lock"
    flock -n 9 || { echo "A playtest is already using $SERVER_HOME"; exit 1; }

    just bots
    just server-build
    echo "Client console: connect 127.0.0.1:{{port}}"
    echo "Server console: botlearn status | botlearn stats | botlearn save | botlearn validate | quit"
    just _server-assets "$PLAYTEST_ASSETS" "{{map}}" 2 "{{port}}" 12311 \
        +set net_ip 127.0.0.1 +set sv_gamespy 0 \
        +set sv_maxclients 4 +set sv_maxbots "{{bots}}" +set sv_numbots "{{bots}}" \
        +set g_bot_autorecord 1 \
        +set g_bot_debug_reaction 0 +set g_bot_debug_state 0 \
        +botlearn status +botlearn validate 2>&1 | tee "$SERVER_HOME/server.log"

# Run the isolated TDM benchmark. Use --survey for tactical patrols or --cover for combat cover.
test-bot-server bots="8" map="dm/mohdm4" +args="": bots server-build
    timeout 120 python3 misc/test-bot-server.py "{{bots}}" "{{map}}" {{args}}
