#!/usr/bin/env python3
"""RealMesh hardware test: two nodes on two serial ports (USB cables).

Each node runs firmware 0.13.1 or newer. The script talks to the console of
each node: "echo off" and "events on" make the console machine-friendly,
"api {json}" runs the same JSON commands the phone app sends over Bluetooth
and answers on one line "API {...}", and every notification the app would get
is printed as "EVT {...}". See HARDWARE_TEST.md for the steps around it.

  python3 tools/hw_test.py --a /dev/ttyUSB0 --b /dev/ttyUSB1
  python3 tools/hw_test.py --a COM5 --b COM6 --only direct,board
  python3 tools/hw_test.py --a ... --b ... --slow        # also restart and mesh time
  python3 tools/hw_test.py --list

Exit code 0 when every test that ran passed. Needs pyserial (pip install pyserial).
"""

import argparse
import json
import os
import random
import re
import string
import sys
import threading
import time

MIN_FIRMWARE = (0, 13, 1)


class TestError(Exception):
    """A check failed: the message says what was expected and what came."""


class Skip(Exception):
    """The test can't run here (the message says why)."""


def version_tuple(text):
    parts = []
    for p in str(text).split("."):
        m = re.match(r"\d+", p)
        parts.append(int(m.group()) if m else 0)
    return tuple((parts + [0, 0, 0])[:3])


def word(n=6):
    return "".join(random.choice(string.ascii_lowercase) for _ in range(n))


# ---------------------------------------------------------------------------
# One node on a serial port
# ---------------------------------------------------------------------------


class Node:
    """A node's console. `port` is anything with readline(), write() and close()
    (a pyserial Serial, or the fake in fake_mesh.py)."""

    def __init__(self, label, port, log_path=None, speed=1.0):
        self.label = label
        self.port = port
        self.speed = speed  # tests scale their waits by this (the fake runs faster)
        self.address = None
        self.status = {}
        self._events = []
        self._answers = []
        self._ready_lines = 0
        self._cond = threading.Condition()
        self._stop = False
        self._log = open(log_path, "a", encoding="utf-8") if log_path else None
        self._reader = threading.Thread(target=self._read, daemon=True)
        self._reader.start()

    # -- reading ------------------------------------------------------------

    def _read(self):
        while not self._stop:
            try:
                raw = self.port.readline()
            except Exception as e:  # port unplugged or closed
                if not self._stop:
                    self._note(f"!! read failed: {e}")
                return
            if not raw:
                continue
            line = raw.decode("utf-8", errors="replace").strip() if isinstance(raw, bytes) else str(raw).strip()
            if not line:
                continue
            self._note(line)
            with self._cond:
                if line.startswith("API "):
                    self._answers.append(self._parse(line[4:]))
                elif line.startswith("EVT "):
                    ev = self._parse(line[4:])
                    if ev is not None:
                        ev["_at"] = time.time()
                        self._events.append(ev)
                elif "RealMesh Node Ready" in line:
                    self._ready_lines += 1
                self._cond.notify_all()

    @staticmethod
    def _parse(text):
        try:
            return json.loads(text)
        except ValueError:
            return {"success": False, "error": "unreadable answer: " + text[:120]}

    def _note(self, line):
        log = self._log
        if log:
            try:
                log.write(f"{time.strftime('%H:%M:%S')} {self.label}: {line}\n")
                log.flush()
            except ValueError:  # closed while the reader was still running
                pass

    # -- writing ------------------------------------------------------------

    def send_line(self, text):
        """Writes one console line in small pieces, so the node's receive
        buffer never overflows on a long command."""
        data = (text + "\n").encode("utf-8")
        self._note(f">> {text}")
        for i in range(0, len(data), 64):
            self.port.write(data[i : i + 64])
            if len(data) > 64:
                time.sleep(0.01)

    def api(self, command, timeout=10, **params):
        """Runs one app command; returns the whole answer ({success, data|error})."""
        with self._cond:
            self._answers.clear()
        self.send_line("api " + json.dumps(dict(command=command, **params), ensure_ascii=True))
        end = time.time() + timeout
        with self._cond:
            while not self._answers:
                left = end - time.time()
                if left <= 0:
                    raise TestError(f"{self.label}: no answer to '{command}' in {timeout} s (is it firmware 0.13.1+?)")
                self._cond.wait(left)
            return self._answers.pop(0)

    def ok(self, command, timeout=10, **params):
        """Runs one app command that must succeed; returns its data."""
        r = self.api(command, timeout=timeout, **params)
        if not r.get("success"):
            raise TestError(f"{self.label}: '{command}' refused: {r.get('error')}")
        return r.get("data") or {}

    # -- events -------------------------------------------------------------

    def mark(self):
        with self._cond:
            return len(self._events)

    def wait_event(self, what, check, timeout, since=0):
        """The first event after `since` for which check(event) is true."""
        end = time.time() + timeout * self.speed
        with self._cond:
            while True:
                for ev in self._events[since:]:
                    if check(ev):
                        return ev
                left = end - time.time()
                if left <= 0:
                    raise TestError(f"{self.label}: {what} did not come in {timeout} s")
                self._cond.wait(min(left, 1.0))

    def no_event(self, what, check, seconds, since=0):
        """Waits `seconds`; fails if an event matching check(event) arrives."""
        end = time.time() + seconds * self.speed
        with self._cond:
            while True:
                for ev in self._events[since:]:
                    if check(ev):
                        raise TestError(f"{self.label}: {what}")
                left = end - time.time()
                if left <= 0:
                    return
                self._cond.wait(min(left, 1.0))

    def sleep(self, seconds):
        time.sleep(seconds * self.speed)

    # -- setup --------------------------------------------------------------

    def start(self, patience=30):
        """Makes the console script-friendly and reads the node's status. A node
        that is still starting (or was restarted by opening the port) gets
        `patience` seconds."""
        end = time.time() + patience * self.speed
        while True:
            self.send_line("")
            self.send_line("echo off")
            self.send_line("events on")
            time.sleep(0.3 * self.speed)
            try:
                self.refresh()
                return
            except TestError:
                if time.time() > end:
                    raise

    def refresh(self):
        self.status = self.ok("status")
        self.address = self.status.get("address")
        return self.status

    def restart(self, timeout=90):
        """Restarts the node, waits for it to say it's ready, then sets the console up again."""
        with self._cond:
            seen = self._ready_lines
        self.api("reboot")
        end = time.time() + timeout * self.speed
        with self._cond:
            while self._ready_lines == seen:
                left = end - time.time()
                if left <= 0:
                    raise TestError(f"{self.label}: did not come back within {timeout} s after the restart")
                self._cond.wait(min(left, 1.0))
        time.sleep(1.0 * self.speed)
        self.start()

    def close(self):
        try:
            self.send_line("events off")
            self.send_line("echo on")
        except Exception:
            pass
        self._stop = True
        try:
            self.port.close()
        except Exception:
            pass
        self._reader.join(timeout=2)
        if self._log:
            self._log.close()
            self._log = None


