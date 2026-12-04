#!/bin/sh
# Puts the plant's Home Assistant files on the server, checks the configuration
# and restarts Home Assistant.
#
#   python3 tools/ha_config.py          # after changing the groups
#   tools/ha_deploy.sh 192.168.6.40 [ssh user@host]
#
# Copies configuration.yaml, packages/, dashboards/ and custom_templates/ from
# server/homeassistant into /opt/homeassistant/config. The first run keeps the
# server's own configuration.yaml as configuration.yaml.before-solar.
set -eu

server=${1:?usage: tools/ha_deploy.sh <server address> [ssh user@host]}
ssh_target=${2:-$server}
cd "$(dirname "$0")/../server/homeassistant"

files="configuration.yaml packages/solar.yaml dashboards/solar.yaml custom_templates/solar.jinja"
staging=/tmp/solar-homeassistant
config=/opt/homeassistant/config

ssh "$ssh_target" "rm -rf $staging && mkdir -p $staging"
tar cf - $files | ssh "$ssh_target" "tar xf - -C $staging"

# One sudo session: copy, check with Home Assistant's own checker, restart only if it passes.
ssh -t "$ssh_target" "set -e
    sudo test -e $config/configuration.yaml.before-solar ||
        sudo cp $config/configuration.yaml $config/configuration.yaml.before-solar
    for f in $files; do sudo install -D -m 644 $staging/\$f $config/\$f; done
    rm -rf $staging
    sudo docker exec homeassistant python -m homeassistant --script check_config -c /config
    sudo docker restart homeassistant >/dev/null"
echo "deployed: Home Assistant is restarting, the dashboard is Solar plant in the sidebar"
