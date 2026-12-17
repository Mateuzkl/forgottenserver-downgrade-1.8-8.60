#!/usr/bin/env bash
# Load run against a throwaway server: disposable MySQL + a server binary + loadbot, with
# per-thread CPU, memory, context switches, the engine's [Perf] reports and an
# optional perf profile of the steady-state window.
#
# Usage: run_load.sh LABEL SERVER_BIN SOURCE_DIR BOTS MONSTERS [DURATION_S] [PERF=1]
# Exit status: nonzero when the bots did not all log in and stay connected, or when a
# requested profile could not be recorded. The results are still written.
set -euo pipefail
label=${1:?label}; bin=$(realpath "${2:?server binary}"); src=$(realpath "${3:?source dir}")
bots=${4:?bots}; monsters=${5:?monsters}; duration=${6:-90}; withperf=${7:-1}
here=$(cd "$(dirname "$0")" && pwd)
LOADBOT_DIR=${LOADBOT_DIR:-$here}

# LABEL becomes a directory name under $HOME, which is deleted below: one plain name only.
if [[ ! "$label" =~ ^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$ ]]; then
    echo "LABEL must be one name of letters, digits, '.', '_' or '-' (got '$label')" >&2; exit 2
fi
for v in bots monsters duration; do
    [[ "${!v}" =~ ^[0-9]+$ ]] || { echo "$v must be a non-negative integer" >&2; exit 2; }
done
# Bounds that keep one run inside a workstation's CPU and RAM; raise them deliberately.
max_bots=1000; max_monsters=5000
if [[ "${LOADBOT_ALLOW_LARGE:-0}" != 1 ]] && (( bots > max_bots || monsters > max_monsters )); then
    echo "BOTS<=$max_bots and MONSTERS<=$max_monsters (set LOADBOT_ALLOW_LARGE=1 to exceed)" >&2; exit 2
fi
(( bots >= 1 )) || { echo "BOTS must be at least 1" >&2; exit 2; }
# The measured window is DURATION-30 s (ramp/warmup and logout margin): keep it >= 15 s.
(( duration >= 45 )) || { echo "DURATION_S must be at least 45" >&2; exit 2; }

perf=
if [[ "$withperf" == 1 ]]; then
    perf=$(command -v perf || true)
    # Ubuntu's /usr/bin/perf is a wrapper that refuses kernels it does not know (WSL2).
    if [[ -z "$perf" ]] || ! "$perf" --version >/dev/null 2>&1; then
        perf=$(ls /usr/lib/linux-tools-*/perf 2>/dev/null | head -1 || true)
    fi
    [[ -n "$perf" ]] && "$perf" --version >/dev/null 2>&1 || { echo "perf not found (PERF=0 to run without)" >&2; exit 2; }
fi

mkdir -p "$HOME/loadres"
out="$HOME/loadres/$label"; run="$HOME/loadrun-$label"
# One run per label at a time: a second one would delete the first one's files.
exec 9>"$HOME/loadres/.$label.lock"
flock -n 9 || { echo "another run with label '$label' is in progress" >&2; exit 2; }
rm -rf -- "$out" "$run"; mkdir -p "$out" "$run"

fixture=$(mktemp -d /tmp/tfs-load-mysql.XXXXXXXX)
socket="$fixture/mysql.sock"
mpid=; spid=
cleanup() {
    [[ -n "$spid" ]] && kill -TERM "$spid" 2>/dev/null && wait "$spid" 2>/dev/null || true
    [[ -n "$mpid" ]] && kill "$mpid" 2>/dev/null && wait "$mpid" 2>/dev/null || true
    [[ "$fixture" =~ ^/tmp/tfs-load-mysql\.[[:alnum:]]{8}$ ]] && rm -rf -- "$fixture"
}
trap cleanup EXIT

mysqld --no-defaults --initialize-insecure --user="$(id -un)" --datadir="$fixture/data" >/dev/null 2>&1
mysqld --no-defaults --user="$(id -un)" --datadir="$fixture/data" --socket="$socket" --skip-networking \
    --secure-file-priv="$fixture" --mysqlx=OFF --max-connections=2000 \
    --pid-file="$fixture/server.pid" --log-error="$fixture/server.log" &
mpid=$!
client=(mysql --no-defaults --protocol=SOCKET --socket="$socket" --user=root)
for ((i=0; i<300; i++)); do "${client[@]}" -e 'SELECT 1' >/dev/null 2>&1 && break; sleep 0.1; done
"${client[@]}" -e "CREATE DATABASE tfs_market_test_load"
"${client[@]}" tfs_market_test_load < "$src/schema.sql"
python3 "$LOADBOT_DIR/seed_accounts.py" --count "$bots" | "${client[@]}" tfs_market_test_load

