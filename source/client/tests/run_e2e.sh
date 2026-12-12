#!/usr/bin/env bash
# Starts a relay on a free port and runs two C clients against it.
set -euo pipefail
cd "$(dirname "$0")/.."
LOG=build/relay.log
RELAY=
trap '[ -n "$RELAY" ] && kill $RELAY 2>/dev/null' EXIT
# Random port in 20000-25999: below the kernel's ephemeral range and disjoint
# from run_sim.sh, so parallel checks cannot collide. Retry if it is taken.
for attempt in 1 2 3 4 5; do
  PORT=$((20000 + RANDOM % 6000))
  PORT=$PORT node ../server/relay.js > "$LOG" 2>&1 &
  RELAY=$!
  for _ in $(seq 50); do
    grep -q 'relay on tcp' "$LOG" && break 2
    kill -0 $RELAY 2>/dev/null || break
    sleep 0.1
  done
  kill $RELAY 2>/dev/null || true; wait $RELAY 2>/dev/null || true; RELAY=
done
[ -n "$RELAY" ] || { echo "e2e: FAIL (relay did not start)"; cat "$LOG"; exit 1; }
# Bob starts late: Alice's first connection attempt is alone, then Bob joins
./build/net_e2e $PORT Alice Bob & A=$!
sleep 1
./build/net_e2e $PORT Bob Alice & B=$!
wait $A; RA=$?
wait $B; RB=$?
[ $RA -eq 0 ] && [ $RB -eq 0 ] && echo "e2e: PASS" || { echo "e2e: FAIL"; cat "$LOG"; exit 1; }
./build/rejoin_test "$PORT"
