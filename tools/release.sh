#!/bin/sh
# Publishes the current commit as the newest firmware of one role. Home
# Assistant then shows "update available" on every node of that role, and
# Install there updates it.
#
#   . ~/esp/esp-idf/export.sh
#   tools/release.sh inverter-node 192.168.6.40 [ssh user@host]
#
# The role is a folder in firmware/. On the server: copies the signed image into
# Home Assistant's www folder, which it serves at /local/, and publishes its
# address and version, retained, at <prefix>/firmware/<role>/url and …/version.
set -eu

usage='usage: tools/release.sh <role, a folder in firmware/> <server address> [ssh user@host]'
role=${1:?$usage}
server=${2:?$usage}
ssh_target=${3:-$server}
cd "$(dirname "$0")/.."
project=firmware/$role
[ -f "$project/CMakeLists.txt" ] || { echo "no firmware for role \"$role\" in firmware/" >&2; exit 1; }

# The version is the commit: two different builds must never share one.
if [ -n "$(git status --porcelain)" ]; then
    echo "uncommitted changes: commit first, the version is taken from the commit" >&2
    exit 1
fi
idf.py -C "$project" build >/dev/null
read -r version bin <<EOF
$(python3 -c 'import json, sys; d = json.load(open(sys.argv[1])); print(d["project_version"], d["app_bin"])' "$project/build/project_description.json")
EOF
python3 tools/check_secrets.py "$project/build/$bin" nodes/*.csv

prefix=$(sed -n 's/^CONFIG_NODE_MQTT_TOPIC_PREFIX="\(.*\)"$/\1/p' "$project/sdkconfig")
file="$role-$version.bin"
url="http://$server:8123/local/firmware/$file"

scp -q "$project/build/$bin" "$ssh_target:/tmp/$file"
ssh -t "$ssh_target" "sudo install -D -m 644 /tmp/$file /opt/homeassistant/config/www/firmware/$file && rm /tmp/$file"

if ! curl -sf -r 0-0 -o /dev/null "$url"; then
    echo "Home Assistant does not serve $url yet. It picks up a new www folder" >&2
    echo "only at start: sudo docker restart homeassistant, then run this again." >&2
    exit 1
fi

# Inverter nodes on firmware older than the split by role (up to 76469a1) still
# follow <prefix>/firmware/…; they get the release there too, and once on it they
# follow their role's topics. Drop this when no node runs such firmware.
topics="$prefix/firmware/$role"
if [ "$role" = inverter-node ]; then
    topics="$topics $prefix/firmware"
fi

# The password is asked on the server and goes no further than its mosquitto_pub.
publish=""
for t in $topics; do
    publish="$publish &&
    mosquitto_pub -h 127.0.0.1 -u homeassistant -P \"\$p\" -r -q 1 -t '$t/url' -m '$url' &&
    mosquitto_pub -h 127.0.0.1 -u homeassistant -P \"\$p\" -r -q 1 -t '$t/version' -m '$version'"
done
ssh -t "$ssh_target" "read -rsp 'MQTT password of user homeassistant: ' p && echo$publish"
echo "published $role $version"
