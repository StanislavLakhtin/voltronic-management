#!/bin/sh
# Publishes the current commit as the newest firmware. Home Assistant then
# shows "update available" on every node, and Install there updates it.
#
#   . ~/esp/esp-idf/export.sh
#   tools/release.sh 192.168.6.40 [ssh user@host]
#
# On the server: copies the signed image into Home Assistant's www folder,
# which it serves at /local/, and publishes its address and version, retained.
set -eu

server=${1:?usage: tools/release.sh <server address> [ssh user@host]}
ssh_target=${2:-$server}
cd "$(dirname "$0")/.."
project=firmware/inverter-node

# The version is the commit: two different builds must never share one.
if [ -n "$(git status --porcelain)" ]; then
    echo "uncommitted changes: commit first, the version is taken from the commit" >&2
    exit 1
fi
idf.py -C "$project" build >/dev/null
python3 tools/check_secrets.py "$project/build/voltronic_node.bin" nodes/*.csv

version=$(python3 -c 'import json, sys; print(json.load(open(sys.argv[1]))["project_version"])' "$project/build/project_description.json")
prefix=$(sed -n 's/^CONFIG_NODE_MQTT_TOPIC_PREFIX="\(.*\)"$/\1/p' "$project/sdkconfig")
file="voltronic_node-$version.bin"
url="http://$server:8123/local/firmware/$file"

scp -q "$project/build/voltronic_node.bin" "$ssh_target:/tmp/$file"
ssh -t "$ssh_target" "sudo install -D -m 644 /tmp/$file /opt/homeassistant/config/www/firmware/$file && rm /tmp/$file"

if ! curl -sf -r 0-0 -o /dev/null "$url"; then
    echo "Home Assistant does not serve $url yet. It picks up a new www folder" >&2
    echo "only at start: sudo docker restart homeassistant, then run this again." >&2
    exit 1
fi

# The password is asked on the server and goes no further than its mosquitto_pub.
ssh -t "$ssh_target" "read -rsp 'MQTT password of user homeassistant: ' p && echo &&
    mosquitto_pub -h 127.0.0.1 -u homeassistant -P \"\$p\" -r -q 1 -t '$prefix/firmware/url' -m '$url' &&
    mosquitto_pub -h 127.0.0.1 -u homeassistant -P \"\$p\" -r -q 1 -t '$prefix/firmware/version' -m '$version'"
echo "published $version"
