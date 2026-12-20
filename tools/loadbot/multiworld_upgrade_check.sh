#!/usr/bin/env bash
# Upgrade check for migration 71: a database created by an older schema.sql (with a
# character, VIP entry, guild and a house with items, access list and guest) is started
# by this server and must reach the current db_version with all of it kept, per world.
# For a local machine you own: it starts and stops its own database and server.
# usage: tools/loadbot/multiworld_upgrade_check.sh <old schema.sql> [tfs binary, default ./tfs] [multiWorld true|false]
#   git show <old commit>:schema.sql > /tmp/old-schema.sql
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
src=$(cd "$here/../.." && pwd)
old=$(realpath "${1:?old schema.sql}")
bin=$(realpath "${2:-$src/tfs}"); mw=${3:-false}
[[ -x "$bin" ]] || { echo "no tfs binary at $bin" >&2; exit 2; }
fixture=$(mktemp -d /tmp/mwup-mysql.XXXXXXXX); run=$(mktemp -d /tmp/mwup-w1.XXXXXXXX)
socket="$fixture/mysql.sock"; mpid=; p1=; fails=0
cleanup() {
    [[ -n "$p1" ]] && kill -TERM "$p1" 2>/dev/null && wait "$p1" 2>/dev/null
    [[ -n "$mpid" ]] && kill "$mpid" 2>/dev/null && wait "$mpid" 2>/dev/null
    for d in "$fixture" "$run"; do [[ "$d" =~ ^/tmp/mwup-[a-z0-9]+\.[[:alnum:]]{8}$ ]] && rm -rf -- "$d"; done
}
trap cleanup EXIT
check() { if [[ "$2" == "$3" ]]; then echo "PASS  $1"; else echo "FAIL  $1"; echo "      expected: $2"; echo "      actual:   $3"; fails=$((fails+1)); fi; }
# MariaDB and MySQL take different initialization and server options.
if command -v mariadb-install-db >/dev/null && command -v mariadbd >/dev/null; then
    mariadb-install-db --no-defaults --user="$(id -un)" --datadir="$fixture/data" \
        --auth-root-authentication-method=normal > "$fixture/init.log" 2>&1 || { cat "$fixture/init.log"; exit 1; }
    mariadbd --no-defaults --user="$(id -un)" --datadir="$fixture/data" --socket="$socket" --skip-networking \
        --pid-file="$fixture/server.pid" --log-error="$fixture/server.log" &
    client=$(command -v mariadb || command -v mysql)
else
    mysqld --no-defaults --initialize-insecure --user="$(id -un)" --datadir="$fixture/data" \
        > "$fixture/init.log" 2>&1 || { cat "$fixture/init.log"; exit 1; }
    mysqld --no-defaults --user="$(id -un)" --datadir="$fixture/data" --socket="$socket" --skip-networking \
        --secure-file-priv="$fixture" --mysqlx=OFF --pid-file="$fixture/server.pid" --log-error="$fixture/server.log" &
    client=$(command -v mysql)
fi
mpid=$!
sql=("$client" --no-defaults --protocol=SOCKET --socket="$socket" --user=root)
for ((i=0; i<300; i++)); do
    "${sql[@]}" -e 'SELECT 1' >/dev/null 2>&1 && break
    kill -0 "$mpid" 2>/dev/null || { echo "database did not start:"; cat "$fixture/server.log"; exit 1; }
    sleep 0.1
done
"${sql[@]}" -e "CREATE DATABASE mwup"
"${sql[@]}" mwup < "$old" || { echo "old schema import failed"; exit 1; }
q() { "${sql[@]}" -N -B mwup -e "$1"; }
q "INSERT INTO accounts (id, name, password, type) VALUES (900001, 'upacc', SHA1('x'), 1)"
q "INSERT INTO players (id, name, account_id, level, vocation, health, healthmax, experience, mana, manamax, cap, town_id, conditions)
   VALUES (900101, 'Old Knight', 900001, 8, 4, 185, 185, 4200, 90, 90, 470, 1, ''), (900102, 'Old Guest', 900001, 8, 4, 185, 185, 4200, 90, 90, 470, 1, '')"
