#!/usr/bin/env python3
"""Writes the plant's Home Assistant sensors and dashboard from the list of groups.

Every group is one node with three parallel inverters on one battery, so the
same sensors and cards repeat for each group: they are written here once.

    python3 tools/ha_config.py

writes server/homeassistant/packages/solar.yaml,
server/homeassistant/dashboards/solar.yaml and the table theme in
server/homeassistant/themes/solar.yaml; server/README.md tells how to put
them on the server. Run it again when a group is added or renamed.
"""

import json
import re
from itertools import combinations
from pathlib import Path

# Node name (as in nodes/*.csv) and the title the dashboard shows for its group.
GROUPS = {
    "inverter-node-1": "Group 1",
    "inverter-node-2": "Group 2",
    "inverter-node-3": "Group 3",
}

PORTS = "abc"

# The grid input from ZECO, before the stabilizers: a PZEM-004T on each line of the power node.
GRID_NODE, GRID_TITLE = "power-node-1", "ZECO grid"
LINES = ("l1", "l2", "l3")
# On, No power, or which lines are lost: the plant badges and the voltage history show it.
GRID_SUPPLY = "sensor.zeco_grid_supply"
# Every state the supply can take. The history strip colours them by their place here,
# through the chart palette in its order: blue, yellow, red, teal, purple, pink, brown,
# light blue. On comes first for blue and No power third for red; the lost lines get the rest.
SUPPLY_STATES = ["On", *(", ".join(lines).upper() + " lost"
                         for n in range(1, len(LINES)) for lines in combinations(LINES, n))]
SUPPLY_STATES.insert(2, "No power")

# Planned load shedding on the hotel's ZECO line. Zanzibar Power Planner, a community
# project and not ZECO's own, reads it from ZECO's WhatsApp groups; its page draws itself
# from this JSON, asked here once every 5 minutes, and nothing else of the site is called.
SHEDDING_PAGE = "https://www.zanzibarpowerplanning.com/"
SHEDDING_URL = SHEDDING_PAGE + "api/status"
SHEDDING_LINE = "jendele"   # Jendele (Chwaka) line

# The battery of each group, the same in all three. The forecast counts down to
# CUT_OFF, where the inverters of groups 1 and 2 switch their output off; group 3
# runs on below it, and for it the forecast says when it passes that line.
BATTERY_KWH = 30.0   # estimated from the nights of December: about 600 Ah at 51.2 V
CUT_OFF = 30         # %
FULL_VOLTS = 57.0    # float is 57.6 V: at that voltage and 100 % from the inverters the battery is full
DRAIN_MINUTES = 30   # how long the consumption the forecast divides by is averaged over
# A string whose energy today is below this share of its neighbours' mean is coloured in the
# table. In the first December days the healthy strings stayed within 92–118 %; 2A, shaded every
# afternoon, gave 81–98 %, and 3C 82–90 %.
SHORTFALL = 0.9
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

    def line(self, line, sensor):
        """A sensor of one grid line of the power node: line('l1', 'voltage')."""
        return f"sensor.{self.node}_{line}_{sensor}"


# ---------------------------------------------------------------- sensors

def values(entities):
    """Numbers of those entities that have one: a silent inverter is left out, not counted as zero."""
    return f"{entities} | select('has_value') | map('states') | map('float')"


def any_value(entities):
    return f"{{{{ {entities} | select('has_value') | list | count > 0 }}}}"


def supply_power(grid, line):
    """What ZECO gives on one line, 0 while the line gives nothing. Each PZEM is fed by the
    line it measures and falls silent with it, so its power goes unavailable exactly when
    the true answer is 0 W; the energy dashboard then dropped the grid instead of showing it at 0."""
    pzem = grid.line(line, "power")
    return {
        "name": f"ZECO {line.upper()} supply power",
        "unique_id": f"solar_grid_{line}_supply_power",
        "unit_of_measurement": "W",
        "device_class": "power",
        "state_class": "measurement",
        "icon": "mdi:transmission-tower",
        "state": f"{{{{ states('{pzem}') | float(0) | round(0) }}}}",
    }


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
        one_way(f"{g.title} battery charging", f"solar_{g.id}_battery_charging",
                g.own("battery power"), "-", "mdi:battery-arrow-up"),
        one_way(f"{g.title} battery discharging", f"solar_{g.id}_battery_discharging",
                g.own("battery power"), "", "mdi:battery-arrow-down"),
    ]


