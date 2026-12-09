#!/usr/bin/env python3
"""Writes the plant's Home Assistant sensors and dashboard from the list of groups.

Every group is one node with three parallel inverters on one battery, so the
same sensors and cards repeat for each group: they are written here once.

    python3 tools/ha_config.py

writes server/homeassistant/packages/solar.yaml and
server/homeassistant/dashboards/solar.yaml; server/README.md tells how to put
them on the server. Run it again when a group is added or renamed.
"""

import json
import re
from pathlib import Path

# Node name (as in nodes/*.csv) and the title the dashboard shows for its group.
GROUPS = {
    "inverter-node-1": "Group 1",
    "inverter-node-2": "Group 2",
    "inverter-node-3": "Group 3",
}

PORTS = "abc"
LEVEL_COLORS = {"OK": "green", "Warning": "amber", "Alarm": "red"}
LEVEL_ICONS = {"OK": "mdi:check-circle", "Warning": "mdi:alert", "Alarm": "mdi:alert-octagon"}

ROOT = Path(__file__).resolve().parent.parent / "server" / "homeassistant"
HEADER = "# Written by tools/ha_config.py: change the script and run it again, not this file.\n"


def slug(text):
    """The object id Home Assistant makes of a name: 'Group 1 status' -> 'group_1_status'."""
    return re.sub(r"[^a-z0-9]+", "_", text.lower()).strip("_")


class Group:
    def __init__(self, node, title):
        self.node = slug(node)    # inverter_node_1: how the node's entities begin
        self.title = title
        self.id = slug(title)     # group_1: how this script's own entities begin

    def inverters(self, sensor):
        """The same sensor of the three inverters, as a Jinja list."""
        return "[" + ", ".join(f"'sensor.{self.node}_{p}_{sensor}'" for p in PORTS) + "]"

    def own(self, name):
        return f"sensor.{self.id}_{slug(name)}"


# ---------------------------------------------------------------- sensors

def values(entities):
    """Numbers of those entities that have one: a silent inverter is left out, not counted as zero."""
    return f"{entities} | select('has_value') | map('states') | map('float')"


def any_value(entities):
    return f"{{{{ {entities} | select('has_value') | list | count > 0 }}}}"


def power_sensor(name, unique_id, entities, icon):
    return {
        "name": name,
        "unique_id": unique_id,
        "unit_of_measurement": "W",
        "device_class": "power",
        "state_class": "measurement",
        "icon": icon,
        "state": f"{{{{ {values(entities)} | sum | round(0) }}}}",
        "availability": any_value(entities),
    }


def status_sensor(name, unique_id, issues):
    """State: the worst level among the issues, or OK. Attribute issues: the list itself."""
    level = "{{ (issues[0].level if issues else 'OK') }}"
    return {
        "name": name,
        "unique_id": unique_id,
        "state": f"{issues}\n{level}",
        "icon": "{{ " + json.dumps(LEVEL_ICONS) + "[this.state] | default('mdi:help-circle') }}",
        "attributes": {"issues": f"{issues}\n{{{{ issues }}}}"},
    }


