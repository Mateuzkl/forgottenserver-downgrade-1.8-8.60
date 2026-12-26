#!/usr/bin/env bash
# Two-world lab: one disposable MariaDB/MySQL, two TFS processes that share it.
#   world 1 "Astra Server"  login/status 7171, game 7172, admin 7170 (login server)
#   world 2 "NexaServer 2"  game 7272, status 7271, admin 7270 (no login port)
# It checks the character list, game logins per world, the shared Account Manager (one
# in the list, it asks the world of each new character, each session in an instance of
# its own), that two worlds never see each other's players at the same position, the world lock,
# per-world house data and world 2 running alone.
# For a local machine you own: it starts and stops its own database and servers.
# usage: tools/loadbot/multiworld_lab.sh [tfs binary, default ./tfs]
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
src=$(cd "$here/../.." && pwd)
bin=$(realpath "${1:-$src/tfs}")
[[ -x "$bin" ]] || { echo "no tfs binary at $bin" >&2; exit 2; }
fixture=$(mktemp -d /tmp/mwlab-mysql.XXXXXXXX)
run1=$(mktemp -d /tmp/mwlab-w1.XXXXXXXX)
run2=$(mktemp -d /tmp/mwlab-w2.XXXXXXXX)
run3=$(mktemp -d /tmp/mwlab-w3.XXXXXXXX)
socket="$fixture/mysql.sock"; mpid=; p1=; p2=; hold=; holdam=; live=; ns1=; ns2=
fails=0
cleanup() {
    [[ -n "$hold" ]] && kill "$hold" 2>/dev/null && wait "$hold" 2>/dev/null
    [[ -n "$holdam" ]] && kill "$holdam" 2>/dev/null && wait "$holdam" 2>/dev/null
    [[ -n "$live" ]] && kill "$live" 2>/dev/null && wait "$live" 2>/dev/null
    # unshare ignores SIGTERM while it waits: signal the server (its child) first.
    for ns in "$ns2" "$ns1"; do
        [[ -n "$ns" ]] || continue
        pkill -TERM -P "$ns" 2>/dev/null; wait "$ns" 2>/dev/null
    done
    [[ -n "$p2" ]] && kill -TERM "$p2" 2>/dev/null && wait "$p2" 2>/dev/null
    [[ -n "$p1" ]] && kill -TERM "$p1" 2>/dev/null && wait "$p1" 2>/dev/null
    [[ -n "$mpid" ]] && kill "$mpid" 2>/dev/null && wait "$mpid" 2>/dev/null
    for d in "$fixture" "$run1" "$run2" "$run3"; do [[ "$d" =~ ^/tmp/mwlab-[a-z0-9]+\.[[:alnum:]]{8}$ ]] && rm -rf -- "$d"; done
}
trap cleanup EXIT
check() { # name expected actual
    if [[ "$2" == "$3" ]]; then echo "PASS  $1"; else echo "FAIL  $1"; echo "      expected: $2"; echo "      actual:   $3"; fails=$((fails+1)); fi
}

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
"${sql[@]}" -e "CREATE DATABASE mwlab"
"${sql[@]}" mwlab < "$src/schema.sql" || { echo "schema import failed"; exit 1; }
q() { "${sql[@]}" -N -B mwlab -e "$1"; }