# ---------------------------------------------------------------------------
# Helpers the tests share
# ---------------------------------------------------------------------------


def expect(cond, message):
    if not cond:
        raise TestError(message)


def needs(node, version, what):
    """Skips a test on firmware older than `version`."""
    if version_tuple(node.status.get("firmware")) < version:
        raise Skip(f"{what} need firmware {'.'.join(map(str, version))}+, {node.label} runs {node.status.get('firmware')}")


def is_message(sender, text, channel=None):
    def check(ev):
        return (
            ev.get("type") == "message"
            and ev.get("from") == sender
            and text in str(ev.get("message", ""))
            and (channel is None or ev.get("channel") == channel)
        )

    return check


def send_direct(a, b, text, timeout=120, **extra):
    """a sends `text` to b; waits until b shows it and a hears it was delivered.
    Returns (b's message event, a's delivery event)."""
    since_a, since_b = a.mark(), b.mark()
    sent = a.ok("send", address=b.address, message=text, **extra)
    got = b.wait_event(f"direct message from {a.address}", is_message(a.address, text, "direct"), timeout, since_b)
    done = a.wait_event(
        f"delivery report for message {sent.get('id')}",
        lambda ev: ev.get("type") == "delivery" and ev.get("id") == sent.get("id") and ev.get("status") in ("delivered", "failed"),
        timeout,
        since_a,
    )
    expect(done.get("status") == "delivered", f"{a.label}: message to {b.address} reported {done.get('status')}")
    return got, done


def board_reply(a, b, command, contains=None, timeout=120):
    """a sends a bulletin board or archive command to b; returns b's answer text."""
    since = a.mark()
    a.ok("send", address=b.address, message=command)
    ev = a.wait_event(
        f"answer from {b.address} to '{command}'",
        lambda e: e.get("type") == "message" and e.get("from") == b.address and (contains is None or contains in str(e.get("message", ""))),
        timeout,
        since,
    )
    return str(ev.get("message", ""))


def knows(node, other):
    """The entry for `other` in node's list of known nodes, or None."""
    offset = 0
    while True:
        data = node.ok("nodes", offset=offset)
        page = data.get("nodes") or []
        for n in page:
            if n.get("address") == other:
                return n
        offset += len(page)
        if not page or offset >= int(data.get("count", 0)):
            return None


# ---------------------------------------------------------------------------
# The tests. Each gets (a, b, notes) and raises TestError / Skip.
# `notes` is a list: lines appended there show up in the report.
# ---------------------------------------------------------------------------

TESTS = []


def test(name, about, slow=False, critical=False):
    def wrap(fn):
        TESTS.append(dict(name=name, about=about, slow=slow, critical=critical, fn=fn))
        return fn

    return wrap


@test("status", "both nodes answer, same firmware, protocol and region", critical=True)
def t_status(a, b, notes):
    for n in (a, b):
        n.refresh()
        expect(n.address and "@" in n.address, f"{n.label}: no address in status ({n.status})")
        expect(version_tuple(n.status.get("firmware")) >= MIN_FIRMWARE,
               f"{n.label}: firmware {n.status.get('firmware')}, need {'.'.join(map(str, MIN_FIRMWARE))} or newer")
    expect(a.address != b.address, f"both nodes are called {a.address}: give one another name (CLI: name <new>)")
    for key in ("firmware", "protocol", "region"):
        expect(a.status.get(key) == b.status.get(key), f"{key} differs: A {a.status.get(key)}, B {b.status.get(key)}")
    for n in (a, b):
        expect(not n.status.get("nameTaken"), f"{n.label}: its name is taken by another node")
    notes.append(f"A {a.address}, B {b.address}, firmware {a.status.get('firmware')}, "
                 f"protocol {a.status.get('protocol')}, region {a.status.get('region')} ({a.status.get('frequency')} MHz)")


