#!/usr/bin/env bash
# Runs CoopCore commands (see CoopCore/Src/Commands.h) in a running game and
# prints the results. Usage: cmd.sh 1|2 "command" ["command" ...]
# cmd.sh 1|2 --thaw lets a game frozen by "freeze" go on.
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)

instance=${1:-}
case "$instance" in
    1) settings="$here/../steam_settings" ;;
    2) settings="$here/p2/steam_settings" ;;
    *) echo "usage: $0 1|2 command..." >&2; exit 2 ;;
esac
shift

# Both games run in Retail/; their files carry the player's Steam ID.
id=$(sed -n 's/^account_steamid=//p' "$settings/configs.user.ini")
base="$here/../Retail/coop-$id"

if [ "${1:-}" = --thaw ]; then
    touch "$base.thaw"
    exit 0
fi

# One command batch per game at a time; the answer file is shared.
exec 9> "$base.lock"
flock 9

rm -f "$base.out"
printf '%s\n' "$@" > "$base.cmd.new"
mv "$base.cmd.new" "$base.cmd"

for _ in $(seq 100); do
    if grep -q '^-- done' "$base.out" 2>/dev/null; then
        grep -v '^-- done' "$base.out"
        exit 0
    fi
    sleep 0.1
done

rm -f "$base.cmd"
echo "no answer from game $instance (not running, or its core is not loaded)" >&2
exit 1
