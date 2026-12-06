#!/bin/sh
# Writes one node's settings (name, Wi-Fi, MQTT, passwords) into its memory
# over USB. Needed once per board, and again only when a password changes.
#
#   . ~/esp/esp-idf/export.sh
#   tools/provision.sh nodes/inverter-node-1.csv [serial port]
#
# The settings file format is in nodes/inverter-node-example.csv.
set -eu

csv=${1:?usage: tools/provision.sh <settings file> [serial port]}
port=${2:-}
: "${IDF_PATH:?run . ~/esp/esp-idf/export.sh first}"

if grep -q 'CHANGE-ME' "$csv"; then
    echo "$csv still has CHANGE-ME in it: fill in every value first" >&2
    exit 1
fi

# The memory image holds the passwords: it lives only for the length of this script.
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

# 0x6000: the size of the nvs partition in firmware/inverter-node/partitions.csv
python "$IDF_PATH/components/nvs_flash/nvs_partition_generator/nvs_partition_gen.py" \
    generate "$csv" "$work/nvs.bin" 0x6000 >/dev/null
python "$IDF_PATH/components/partition_table/parttool.py" ${port:+--port "$port"} \
    write_partition --partition-name nvs --input "$work/nvs.bin"
echo "settings written; the node reads them at its next start"