@test("neighbours", "each node hears the other directly (announces)")
def t_neighbours(a, b, notes):
    end = time.time() + 400 * a.speed  # announces asked for may wait up to 5 minutes
    last_ask = 0
    while True:
        na, nb = knows(a, b.address), knows(b, a.address)
        if na and nb:
            break
        if time.time() > end:
            missing = [n.label for n, e in ((a, na), (b, nb)) if not e]
            raise TestError(f"{' and '.join(missing)} still don't list the other node after 400 s")
        if time.time() - last_ask > 60 * a.speed:
            for n in (a, b):
                n.api("announce")  # refused within 5 min of the last one; fine
            last_ask = time.time()
        a.sleep(5)
    expect(na.get("hops") == 1 and nb.get("hops") == 1, f"not direct neighbours: hops {na.get('hops')} / {nb.get('hops')}")
    notes.append(f"A hears B {na.get('rssi')} dBm / {na.get('snr')} dB, B hears A {nb.get('rssi')} dBm / {nb.get('snr')} dB")


@test("direct", "direct message both ways, with delivery report")
def t_direct(a, b, notes):
    t0 = time.time()
    got, _ = send_direct(a, b, "hw A->B " + word())
    notes.append(f"A->B delivered in {time.time() - t0:.0f} s, {got.get('hops')} hop(s), RSSI {got.get('rssi')}")
    t0 = time.time()
    send_direct(b, a, "hw B->A " + word())
    notes.append(f"B->A delivered in {time.time() - t0:.0f} s")


@test("long", "longest direct message (400 bytes, split in parts) arrives whole")
def t_long(a, b, notes):
    longest = 400
    r = a.api("send", address=b.address, message="x" * (longest + 1))
    expect(not r.get("success"), f"A took a message of {longest + 1} bytes")
    err = str(r.get("error", ""))
    if "max " in err:  # an encrypted direct message has room for a little less
        longest = int("".join(ch for ch in err.split("max ", 1)[1] if ch.isdigit()) or longest)
    body = "hw long " + word(8) + " "
    text = (body + "".join(random.choice(string.ascii_letters + " ") for _ in range(longest)))[:longest]
    got, _ = send_direct(a, b, text, timeout=180)
    expect(got.get("message") == text, f"B got {len(str(got.get('message')))} bytes, sent {len(text)}")
    notes.append(f"{longest} bytes arrived unchanged")


@test("unicode", "Serbian Cyrillic and Latin letters arrive unchanged")
def t_unicode(a, b, notes):
    text = "Ћао из теста, čćžšđ " + word(4)
    got, _ = send_direct(a, b, text)
    expect(got.get("message") == text, f"B got {got.get('message')!r}")


@test("important", "important direct message arrives marked important")
def t_important(a, b, notes):
    got, _ = send_direct(a, b, "hw important " + word(), important=True)
    expect(got.get("important") is True, f"B got it without the important mark: {got}")


@test("public", "message on the public channel (svet)")
def t_public(a, b, notes):
    text = "hw svet " + word()
    since = b.mark()
    a.ok("send", address="svet", message=text)
    b.wait_event("public message", is_message(a.address, text, "svet"), 90, since)


@test("channel", "private channel with a shared key")
def t_channel(a, b, notes):
    name = "hwt" + word(4)
    try:
        made = a.ok("addChannel", name=name)
        key = next((c["key"] for c in made.get("channels", []) if c.get("name") == name), None)
        expect(key, f"A made #{name} but listed no key")
        b.ok("addChannel", name=name, key=key)
        text = "hw channel " + word()
        since = b.mark()
        a.ok("send", address="#" + name, message=text)
        got = b.wait_event(f"message on #{name}", is_message(a.address, text, "#" + name), 90, since)
        notes.append(f"#{name} works ({got.get('hops')} hop)")
    finally:
        for n in (a, b):
            n.api("removeChannel", name=name)


@test("encryption", "direct messages are encrypted and both sides show the same security code")
def t_encryption(a, b, notes):
    if not a.ok("settings").get("encryptDirect"):
        raise Skip("A has encryption of direct messages turned off (CLI: encrypt on)")
    for x, y in ((a, b), (b, a)):
        if not x.ok("security", address=y.address).get("haveKey"):
            since = x.mark()
            x.ok("security", address=y.address, request=True)
            x.wait_event(f"key of {y.address}",
                         lambda ev: ev.get("type") == "key" and ev.get("peer") == y.address and ev.get("event") in ("learned", "changed"),
                         120, since)
    ca = a.ok("security", address=b.address).get("code")
    cb = b.ok("security", address=a.address).get("code")
    expect(ca and ca == cb, f"security codes differ: A {ca}, B {cb}")
    got, _ = send_direct(a, b, "hw secret " + word())
    expect(got.get("encrypted") is True, f"B got the message unencrypted: {got}")
    notes.append(f"security code {ca}")


@test("priorities", "per-type priorities are saved and reset")
def t_priorities(a, b, notes):
    before = a.ok("priorities")
    try:
        new_public = before["public"] + 1 if before["public"] < before["max"] else before["public"] - 1
        after = a.ok("setPriorities", public=new_public)
        expect(after.get("public") == new_public, f"public priority {after.get('public')}, set {new_public}")
        expect(a.ok("priorities").get("public") == new_public, "the new priority was not kept")
        bad = a.api("setPriorities", direct=0)
        expect(not bad.get("success"), "a direct priority of 0 was taken")
        reset = a.ok("setPriorities", reset=True)
        expect(reset.get("default") is True, f"reset left {reset}")
    finally:
        keys = ("public", "channel", "direct", "announce", "globalCap")
        a.api("setPriorities", **{k: before[k] for k in keys if k in before})