def one_way(name, unique_id, source, sign, icon):
    """One direction of a power that changes sign: the battery's charging or discharging alone."""
    return {
        "name": name,
        "unique_id": unique_id,
        "unit_of_measurement": "W",
        "device_class": "power",
        "state_class": "measurement",
        "icon": icon,
        "state": f"{{{{ [0, {sign}(states('{source}') | float(0))] | max }}}}",   # 0 first: max keeps it over -0.0
        "availability": f"{{{{ has_value('{source}') }}}}",
    }


def energy_sensors(g):
    """kWh counters for Home Assistant's energy dashboard, which wants energy, not power:
    the inverters keep no counters of their own, so power is summed over time here."""
    counters = [("solar energy", "solar power"), ("load energy", "load"),
                ("battery energy in", "battery charging"), ("battery energy out", "battery discharging")]
    return [{
        "platform": "integration",
        "name": f"{g.title} {name}",
        "unique_id": f"solar_{g.id}_{slug(name)}",
        "source": g.own(source),
        "method": "left",          # power holds between readings: no guessing of a slope
        "unit_prefix": "k",
        "round": 3,
        "max_sub_interval": {"minutes": 5},
    } for name, source in counters]


def solar_today(g):
    """Energy of each string since midnight, from its power once a minute.

    The inverters keep no energy counters, and power alone hides a loss that comes
    for two hours a day: a string shaded each afternoon looks fine at noon.
    """
    sensors = []
    for p in PORTS:
        power = f"sensor.{g.node}_{p}_solar_power"
        sensors.append({
            "name": f"{g.title} {p.upper()} solar today",
            "unique_id": f"solar_{g.id}_{p}_solar_today",
            "unit_of_measurement": "kWh",
            "device_class": "energy",
            "state_class": "total_increasing",
            "icon": "mdi:solar-panel",
            "state": f"""\
{{%- set old = this.state | float(0) if this.attributes.day == now().date() | string else 0 %}}
{{{{ (old + states('{power}') | float(0) / 60000) | round(4) }}}}""",
            # The day the count belongs to: the first minute of a new one starts it from zero.
            "attributes": {"day": "{{ now().date() | string }}"},
        })
    return {"triggers": [{"trigger": "time_pattern", "minutes": "/1"}], "sensor": sensors}


def battery_counter(g):
    """The group's own count of its battery charge, once a minute, and what follows from it.

    The inverters' charge follows the battery voltage, which is flat for this
    chemistry: in the evening it loses 40 % in 50 Ah, at night 18 % in 130 Ah.
    So the charge is counted here from the energy in and out of the battery,
    and set right at the two moments when it is known for sure: 100 % when the
    battery sits at float, CUT_OFF when the group goes dark at night.
    """
    charge, power = g.own("battery charge"), g.own("battery power")
    counted, drain = g.own("battery charge counted"), g.own("battery drain")
    per_minute = 100 / (BATTERY_KWH * 1000 * 60)   # % of the battery that 1 W takes in a minute
    return {
        "triggers": [
            {"trigger": "time_pattern", "minutes": "/1", "id": "tick"},
            {"trigger": "template", "id": "full", "for": "00:10:00",
             "value_template": f"{{{{ states('{g.own('battery voltage')}') | float(0) >= {FULL_VOLTS}"
                               f" and states('{charge}') | float(0) >= 99 }}}}"},
            # The node dies with the inverters it watches: its sensors go unavailable.
            {"trigger": "state", "entity_id": charge, "to": "unavailable", "id": "dark"},
        ],
        "sensor": [
            {
                "name": f"{g.title} battery charge counted",
                "unique_id": f"solar_{g.id}_battery_charge_counted",
                "unit_of_measurement": "%",
                "device_class": "battery",
                "state_class": "measurement",
                "state": f"""\
{{%- set old = this.state | float(none) %}}
{{%- set watts = states('{power}') | float(none) %}}
{{%- if trigger.id == 'full' %}}100
{{%- elif old is none %}}{{{{ states('{charge}') | float({CUT_OFF}) }}}}
{{%- elif trigger.id == 'dark' %}}{{{{ {CUT_OFF} if trigger.from_state.state | float(100) <= {CUT_OFF + 2} else old }}}}
{{%- elif watts is none %}}{{{{ old }}}}
{{%- else %}}{{{{ ([[old - watts * {per_minute:.9f}, 100] | min, 0] | max) | round(4) }}}}
{{%- endif %}}""",
                # Unavailable until there is something to start from: right after a restart
                # the inverters' charge is not there yet, and a guess would stick.
                "availability": f"{{{{ has_value('{counted}') or has_value('{charge}') }}}}",
            },
            {
                # Battery power averaged over DRAIN_MINUTES: each minute moves the average
                # 1/DRAIN_MINUTES of the way to the present value.
                "name": f"{g.title} battery drain",
                "unique_id": f"solar_{g.id}_battery_drain",
                "unit_of_measurement": "W",
                "device_class": "power",
                "state_class": "measurement",
                "state": f"""\
{{%- set old = this.state | float(none) %}}
{{%- set watts = states('{power}') | float(none) %}}
{{{{ (old if watts is none else watts if old is none else old + (watts - old) / {DRAIN_MINUTES}) | float(0) | round(0) }}}}""",
                "availability": f"{{{{ has_value('{drain}') or has_value('{power}') }}}}",
            },
            {
                # When the counted charge reaches CUT_OFF at the present drain, to five
                # minutes; known only while the battery gives power. Takes the other two
                # as they were a minute ago.
                "name": f"{g.title} battery runs out",
                "unique_id": f"solar_{g.id}_battery_runs_out",
                "device_class": "timestamp",
                "state": f"""\
{{%- set kwh = (states('{counted}') | float({CUT_OFF}) - {CUT_OFF}) * {BATTERY_KWH / 100} %}}
{{%- set hours = [kwh, 0] | max * 1000 / [states('{drain}') | float(0), 1] | max %}}
{{%- set at = now() + timedelta(hours=hours) %}}
{{{{ at.replace(minute=at.minute // 5 * 5, second=0, microsecond=0).isoformat() }}}}""",
                # Without a counted charge there is nothing to count down from.
                "availability": f"{{{{ has_value('{counted}') and states('{drain}') | float(0) > 50 }}}}",
            },
        ],
    }


