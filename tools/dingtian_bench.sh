#!/bin/sh
# Bench check of a Dingtian relay board before it goes into a panel: does a
# repeated DELAY command extend the hold, and does the relay let go by itself?
#
#   tools/dingtian_bench.sh <serial number> <relay 1-4> [server] [ssh user@host]
#
# Sends "on for 30 s", repeats it 20 s later and prints when the relay reports
# on and off, in seconds from the first command:
#   off at about 50 s: a repeat starts the time over, so the decider may repeat
#                      "hold 120 s" every 60 s;
#   off at about 30 s: the time runs from the first command and a repeat does
#                      not hold, so the decider must not rely on repeating.
# The board must already be on the broker (devices/dingtian-switch/README.md).
# The MQTT password of the user homeassistant is asked on the server and goes no
# further than its mosquitto_pub and mosquitto_sub. Set RELAY_PASS if the board
# has a relay password.
set -eu
usage='usage: tools/dingtian_bench.sh <serial number> <relay 1-4> [server] [ssh user@host]'
sn=${1:?$usage}
relay=${2:?$usage}
server=${3:-192.168.6.40}
ssh_target=${4:-$server}
pass=${RELAY_PASS:-0}
case "$sn$relay$pass" in
    *[!0-9]*) echo "the serial number, the relay and RELAY_PASS are numbers" >&2; exit 1 ;;
esac
remote=/tmp/dingtian-bench.sh

ssh "$ssh_target" "cat > $remote" <<EOF
base=/dingtian/relay$sn
command='{"type":"DELAY","idx":"$relay","status":"ON","time":"30","pass":"$pass"}'
printf 'MQTT password of user homeassistant: '
stty -echo; read -r p; stty echo; echo
start=\$(date +%s.%N)
since() { echo "\$1 \$start" | awk '{ printf "%5.1f s", \$1 - \$2 }'; }
mosquitto_sub -h 127.0.0.1 -u homeassistant -P "\$p" -W 70 -F '%U %t %p' \\
    -t "\$base/out/relay$relay" -t "\$base/out/r$relay" -t "\$base/out/lwt_availability" |
    while read -r at topic payload; do echo "\$(since "\$at")  \$topic  \$payload"; done &
sleep 1
send() {
    mosquitto_pub -h 127.0.0.1 -u homeassistant -P "\$p" -q 1 -t "\$base/in/control" -m "\$command"
    echo "\$(since "\$(date +%s.%N)")  sent: relay $relay on for 30 s"
}
send
sleep 20
send
wait
echo "done: off near 50 s means a repeat extends the hold, near 30 s means it does not"
EOF
ssh -t "$ssh_target" "sh $remote; rm -f $remote"