@test("quick", "quick messages: the list is saved, refused when wrong, and sends like the button")
def t_quick(a, b, notes):
    needs(a, (0, 14, 0), "quick messages")
    before = a.ok("quickMessages")
    try:
        mine = ["hwq " + word(), "Брза " + word(), "ok " + word()]
        after = a.ok("setQuickMessages", texts=mine)
        expect(after.get("texts") == mine, f"the list came back as {after.get('texts')}")
        expect(a.ok("quickMessages").get("texts") == mine, "the new list was not kept")
        for bad, why in (([], "an empty list"), (["x"] * 9, "nine texts"), (["y" * 61], "a 61-byte text"),
                         (["ok", "  "], "an empty text")):
            expect(not a.api("setQuickMessages", texts=bad).get("success"), f"{why} was taken")
        expect(a.ok("quickMessages").get("texts") == mine, "a refused list changed the saved one")
        # As the button would: to B directly, then to everyone
        since_a, since_b = a.mark(), b.mark()
        sent = a.ok("sendQuick", index=1, to=b.address)
        expect(sent.get("text") == mine[1], f"sent {sent.get('text')!r}, not text 2")
        b.wait_event("the quick message at B", is_message(a.address, mine[1]), 120, since_b)
        a.wait_event("quickSent", lambda e: e.get("type") == "quickSent" and e.get("id") == sent.get("id")
                     and e.get("to") == b.address, 20, since_a)
        since_b = b.mark()
        a.ok("sendQuick", index=2)
        b.wait_event("the quick message on svet", is_message(a.address, mine[2], channel="svet"), 120, since_b)
        expect(not a.api("sendQuick", index=3).get("success"), "a fourth text was sent from a list of three")
        notes.append("3 texts saved, sent directly and to svet")
    finally:
        if before.get("default"):
            a.api("setQuickMessages", reset=True)
        else:
            a.api("setQuickMessages", texts=before.get("texts"))


@test("waypoint", "waypoints: sent to svet and directly, moved, refused when wrong, deleted")
def t_waypoint(a, b, notes):
    needs(a, (0, 15, 0), "waypoints")
    needs(b, (0, 15, 0), "waypoints")
    made = []

    def is_wp(wid, deleted=False):
        return lambda e: (e.get("type") == "waypoint" and e.get("author") == a.address and e.get("id") == wid
                          and bool(e.get("deleted")) == deleted)

    try:
        for bad, why in ((dict(lat=91, lon=19, name="x"), "latitude 91"), (dict(lat=45, lon=181, name="x"), "longitude 181"),
                         (dict(lat=45, lon=19, name=""), "an empty name"), (dict(lat=45, lon=19, name="a;b"), "a name with ';'"),
                         (dict(lat=45, lon=19, name="n" * 31), "a 31-byte name"),
                         (dict(lat=45, lon=19, name="x", note="o" * 101), "a 101-byte note"),
                         (dict(lat=0, lon=0, name="x"), "position 0, 0")):
            expect(not a.api("sendWaypoint", **bad).get("success"), f"{why} was taken")
        name = "hw Код моста " + word()[:6]
        since_b = b.mark()
        sent = a.ok("sendWaypoint", lat=45.2671234, lon=19.8330567, name=name, note="Ponesi vodu; ima mesta", icon="f")
        w = sent.get("waypoint") or {}
        wid = w.get("id")
        expect(wid, f"no waypoint in the answer: {sent}")
        made.append(wid)
        ev = b.wait_event("the waypoint at B", is_wp(wid), 120, since_b)
        expect(abs(ev.get("lat", 0) - 45.2671234) < 2e-7 and abs(ev.get("lon", 0) - 19.8330567) < 2e-7,
               f"position changed on the way: {ev.get('lat')}, {ev.get('lon')}")
        expect(ev.get("name") == name and ev.get("note") == "Ponesi vodu; ima mesta" and ev.get("icon") == "f",
               f"name, note or icon changed: {ev}")
        listed = [p for p in b.ok("waypoints").get("waypoints", []) if p.get("author") == a.address and p.get("id") == wid]
        expect(listed, "B does not list the waypoint")
        # Moved: the same id with a new place
        since_b = b.mark()
        a.ok("sendWaypoint", id=wid, lat=45.25, lon=19.85, name=name)
        ev = b.wait_event("the moved waypoint at B", is_wp(wid), 120, since_b)
        expect(abs(ev.get("lat", 0) - 45.25) < 2e-7, f"B did not move the waypoint: {ev.get('lat')}")
        kept = [p for p in b.ok("waypoints").get("waypoints", []) if p.get("author") == a.address and p.get("id") == wid]
        expect(len(kept) == 1, f"B keeps {len(kept)} copies of the moved waypoint")
        # Directly to B only
        since_b = b.mark()
        direct = a.ok("sendWaypoint", lat=44.8, lon=20.46, name="hw samo tebi", to=b.address).get("waypoint") or {}
        made.append(direct.get("id"))
        ev = b.wait_event("the direct waypoint at B", is_wp(direct.get("id")), 120, since_b)
        expect(ev.get("to") == b.address, f"a direct waypoint arrived as sent to {ev.get('to')!r}")
        # Deleted
        since_b = b.mark()
        a.ok("deleteWaypoint", id=wid)
        made.remove(wid)
        b.wait_event("the deletion at B", is_wp(wid, deleted=True), 120, since_b)
        gone = [p for p in b.ok("waypoints").get("waypoints", []) if p.get("author") == a.address and p.get("id") == wid]
        expect(not gone, "B still lists the deleted waypoint")
        expect(not a.api("deleteWaypoint", id=wid).get("success"), "a deleted waypoint was deleted again")
        notes.append("sent, moved, sent directly and deleted")
    finally:
        for wid in made:
            if wid:
                a.api("deleteWaypoint", id=wid)


