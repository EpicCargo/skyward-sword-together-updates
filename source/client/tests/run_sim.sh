#!/usr/bin/env bash
# Starts a relay on a free port and runs two simulated players walking circles.
set -euo pipefail
cd "$(dirname "$0")/.."
LOG=build/relay_sim.log
RELAY=
trap '[ -n "$RELAY" ] && kill $RELAY 2>/dev/null' EXIT
# Random port in 26000-31999: below the kernel's ephemeral range and disjoint
# from run_e2e.sh, so parallel checks cannot collide. Retry if it is taken.
for attempt in 1 2 3 4 5; do
  PORT=$((26000 + RANDOM % 6000))
  PORT=$PORT node ../server/relay.js > "$LOG" 2>&1 &
  RELAY=$!
  for _ in $(seq 50); do
    grep -q 'relay on tcp' "$LOG" && break 2
    kill -0 $RELAY 2>/dev/null || break
    sleep 0.1
  done
  kill $RELAY 2>/dev/null || true; wait $RELAY 2>/dev/null || true; RELAY=
done
[ -n "$RELAY" ] || { echo "sim: FAIL (relay did not start)"; cat "$LOG"; exit 1; }
./build/two_player_sim $PORT Alice Bob & A=$!
sleep 0.5
./build/two_player_sim $PORT Bob Alice & B=$!
RA=0; RB=0
wait $A || RA=$?
wait $B || RB=$?
[ $RA -eq 0 ] && [ $RB -eq 0 ] && echo "sim: PASS" || { echo "sim: FAIL"; cat "$LOG"; exit 1; }
