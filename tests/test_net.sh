#!/bin/sh
# M1 network tests: real server + rawclient/client over loopback (PLAN.md M1 checks).
cd "$(dirname "$0")/.." || exit 1
ROOT=$(pwd)
W=$(mktemp -d)
PORT=$((39000 + $$ % 1000))
BUSY_PORT=$((PORT + 1))
fail=0

cleanup() {
    kill "$SERVER_PID" "$BUSY_PID" 2>/dev/null
    wait "$SERVER_PID" "$BUSY_PID" 2>/dev/null # no "Terminated" noise
    rm -rf "$W"
}
trap cleanup EXIT

pass() { echo "PASS $1"; }
bad() { echo "FAIL $1"; fail=1; }
# check <description> <command...>: passes when the command succeeds
check() { d=$1; shift; if "$@"; then pass "$d"; else bad "$d"; fi; }

# raw <name> <wait_ms>: stdin lines -> rawclient, output in $W/<name>.out
raw() { "$ROOT/tools/rawclient" -p "$PORT" -t "$2" > "$W/$1.out" 2>&1; }

# Counts lines in a file that contain a fixed string.
count() { grep -cF -- "$2" "$W/$1.out"; }

"$ROOT/server/server" -p "$PORT" -D "$W/tf.db" -l "$W/server.log" -f "$W/storage" > "$W/server.out" 2>&1 &
SERVER_PID=$!
sleep 0.5

PING='{"kind":"REQ","id":1,"type":"PING","data":{}}'

# 1. PING round trip
echo "$PING" | raw ping 300
check "PING -> RES OK with server_time" grep -qE '^\[RECV fd=[0-9]+ len=[0-9]+\] \{"kind":"RES","id":1,"status":"OK","data":\{"server_time":"[0-9-]+T[0-9:]+Z"\}\}$' "$W/ping.out"

# 2. Printed bytes are identical on both sides (rule 8)
sent=$(grep -F '[SEND' "$W/ping.out" | sed 's/^[^]]*] //')
recvd=$(grep -F '[RECV' "$W/server.out" | head -1 | sed 's/^[^]]*] //')
check "client [SEND] bytes == server [RECV] bytes" [ "$sent" = "$recvd" ]
s_sent=$(grep -F '[SEND' "$W/server.out" | head -1 | sed 's/^[^]]*] //')
c_recv=$(grep -F '[RECV' "$W/ping.out" | sed 's/^[^]]*] //')
check "server [SEND] bytes == client [RECV] bytes" [ "$s_sent" = "$c_recv" ]

# 3. Frame sent one byte per send()
echo '!split {"kind":"REQ","id":2,"type":"PING","data":{}}' | raw split 300
check "frame split into 1-byte sends is answered" [ "$(count split '"id":2,"status":"OK"')" -eq 1 ]

# 4. Two frames in one send()
echo '!pair {"kind":"REQ","id":3,"type":"PING","data":{}}' | raw pair 300
check "two frames in one send -> two replies" [ "$(count pair '"id":3,"status":"OK"')" -eq 2 ]

# 5. Business errors keep the connection open
printf '%s\n%s\n%s\n' \
    '{"kind":"REQ","id":4,"type":"NOPE","data":{}}' \
    '{"kind":"REQ","id":5,"type":"PING"}' \
    '{"kind":"REQ","id":6,"type":"PING","data":{}}' | raw keep 300
check "unknown type -> UNKNOWN_TYPE" [ "$(count keep '"id":4,"status":"ERROR","error":{"code":"UNKNOWN_TYPE"')" -eq 1 ]
check "missing data -> INVALID_REQUEST" [ "$(count keep '"id":5,"status":"ERROR","error":{"code":"INVALID_REQUEST"')" -eq 1 ]
check "connection still usable after errors" [ "$(count keep '"id":6,"status":"OK"')" -eq 1 ]