# Datapack and config of the binary's own revision.
cp -r "$src/data" "$run/data"
cp "$src/key.pem" "$run/"
cp "$here/load_scenario.lua" "$run/data/scripts/zz_load_scenario.lua"
cp "$bin" "$run/tfs"
sed -e "s|^mysqlDatabase = .*|mysqlDatabase = \"tfs_market_test_load\"|" \
    -e "s|^mysqlSock = .*|mysqlSock = \"$socket\"|" \
    -e "s|^mysqlUser = .*|mysqlUser = \"root\"|" -e "s|^mysqlHost = .*|mysqlHost = \"localhost\"|" \
    -e "s|^mysqlPass = .*|mysqlPass = \"\"|" \
    -e "s|^maxPlayers = .*|maxPlayers = 0|" \
    -e "s|^maxConnectionsPerIP = .*|maxConnectionsPerIP = 0|" \
    -e "s|^connectionRateLimitAllowed = .*|connectionRateLimitAllowed = 100000|" \
    -e "s|^connectionRateLimitMS = .*|connectionRateLimitMS = 1|" \
    -e "s|^bruteForceIpFailures = .*|bruteForceIpFailures = 100000|" \
    -e "s|^performanceMetricsEnabled = .*|performanceMetricsEnabled = true|" \
    -e "s|^ip = .*|ip = \"127.0.0.1\"|" \
    -e "s|^bindOnlyGlobalAddress = .*|bindOnlyGlobalAddress = true|" \
    "$src/config.lua.dist" > "$run/config.lua"
# No limits and predictable accounts: listen on loopback only.
grep -q '^bindOnlyGlobalAddress = true$' "$run/config.lua" && grep -q '^ip = "127.0.0.1"$' "$run/config.lua" \
    || { echo "could not force a loopback-only config" >&2; exit 1; }

cd "$run"
LOAD_MONSTERS=$monsters ./tfs > "$out/server.log" 2>&1 &
spid=$!
for ((i=0; i<600; i++)); do grep -q "SERVER ONLINE" "$out/server.log" && break; sleep 0.5; done
grep -q "SERVER ONLINE" "$out/server.log" || { echo "server did not come online"; tail -30 "$out/server.log"; exit 1; }
grep "\[load\]" "$out/server.log" || true
echo "rss_after_startup_kb=$(awk '/VmRSS/{print $2}' /proc/$spid/status)" | tee "$out/summary.txt"

ramp=$(( bots / 10 + 5 ))
python3 "$LOADBOT_DIR/loadbot.py" --key "$run/key.pem" --count "$bots" --ramp "$ramp" --duration "$duration" \
    $( [[ "${LOADBOT_ALLOW_LARGE:-0}" == 1 ]] && echo --allow-large ) \
    > "$out/loadbot.txt" 2>&1 &
bpid=$!

# Steady-state window: after the ramp plus 15 s of warmup, for duration-30 s.
sleep $(( ramp + 15 ))
window=$(( duration - 30 ))
snap() { for t in /proc/$spid/task/*; do echo "$(basename $t) $(cat $t/comm | tr ' ' '_') $(awk '{print $14+$15}' $t/stat)"; done; }
# Context switches of every thread of the server, not only the main one.
ctxt() { cat /proc/$spid/task/*/status 2>/dev/null | awk '/^voluntary_ctxt_switches/{v+=$2} /^nonvoluntary_ctxt_switches/{n+=$2} END{print "voluntary_ctxt_switches: " v; print "nonvoluntary_ctxt_switches: " n}'; }
snap > "$out/threads.before"
ctxt > "$out/ctxt.before"
t0=$(date +%s.%N)
perf_status=0
if [[ "$withperf" == 1 ]]; then
    "$perf" record -F 199 -g --call-graph dwarf,16384 -p "$spid" -o "$out/perf.data" -- sleep "$window" > "$out/perf-record.log" 2>&1 \
        || perf_status=$?
    if (( perf_status != 0 )) || [[ ! -s "$out/perf.data" ]]; then
        (( perf_status != 0 )) || perf_status=1
        echo "PROFILE FAILED (perf record status $perf_status), see $out/perf-record.log" | tee -a "$out/summary.txt" >&2
    fi
else
    sleep "$window"
fi
t1=$(date +%s.%N)
snap > "$out/threads.after"
ctxt > "$out/ctxt.after"
cat /proc/$spid/smaps_rollup > "$out/smaps_rollup.txt"
hz=$(getconf CLK_TCK)
python3 - "$out" "$t0" "$t1" "$hz" <<'EOF' | tee -a "$out/summary.txt"
import sys
out, t0, t1, hz = sys.argv[1], float(sys.argv[2]), float(sys.argv[3]), int(sys.argv[4])
def load(p):
    d = {}
    for line in open(p):
        tid, comm, ticks = line.split()
        d[tid] = (comm, int(ticks))
    return d
a, b = load(f"{out}/threads.before"), load(f"{out}/threads.after")
wall = t1 - t0
byname, total = {}, 0.0
for tid, (comm, ticks) in b.items():
    used = (ticks - a.get(tid, (comm, 0))[1]) / hz
    total += used
    byname[f"{comm}:{tid}"] = used
print(f"window_s={wall:.1f} process_cpu_pct={100*total/wall:.1f}")
for comm, used in sorted(byname.items(), key=lambda kv: -kv[1])[:8]:
    print(f"  thread {comm:<16} cpu_pct={100*used/wall:.1f}")
EOF
awk '/^Rss|^Pss|^Private/{print "  " $1 " " $2 " kB"}' "$out/smaps_rollup.txt" | tee -a "$out/summary.txt"
paste "$out/ctxt.before" "$out/ctxt.after" | awk '{print "  " $1 " delta=" $4-$2}' | tee -a "$out/summary.txt"
bot_status=0
wait "$bpid" || bot_status=$?
cat "$out/loadbot.txt" | tee -a "$out/summary.txt"
echo "server_log=$out/server.log"
if (( bot_status != 0 )); then
    echo "LOAD RUN FAILED: loadbot exit status $bot_status (not every bot logged in and stayed connected)" | tee -a "$out/summary.txt" >&2
    exit "$bot_status"
fi
exit "$perf_status"