def group_sensors(g):
    issues = ("{% from 'solar.jinja' import group_issues %}"
              f"{{% set issues = group_issues('{g.node}') | from_json %}}")
    charge = g.inverters("battery_charge_current")
    discharge = g.inverters("battery_discharge_current")
    volts = g.inverters("battery_voltage")
    return [
        status_sensor(f"{g.title} status", f"solar_{g.id}_status", issues),
        power_sensor(f"{g.title} solar power", f"solar_{g.id}_solar_power",
                     g.inverters("solar_power"), "mdi:solar-power"),
        power_sensor(f"{g.title} load", f"solar_{g.id}_load",
                     g.inverters("output_power"), "mdi:home-lightning-bolt"),
        {
            "name": f"{g.title} battery voltage",
            "unique_id": f"solar_{g.id}_battery_voltage",
            "unit_of_measurement": "V",
            "device_class": "voltage",
            "state_class": "measurement",
            "state": f"{{{{ {values(volts)} | average(default=0) | round(1) }}}}",
            "availability": any_value(volts),
        },
        {
            "name": f"{g.title} battery charge",
            "unique_id": f"solar_{g.id}_battery_charge",
            "unit_of_measurement": "%",
            "device_class": "battery",
            "state_class": "measurement",
            "state": f"{{{{ {values(g.inverters('battery_charge'))} | average(default=0) | round(0) }}}}",
            "availability": any_value(g.inverters("battery_charge")),
        },
        {
            # One battery for the group: what flows in or out of it is the sum over
            # the three inverters. Seen from the load, as Home Assistant's energy
            # dashboard expects: positive while the battery gives power, negative
            # while it charges, so that load ≈ solar + battery minus the losses.
            "name": f"{g.title} battery power",
            "unique_id": f"solar_{g.id}_battery_power",
            "unit_of_measurement": "W",
            "device_class": "power",
            "state_class": "measurement",
            "icon": "{{ 'mdi:battery-arrow-down' if this.state | float(0) > 0 else 'mdi:battery-arrow-up' }}",
            "state": (f"{{% set amps = ({values(discharge)} | sum) - ({values(charge)} | sum) %}}\n"
                      f"{{{{ (amps * ({values(volts)} | average(default=0))) | round(0) }}}}"),
            "availability": any_value(volts),
        },
    ]


def plant_sensors(groups):
    """The plant as a whole: every group's issues, named by group, alarms first."""
    pairs = ", ".join(f"('{g.title}', '{g.own('status')}')" for g in groups)
    issues = ("{% set ns = namespace(all=[]) %}"
              f"{{% for title, status in [{pairs}] %}}"
              "{% for issue in state_attr(status, 'issues') or [] %}"
              "{% set ns.all = ns.all + [dict(issue, group=title)] %}"
              "{% endfor %}{% endfor %}"
              "{% set issues = ns.all | sort(attribute='level') %}")   # 'Alarm' sorts before 'Warning'
    return [
        status_sensor("Plant status", "solar_plant_status", issues),
        power_sensor("Plant solar power", "solar_plant_solar_power",
                     "[" + ", ".join(f"'{g.own('solar power')}'" for g in groups) + "]", "mdi:solar-power"),
        power_sensor("Plant load", "solar_plant_load",
                     "[" + ", ".join(f"'{g.own('load')}'" for g in groups) + "]", "mdi:home-lightning-bolt"),
    ]


# ---------------------------------------------------------------- dashboard

def status_badges(entity, kind):
    """One badge per level, each shown only in its own state: a badge cannot change colour by itself."""
    return [{
        "type": "entity",
        "entity": entity,
        "color": LEVEL_COLORS[level],
        "icon": LEVEL_ICONS[level],
        "visibility": [{"condition": "state", "entity": entity, "state": level}],
        **kind,
    } for level in LEVEL_COLORS]


def tile(entity, name, color, **extra):
    return {"type": "tile", "entity": entity, "name": name, "color": color, **extra}


# Numbers only, units in a line under the table: three groups side by side leave each table
# little room, and "294 V" broke over two lines. An off value is coloured
# (amber off target, red out of limits) instead of carrying a sign.
INVERTER_TABLE = """\
{%- from 'solar.jinja' import pv_level %}
{%- set colour = {'Alarm': '#c62828', 'Warning': '#e65100'} %}
{%- macro n(id) -%}
{{ (states(id) | float | round(0) | int) if has_value(id) else '—' }}
{%- endmacro %}
| | Mode | PV | Solar | Out | Load | Heat |
|:--|:--|--:|--:|--:|--:|--:|
{%- for p in ['a', 'b', 'c'] %}
{%- set e = 'sensor.NODE_' ~ p %}
{%- set level = pv_level(e ~ '_solar_voltage') %}
{%- set pv = n(e ~ '_solar_voltage') %}
| **{{ p | upper }}** | {{ states(e ~ '_mode') }} | {{ ('<font color="' ~ colour[level] ~ '"><b>' ~ pv ~ '</b></font>') if level else pv }} | {{ n(e ~ '_solar_power') }} | {{ n(e ~ '_output_power') }} | {{ n(e ~ '_output_load') }} | {{ n(e ~ '_heat_sink_temperature') }} |
{%- endfor %}

<sub>PV in V, solar and output in W, load in %, heat sink in °C</sub>"""