# 6. Broken framing / envelope -> PROTOCOL_ERROR event, then the server closes
expect_close() { # <name> <code>
    if [ "$(count "$1" "\"type\":\"PROTOCOL_ERROR\",\"data\":{\"code\":\"$2\"")" -eq 1 ] &&
        [ "$(count "$1" 'server closed the connection')" -eq 1 ]; then pass "$3"; else bad "$3"; fi
}
echo '{oops' | raw badjson 300
expect_close badjson PROTOCOL_ERROR "invalid JSON -> PROTOCOL_ERROR + close"
echo '!len 0' | raw zero 300
expect_close zero PROTOCOL_ERROR "N=0 -> PROTOCOL_ERROR + close"
echo '!len 300000 x' | raw huge 300
expect_close huge MESSAGE_TOO_LARGE "N>256 KiB -> MESSAGE_TOO_LARGE + close"
PAD=$(head -c 70000 /dev/zero | tr '\0' x)
echo "{\"kind\":\"REQ\",\"id\":7,\"type\":\"PING\",\"data\":{\"pad\":\"$PAD\"}}" | raw over64 300
expect_close over64 MESSAGE_TOO_LARGE "PING frame >64 KiB -> MESSAGE_TOO_LARGE + close"
printf '{"kind":"REQ","id":8,"type":"PING","data":{"t":"\377"}}\n' | raw utf8 300
expect_close utf8 PROTOCOL_ERROR "invalid UTF-8 -> PROTOCOL_ERROR + close"
echo '{"kind":"RES","id":9,"type":"PING","data":{}}' | raw kind 300
expect_close kind PROTOCOL_ERROR "kind not REQ -> PROTOCOL_ERROR + close"
echo '{"kind":"REQ","id":0,"type":"PING","data":{}}' | raw id0 300
expect_close id0 PROTOCOL_ERROR "id 0 -> PROTOCOL_ERROR + close"

# 7. Two clients at once: A floods, B is still answered promptly
echo '!flood 2000 {"kind":"REQ","id":10,"type":"PING","data":{}}' | raw flood 3000 &
A=$!
sleep 0.1
echo '{"kind":"REQ","id":11,"type":"PING","data":{}}' | raw quick 500 # B gives up after 0.5 s
wait $A
check "B answered within 0.5 s while A floods" [ "$(count quick '"id":11,"status":"OK"')" -eq 1 ]
check "A gets all 2000 flood replies" [ "$(count flood '"id":10,"status":"OK"')" -eq 2000 ]

# 8. Killed client: its connection is closed and freed
printf '!sleep 5000\n' | "$ROOT/tools/rawclient" -p "$PORT" > /dev/null 2>&1 &
K=$!
sleep 0.3
kill -9 $K
wait $K 2>/dev/null
sleep 0.3
check "killed client: connection closed and freed" \
    [ "$(grep -c 'accepted' "$W/server.log")" -eq "$(grep -c 'freed' "$W/server.log")" ]
check "active connections back to 0" sh -c "grep 'closed' '$W/server.log' | tail -1 | grep -q 'active=0'"

# 9. Real client: ping command
printf 'ping\nquit\n' | "$ROOT/client/client" 127.0.0.1 "$PORT" > "$W/client.out" 2>&1
check "client ping prints raw frames and OK line" sh -c \
    "grep -qF '[SEND' '$W/client.out' && grep -qF '[RECV' '$W/client.out' && grep -qF 'PING #1 OK' '$W/client.out'"
check "client quit is not reported as a disconnect" [ "$(count client 'Server disconnected')" -eq 0 ]

# 10. Server log records both directions
check "log has RECV and SEND lines" sh -c "grep -q ' RECV conn#' '$W/server.log' && grep -q ' SEND conn#' '$W/server.log'"

# 11. Pool 1 worker + queue 1 + slow jobs: extra requests get BUSY
"$ROOT/server/server" -p "$BUSY_PORT" -w 1 -q 1 -d 300 -D "$W/busy.db" -l "$W/busy.log" -f "$W/busy_storage" > "$W/busy.out" 2>&1 &
BUSY_PID=$!
sleep 0.5
PIDS=""
for i in 1 2 3 4; do
    echo "{\"kind\":\"REQ\",\"id\":$i,\"type\":\"PING\",\"data\":{}}" |
        "$ROOT/tools/rawclient" -p "$BUSY_PORT" -t 1500 > "$W/busy$i.out" 2>&1 &
    PIDS="$PIDS $!"
done
wait $PIDS # not a bare wait: that would also wait for the servers
busy=$(cat "$W"/busy[1-4].out | grep -cF '"code":"BUSY"')
ok=$(cat "$W"/busy[1-4].out | grep -cF '"status":"OK"')
check "queue full -> BUSY (got $busy BUSY, $ok OK of 4)" [ "$busy" -ge 1 -a "$((busy + ok))" -eq 4 ]

[ $fail -eq 0 ] && echo "ALL PASS" || echo "FAILED"
exit $fail