@test("nbinfo", "neighbour info: B tells A which nodes it hears, and not twice a minute")
def t_nbinfo(a, b, notes):
    needs(a, (0, 15, 0), "neighbour info")
    needs(b, (0, 15, 0), "neighbour info")
    own = b.ok("neighbourInfo")
    if not own.get("on"):
        b.ok("neighbourInfo", on=True)
    try:
        expect(any(n.get("address") == a.address for n in own.get("neighbours", [])),
               f"B's own list lacks A: {own.get('neighbours')}")
        since = a.mark()
        r = a.api("askNeighbours", address=b.address)
        if not r.get("success"):
            raise TestError(f"askNeighbours refused: {r.get('error')}")
        ev = a.wait_event("B's neighbour list", lambda e: e.get("type") == "neighbours" and e.get("from") == b.address,
                          120, since)
        mine = [n for n in ev.get("neighbours", []) if n.get("address") == a.address]
        expect(mine, f"B's answer lacks A: {ev.get('neighbours')}")
        notes.append(f"B hears A with SNR {mine[0].get('snr')} dB")
        # A second question right away gets no answer
        refused = b.ok("neighbourInfo").get("refused", 0)
        a.ok("askNeighbours", address=b.address)
        b.sleep(3)
        deadline = time.time() + 60
        while time.time() < deadline and b.ok("neighbourInfo").get("refused", 0) <= refused:
            b.sleep(3)
        expect(b.ok("neighbourInfo").get("refused", 0) > refused, "B answered the same question twice within a minute")
        # Turning answers off is kept
        expect(b.ok("neighbourInfo", on=False).get("on") is False, "B did not turn answering off")
    finally:
        b.api("neighbourInfo", on=bool(own.get("on", True)))


def log_since(node, seq):
    """All of node's packet log entries after seq (pages through 20 at a time). Returns (entries, lost)."""
    entries, lost = [], 0
    for _ in range(10):
        r = node.ok("packetLog", since=seq, limit=20)
        lost += r.get("lost", 0)
        page = r.get("entries", [])
        entries += page
        if not r.get("more") or not page:
            break
        seq = page[-1].get("seq", seq)
    return entries, lost


def find_entry(entries, **want):
    return [e for e in entries if all(e.get(k) == v for k, v in want.items())]


@test("packetlog", "packet log shows the message both ways, off and clear work")
def t_packetlog(a, b, notes):
    needs(a, (0, 16, 0), "packet log")
    needs(b, (0, 16, 0), "packet log")
    was_a, was_b = a.ok("packetLog", limit=1), b.ok("packetLog", limit=1)
    a.ok("packetLog", on=True)
    b.ok("packetLog", on=True)
    try:
        seq_a, seq_b = was_a.get("lastSeq", 0), was_b.get("lastSeq", 0)
        text = f"log test {random.randint(1000, 9999)}"
        since_b = b.mark()
        sent_id = a.ok("send", address=b.address, message=text).get("id")
        b.wait_event("the log test message", is_message(a.address, text, "direct"), 120, since_b)
        b.sleep(5)  # B's ACK goes out and reaches A
        deadline = time.time() + 60
        while True:
            got_a, lost_a = log_since(a, seq_a)
            got_b, lost_b = log_since(b, seq_b)
            done = find_entry(got_a, dir="R", type="ACK", **{"from": b.address}) and find_entry(got_b, dir="T", type="ACK")
            if done or time.time() > deadline:
                break
            a.sleep(3)
        expect(lost_a == 0 and lost_b == 0, f"log lost entries during the test (A {lost_a}, B {lost_b}); too much traffic?")
        expect(find_entry(got_a, dir="T", type="DATA", id=sent_id, to=b.address),
               f"A's log lacks the sent message {sent_id}: {[(e.get('dir'), e.get('type'), e.get('id')) for e in got_a]}")
        rx = find_entry(got_b, dir="R", type="DATA", id=sent_id, **{"from": a.address})
        expect(rx, f"B's log lacks the received message {sent_id}: {[(e.get('dir'), e.get('type'), e.get('id')) for e in got_b]}")
        expect("rssi" in rx[0] and "snr" in rx[0], f"B's received entry has no signal: {rx[0]}")
        expect(find_entry(got_b, dir="T", type="ACK", to=a.address), "B's log lacks the ACK it sent")
        expect(find_entry(got_a, dir="R", type="ACK", **{"from": b.address}), "A's log lacks B's ACK")
        notes.append(f"B logged the message at {rx[0].get('rssi')} dBm, {rx[0].get('snr')} dB")
        # Switched off: nothing new is kept, the counters still count
        off = b.ok("packetLog", on=False, limit=1)
        expect(off.get("on") is False, "B did not switch its log off")
        send_direct(a, b, f"log off {random.randint(1000, 9999)}")
        now = b.ok("packetLog", limit=1)
        expect(now.get("lastSeq") == off.get("lastSeq"), f"B kept entries while off ({off.get('lastSeq')} -> {now.get('lastSeq')})")
        expect(now.get("received", 0) > off.get("received", 0), "B's received counter stopped while the log was off")
        # Cleared: a reader from before learns it missed entries
        b.ok("packetLog", on=True, clear=True)
        after = b.ok("packetLog", since=seq_b)
        expect(after.get("lost", 0) > 0, f"after clear, reading from {seq_b} reports nothing lost: {after}")
    finally:
        a.api("packetLog", on=bool(was_a.get("on", True)))
        b.api("packetLog", on=bool(was_b.get("on", True)))