# What each group's day is counted in: the name of the daily meter and its source.
DAILY = (("solar", "solar energy"), ("battery out", "battery energy out"),
         ("battery in", "battery energy in"), ("load", "load energy"))


def daily_meters(groups, grid):
    """Energy since midnight: ZECO per line from the PZEM's own counter, and each
    group's solar, battery out and in, and rooms from the counters summed here."""
    meters = {slug(f"{grid.title} {line} today"): {
        "name": f"{grid.title} {line.upper()} today",
        "unique_id": f"solar_grid_{line}_today",
        "source": grid.line(line, "energy"),
        "cycle": "daily",
    } for line in LINES}
    for g in groups:
        for name, source in DAILY:
            meters[slug(f"{g.title} {name} today")] = {
                "name": f"{g.title} {name} today",
                "unique_id": f"solar_{g.id}_{slug(name)}_today",
                "source": g.own(source),
                "cycle": "daily",
            }
    return meters


def plant_sensors(groups, grid):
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
        *(supply_power(grid, line) for line in LINES),
        power_sensor("Plant grid power", "solar_plant_grid_power",
                     "[" + ", ".join(f"'sensor.zeco_{line}_supply_power'" for line in LINES) + "]",
                     "mdi:transmission-tower"),
        {
            # Everything the hotel draws: the groups' rooms behind the inverters and the
            # rooms on the grid behind the stabilizers. ZECO never feeds the inverters,
            # so what comes in from it is load; without grid power that part is 0.
            "name": "Plant total load",
            "unique_id": "solar_plant_total_load",
            "unit_of_measurement": "W",
            "device_class": "power",
            "state_class": "measurement",
            "icon": "mdi:home-lightning-bolt-outline",
            "state": "{{ (states('sensor.plant_load') | float(0) + states('sensor.plant_grid_power') | float(0)) | round(0) }}",
            "availability": "{{ has_value('sensor.plant_load') }}",
        },
        {
            # On, No power, or which lines are lost. The node has no battery yet and goes
            # dark with the grid, so a silent node counts as no power too.
            "name": "ZECO grid supply",
            "unique_id": "solar_grid_supply",
            "icon": "{{ 'mdi:transmission-tower-off' if this.state == 'No power' else 'mdi:transmission-tower' }}",
            "device_class": "enum",
            "attributes": {"options": f"{{{{ {SUPPLY_STATES!r} }}}}"},
            "state": ("{% set ns = namespace(on=[], off=[]) %}"
                      f"{{% for line in {list(LINES)!r} %}}"
                      f"{{% if states('sensor.{grid.node}_' ~ line ~ '_condition') in ['normal', 'low', 'high'] %}}"
                      "{% set ns.on = ns.on + [line | upper] %}{% else %}{% set ns.off = ns.off + [line | upper] %}"
                      "{% endif %}{% endfor %}"
                      "{{ 'No power' if not ns.on else (ns.off | join(', ') ~ ' lost') if ns.off else 'On' }}"),
        },
    ]


