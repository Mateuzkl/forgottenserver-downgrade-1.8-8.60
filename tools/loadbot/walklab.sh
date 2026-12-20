#!/usr/bin/env bash
# Walk timing lab: disposable MySQL + server on loopback + walkprobe under tc netem.
#
# Usage: walklab.sh SERVER_BIN SOURCE_DIR OUT_DIR "LEVELS" "DELAYS_MS" [EXTRA_PROBE_ARGS...]
#   LEVELS     space separated character levels, e.g. "8 300 600"
#   DELAYS_MS  one-way netem delay on lo, e.g. "0 15 30 50 75 100 150"; RTT = 2 x delay.
#              A value "D/J/L" adds jitter J ms and loss L% (e.g. "75/20/0.5").
# Needs root (tc). Removes its qdisc, database and run directory at exit.
set -euo pipefail
bin=$(realpath "${1:?server binary}"); src=$(realpath "${2:?source dir}"); out=${3:?out dir}
levels=${4:?levels}; delays=${5:?delays}; shift 5
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$out"; out=$(realpath "$out")
run=$(mktemp -d /tmp/walklab-run.XXXXXXXX)
fixture=$(mktemp -d /tmp/walklab-mysql.XXXXXXXX)
socket="$fixture/mysql.sock"; mpid=; spid=
# The lab owns the root qdisc of lo only while it installed one; never touch a qdisc
# that someone else set up (another run, or the operator).
own_qdisc=0
drop_qdisc() {
    if (( own_qdisc )); then
        tc qdisc del dev lo root 2>/dev/null || true
        own_qdisc=0
    fi
}
cleanup() {
    drop_qdisc
    [[ -n "$spid" ]] && kill -TERM "$spid" 2>/dev/null && wait "$spid" 2>/dev/null || true
    [[ -n "$mpid" ]] && kill "$mpid" 2>/dev/null && wait "$mpid" 2>/dev/null || true
    [[ "$fixture" =~ ^/tmp/walklab-mysql\.[[:alnum:]]{8}$ ]] && rm -rf -- "$fixture"
    [[ "$run" =~ ^/tmp/walklab-run\.[[:alnum:]]{8}$ ]] && rm -rf -- "$run"
}
trap cleanup EXIT
if tc qdisc show dev lo | grep -q 'qdisc netem'; then
    echo "lo already has a netem qdisc (another run?); remove it first" >&2; exit 2
fi

mysqld --no-defaults --initialize-insecure --user="$(id -un)" --datadir="$fixture/data" >/dev/null 2>&1
mysqld --no-defaults --user="$(id -un)" --datadir="$fixture/data" --socket="$socket" --skip-networking \
    --secure-file-priv="$fixture" --mysqlx=OFF --pid-file="$fixture/server.pid" --log-error="$fixture/server.log" &
mpid=$!
client=(mysql --no-defaults --protocol=SOCKET --socket="$socket" --user=root)
for ((i=0; i<300; i++)); do "${client[@]}" -e 'SELECT 1' >/dev/null 2>&1 && break; sleep 0.1; done
"${client[@]}" -e "CREATE DATABASE walklab"
"${client[@]}" walklab < "$src/schema.sql"
first=1
# "god" seeds a level 8 character in the god group (access: steps at maxGodSpeed)
for lv in $levels; do
    python3 "$here/seed_accounts.py" --count 1 --first "$first" --level "${lv/god/8}" \
        --account-prefix walk --char-prefix Walker | "${client[@]}" walklab
    if [[ "$lv" == god ]]; then
        "${client[@]}" walklab -e "UPDATE players SET group_id = 6 WHERE name = 'Walker$first';
            UPDATE accounts SET type = 5 WHERE name = 'walk$first'"
    fi
    first=$((first + 1))
done

cp -r "$src/data" "$run/data"; cp "$src/key.pem" "$run/"; cp "$bin" "$run/tfs"
sed -e "s|^mysqlDatabase = .*|mysqlDatabase = \"walklab\"|" \
    -e "s|^mysqlSock = .*|mysqlSock = \"$socket\"|" \
    -e "s|^mysqlUser = .*|mysqlUser = \"root\"|" -e "s|^mysqlHost = .*|mysqlHost = \"localhost\"|" \
    -e "s|^mysqlPass = .*|mysqlPass = \"\"|" \
    -e "s|^ip = .*|ip = \"127.0.0.1\"|" -e "s|^bindOnlyGlobalAddress = .*|bindOnlyGlobalAddress = true|" \
    -e "s|^connectionRateLimitAllowed = .*|connectionRateLimitAllowed = 100000|" \
    -e "s|^bruteForceIpFailures = .*|bruteForceIpFailures = 100000|" \
    "$src/config.lua.dist" > "$run/config.lua"
grep -q '^ip = "127.0.0.1"$' "$run/config.lua" || { echo "loopback config failed" >&2; exit 1; }
cd "$run"
TFS_WALK_TRACE_PLAYER_GUID=${WALK_TRACE_GUID:-0} ./tfs > "$out/server.log" 2>&1 &
spid=$!
for ((i=0; i<600; i++)); do grep -q "SERVER ONLINE" "$out/server.log" && break; sleep 0.5; done
grep -q "SERVER ONLINE" "$out/server.log" || { tail -30 "$out/server.log"; exit 1; }

n=1
for lv in $levels; do
    # step speed as the server computes it: playerMaxSpeed caps players, gods use maxGodSpeed
    if [[ "$lv" == god ]]; then
        speed=$(awk -F'= *' '/^maxGodSpeed/{print $2}' "$run/config.lua")
    else
        speed=$((220 + 2 * (lv - 1)))
        max=$(awk -F'= *' '/^playerMaxSpeed/{print $2}' "$run/config.lua")
        (( speed > max )) && speed=$max
    fi
    for d in $delays; do
        IFS=/ read -r dl jit loss <<<"$d"
        drop_qdisc
        if [[ "$dl" != 0 || -n "${jit:-}" ]]; then
            spec="delay ${dl}ms"; [[ -n "${jit:-}" ]] && spec+=" ${jit}ms distribution normal"
            [[ -n "${loss:-}" ]] && spec+=" loss ${loss}%"
            # jitter must not reorder TCP segments on lo
            tc qdisc add dev lo root netem $spec rate 10gbit
            own_qdisc=1
        fi
        tag="lv${lv}_d${d//\//-}"
        # ground speed of the probe area comes from the calibration (GROUND env, default 150)
        # both sides never go below the 50 ms server beat
        step=$(python3 -c "print(max(50, 1000*${GROUND:-150}//$speed))")
        sleep 1
        # a reused OUT_DIR must not report an earlier run's result for a failed probe
        rm -f -- "$out/$tag.json"
        python3 "$here/walkprobe.py" --key "$run/key.pem" --account "walk$n" --password loadbot \
            --character "Walker$n" --step-ms "$step" --json "$out/$tag.json" "$@" > "$out/$tag.txt" 2>&1 \
            || echo "probe $tag exit $?" >> "$out/errors.txt"
        echo "$tag step_ms=$step $(python3 -c "import json;s=json.load(open('$out/$tag.json'))['summary'];c=s['confirm_interval_ms'];print('ack_p50=%.0f stall_mean=%.0f stalled=%s/%s conf_iv_p50=%s'%(s['ack_ms']['p50'],s['stall_ms']['mean'],s['stall_ms']['steps_with_stall'],s['steps_ok'],'%.0f'%c['p50'] if c else 'n/a'))" 2>/dev/null || echo failed)"
    done
    n=$((n + 1))
done