@test("probe", "'who hears me?' finds the other node")
def t_probe(a, b, notes):
    since = a.mark()
    r = a.api("probe")
    if not r.get("success"):
        a.sleep(65)  # asked less than a minute ago
        a.ok("probe")
    ev = a.wait_event("probe answers", lambda e: e.get("type") == "probe", 90, since)
    found = [n for n in ev.get("nodes", []) if n.get("address") == b.address]
    expect(found, f"probe answers did not include {b.address}: {ev.get('nodes')}")
    f = found[0]
    notes.append(f"B hears A {f.get('rssiThere')} dBm, A hears B {f.get('rssiHere')} dBm")


@test("trace", "trace route to the other node and back")
def t_trace(a, b, notes):
    since = a.mark()
    sent = a.ok("trace", target=b.address)
    ev = a.wait_event("trace result", lambda e: e.get("type") == "trace" and e.get("id") == sent.get("id"), 120, since)
    expect(ev.get("success") is True, f"trace to {b.address} got no answer")


@test("range", "range test: 3 probes 10 s apart, at least 2 answered")
def t_range(a, b, notes):
    since = a.mark()
    a.ok("rangeTest", target=b.address, count=3, interval=10)
    ev = a.wait_event("range test result", lambda e: e.get("type") == "rangeTest", 180, since)
    expect(int(ev.get("answered", 0)) >= 2, f"only {ev.get('answered')} of {ev.get('sent')} answered")
    notes.append(f"{ev.get('answered')}/{ev.get('sent')} answered, RSSI {ev.get('minRssi')}..{ev.get('maxRssi')} dBm")


@test("admin", "remote admin: B allows A, A reads B's status over the air")
def t_admin(a, b, notes):
    had = a.address in (b.ok("admins").get("admins") or [])
    try:
        if not had:
            b.ok("addAdmin", address=a.address)
        since = a.mark()
        sent = a.ok("admin", to=b.address, cmd="status")
        ev = a.wait_event("admin answer",
                          lambda e: e.get("type") == "adminReply" and e.get("from") == b.address and e.get("tag") == sent.get("tag"),
                          120, since)
        expect(ev.get("reply") or ev.get("text"), f"empty admin answer: {ev}")
    finally:
        if not had:
            b.api("removeAdmin", address=a.address)
    # Without permission the command must be refused
    since = a.mark()
    sent = a.ok("admin", to=b.address, cmd="status")
    ev = a.wait_event("admin answer (refusal)",
                      lambda e: e.get("type") == "adminReply" and e.get("from") == b.address and e.get("tag") == sent.get("tag"),
                      120, since)
    reply = ev.get("reply") if isinstance(ev.get("reply"), dict) else {}
    expect(reply.get("err") == "not allowed", f"B answered A's admin command although A was removed: {ev}")
    notes.append("allowed when on the list, refused after removal")


@test("block", "a blocked sender's messages are hidden, unblocking shows them again")
def t_block(a, b, notes):
    b.ok("block", address=a.address)
    try:
        since = b.mark()
        text = "hw blocked " + word()
        a.ok("send", address=b.address, message=text)
        b.no_event("showed a message from a blocked node", is_message(a.address, text), 60, since)
    finally:
        b.ok("unblock", address=a.address)
    send_direct(a, b, "hw unblocked " + word())


@test("board", "bulletin board on B: post, list and read over direct messages")
def t_board(a, b, notes):
    before = b.ok("board")
    try:
        b.ok("setBoard", enabled=True, language="en")
        text = "hwboard " + word()
        board_reply(a, b, "post #hwtest " + text)
        posts = b.ok("board").get("posts") or []
        mine = [p for p in posts if text in str(p.get("text", ""))]
        expect(mine, f"B's board does not hold the post: {posts}")
        expect(mine[0].get("author") == a.address, f"post author {mine[0].get('author')}, expected {a.address}")
        listed = board_reply(a, b, "list")
        expect(text[:20] in listed or "hwboard" in listed, f"'list' answer does not show the post: {listed!r}")
        read = board_reply(a, b, f"read {mine[0].get('id')}")
        expect(text in read, f"'read' answer does not hold the post: {read!r}")
        b.ok("setBoard", delete=mine[0].get("id"))
        notes.append(f"post #{mine[0].get('id')} made, listed, read and deleted")
    finally:
        b.api("setBoard", enabled=bool(before.get("enabled")), language=before.get("language", "sr"))


