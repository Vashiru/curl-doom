#!/usr/bin/env bash
# The driver: a clock. It runs `curl -K next.cfg` in a loop inside the
# machine root and nothing else.
#
# It never reads machine state and never branches on it. Between steps it
# only checks control files:
#   control/stop, control/pause   written by ./curlmachine (the operator)
#   ctl/stop                      written by the machine's halt template
# and it counts its own loop iterations for the status display
# (status/driver, rewritten every STATUS_EVERY steps). If curl exits
# non-zero the machine has faulted (a lookup file is missing, for example);
# the clock stops, records curl's exit code in status/fault and exits 3.
#
#   driver.sh ROOT [MAX_STEPS]
#
# status/driver: STEPS NOW START_TIME START_STEPS STATE
set -euo pipefail

root=$1
max=${2:-0}
STATUS_EVERY=${STATUS_EVERY:-20}
CURL=${CURL:-curl}
cd "$root"
mkdir -p status control
rm -f status/fault

n=0
if [[ -f status/driver ]]; then read -r n _ < status/driver || n=0; fi
start=$n
t0=$(date +%s)
echo "$n $t0 $t0 $start running" > status/driver.tmp && mv status/driver.tmp status/driver

state=stopped
while :; do
  if [[ -e ctl/stop ]]; then state=halted; break; fi
  if [[ -e control/stop ]]; then break; fi
  if [[ -e control/pause ]]; then
    echo "$n $(date +%s) $t0 $start paused" > status/driver.tmp && mv status/driver.tmp status/driver
    sleep 1
    continue
  fi
  rc=0
  "$CURL" -q -K next.cfg || rc=$?
  if (( rc != 0 )); then
    echo "$n $(date +%s) curl exited $rc" > status/fault
    state=fault
    break
  fi
  n=$((n + 1))
  if (( n % STATUS_EVERY == 0 )); then
    echo "$n $(date +%s) $t0 $start running" > status/driver.tmp && mv status/driver.tmp status/driver
  fi
  if (( max > 0 && n - start >= max )); then break; fi
done
echo "$n $(date +%s) $t0 $start $state" > status/driver.tmp && mv status/driver.tmp status/driver
[[ $state == fault ]] && exit 3
exit 0