def shedding(line):
    """The hotel's line from one request: what to show, whether it is off now, and when the
    window that matters starts and ends. Each entity takes its part of solar.jinja's shedding()."""
    def part(expression):
        return ("{% from 'solar.jinja' import shedding %}"
                "{%- set x = shedding(value_json, '" + line + "') | from_json %}{{ " + expression + " }}")

    def moment(name, unique_id, key, icon):
        return {"name": name, "unique_id": unique_id, "device_class": "timestamp", "icon": icon,
                "availability": part(f"x.{key} is not none"), "value_template": part(f"x.{key}")}

    return [{
        "resource": SHEDDING_URL,
        "scan_interval": 300,
        "timeout": 30,
        "sensor": [
            {"name": "ZECO load shedding", "unique_id": "zeco_load_shedding", "icon": "mdi:calendar-clock",
             "value_template": part("x.text")},
            moment("ZECO load shedding starts", "zeco_load_shedding_starts", "start", "mdi:power-plug-off"),
            moment("ZECO load shedding ends", "zeco_load_shedding_ends", "end", "mdi:power-plug"),
        ],
        "binary_sensor": [
            {"name": "ZECO load shedding now", "unique_id": "zeco_load_shedding_now",
             "icon": "mdi:transmission-tower-off", "value_template": part("x.on")},
        ],
    }]


def shedding_level():
    """Alarm while the hotel's line is off, Warning while its next window is less than 12 hours off,
    else OK: which of the banner's cards is shown."""
    return {"name": "ZECO load shedding level", "unique_id": "zeco_load_shedding_level", "icon": "mdi:calendar-alert",
            "state": "{%- set start = states('sensor.zeco_load_shedding_starts') | as_datetime(none) %}"
                     "{{ 'Alarm' if is_state('binary_sensor.zeco_load_shedding_now', 'on')"
                     " else 'Warning' if start and start - now() < timedelta(hours=12) else 'OK' }}"}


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


# The tables are markdown, and Home Assistant draws them from these variables of its own. A
# theme that sets only them leaves every colour to the user's theme: on the table cards it
# drops the grid of cell borders for a hairline under each row and gives the numbers room.
TABLE_THEME = "Solar tables"
TABLE_STYLE = {
    "markdown-table-border-style": "none none solid none",
    "markdown-table-border-width": "0 0 1px 0",
    "markdown-table-border-color": "var(--divider-color)",
    "markdown-table-padding-block": "0.5em",
    "markdown-table-padding-inline": "0.45em",
}


# A card cannot change its colour by itself, as a badge cannot: an alert is one card per level, each
# shown only in its own level and drawn in its own theme. The card itself is the alert, tinted the way
# Home Assistant tints its own: so it keeps its neighbours' shadow, and no padded rim frames a box inside.
ALERT_KINDS = {"Alarm": ("error", "mdi:alert-circle-outline"),
               "Warning": ("warning", "mdi:alert-outline"),
               "OK": ("info", "mdi:information-outline")}


def alert_theme(kind):
    return f"Solar {kind}"


ALERT_STYLES = {alert_theme(kind): {
    "ha-card-background": f"color-mix(in srgb, var(--{kind}-color) 12%, var(--card-background-color))",
    "icon-primary-color": f"var(--{kind}-color)",
} for kind, _ in ALERT_KINDS.values()}


def alert_cards(entity, content, levels=("Alarm", "Warning")):
    """One markdown card for each of the entity's levels, shown only in it; ICON in content is its icon."""
    return [{"type": "markdown", "theme": alert_theme(kind), "grid_options": {"columns": "full"},
             "content": content.replace("ICON", f'<ha-icon icon="{icon}"></ha-icon>'),
             "visibility": [{"condition": "state", "entity": entity, "state": level}]}
            for level, (kind, icon) in ALERT_KINDS.items() if level in levels]


def nbsp(text):
    """A row's name on one line: on a phone "Group 1" broke after "Group"."""
    return text.replace(" ", "&nbsp;")


def table(content, columns):
    return {"type": "markdown", "theme": TABLE_THEME, "content": content, "grid_options": {"columns": columns}}