q "INSERT INTO account_viplist (account_id, player_id, description) VALUES (900001, 900102, 'friend')"
q "INSERT INTO guilds (name, ownerid, creationdata) VALUES ('Old Guild', 900101, UNIX_TIMESTAMP())"
q "INSERT INTO houses (id, owner, name, town_id) VALUES (1, 900101, 'Old House', 1)"
q "INSERT INTO tile_store (house_id, data) VALUES (1, UNHEX('000000000000000000'))"
q "INSERT INTO house_lists (house_id, listid, list) VALUES (1, 256, 'Old Guest')"
q "INSERT INTO house_guests (house_id, player_id) VALUES (1, 900102)"
before=$(q "SELECT value FROM server_config WHERE config = 'db_version'")
echo "old db_version: $before"

cp -r "$src/data" "$run/data"; cp "$src/key.pem" "$run/"; cp "$bin" "$run/tfs"
sed -e "s|^mysqlDatabase = .*|mysqlDatabase = \"mwup\"|" -e "s|^mysqlSock = .*|mysqlSock = \"$socket\"|" \
    -e "s|^mysqlUser = .*|mysqlUser = \"root\"|" -e "s|^mysqlHost = .*|mysqlHost = \"localhost\"|" -e "s|^mysqlPass = .*|mysqlPass = \"\"|" \
    -e "s|^ip = .*|ip = \"127.0.0.1\"|" -e "s|^bindOnlyGlobalAddress = .*|bindOnlyGlobalAddress = true|" \
    -e "s|^multiWorld = .*|multiWorld = $mw|" -e "s|^worldName = .*|worldName = \"Astra Server\"|" \
    "$src/config.lua.dist" > "$run/config.lua"
(cd "$run" && exec ./tfs > server.log 2>&1) & p1=$!
for ((i=0; i<900; i++)); do grep -q "SERVER ONLINE" "$run/server.log" && break; kill -0 "$p1" 2>/dev/null || break; sleep 0.2; done
check "server online after the upgrade" "1" "$(grep -c 'SERVER ONLINE' "$run/server.log")"
check "db_version after the upgrade" "73" "$(q "SELECT value FROM server_config WHERE config = 'db_version'")"
grep -iE "migration|failed|error" "$run/server.log" | grep -viE "condition.lua|promote|Lua Script Error|Scripts Interface|^\s*\[ERROR *\] \^ *$" | head -10 | sed 's/^/LOG /'
kill -TERM "$p1"; wait "$p1"; p1=
check "world 1 row" "1" "$(q "SELECT COUNT(*) FROM worlds WHERE id = 1")"
check "characters kept in world 1" "2 2" "$(q "SELECT COUNT(*), SUM(world_id = 1) FROM players WHERE account_id = 900001" | tr '\t' ' ')"
check "VIP entry kept" "1" "$(q "SELECT COUNT(*) FROM account_viplist WHERE account_id = 900001 AND world_id = 1")"
check "guild kept" "1" "$(q "SELECT COUNT(*) FROM guilds WHERE name = 'Old Guild' AND world_id = 1")"
check "house owner kept" "900101" "$(q "SELECT owner FROM houses WHERE id = 1 AND world_id = 1" | tr '\t' ' ')"
check "house items kept" "1" "$(q "SELECT COUNT(*) > 0 FROM tile_store WHERE house_id = 1 AND world_id = 1")"
check "house list kept" "1" "$(q "SELECT COUNT(*) FROM house_lists WHERE house_id = 1 AND world_id = 1")"
check "house guest kept" "1" "$(q "SELECT COUNT(*) FROM house_guests WHERE house_id = 1 AND world_id = 1")"
check "new keys in place" "players_name_world_unique guilds_name_world_unique account_player_world_unique" \
  "$(q "SELECT INDEX_NAME FROM information_schema.STATISTICS WHERE TABLE_SCHEMA = DATABASE() AND INDEX_NAME IN ('players_name_world_unique','guilds_name_world_unique','account_player_world_unique') AND SEQ_IN_INDEX = 1 ORDER BY FIELD(INDEX_NAME,'players_name_world_unique','guilds_name_world_unique','account_player_world_unique')" | tr '\n' ' ' | sed 's/ $//')"
check "house_guests key holds the world" "house_id player_id world_id" "$(q "SELECT COLUMN_NAME FROM information_schema.STATISTICS WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = 'house_guests' AND INDEX_NAME = 'PRIMARY' ORDER BY SEQ_IN_INDEX" | tr '\n' ' ' | sed 's/ $//')"
echo "fails=$fails"; exit $(( fails > 0 ))
