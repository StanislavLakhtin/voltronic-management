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

# The version is firmware/VERSION and the commit, 1.0.0+80132de: two different
# builds must never share one. Home Assistant offers an update only for a higher
# number, so a number goes out once, from one commit: the tag firmware-v<number>
# marks it, and another commit with the same number is refused.
if [ -n "$(git status --porcelain)" ]; then
    echo "uncommitted changes: commit first, the version is taken from the commit" >&2
    exit 1
fi
number=$(tr -d '[:space:]' < firmware/VERSION)
tag="firmware-v$number"
if tagged=$(git rev-parse -q --verify "refs/tags/$tag^{commit}"); then
    if [ "$tagged" != "$(git rev-parse HEAD)" ]; then
        echo "$number went out from commit $(git rev-parse --short "$tagged"): raise the number in firmware/VERSION" >&2
        exit 1
    fi
else
    git tag "$tag"
fi
idf.py -C "$project" build >/dev/null
read -r version bin <<EOF
$(python3 -c 'import json, sys; d = json.load(open(sys.argv[1])); print(d["project_version"], d["app_bin"])' "$project/build/project_description.json")
EOF
python3 tools/check_secrets.py "$project/build/$bin" nodes/*.csv

prefix=$(sed -n 's/^CONFIG_NODE_MQTT_TOPIC_PREFIX="\(.*\)"$/\1/p' "$project/sdkconfig")
file="$role-$(printf %s "$version" | tr + _).bin"   # no '+' in an address
url="http://$server:8123/local/firmware/$file"

scp -q "$project/build/$bin" "$ssh_target:/tmp/$file"
ssh -t "$ssh_target" "sudo install -D -m 644 /tmp/$file /opt/homeassistant/config/www/firmware/$file && rm /tmp/$file"

if ! curl -sf -r 0-0 -o /dev/null "$url"; then
    echo "Home Assistant does not serve $url yet. It picks up a new www folder" >&2
    echo "only at start: sudo docker restart homeassistant, then run this again." >&2
    exit 1
fi

# The password is asked on the server and goes no further than its mosquitto_pub.
topic="$prefix/firmware/$role"
ssh -t "$ssh_target" "read -rsp 'MQTT password of user homeassistant: ' p && echo &&
    mosquitto_pub -h 127.0.0.1 -u homeassistant -P \"\$p\" -r -q 1 -t '$topic/url' -m '$url' &&
    mosquitto_pub -h 127.0.0.1 -u homeassistant -P \"\$p\" -r -q 1 -t '$topic/version' -m '$version'"
echo "published $role $version"