# Numbers only, each unit under its column's name: three groups side by side leave each table
# little room, and "294 V" broke over two lines. No load in %: it is Out over the inverter's rating. An off value is coloured instead of carrying
# a sign: PV amber behind its neighbours, red cut off or too high; today's energy amber below
# SHORTFALL of the neighbours' mean, which is (the group's total - this string's) / 2.
INVERTER_TABLE = """\
{%- from 'solar.jinja' import pv_issue %}
{%- set colour = {'Alarm': '#c62828', 'Warning': '#e65100'} %}
{%- macro n(id) -%}
{{ (states(id) | float | round(0) | int) if has_value(id) else '—' }}
{%- endmacro %}
{%- set ns = namespace(total=0) %}
{%- for p in ['a', 'b', 'c'] %}{% set ns.total = ns.total + states('sensor.GROUP_' ~ p ~ '_solar_today') | float(0) %}{% endfor %}
| | Mode | PV<br><sub>V</sub> | Solar<br><sub>W</sub> | Today<br><sub>kWh</sub> | Out<br><sub>W</sub> | Heat<br><sub>°C</sub> |
|:--|:--|--:|--:|--:|--:|--:|
{%- for p in ['a', 'b', 'c'] %}
{%- set e = 'sensor.NODE_' ~ p %}
{%- set level = (pv_issue('NODE', p) | from_json).level | default('') %}
{%- set pv = n(e ~ '_solar_voltage') %}
{%- set today = 'sensor.GROUP_' ~ p ~ '_solar_today' %}
{%- set kwh = states(today) | float(0) %}
{%- set others = (ns.total - kwh) / 2 %}
{%- set shown = ('%.1f' | format(kwh)) if has_value(today) else '—' %}
{%- set low = has_value(today) and others >= 1 and kwh < SHORTFALL * others %}
| **{{ p | upper }}** | {{ states(e ~ '_mode') }} | {{ ('<font color="' ~ colour[level] ~ '"><b>' ~ pv ~ '</b></font>') if level else pv }} | {{ n(e ~ '_solar_power') }} | {{ ('<font color="' ~ colour.Warning ~ '">' ~ shown ~ '</font>') if low else shown }} | {{ n(e ~ '_output_power') }} | {{ n(e ~ '_heat_sink_temperature') }} |
{%- endfor %}"""

# The grid input, a line per row. A line that is off is coloured: red without voltage or below
# the low limit, amber above the high one. Today is the line's own meter since midnight.
# A word joiner after the dash keeps "162–166" on one line on a phone.
GRID_TABLE = """\
{%- set colour = {'low': '#c62828', 'lost': '#c62828', 'high': '#e65100'} %}
{%- macro n(id, digits=0, scale=1) -%}
{%- set v = ((states(id) | float / scale) | round(digits)) if has_value(id) else none -%}
{{ '—' if v is none else v if digits else v | int }}
{%- endmacro %}
{%- set ns = namespace(amps=0, watts=0, wh=0) %}
| | Condition | Voltage<br><sub>V</sub> | Min–max<br><sub>V</sub> | Current<br><sub>A</sub> | Power<br><sub>kW</sub> | Power factor | Frequency<br><sub>Hz</sub> | Today<br><sub>kWh</sub> |
|:--|:--|--:|--:|--:|--:|--:|--:|--:|
{%- for line in LINES %}
{%- set e = 'sensor.NODE_' ~ line %}
{%- set c = states(e ~ '_condition') %}
{%- set today = 'sensor.METER_' ~ line ~ '_today' %}
{%- set ns.amps = ns.amps + states(e ~ '_current') | float(0) %}
{%- set ns.watts = ns.watts + states(e ~ '_power') | float(0) %}
{%- set ns.wh = ns.wh + states(today) | float(0) %}
| **{{ line | upper }}** | {{ ('<font color="' ~ colour[c] ~ '"><b>' ~ c ~ '</b></font>') if c in colour else c }} | {{ n(e ~ '_voltage') }} | {{ n(e ~ '_voltage_min') }}–⁠{{ n(e ~ '_voltage_max') }} | {{ n(e ~ '_current', 1) }} | {{ n(e ~ '_power', 2, 1000) }} | {{ n(e ~ '_power_factor', 2) }} | {{ n(e ~ '_frequency', 1) }} | {{ n(today, 1, 1000) }} |
{%- endfor %}
| **All** | | | | {{ ns.amps | round(1) }} | {{ (ns.watts / 1000) | round(2) }} | | | {{ (ns.wh / 1000) | round(1) }} |"""


