#!/bin/sh
# Puts the plant's Home Assistant files on the server, checks the configuration
# and restarts Home Assistant.
#
#   python3 tools/ha_config.py          # after changing the groups
#   tools/ha_deploy.sh 192.168.6.40 [ssh user@host]
#
# Copies configuration.yaml, packages/, dashboards/, themes/ and custom_templates/ from
# server/homeassistant into /opt/homeassistant/config, and energy.json into the
# energy dashboard's settings. The first run keeps the server's own
# configuration.yaml and energy settings as *.before-solar.
set -eu

server=${1:?usage: tools/ha_deploy.sh <server address> [ssh user@host]}
ssh_target=${2:-$server}
cd "$(dirname "$0")/../server/homeassistant"

files="configuration.yaml packages/solar.yaml dashboards/solar.yaml themes/solar.yaml custom_templates/solar.jinja"
staging=/tmp/solar-homeassistant
config=/opt/homeassistant/config

ssh "$ssh_target" "rm -rf $staging && mkdir -p $staging"
tar cf - $files energy.json -C ../../tools ha_energy.py | ssh "$ssh_target" "tar xf - -C $staging"

# One sudo session: copy, check with Home Assistant's own checker, restart only if it passes.
# The energy settings go in while Home Assistant is stopped: it keeps them in memory
# and would write its old ones back. Once stopped, it is started again however the
# script ends: the trap runs on success and on every failure after the stop.
ssh -t "$ssh_target" "set -e
    sudo test -e $config/configuration.yaml.before-solar ||
        sudo cp $config/configuration.yaml $config/configuration.yaml.before-solar
    for f in $files; do sudo install -D -m 644 $staging/\$f $config/\$f; done
    sudo docker exec homeassistant python -m homeassistant --script check_config -c /config
    trap 'sudo docker start homeassistant >/dev/null; rm -rf $staging' EXIT
    sudo docker stop homeassistant >/dev/null
    if sudo test -e $config/.storage/energy && ! sudo test -e $config/.storage/energy.before-solar; then
        sudo cp $config/.storage/energy $config/.storage/energy.before-solar
    fi
    sudo python3 $staging/ha_energy.py $staging/energy.json $config/.storage/energy"
echo "deployed: Home Assistant is restarting, the dashboard is Solar plant in the sidebar"
