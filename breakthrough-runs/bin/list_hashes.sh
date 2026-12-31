#!/bin/bash
# usage: list_hashes.sh SCRATCH_DIR GAME  -> prints "name hash" for every named DFA link of the game
cd "$1/$2" 2>/dev/null || exit 1
for f in *; do [ -L "$f" ] && printf '%s %s\n' "$f" "$(basename "$(readlink "$f")")"; done | sort