def energy_table(groups, grid):
    """The day so far, kWh: what each group's sun made, what its battery gave and took,
    what its rooms used, and the rooms on ZECO behind the stabilizers."""
    def today(entity_slug):
        return f"sensor.{entity_slug}_today"
    rows, sums = [], {name: [] for name, _ in DAILY}
    for g in groups:
        cells = []
        for name, _ in DAILY:
            entity = today(slug(f"{g.title} {name}"))
            sums[name].append(entity)
            cells.append(f"{{{{ total(['{entity}']) }}}}")
        rows.append(f"| **{nbsp(g.title)}** | " + " | ".join(cells) + " |")
    grid_lines = [today(slug(f"{grid.title} {line}")) for line in LINES]
    rows.append(f"| **{nbsp(grid.title)}** | | | | {{{{ total({grid_lines!r}) }}}} |")
    total = " | ".join(f"{{{{ total({sums[name]!r}) }}}}" for name, _ in DAILY[:3])
    rows.append(f"| **All** | {total} | **{{{{ total({sums['load'] + grid_lines!r}) }}}}** |")
    return "\n".join([
        # kWh whatever the meter counts in: the grid's come from the PZEM in Wh.
        "{%- macro total(ids) -%}{%- set ns = namespace(kwh=0, any=false) -%}"
        "{%- for id in ids if has_value(id) -%}"
        "{%- set ns.kwh = ns.kwh + states(id) | float / (1000 if state_attr(id, 'unit_of_measurement') == 'Wh' else 1) -%}"
        "{%- set ns.any = true -%}{%- endfor -%}"
        "{{ ns.kwh | round(1) if ns.any else '—' }}{%- endmacro %}",
        "| | Solar<br><sub>kWh</sub> | Battery gave<br><sub>kWh</sub> | Battery took<br><sub>kWh</sub> | Load<br><sub>kWh</sub> |",
        "|:--|--:|--:|--:|--:|",
        *rows,
        "",
        "<sub>Since midnight. Load of a group is its rooms behind the inverters; ZECO grid is the rooms on "
        "the grid behind the stabilizers; All is the whole hotel.</sub>",
    ])


def energy_section(groups, grid):
    return {
        "type": "grid",
        "column_span": 3,
        "cards": [
            {"type": "heading", "heading": "Energy today", "icon": "mdi:chart-box-outline"},
            table(energy_table(groups, grid), "full"),
        ],
    }


# Load shedding on the hotel's line, across the page, in the colour of its level (red while it is
# on, amber while the next window is less than 12 hours off, blue when nothing is near); with how
# long is left and a link to the site, which says it is a community reading of ZECO's groups and
# not ZECO's own word.
SHEDDING_BANNER = """\
{%- from 'solar.jinja' import duration %}
{%- set on = is_state('binary_sensor.zeco_load_shedding_now', 'on') %}
{%- set start = states('sensor.zeco_load_shedding_starts') | as_datetime(none) %}
{%- set end = states('sensor.zeco_load_shedding_ends') | as_datetime(none) %}
{%- set hours = (start - now()).total_seconds() / 3600 if start else none %}
ICON <b>Load shedding · LINE</b><br>
{%- if has_value('sensor.zeco_load_shedding') %}
<b>{{ states('sensor.zeco_load_shedding') }}</b>
{%- if on and end and end > now() %} · power back in {{ duration((end - now()).total_seconds() / 3600) }}
{%- elif not on and hours is not none %} · in {{ duration(hours) }}{% endif %}
{%- else %}<b>No news from the schedule site</b>{% endif %}<br>
<a href="PAGE" target="_blank" rel="noopener noreferrer">Open the schedule on Zanzibar Power Planner</a>
<sub> · a community reading of ZECO's WhatsApp groups, not ZECO's own</sub>"""


# One alert per group, one line per complaint, alarms in bold: compact even when many inverters complain.
GROUP_ALERT = """\
ICON <b>TITLE</b>
{%- for issue in state_attr('STATUS', 'issues') or [] %}<br>
{{- '<b>' if issue.level == 'Alarm' }}{{ issue.text }}{{ '</b>' if issue.level == 'Alarm' }}{% endfor %}"""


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
            {"type": "markdown", "grid_options": {"columns": 12},
             "content": "{% from 'solar.jinja' import battery_forecast %}"
                        f"{{{{ battery_forecast('{g.id}', {CUT_OFF}, {BATTERY_KWH}) }}}}"},
            table(INVERTER_TABLE.replace("NODE", g.node).replace("GROUP", g.id).replace("SHORTFALL", str(SHORTFALL)), 12),
        ],
    }