@test("archive", "archive on B: a public message can be found with 'find'")
def t_archive(a, b, notes):
    before = b.ok("archive")
    try:
        b.ok("setArchive", enabled=True, scope="all", language="en")
        key = "hwarc" + word()
        since = b.mark()
        a.ok("send", address="svet", message=f"hw archive {key}")
        b.wait_event("public message for the archive", is_message(a.address, key, "svet"), 90, since)
        found = b.ok("archive", find=key).get("messages") or []
        expect(found, f"B's archive does not find {key}")
        answer = board_reply(a, b, f"find {key}")
        expect(key in answer, f"'find' answer does not hold the message: {answer!r}")
        notes.append("archived and found over the air")
    finally:
        b.api("setArchive", enabled=bool(before.get("enabled")),
              scope="all" if before.get("scope") == "all" else "sub", language=before.get("language", "sr"))


@test("time", "time from the 'phone' (this computer) is taken, shown and sent in announces")
def t_time(a, b, notes):
    now = int(time.time())
    tz = -time.timezone // 60 if not time.localtime().tm_isdst else -time.altzone // 60
    t = a.ok("setTime", unix=now, tz=tz)
    expect(t.get("valid") is True and t.get("source") == "phone" and t.get("stratum") == 1, f"after setTime: {t}")
    expect(abs(int(t.get("unix", 0)) - now) <= 5, f"node time {t.get('unix')}, computer {now}")
    st = a.ok("status")
    expect(abs(int(st.get("unix", 0)) - int(time.time())) <= 5, f"status unix {st.get('unix')}")
    bad = a.api("setTime", unix=1000000000)  # 2001: before 2026, must be refused
    expect(not bad.get("success"), "a time in 2001 was taken")
    time.sleep(3)  # real seconds: the node's clock runs on its own
    t2 = a.ok("time")
    expect(2 <= int(t2.get("unix", 0)) - int(t.get("unix", 0)) <= 6, f"node clock did not run: {t.get('unix')} -> {t2.get('unix')}")
    notes.append(f"A time set, tz {tz} min")


@test("mesh_time", "B learns the time from A over the air (needs B without time: run after 'restart')", slow=True)
def t_mesh_time(a, b, notes):
    tb = b.ok("time")
    if tb.get("valid") and tb.get("stratum") == 1:
        raise Skip("B already has time from a phone or this computer; restart it first (the 'restart' test does)")
    a.ok("setTime", unix=int(time.time()))
    end = time.time() + 420 * a.speed  # A may announce at most every 5 minutes
    while True:
        tb = b.ok("time")
        if tb.get("valid") and tb.get("source") == "mesh":
            break
        if time.time() > end:
            raise TestError(f"B did not learn the time from A in 7 minutes: {tb}")
        a.api("announce")
        a.sleep(15)
    expect(tb.get("stratum") == 2, f"B's stratum {tb.get('stratum')}, expected 2 (one hop from A)")
    expect(abs(int(tb.get("unix", 0)) - int(time.time())) <= 10, f"B's time is off: {tb.get('unix')}")
    entry = knows(b, a.address)
    expect(entry and entry.get("stratum") == 1, f"B's node list shows A without stratum 1: {entry}")
    notes.append("B got the time from A, stratum 2")


@test("restart", "B restarts; board posts, priorities, quick messages, waypoints and its name survive", slow=True)
def t_restart(a, b, notes):
    board = b.ok("board")
    b.ok("setBoard", enabled=True, language="en")
    text = "hwkeep " + word()
    board_reply(a, b, "post " + text)
    prio = b.ok("priorities")
    has_quick = version_tuple(b.status.get("firmware")) >= (0, 14, 0)
    if has_quick:
        quick_before = b.ok("quickMessages")
        quick = ["hwkeep " + word(), "drugi"]
        b.ok("setQuickMessages", texts=quick)
    has_wp = version_tuple(b.status.get("firmware")) >= (0, 15, 0)
    if has_wp:
        kept_wp = (b.ok("sendWaypoint", lat=44.0123456, lon=20.9876543, name="hwkeep " + word()[:6]).get("waypoint")
                   or {})
    address = b.address
    b.restart()
    expect(b.address == address, f"B came back as {b.address}, was {address}")
    posts = b.ok("board").get("posts") or []
    mine = [p for p in posts if text in str(p.get("text", ""))]
    expect(mine, "the board post did not survive the restart")
    expect(b.ok("priorities").get("announce") == prio.get("announce"), "priorities changed across the restart")
    if has_quick:
        expect(b.ok("quickMessages").get("texts") == quick, "the quick messages were not kept across the restart")
        if quick_before.get("default"):
            b.api("setQuickMessages", reset=True)
        else:
            b.api("setQuickMessages", texts=quick_before.get("texts"))
    if has_wp:
        back = [p for p in b.ok("waypoints").get("waypoints", [])
                if p.get("author") == b.address and p.get("id") == kept_wp.get("id")]
        b.api("deleteWaypoint", id=kept_wp.get("id"))
        expect(back and abs(back[0].get("lat", 0) - 44.0123456) < 2e-7, "the waypoint was not kept across the restart")
    t = b.ok("time")
    # The time isn't kept across a restart; B may already have it again from A
    expect(not t.get("valid") or t.get("source") == "mesh", f"B has time from {t.get('source')} right after a restart: {t}")
    b.ok("setBoard", delete=mine[0].get("id"))
    b.api("setBoard", enabled=bool(board.get("enabled")), language=board.get("language", "sr"))
    notes.append("post kept across restart; " + ("time learnt again from A" if t.get("valid") else "time forgotten, as expected"))


