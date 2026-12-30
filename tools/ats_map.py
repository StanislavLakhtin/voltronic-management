#!/usr/bin/env python3
"""Finds which input reports each ATS, so nobody has to trace or sort the wires.

    tools/ats_map.py                 # every group of the table
    tools/ats_map.py 2.1.h 2.3.l     # only these

devices/dingtian-switch/groups.csv says which relay holds which group; this fills
in its last column. It holds one group on solar for a few seconds with the board's
own timed command: the input that closes with the relay and opens after it belongs
to that ATS. Only relays in the table are ever switched, one at a time, and each
lets go by itself, even if this script or the network dies.

THIS MOVES LIVE LOADS: every group tried goes to solar and back to ZECO. The ATS
must be in Auto and solar phase 3 present, or no input will answer.

The MQTT password of the user homeassistant is asked here. On the server it lives
only in a private temporary directory, never on a command line, until the end.
"""

import argparse
import csv
import getpass
import json
import queue
import re
import subprocess
import sys
import threading
import time
from pathlib import Path

TABLE = Path(__file__).resolve().parent.parent / "devices/dingtian-switch/groups.csv"
CHANNELS = range(1, 5)

# Runs on the server: the first line it reads is the password, every next one is
# "topic payload" to publish; what the boards say comes back the same way.
REMOTE = r"""
umask 077
XDG_CONFIG_HOME=$(mktemp -d) && export XDG_CONFIG_HOME || exit 1
trap 'kill $sub 2>/dev/null; rm -rf "$XDG_CONFIG_HOME"' EXIT
trap 'exit 1' HUP INT TERM
IFS= read -r password
for tool in mosquitto_pub mosquitto_sub; do
    printf '%s\n' '-h 127.0.0.1' '-u homeassistant' "-P $password" > "$XDG_CONFIG_HOME/$tool"
done
mosquitto_sub -F '%t %p' -t '/dingtian/+/out/+' </dev/null &
sub=$!
while read -r topic payload; do mosquitto_pub -q 1 -t "$topic" -m "$payload" </dev/null; done
"""


class Boards:
    """What the boards last said about themselves, and the way to command them."""

    def __init__(self, server, password):
        self.said = {}
        self.news = queue.Queue()
        self.ssh = subprocess.Popen(["ssh", server, REMOTE], text=True, bufsize=1,
                                    stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        self.ssh.stdin.write(password + "\n")
        threading.Thread(target=lambda: [self.news.put(line) for line in self.ssh.stdout], daemon=True).start()

    def close(self):
        self.ssh.stdin.close()
        self.ssh.wait(timeout=10)

    def wait(self, seconds, until=lambda: False):
        """Listens until the condition holds, at most this long; says whether it does."""
        end = time.monotonic() + seconds
        while not until() and (left := end - time.monotonic()) > 0:
            try:
                topic, _, payload = self.news.get(timeout=left).strip().partition(" ")
            except queue.Empty:
                break
            if m := re.fullmatch(r"/dingtian/relay(\d+)/out/(\w+)", topic):
                self.said[m[1], m[2]] = payload
        return until()

    def closed_inputs(self, board):
        return {i for i in CHANNELS if self.said.get((board, f"i{i}")) == "ON"}

    def relays(self, board):
        return [self.said.get((board, f"r{n}")) for n in CHANNELS]

    def answer(self, board, relay, seconds):
        """The inputs that close with this relay and open after it."""
        if not self.wait(5, lambda: None not in self.relays(board)
                         and self.said.get((board, "lwt_availability")) == "online"):
            raise RuntimeError(f"board {board} is not on the broker, or the password is wrong")
        if "ON" in self.relays(board):
            raise RuntimeError(f"board {board} already holds a group: {self.relays(board)}")
        before = self.closed_inputs(board)
        command = {"type": "DELAY", "idx": str(relay), "status": "ON", "time": str(seconds), "pass": "0"}
        self.ssh.stdin.write(f"/dingtian/relay{board}/in/control {json.dumps(command)}\n")
        if not self.wait(5, lambda: self.said[board, f"r{relay}"] == "ON"):
            raise RuntimeError(f"relay {relay} of board {board} did not switch on")
        self.wait(seconds - 1, lambda: self.said[board, f"r{relay}"] == "OFF")
        during = self.closed_inputs(board)
        if not self.wait(6, lambda: self.said[board, f"r{relay}"] == "OFF"):
            raise RuntimeError(f"RELAY {relay} OF BOARD {board} IS STILL ON: release it on the board's page")
        self.wait(3)
        return during - before - self.closed_inputs(board)


def main():
    parser = argparse.ArgumentParser(description="Finds which input reports each ATS.")
    parser.add_argument("groups", nargs="*", help="groups to try, all of the table by default")
    parser.add_argument("--seconds", type=int, choices=range(3, 61), default=8, metavar="3-60",
                        help="how long to hold each group on solar (8)")
    parser.add_argument("--server", default="192.168.6.40")
    parser.add_argument("--table", type=Path, default=TABLE)
    args = parser.parse_args()

    with args.table.open(newline="", encoding="utf-8") as f:
        rows = list(csv.DictReader(f))
    if unknown := set(args.groups) - {row["group"] for row in rows}:
        parser.error(f"not in {args.table.name}: {', '.join(sorted(unknown))}")
    chosen = [row for row in rows if not args.groups or row["group"] in args.groups]

    print(f"Each goes to solar for {args.seconds} s and back to ZECO: {', '.join(r['group'] for r in chosen)}")
    if input("Switch them now? [y/N] ").strip().lower() != "y":
        return "nothing switched"

    unclear = False
    boards = Boards(args.server, getpass.getpass("MQTT password of user homeassistant: "))
    try:
        for row in chosen:
            found = boards.answer(row["board"], int(row["relay"]), args.seconds)
            was = f"I{row['input']}" if row["input"] else "unknown"
            if len(found) == 1:
                row["input"] = str(found.pop())
                now = f"I{row['input']}"
            else:
                unclear = True
                now = f"UNCLEAR: {', '.join(f'I{i}' for i in sorted(found)) or 'no input'} answered"
            print(f"{row['group']}  board {row['board']} relay {row['relay']}  {now}  (was {was})", flush=True)
    except RuntimeError as problem:
        return str(problem)
    finally:
        boards.close()
        with args.table.open("w", newline="", encoding="utf-8") as f:
            table = csv.DictWriter(f, rows[0].keys(), lineterminator="\n")
            table.writeheader()
            table.writerows(rows)
    return "the unclear groups keep the input they had in the table" if unclear else 0


if __name__ == "__main__":
    sys.exit(main())