def shedding_on(card, on):
    """The card shown only while the hotel's line is off, or only while it is not."""
    return {**card, "visibility": [{"condition": "state", "entity": "binary_sensor.zeco_load_shedding_now",
                                    ("state" if on else "state_not"): "on"}]}


def shedding_badges():
    """Load shedding on the hotel's line, named, always: red while it is on, else grey with the next window."""
    badge = {"type": "entity", "entity": "sensor.zeco_load_shedding", "name": "Load shedding",
             "show_name": True, "show_state": True, "tap_action": {"action": "url", "url_path": SHEDDING_PAGE}}
    return [shedding_on({**badge, "color": "red"}, True), shedding_on({**badge, "color": "grey"}, False)]


def grid_badges(kind):
    """The grid's power while it has some, else what is wrong: No power in red, lost lines in amber."""
    supply = GRID_SUPPLY
    return [
        {"type": "entity", "entity": "sensor.plant_grid_power", "color": "deep-purple",
         "visibility": [{"condition": "state", "entity": supply, "state": "On"}], **kind},
        {"type": "entity", "entity": supply, "color": "red", "show_state": True,
         "visibility": [{"condition": "state", "entity": supply, "state": "No power"}], **kind},
        {"type": "entity", "entity": "sensor.plant_grid_power", "color": "amber",
         "visibility": [{"condition": "state", "entity": supply, "state_not": ["On", "No power"]}], **kind},
        {"type": "entity", "entity": supply, "color": "amber", "show_state": True,
         "visibility": [{"condition": "state", "entity": supply, "state_not": ["On", "No power"]}], **kind},
    ]


# A section that spans several columns has twelve grid cells per column: its cards take
# "full", not 12, to fill it.
def grid_section(grid):
    return {
        "type": "grid",
        "column_span": 3,
        "cards": [
            {"type": "heading", "heading": grid.title, "icon": "mdi:transmission-tower",
             "badges": grid_badges({"show_state": True})},
            table(GRID_TABLE.replace("NODE", grid.node).replace("METER", slug(grid.title))
                            .replace("LINES", repr(list(LINES))), "full"),
        ],
    }


def grid_history_section(grid):
    return {
        "type": "grid",
        "column_span": 3,
        "cards": [
            {"type": "heading", "heading": grid.title, "icon": "mdi:transmission-tower"},
            # A text sensor in a history graph becomes a strip over the lines, on the same
            # time axis: the gaps in the voltage get their reason, no power or lost lines.
            {"type": "history-graph", "title": "Voltage", "hours_to_show": 24,
             "entities": [{"entity": GRID_SUPPLY, "name": "Supply"}]
                         + [{"entity": grid.line(line, "voltage"), "name": line.upper()} for line in LINES],
             "grid_options": {"columns": "full"}},
            {"type": "history-graph", "title": "Power", "hours_to_show": 24,
             "entities": [{"entity": grid.line(line, "power"), "name": line.upper()} for line in LINES],
             "grid_options": {"columns": "full"}},
        ],
    }