mkconf() { # dir worldId loginServer name
    cp -r "$src/data" "$1/data"; cp "$src/key.pem" "$1/"; cp "$bin" "$1/tfs"
    sed -e "s|^mysqlDatabase = .*|mysqlDatabase = \"mwlab\"|" \
        -e "s|^mysqlSock = .*|mysqlSock = \"$socket\"|" \
        -e "s|^mysqlUser = .*|mysqlUser = \"root\"|" -e "s|^mysqlHost = .*|mysqlHost = \"localhost\"|" \
        -e "s|^mysqlPass = .*|mysqlPass = \"\"|" \
        -e "s|^ip = .*|ip = \"127.0.0.1\"|" -e "s|^bindOnlyGlobalAddress = .*|bindOnlyGlobalAddress = true|" \
        -e "s|^serverName = .*|serverName = \"$4\"|" \
        -e "s|^multiWorld = .*|multiWorld = true|" -e "s|^worldId = .*|worldId = $2|" \
        -e "s|^multiWorldLoginServer = .*|multiWorldLoginServer = $3|" -e "s|^adminPort = .*|adminPort = $5|" \
        -e "s|^marketSystemEnabled = .*|marketSystemEnabled = true|" \
        -e "s|^connectionRateLimitAllowed = .*|connectionRateLimitAllowed = 100000|" \
        -e "s|^bruteForceIpFailures = .*|bruteForceIpFailures = 100000|" \
        "$src/config.lua.dist" > "$1/config.lua"
    grep -q '^multiWorld = true$' "$1/config.lua" || { echo "config edit failed"; exit 1; }
}
wait_online() { # log pid
    for ((i=0; i<900; i++)); do
        grep -q "SERVER ONLINE" "$1" && return 0
        kill -0 "$2" 2>/dev/null || { echo "server exited:"; tail -30 "$1"; return 1; }
        sleep 0.2
    done
    echo "server not online in 180s"; tail -30 "$1"; return 1
}

echo "== world 1 (runs the migration) =="
mkconf "$run1" 1 true "Astra Server" 7170
# Lab-only command to call player:addTibiaCoins / player:removeTibiaCoins.
cat > "$run1/data/scripts/talkactions/lab_coins.lua" <<'LUA'
local labCoins = TalkAction("/labcoins")
function labCoins.onSay(player, words, param)
	local op, amount = param:match("^(%a+) (%d+)$")
	local ok
	if op == "add" then
		ok = player:addTibiaCoins(tonumber(amount))
	elseif op == "remove" then
		ok = player:removeTibiaCoins(tonumber(amount))
	end
	player:sendTextMessage(MESSAGE_STATUS_CONSOLE_BLUE, "labcoins " .. tostring(ok))
	return false
end
labCoins:separator(" ")
labCoins:register()
LUA
(cd "$run1" && exec ./tfs > server.log 2>&1) & p1=$!
wait_online "$run1/server.log" "$p1" || exit 1
check "world 1 row filled from config.lua" "Astra Server 127.0.0.1 7172" "$(q "SELECT name, ip, port FROM worlds WHERE id = 1" | tr '\t' ' ')"
check "db_version after migrations" "74" "$(q "SELECT value FROM server_config WHERE config = 'db_version'")"
check "no duplicate house foreign keys" "1 1 1" "$(q "SELECT COUNT(*) FROM information_schema.REFERENTIAL_CONSTRAINTS WHERE CONSTRAINT_SCHEMA = DATABASE() AND CONSTRAINT_NAME IN ('fk_house_lists_house_world') UNION ALL SELECT COUNT(*) FROM information_schema.REFERENTIAL_CONSTRAINTS WHERE CONSTRAINT_SCHEMA = DATABASE() AND TABLE_NAME = 'house_guests' AND REFERENCED_TABLE_NAME = 'houses' UNION ALL SELECT COUNT(*) FROM information_schema.REFERENTIAL_CONSTRAINTS WHERE CONSTRAINT_SCHEMA = DATABASE() AND TABLE_NAME = 'tile_store' AND REFERENCED_TABLE_NAME = 'houses'" | tr '\n' ' ' | sed 's/ $//')"

echo "== world 2 row, accounts and characters =="
q "INSERT INTO worlds (id, name, type, motd, location, ip, port, port_status, creation)
   VALUES (2, 'NexaServer 2', 'pvp', 'Welcome to NexaServer 2', 'South America', '127.0.0.1', 7272, 7271, UNIX_TIMESTAMP())"