# One box per group, one line per complaint, alarms in bold: compact even when many inverters complain.
ALERTS = """\
{%- for g in (state_attr('sensor.plant_status', 'issues') or []) | groupby('group') %}
{%- set alarm = g.list | selectattr('level', 'eq', 'Alarm') | list | count > 0 %}
<ha-alert alert-type="{{ 'error' if alarm else 'warning' }}" title="{{ g.grouper }}">
{%- for issue in g.list %}{{ '<b>' if issue.level == 'Alarm' }}{{ issue.text }}{{ '</b>' if issue.level == 'Alarm' }}{{ '<br>' if not loop.last }}{% endfor -%}
</ha-alert>
{%- endfor %}"""


def group_section(g):
    return {
        "type": "grid",
        "cards": [
            {"type": "heading", "heading": g.title, "icon": "mdi:solar-panel",
             "badges": status_badges(g.own("status"), {"show_state": True})},
            {"type": "gauge", "entity": g.own("battery charge"), "name": "Battery", "needle": True,
             "min": 0, "max": 100, "unit": "%",
             "segments": [{"from": 0, "color": "var(--red-color)"},
                          {"from": 25, "color": "var(--amber-color)"},
                          {"from": 50, "color": "var(--green-color)"}],
             "grid_options": {"columns": 6, "rows": 2}},
            tile(g.own("battery voltage"), "Battery voltage", "teal"),
            tile(g.own("battery power"), "Battery output", "green"),
            tile(g.own("solar power"), "Solar", "amber"),
            tile(g.own("load"), "Load", "blue"),
            {"type": "markdown", "content": INVERTER_TABLE.replace("NODE", g.node),
             "grid_options": {"columns": 12}},
        ],
    }


def history_section(g):
    return {
        "type": "grid",
        "cards": [
            {"type": "heading", "heading": g.title, "icon": "mdi:chart-line"},
            {"type": "history-graph", "title": "Battery", "hours_to_show": 24,
             "entities": [{"entity": g.own("battery charge"), "name": "Charge"},
                          {"entity": g.own("battery voltage"), "name": "Voltage"}],
             "grid_options": {"columns": 12}},
            {"type": "history-graph", "title": "PV voltage", "hours_to_show": 24,
             "entities": [{"entity": f"sensor.{g.node}_{p}_solar_voltage", "name": p.upper()} for p in PORTS],
             "grid_options": {"columns": 12}},
            {"type": "history-graph", "title": "Power", "hours_to_show": 24,
             "entities": [{"entity": g.own("solar power"), "name": "Solar"},
                          {"entity": g.own("load"), "name": "Load"},
                          {"entity": g.own("battery power"), "name": "Battery output"}],
             "grid_options": {"columns": 12}},
        ],
    }


def node_section(node, g):
    n = g.node
    return {
        "type": "grid",
        "cards": [
            {"type": "heading", "heading": f"{node} · {g.title}", "icon": "mdi:access-point"},
            tile(f"sensor.{n}_wi_fi_signal", "Wi-Fi signal", "blue"),
            tile(f"sensor.{n}_packet_loss", "Packet loss", "orange"),
            tile(f"sensor.{n}_wi_fi_disconnects", "Disconnects", "orange"),
            tile(f"sensor.{n}_gateway_reply_time", "Router reply", "blue"),
            tile(f"update.{n}_firmware", "Firmware", "purple", grid_options={"columns": 12}),
        ],
    }