def history_section(g):
    return {
        "type": "grid",
        "cards": [
            {"type": "heading", "heading": g.title, "icon": "mdi:chart-line"},
            {"type": "history-graph", "title": "Battery", "hours_to_show": 24,
             "entities": [{"entity": g.own("battery charge"), "name": "Charge"},
                          {"entity": g.own("battery charge counted"), "name": "Counted"},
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


def dashboard(groups, grid):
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
                              "show_name": True, "color": "amber"}]
                          + grid_badges({"show_name": True, "name": "Grid"})
                          + shedding_badges()
                          + [{"type": "entity", "entity": "sensor.plant_load", "name": "Inverters",
                              "show_name": True, "color": "blue"},
                             {"type": "entity", "entity": "sensor.plant_total_load", "name": "Total load",
                              "show_name": True, "color": "indigo"}],
                "sections": [
                    {"type": "grid",
                     "column_span": 3,
                     "cards": alert_cards("sensor.zeco_load_shedding_level",
                                          SHEDDING_BANNER.replace("LINE", "Jendele (Chwaka) line")
                                                         .replace("PAGE", SHEDDING_PAGE), ALERT_KINDS)},
                    {"type": "grid",
                     "column_span": 3,
                     "visibility": [{"condition": "state", "entity": "sensor.plant_status", "state_not": "OK"}],
                     "cards": [{"type": "heading", "heading": "Needs attention", "icon": "mdi:bell-alert"}]
                              + [card for g in groups for card in alert_cards(
                                  g.own("status"), GROUP_ALERT.replace("TITLE", g.title).replace("STATUS", g.own("status")))]},
                    grid_section(grid),
                    energy_section(groups, grid),
                ] + [group_section(g) for g in groups],
            },
            {
                "title": "History",
                "path": "history",
                "icon": "mdi:chart-line",
                "type": "sections",
                "max_columns": 3,
                "sections": [grid_history_section(grid)] + [history_section(g) for g in groups],
            },
            {
                "title": "Nodes",
                "path": "nodes",
                "icon": "mdi:access-point-network",
                "type": "sections",
                "max_columns": 3,
                "sections": [node_section(node, Group(node, title))
                             for node, title in [*GROUPS.items(), (GRID_NODE, GRID_TITLE)]],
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


def energy_prefs(groups, grid):
    """What the energy dashboard shows, as its own settings: Home Assistant keeps them
    in .storage, not in YAML, so tools/ha_deploy.sh puts them there.
    ZECO as one grid connection per line, each with its own meter, so that one silent
    PZEM leaves a gap and not a false reset of a summed counter; its power is 0 while
    the line is off. Solar and a battery per group, and each group's rooms as one
    consumer: what is left of the house total is the rooms on the grid behind the
    stabilizers, and the inverters' losses. The battery is measured per direction,
    charged by solar and giving to the house only: ZECO never reaches the inverters,
    and from totals alone the dashboard drew ZECO charging the battery whenever
    solar went to the rooms and the battery charged in the same hour."""
    forecast = ["01M8RS5R6XTM7K1YP7GWRR2DMG"]   # Forecast.Solar, set up by hand on the server
    solar = [{"type": "solar", "stat_energy_from": g.own("solar energy"), "stat_rate": g.own("solar power"),
              "config_entry_solar_forecast": forecast} for g in groups]
    battery = [{"type": "battery",
                "stat_energy_from_solar": g.own("battery energy in"), "stat_energy_to_home": g.own("battery energy out"),
                "power_config": {"stat_rate_from_solar": g.own("battery charging"),
                                 "stat_rate_to_home": g.own("battery discharging")},
                # Home Assistant puts here a power it makes of power_config when the settings are
                # saved in its own editor; tools/ha_deploy.sh writes them directly, so ours goes here.
                "stat_rate": g.own("battery power")} for g in groups]
    mains = [{"type": "grid", "stat_energy_from": grid.line(line, "energy"), "stat_energy_to": None,
              "stat_cost": None, "entity_energy_price": None, "number_energy_price": None,
              "stat_compensation": None, "entity_energy_price_export": None, "number_energy_price_export": None,
              "stat_rate": f"sensor.zeco_{line}_supply_power"} for line in LINES]
    return {
        "energy_sources": mains + solar + battery,
        "device_consumption": [{"stat_consumption": g.own("load energy"), "name": g.title,
                                "stat_rate": g.own("load")} for g in groups],
        "device_consumption_water": [],
        "device_consumption_gas": [],
    }


def write_json(path, value):
    path.write_text(json.dumps(value, indent=2) + "\n", encoding="utf-8")
    print(f"wrote {path.relative_to(ROOT.parent.parent)}")


def write(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(HEADER + "\n".join(to_yaml(value)) + "\n", encoding="utf-8")
    print(f"wrote {path.relative_to(ROOT.parent.parent)}")


def main():
    groups = [Group(node, title) for node, title in GROUPS.items()]
    grid = Group(GRID_NODE, GRID_TITLE)
    sensors = [s for g in groups for s in group_sensors(g)] + plant_sensors(groups, grid) + [shedding_level()]
    write(ROOT / "packages" / "solar.yaml",
          {"template": [{"sensor": sensors}] + [c(g) for g in groups for c in (battery_counter, solar_today)],
           "sensor": [s for g in groups for s in energy_sensors(g)],
           "utility_meter": daily_meters(groups, grid),
           "rest": shedding(SHEDDING_LINE)})
    write_json(ROOT / "energy.json", energy_prefs(groups, grid))
    write(ROOT / "dashboards" / "solar.yaml", dashboard(groups, grid))
    write(ROOT / "themes" / "solar.yaml", {TABLE_THEME: TABLE_STYLE, **ALERT_STYLES})


if __name__ == "__main__":
    main()
