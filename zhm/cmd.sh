#!/usr/bin/env bash
# Runs CoopCore commands (see CoopCore/Src/Commands.h) in a running game and
# prints the results. Usage: cmd.sh 1|2 "command" ["command" ...]
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)

case "${1:-}" in
    1) dir="$here/../Retail" ;;
    2) dir="$here/p2" ;;
    *) echo "usage: $0 1|2 command..." >&2; exit 2 ;;
esac
shift

rm -f "$dir/coop.out"
printf '%s\n' "$@" > "$dir/coop.cmd.new"
mv "$dir/coop.cmd.new" "$dir/coop.cmd"

for _ in $(seq 100); do
    if grep -q '^-- done' "$dir/coop.out" 2>/dev/null; then
        grep -v '^-- done' "$dir/coop.out"
        exit 0
    fi
    sleep 0.1
done

rm -f "$dir/coop.cmd"
echo "no answer from game $1 (not running, or its core is not loaded)" >&2
exit 1