q "INSERT INTO accounts (id, name, password, type) VALUES (900001, 'mwacc', SHA1('mwpass'), 1)"
for c in "Astra Knight:1" "Nexa Knight:2" "Twin Name:1" "Twin Name:2"; do
    q "INSERT INTO players (name, account_id, level, vocation, health, healthmax, experience, mana, manamax, cap, town_id, conditions, world_id)
       VALUES ('${c%%:*}', 900001, 8, 4, 185, 185, 4200, 90, 90, 470, 1, '', ${c##*:})"
done
check "same name allowed in two worlds" "2" "$(q "SELECT COUNT(*) FROM players WHERE name = 'Twin Name'")"

echo "== market statistics, seeded before world 2 refreshes its own =="
# market.lua rebuilds the statistics of its world at startup: world 2 must count only
# its own accepted sales and leave the statistics of world 1 alone.
now=$(date +%s)
for h in "Astra Knight:1:100" "Nexa Knight:2:900"; do
    IFS=: read -r who w price <<< "$h"
    q "INSERT INTO market_history (player_id, world_id, sale, itemtype, amount, price, expires_at, inserted, state)
       VALUES ((SELECT id FROM players WHERE name = '$who'), $w, 1, 2160, 1, $price, $now, $now, 3)"
done
q "INSERT INTO market_statistics (itemtype, world_id, sale, day, transactions, total_price, highest_price, lowest_price)
   VALUES (2160, 1, 1, FLOOR($now / 86400) * 86400, 7, 3885, 555, 555)"

echo "== world 2 =="
mkconf "$run2" 2 false "NexaServer 2" 7270
# World 2 starts its characters at another level: the shared Account Manager (world 1)
# must use it for world 2's characters.
sed -i -e 's/^newPlayerLevel = .*/newPlayerLevel = 20/' -e 's/^newPlayerCap = .*/newPlayerCap = 777/' "$run2/config.lua"
(cd "$run2" && exec ./tfs > server.log 2>&1) & p2=$!
wait_online "$run2/server.log" "$p2" || exit 1
check "world 2 banner shows its own ports" "1" "$(grep -c 'Ports *- / 7272' "$run2/server.log")"
check "world 2 listens on 7270/7271/7272 and not on 7171" "7270 7271 7272" "$(ss -ltnp | grep "pid=$p2," | grep -oE '127\.0\.0\.1:[0-9]+' | cut -d: -f2 | sort -u | tr '\n' ' ' | sed 's/ $//')"
check "world 1 listens on admin 7170 and 7171/7172" "7170 7171 7172" "$(ss -ltnp | grep "pid=$p1," | grep -oE '127\.0\.0\.1:[0-9]+' | cut -d: -f2 | sort -u | tr '\n' ' ' | sed 's/ $//')"

check "world 2 wrote its house rows at startup" "1" "$(q "SELECT COUNT(*) > 0 FROM houses WHERE world_id = 2")"
check "world 2 statistics count only its own sales" "1 900 900" "$(q "SELECT transactions, highest_price, lowest_price FROM market_statistics WHERE world_id = 2 AND itemtype = 2160" | tr '\t' ' ')"
check "world 1 statistics survive a world 2 refresh" "7 555" "$(q "SELECT transactions, highest_price FROM market_statistics WHERE world_id = 1 AND itemtype = 2160" | tr '\t' ' ')"

probe() { python3 "$here/multiworld_probe.py" "$here" "$@" --key "$src/key.pem" --account mwacc --password mwpass; }
echo "== character list from the login server (7171) =="
list=$(probe charlist --port 7171)
echo "$list" | python3 -c 'import json,sys; [print("      ", c) for c in json.load(sys.stdin)]'
check "character list carries the world of each character" \
  '[["Account Manager", "Account Manager", 7172], ["Astra Knight", "Astra Server", 7172], ["Twin Name", "Astra Server", 7172], ["Nexa Knight", "NexaServer 2", 7272], ["Twin Name", "NexaServer 2", 7272]]' \
  "$(echo "$list" | python3 -c 'import json,sys; print(json.dumps([[c["name"], c["world"], c["port"]] for c in json.load(sys.stdin)]))')"

echo "== game logins =="
check "Astra Knight on world 1" "OK" "$(probe game --port 7172 --character 'Astra Knight')"
check "Nexa Knight on world 2" "OK" "$(probe game --port 7272 --character 'Nexa Knight')"
r=$(probe game --port 7172 --character 'Nexa Knight'); check "Nexa Knight refused on world 1" "REFUSED" "${r%%:*}"
r=$(probe game --port 7272 --character 'Astra Knight'); check "Astra Knight refused on world 2" "REFUSED" "${r%%:*}"
q "UPDATE players SET lastlogin = 0 WHERE name = 'Twin Name'"
check "Twin Name on world 2" "OK" "$(probe game --port 7272 --character 'Twin Name')"
sleep 2
check "only the world 2 Twin Name logged in" "1:0 2:1" "$(q "SELECT world_id, lastlogin > 0 FROM players WHERE name = 'Twin Name' ORDER BY world_id" | tr '\t' ':' | tr '\n' ' ' | sed 's/ $//')"

echo "== one shared Account Manager (accountManagerWorld = 1) =="
check "each world still has its Account Manager row" "1 2" "$(q "SELECT world_id FROM players WHERE account_id = 1 AND name = 'Account Manager' ORDER BY world_id" | tr '\n' ' ' | sed 's/ $//')"
am() { probe game --port 7172 --character 'Account Manager' --say "$1" --hold 1; }
create="character|%s|yes|male|yes|knight|yes|%s"
r=$(am "$(printf "$create" 'Nexa Made' 2)")
echo "$r" | sed -n 's/^HEARD: /      heard: /p' | cut -c1-400
check "the Account Manager asks the world after the vocation" "1" "$(echo "$r" | grep -c "In which world should this character be created? Type the world name or number: 1 - 'Astra Server', 2 - 'NexaServer 2'")"
check "world 2 by number: the character is in world 2" "2" "$(q "SELECT world_id FROM players WHERE name = 'Nexa Made'")"
am "$(printf "$create" 'Astra Made' 'astra server')" > /dev/null
check "world 1 by name (any case): the character is in world 1" "1" "$(q "SELECT world_id FROM players WHERE name = 'Astra Made'")"
check "each world's character starts with its own world's newPlayer settings" "Astra Made 8 470 | Nexa Made 20 777" \
  "$(q "SELECT CONCAT(name, ' ', level, ' ', cap) FROM players WHERE name IN ('Astra Made', 'Nexa Made') ORDER BY name" | paste -sd'|' | sed 's/|/ | /')"
saved=$(q "SELECT value FROM server_config WHERE config = 'new_player_2'")
q "DELETE FROM server_config WHERE config = 'new_player_2'"
r=$(am "$(printf "$create" 'Early Made' 2)")
check "a world that has not published its settings is not offered for creation" "1 0" "$(echo "$r" | grep -c 'NexaServer 2 is not ready for new characters yet') $(q "SELECT COUNT(*) FROM players WHERE name = 'Early Made'")"
q "INSERT INTO server_config (config, value) VALUES ('new_player_2', '$saved')"
r=$(am "$(printf "$create" 'Lost Made' 9)")
check "an unknown world is asked again, nothing created" "1 0" "$(echo "$r" | grep -c "I don't know that world") $(q "SELECT COUNT(*) FROM players WHERE name = 'Lost Made'")"
r=$(am "$(printf "$create" 'Twin Name' 2)")
check "a name taken in the chosen world is refused" "1 2" "$(echo "$r" | grep -c 'already exists in NexaServer 2') $(q "SELECT COUNT(*) FROM players WHERE name = 'Twin Name'")"
am "$(printf "$create" 'Nexa Knight' 1)" > /dev/null
check "the same name in another world is allowed" "1 2" "$(q "SELECT world_id FROM players WHERE name = 'Nexa Knight' ORDER BY world_id" | tr '\n' ' ' | sed 's/ $//')"
check "Nexa Made logs in on world 2" "OK" "$(probe game --port 7272 --character 'Nexa Made')"
r=$(probe game --port 7172 --character 'Nexa Made'); check "Nexa Made refused on world 1" "REFUSED" "${r%%:*}"
am "delete|Nexa Made|yes" > /dev/null
check "the shared Account Manager deletes a world 2 character" "1" "$(q "SELECT deletion <> 0 FROM players WHERE name = 'Nexa Made'")"
r=$(am "delete|Nexa Knight|yes|2")
check "a name in two worlds: it asks from which world" "1" "$(echo "$r" | grep -c 'in more than one world. From which world should it be deleted?')"
check "only the chosen world's character is deleted" "1:0 2:1" "$(q "SELECT world_id, deletion <> 0 FROM players WHERE name = 'Nexa Knight' ORDER BY world_id" | tr '\t' ':' | tr '\n' ' ' | sed 's/ $//')"
q "UPDATE players SET deletion = 0 WHERE name = 'Nexa Knight'"
q "DELETE FROM players WHERE name = 'Nexa Knight' AND world_id = 1"

echo "== /coins changes the account balance under a row lock =="
# A gamemaster in world 1 adjusts the coins of a world 1 character; the balance is the
# account's, so the command reads and writes it in one locked transaction.
q "INSERT INTO accounts (id, name, password, type, tibia_coins) VALUES (900002, 'mwgod', SHA1('mwpass'), 6, 0)"
q "INSERT INTO players (name, account_id, group_id, level, vocation, health, healthmax, experience, mana, manamax, cap, town_id, conditions, world_id)
   VALUES ('Lab God', 900002, 6, 8, 4, 185, 185, 4200, 90, 90, 470, 1, '', 1)"
q "UPDATE accounts SET tibia_coins = 100 WHERE id = 900001"
python3 "$here/multiworld_probe.py" "$here" game --port 7172 --key "$src/key.pem" --account mwgod --password mwpass --character 'Lab God' \
  --say "/coins add, Astra Knight, 25|/coins remove, Astra Knight, 5|/coins remove, Astra Knight, 1000" --hold 1 > /dev/null
check "/coins add and remove apply to the account, an excessive removal changes nothing" "120" "$(q "SELECT tibia_coins FROM accounts WHERE id = 900001")"
check "/coins leaves no open transaction behind (history written)" "2" "$(q "SELECT COUNT(*) FROM shop_history WHERE account = 900001")"
# player:addTibiaCoins / removeTibiaCoins change the balance with one relative update.
q "UPDATE players SET lastlogin = 0 WHERE name = 'Lab God'"
python3 "$here/multiworld_probe.py" "$here" game --port 7172 --key "$src/key.pem" --account mwgod --password mwpass --character 'Lab God' \
  --say "/labcoins add 30|/labcoins remove 50|/labcoins remove 10" --hold 1 > /dev/null
check "addTibiaCoins and removeTibiaCoins apply, a removal above the balance is refused" "20" "$(q "SELECT tibia_coins FROM accounts WHERE id = 900002")"

echo "== the worlds do not see each other at the same position =="
# Astra Knight stands on world 1 where the Account Manager appears. Lab Peer (another
# account, world 1, same position) is the control and must see it; Nexa Knight (world 2,
# same position) and every Account Manager session (a private instance) must not.
q "INSERT INTO accounts (id, name, password, type) VALUES (900003, 'mwpeer', SHA1('mwpass'), 1)"
q "INSERT INTO players (name, account_id, level, vocation, health, healthmax, experience, mana, manamax, cap, town_id, conditions, world_id)
   VALUES ('Lab Peer', 900003, 8, 4, 185, 185, 4200, 90, 90, 470, 1, '', 1)"
peer() { python3 "$here/multiworld_probe.py" "$here" game --port 7172 --key "$src/key.pem" --account mwpeer --password mwpass --character 'Lab Peer' "$@"; }
q "UPDATE players p JOIN (SELECT posx, posy, posz FROM players WHERE account_id = 1 AND name = 'Account Manager' AND world_id = 1) am
   SET p.posx = am.posx, p.posy = am.posy, p.posz = am.posz WHERE p.name IN ('Astra Knight', 'Nexa Knight', 'Lab Peer')"
probe game --port 7172 --character 'Astra Knight' --hold 25 > "$run1/hold.log" 2>&1 & hold=$!
sleep 3
check "Astra Knight is online on world 1" "1" "$(q "SELECT COUNT(*) FROM players_online o JOIN players p ON p.id = o.player_id WHERE p.name = 'Astra Knight' AND o.world_id = 1")"
r=$(peer --look 'Astra Knight' --hold 2)
check "control: Lab Peer (another account, world 1, same position) sees Astra Knight" "SEEN: Astra Knight" "$(echo "$r" | grep '^SEEN')"
r=$(probe game --port 7172 --character 'Account Manager' --look 'Astra Knight' --hold 2)
check "the shared Account Manager (world 1) does not see Astra Knight" "SEEN: -" "$(echo "$r" | grep '^SEEN')"
r=$(probe game --port 7272 --character 'Account Manager' --look 'Astra Knight' --hold 2)
check "the Account Manager of world 2 does not see Astra Knight" "SEEN: -" "$(echo "$r" | grep '^SEEN')"
r=$(probe game --port 7272 --character 'Nexa Knight' --look 'Astra Knight' --hold 2)
check "Nexa Knight (world 2, same position) does not see Astra Knight" "SEEN: -" "$(echo "$r" | grep '^SEEN')"
wait "$hold"; hold=
# The other way round: a player next to a live Account Manager session does not see it.
# Astra Knight stands on the same tile at the same time: Lab Peer seeing it proves the
# look ran while both were there.
probe game --port 7172 --character 'Astra Knight' --hold 14 > "$run1/hold.log" 2>&1 & hold=$!
probe game --port 7172 --character 'Account Manager' --hold 12 > "$run1/hold-am.log" 2>&1 & holdam=$!
sleep 4
r=$(peer --look 'Account Manager|Astra Knight' --hold 2)
check "Lab Peer sees Astra Knight but not the Account Manager on its tile" "SEEN: Astra Knight" "$(echo "$r" | grep '^SEEN')"
wait "$holdam"; wait "$hold"; hold=; holdam=
check "the Account Manager session was online during that look" "OK" "$(head -1 "$run1/hold-am.log")"
check "the Account Manager keeps its position after logout" "1" "$(q "SELECT COUNT(*) FROM players a JOIN players k ON k.name = 'Lab Peer' WHERE a.account_id = 1 AND a.name = 'Account Manager' AND a.world_id = 1 AND a.posx = k.posx AND a.posy = k.posy AND a.posz = k.posz")"

echo "== one process per world =="
check "world 1 and world 2 hold their locks" "2" "$(q "SELECT COUNT(*) FROM server_config WHERE config IN ('world_lock_1', 'world_lock_2')")"
mkconf "$run3" 2 false "NexaServer 2" 0
(cd "$run3" && timeout 120 ./tfs > server.log 2>&1); rc=$?
check "a second process for world 2 refuses to start" "1 1" "$(( rc != 0 )) $(grep -c 'world 2 is already running' "$run3/server.log")"

echo "== house data stays per world =="
# House 1 of world 2: owner, an access list and an item row (position 0,0,0 is skipped
# on load). World 1 saving its own house 1 must not touch any of them.
hid=1
q "INSERT INTO houses (id, world_id, owner, name, town_id) VALUES ($hid, 2, (SELECT id FROM players WHERE name = 'Nexa Knight'), 'Nexa House', 1)
   ON DUPLICATE KEY UPDATE owner = VALUES(owner), name = VALUES(name)"
q "INSERT INTO tile_store (house_id, world_id, data) VALUES ($hid, 2, UNHEX('000000000000000000'))"
q "INSERT INTO house_lists (house_id, world_id, listid, list) VALUES ($hid, 2, 256, 'Nexa Knight')"
kill -TERM "$p1"; wait "$p1"; p1=
check "world 1 released its lock on shutdown" "0" "$(q "SELECT COUNT(*) FROM server_config WHERE config = 'world_lock_1'")"
check "world 1 saved its houses on shutdown" "1" "$(q "SELECT COUNT(*) > 0 FROM houses WHERE world_id = 1")"
check "world 2 house row untouched" "Nexa House" "$(q "SELECT name FROM houses WHERE world_id = 2 AND id = $hid AND owner > 0")"
check "world 2 house items survive a world 1 save" "1" "$(q "SELECT COUNT(*) FROM tile_store WHERE world_id = 2 AND house_id = $hid")"
check "world 2 house lists survive a world 1 save" "1" "$(q "SELECT COUNT(*) FROM house_lists WHERE world_id = 2 AND house_id = $hid")"

echo "== world 2 alone (world 1 down) =="
check "world 2 still serves its character" "OK" "$(probe game --port 7272 --character 'Nexa Knight')"
r=$(probe charlist --port 7171 2>&1 | tail -1); check "no login service without world 1" "1" "$(echo "$r" | grep -c 'ConnectionRefusedError')"

echo "== world 2 loses its lock to another process =="
# As if an operator had removed world 2's lock and another process took the world:
# world 2 must stop by itself without saving the world (a save would delete 91002, which
# is not in its storage map) and leave the new owner's lock alone.
q "INSERT INTO game_storage (\`key\`, value, world_id) VALUES (91002, 555, 2)"
q "UPDATE server_config SET value = CONCAT('otherhost|1|', UNIX_TIMESTAMP()) WHERE config = 'world_lock_2'"
for ((i=0; i<500; i++)); do kill -0 "$p2" 2>/dev/null || break; sleep 0.2; done
stopped=$(kill -0 "$p2" 2>/dev/null && echo running || echo stopped)
[[ "$stopped" == running ]] && kill -TERM "$p2"
wait "$p2"; p2=
check "world 2 stops by itself after losing its lock" "stopped 1" "$stopped $(grep -c 'is now run by another process' "$run2/server.log")"
check "world 2 did not save the world after losing it" "555" "$(q "SELECT value FROM game_storage WHERE \`key\` = 91002 AND world_id = 2")"
check "world 2 left the new owner's lock alone" "otherhost" "$(q "SELECT SUBSTRING_INDEX(value, '|', 1) FROM server_config WHERE config = 'world_lock_2'")"

echo "== world 2 restarts and stops normally, world 1 starts again on its own =="
# The other owner is gone. Each world saves its global storages by rewriting its own
# rows: a world 2 shutdown must leave world 1's global storages alone.
q "DELETE FROM server_config WHERE config = 'world_lock_2'"
q "INSERT INTO game_storage (\`key\`, value, world_id) VALUES (91001, 777, 1)"
(cd "$run2" && exec ./tfs > server2.log 2>&1) & p2=$!
wait_online "$run2/server2.log" "$p2" || exit 1
# Account storages are shared: a row another world saved after world 2 loaded them
# must survive world 2's save (it writes only the keys it changed).
q "INSERT INTO account_storage (account_id, \`key\`, value) VALUES (900001, 91003, 42)"
kill -TERM "$p2"; wait "$p2"; p2=
check "world 1 global storage survives a world 2 save" "777" "$(q "SELECT value FROM game_storage WHERE \`key\` = 91001 AND world_id = 1")"
check "world 2 kept its own global storage" "555" "$(q "SELECT value FROM game_storage WHERE \`key\` = 91002 AND world_id = 2")"
check "an account storage saved elsewhere survives a world 2 save" "42" "$(q "SELECT value FROM account_storage WHERE account_id = 900001 AND \`key\` = 91003")"
check "world 2 released its lock on shutdown" "0" "$(q "SELECT COUNT(*) FROM server_config WHERE config = 'world_lock_2'")"

echo "== the world lock is taken over only from a process proven gone =="
host=$(hostname); boot=$(cat /proc/sys/kernel/random/boot_id); machine=$(cat /etc/machine-id)
pidns=$(readlink /proc/self/ns/pid)
lock() { # pid, heartbeat, boot id, pid namespace
    q "REPLACE INTO server_config (config, value) VALUES ('world_lock_2', '$host|$1|$2|$3|$machine|$4|0123456789abcdef')"
}
start_w2() { # prints online | refused | exited | timeout; runs in a subshell, so it reaps its own server
    local p
    (cd "$run2" && exec ./tfs > server3.log 2>&1) & p=$!
    for ((i=0; i<900; i++)); do
        grep -q "SERVER ONLINE" "$run2/server3.log" && break
        kill -0 "$p" 2>/dev/null || break
        sleep 0.2
    done
    if grep -q "SERVER ONLINE" "$run2/server3.log"; then
        kill -TERM "$p"; wait "$p"; echo online
    elif kill -0 "$p" 2>/dev/null; then
        kill -KILL "$p"; wait "$p" 2>/dev/null; echo timeout
    else
        wait "$p"; grep -q "world 2 is already running" "$run2/server3.log" && echo refused || echo "exited"
    fi
}
# A live process of this host under another name, with a heartbeat far in the past.
cp /bin/sleep "$run2/tfs-old"; "$run2/tfs-old" 600 & live=$!
lock "$live" 1000 "$boot" "$pidns"
check "a live process keeps its lock, whatever its name or heartbeat" "refused" "$(start_w2)"
q "REPLACE INTO server_config (config, value) VALUES ('world_lock_2', '$host')"
check "a malformed lock (one field) is not taken over" "refused" "$(start_w2)"
q "REPLACE INTO server_config (config, value) VALUES ('world_lock_2', '$host|$live')"
check "a malformed lock (two fields) is not taken over" "refused" "$(start_w2)"
kill "$live"; wait "$live" 2>/dev/null; gonepid=$live; live=
q "REPLACE INTO server_config (config, value) VALUES ('world_lock_2', 'otherhost|1|1000|x|y|z|n')"
check "an old lock of another host is not taken over" "refused" "$(start_w2)"
q "REPLACE INTO server_config (config, value) VALUES ('world_lock_2', '$host|$gonepid|1000|$boot')"
check "a lock without machine id and pid namespace (older version) is not taken over" "refused" "$(start_w2)"
q "REPLACE INTO server_config (config, value) VALUES ('world_lock_2', '$host|$gonepid|1000|$boot|other-machine|$pidns|n')"
check "a lock of another machine with the same host name is not taken over" "refused" "$(start_w2)"
lock "$gonepid" 1000 "$boot" "pid:[1]"
check "a gone pid of another pid namespace is not taken over" "refused" "$(start_w2)"
lock "$gonepid" 1000 "$boot" "$pidns"
check "a lock of a process gone from this machine is taken over" "online" "$(start_w2)"
lock 1 1000 before-reboot "pid:[1]"
check "a lock written before this machine rebooted is taken over" "online" "$(start_w2)"

echo "== two live processes with the same host name and pid in separate pid namespaces =="
# Both run as pid 1 of their own pid namespace: the second must not take the first's lock.
# A new pid namespace needs CAP_SYS_ADMIN (root, or a user namespace where allowed).
nsrun=
if unshare --pid --fork true 2>/dev/null; then nsrun="unshare --pid --fork"
elif unshare --user --map-root-user --pid --fork true 2>/dev/null; then nsrun="unshare --user --map-root-user --pid --fork"
fi
if [[ -z "$nsrun" ]]; then
    echo "SKIP  pid namespace checks: unshare --pid is not permitted here (run the lab as root to include them)"
else
    q "DELETE FROM server_config WHERE config = 'world_lock_2'"
    (cd "$run2" && exec $nsrun ./tfs > server4.log 2>&1) & ns1=$!
    wait_online "$run2/server4.log" "$ns1" || exit 1
    before=$(q "SELECT value FROM server_config WHERE config = 'world_lock_2'")
    check "the first process runs as pid 1" "1" "$(echo "$before" | cut -d'|' -f2)"
    (cd "$run2" && exec $nsrun ./tfs > server5.log 2>&1) & ns2=$!
    for ((i=0; i<900; i++)); do kill -0 "$ns2" 2>/dev/null || break; grep -q "SERVER ONLINE" "$run2/server5.log" && break; sleep 0.2; done
    kill -0 "$ns2" 2>/dev/null && pkill -TERM -P "$ns2"
    wait "$ns2"; ns2=
    check "the second process, also pid 1, is refused" "1" "$(grep -c 'world 2 is already running' "$run2/server5.log")"
    check "the first process kept its lock" "$(echo "$before" | cut -d'|' -f7)" "$(q "SELECT value FROM server_config WHERE config = 'world_lock_2'" | cut -d'|' -f7)"
    pkill -TERM -P "$ns1"; wait "$ns1"; ns1=
    check "the first process released its lock" "0" "$(q "SELECT COUNT(*) FROM server_config WHERE config = 'world_lock_2'")"
fi
(cd "$run1" && exec ./tfs > server2.log 2>&1) & p1=$!
wait_online "$run1/server2.log" "$p1" || exit 1
check "world 1 restarts alone and serves its character" "OK" "$(probe game --port 7172 --character 'Astra Knight')"

grep -iE "error|warn" "$run1/server.log" "$run2/server.log" | grep -viE "warning - |0 errors" | head -20 | sed 's/^/LOG /'
echo "fails=$fails"
exit $(( fails > 0 ))