def dashboard(groups):
    return {
        "title": "Solar plant",
        "views": [
            {
                "title": "Plant",
                "path": "plant",
                "icon": "mdi:solar-power-variant",
                "type": "sections",
                "max_columns": 3,
                "badges": status_badges("sensor.plant_status", {"show_state": True, "show_name": True,
                                                                "name": "Plant"})
                          + [{"type": "entity", "entity": "sensor.plant_solar_power", "name": "Solar",
                              "show_name": True, "color": "amber"},
                             {"type": "entity", "entity": "sensor.plant_load", "name": "Load",
                              "show_name": True, "color": "blue"}],
                "sections": [
                    {"type": "grid",
                     "column_span": 3,
                     "visibility": [{"condition": "state", "entity": "sensor.plant_status", "state_not": "OK"}],
                     "cards": [{"type": "heading", "heading": "Needs attention", "icon": "mdi:bell-alert"},
                               {"type": "markdown", "content": ALERTS, "grid_options": {"columns": 12}}]},
                ] + [group_section(g) for g in groups],
            },
            {
                "title": "History",
                "path": "history",
                "icon": "mdi:chart-line",
                "type": "sections",
                "max_columns": 3,
                "sections": [history_section(g) for g in groups],
            },
            {
                "title": "Nodes",
                "path": "nodes",
                "icon": "mdi:access-point-network",
                "type": "sections",
                "max_columns": 3,
                "sections": [node_section(node, Group(node, title)) for node, title in GROUPS.items()],
            },
        ],
    }


# ---------------------------------------------------------------- YAML

RESERVED = {"yes", "no", "on", "off", "true", "false", "null", "y", "n", "~"}


def scalar(value):
    if isinstance(value, bool):
        return "true" if value else "false"
    if isinstance(value, (int, float)):
        return str(value)
    if re.fullmatch(r"[A-Za-z_][A-Za-z0-9_./:-]*", value) and value.lower() not in RESERVED:
        return value
    return json.dumps(value, ensure_ascii=False)   # a JSON string is a valid YAML one


def to_yaml(value, indent=0):
    """Plain YAML for dictionaries, lists and scalars; text with line breaks or Jinja as a block."""
    pad = "  " * indent
    lines = []
    if isinstance(value, dict):
        for key, item in value.items():
            if isinstance(item, str) and ("\n" in item or "{" in item):
                lines.append(f"{pad}{key}: >-" if "\n" not in item else f"{pad}{key}: |-")
                lines += [f"{pad}  {line}" if line else "" for line in item.split("\n")]
            elif isinstance(item, (dict, list)) and item:
                lines.append(f"{pad}{key}:")
                lines += to_yaml(item, indent + 1)
            elif isinstance(item, (dict, list)):
                lines.append(f"{pad}{key}: {'{}' if isinstance(item, dict) else '[]'}")
            else:
                lines.append(f"{pad}{key}: {scalar(item)}")
    else:
        for item in value:
            if isinstance(item, dict):
                inner = to_yaml(item, indent + 1)
                inner[0] = f"{pad}- {inner[0][len(pad) + 2:]}"
                lines += inner
            else:
                lines.append(f"{pad}- {scalar(item)}")
    return lines


def write(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(HEADER + "\n".join(to_yaml(value)) + "\n", encoding="utf-8")
    print(f"wrote {path.relative_to(ROOT.parent.parent)}")


def main():
    groups = [Group(node, title) for node, title in GROUPS.items()]
    sensors = [s for g in groups for s in group_sensors(g)] + plant_sensors(groups)
    write(ROOT / "packages" / "solar.yaml", {"template": [{"sensor": sensors}]})
    write(ROOT / "dashboards" / "solar.yaml", dashboard(groups))


if __name__ == "__main__":
    main()