@test("sos", "SOS from A reaches B marked as an emergency (repeats a few times on air)", slow=True)
def t_sos(a, b, notes):
    since = b.mark()
    a.ok("sos")
    ev = b.wait_event("SOS", lambda e: e.get("type") == "message" and e.get("from") == a.address and e.get("emergency") is True, 120, since)
    notes.append(f"SOS text: {str(ev.get('message'))[:60]}")


ORDER = ["status", "neighbours", "direct", "long", "unicode", "important", "public", "channel", "encryption",
         "priorities", "quick", "waypoint", "nbinfo", "packetlog", "probe", "trace", "range", "admin", "block", "board", "archive", "time",
         "restart", "mesh_time", "sos"]


# ---------------------------------------------------------------------------
# Running
# ---------------------------------------------------------------------------


def run(a, b, names, out=print):
    """Runs the named tests in ORDER. Returns a list of result dicts."""
    by_name = {t["name"]: t for t in TESTS}
    results = []
    for name in [n for n in ORDER if n in names]:
        t = by_name[name]
        notes = []
        start = time.time()
        out(f"-- {name}: {t['about']}")
        try:
            t["fn"](a, b, notes)
            state, why = "PASS", ""
        except Skip as e:
            state, why = "SKIP", str(e)
        except TestError as e:
            state, why = "FAIL", str(e)
        except Exception as e:  # a bug in the script or an answer it didn't expect
            state, why = "ERROR", f"{type(e).__name__}: {e}"
        took = time.time() - start
        results.append(dict(name=name, state=state, why=why, notes=notes, seconds=round(took, 1)))
        out(f"   {state} ({took:.0f} s){': ' + why if why else ''}")
        for n in notes:
            out(f"   {n}")
        if t["critical"] and state != "PASS":
            out("   Stopping: the other tests need this one.")
            break
    return results


def summary(results, out=print):
    counts = {}
    for r in results:
        counts[r["state"]] = counts.get(r["state"], 0) + 1
    out("")
    out("Result: " + ", ".join(f"{counts.get(k, 0)} {k.lower()}" for k in ("PASS", "FAIL", "ERROR", "SKIP")))
    for r in results:
        if r["state"] in ("FAIL", "ERROR"):
            out(f"  {r['name']}: {r['why']}")
    return all(r["state"] in ("PASS", "SKIP") for r in results)


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--a", help="serial port of node A (e.g. /dev/ttyUSB0 or COM5)")
    p.add_argument("--b", help="serial port of node B")
    p.add_argument("--baud", type=int, default=115200)
    p.add_argument("--only", help="comma-separated test names")
    p.add_argument("--skip", help="comma-separated test names to leave out")
    p.add_argument("--slow", action="store_true", help="also run the slow tests (restart, mesh_time, sos)")
    p.add_argument("--list", action="store_true", help="list the tests and exit")
    p.add_argument("--log-dir", default="hw-test-logs", help="where the full console logs go")
    p.add_argument("--report", help="write the results as JSON to this file")
    p.add_argument("--fake", action="store_true", help="run against two simulated nodes (checks the script itself)")
    args = p.parse_args(argv)

    if args.list:
        for name in ORDER:
            t = next(t for t in TESTS if t["name"] == name)
            print(f"{name:12} {'(slow) ' if t['slow'] else ''}{t['about']}")
        return 0

    names = set(args.only.split(",")) if args.only else {t["name"] for t in TESTS if args.slow or not t["slow"]}
    unknown = names - {t["name"] for t in TESTS}
    if unknown:
        p.error("unknown test(s): " + ", ".join(sorted(unknown)))
    if args.skip:
        names -= set(args.skip.split(","))
    names.add("status")  # everything else needs the addresses

    os.makedirs(args.log_dir, exist_ok=True)
    stamp = time.strftime("%Y%m%d-%H%M%S")
    log_path = os.path.join(args.log_dir, f"console-{stamp}.log")

    if args.fake:
        sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
        from fake_mesh import FakeMesh

        mesh = FakeMesh()
        port_a, port_b = mesh.port("ana", "test"), mesh.port("mika", "test")
        speed = 0.02
    else:
        if not args.a or not args.b:
            p.error("give both ports: --a PORT --b PORT (or --fake)")
        try:
            import serial  # pyserial
        except ImportError:
            print("pyserial is missing: pip install pyserial", file=sys.stderr)
            return 2
        def open_port(name):
            # DTR/RTS low: on these boards they are wired to reset and boot mode,
            # so opening the port must not restart the node
            port = serial.Serial()
            port.port, port.baudrate, port.timeout = name, args.baud, 0.5
            port.dtr = port.rts = False
            port.open()
            return port

        port_a, port_b = open_port(args.a), open_port(args.b)
        speed = 1.0

    a = Node("A", port_a, log_path, speed)
    b = Node("B", port_b, log_path, speed)
    try:
        for n in (a, b):
            try:
                n.start()
            except TestError as e:
                print(f"{e}\nCheck the port, that nothing else (a serial monitor) has it open, and that the node runs 0.13.1+.")
                return 2
        results = run(a, b, names)
    finally:
        a.close()
        b.close()
    ok = summary(results)
    print(f"Console log: {log_path}")
    if args.report:
        with open(args.report, "w", encoding="utf-8") as f:
            json.dump(dict(when=stamp, a=a.address, b=b.address, firmware=a.status.get("firmware"), results=results), f,
                      ensure_ascii=False, indent=2)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
