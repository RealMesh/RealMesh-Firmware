"""Two (or more) simulated RealMesh nodes behind fake serial ports.

Used by tools/test_hw_test.py (and `hw_test.py --fake`) to check the hardware
test script itself without hardware. The answers copy the shapes that
src/RealMeshMobileAPI.cpp and src/main.cpp print (firmware 0.16.0); the radio
is perfect and instant. Faults can be switched on to check that the script
notices them.
"""

import json
import queue
import threading
import time


class FakePort:
    """Looks like a pyserial port: readline() with a timeout, write(), close()."""

    def __init__(self, node):
        self.node = node
        self.out = queue.Queue()
        self.buffer = b""
        self.closed = False

    def readline(self):
        if self.closed:
            raise OSError("port closed")
        try:
            return self.out.get(timeout=0.1)
        except queue.Empty:
            return b""

    def write(self, data):
        self.buffer += data
        while b"\n" in self.buffer:
            line, self.buffer = self.buffer.split(b"\n", 1)
            self.node.console(line.decode("utf-8").strip())
        return len(data)

    def close(self):
        self.closed = True


class FakeNode:
    MAX_LENGTH = 400
    MAX_ENCRYPTED = 384

    def __init__(self, mesh, name, sub):
        self.mesh = mesh
        self.address = f"{name}@{sub}"
        self.port = FakePort(self)
        self.lock = threading.RLock()
        self.echo = True
        self.events = False
        self.next_id = 0x1000
        self.channels = {}
        self.admins = []
        self.blocked = []
        self.keys = set()
        self.defaults = dict(public=64, channel=64, direct=128, announce=32, globalCap=128)
        self.prio = dict(self.defaults)
        self.board = dict(enabled=False, language="sr", maxAgeDays=14, posts=[], next=1)
        self.archive = dict(enabled=False, scope="sub", language="sr", messages=[], next=1)
        self.time = None  # dict(unix_at_set, set_at, source, stratum)
        self.tz = 0
        self.heard = set()  # addresses heard in announces
        self.encrypt = True
        self.quick_defaults = ["OK", "Stizem uskoro", "Gde si?", "Sve je u redu", "Javi se kad mozes",
                               "Treba mi pomoc", "Kasnim malo", "Hvala!"]
        self.quick = list(self.quick_defaults)
        self.waypoints = {}   # (author, id) -> dict
        self.nb_on = True
        self.nb_asked = {}    # asker -> time
        self.nb_answered = 0
        self.nb_refused = 0
        self.plog = dict(on=True, ring=[], last=0, rx=0, tx=0, drop=0)

    # -- output --------------------------------------------------------------

    def print(self, line):
        self.port.out.put((line + "\n").encode("utf-8"))

    def event(self, doc):
        if self.events:
            self.print("EVT " + json.dumps(doc, ensure_ascii=False))

    def answer(self, ok, data=None, error=None):
        doc = {"success": ok, "timestamp": int(time.time() * 1000) % 100000}
        if ok and data is not None:
            doc["data"] = data
        if not ok and error:
            doc["error"] = error
        self.print("API " + json.dumps(doc, ensure_ascii=False))

    def new_id(self):
        self.next_id += 1
        return self.next_id

    # -- console -------------------------------------------------------------

    def console(self, line):
        with self.lock:
            if self.echo:
                self.print("realmesh> " + line)
            if not line:
                return
            cmd, _, args = line.partition(" ")
            if cmd == "echo":
                self.echo = args.strip() != "off"
                self.print(f"Echo: {'on' if self.echo else 'off'}")
            elif cmd == "events":
                self.events = args.strip() == "on"
                self.print(f"Events on the console: {'on' if self.events else 'off'}")
            elif cmd == "api":
                try:
                    doc = json.loads(args)
                except ValueError:
                    return self.answer(False, error="Invalid JSON")
                if self.mesh.silent_api:
                    return
                self.api(doc.pop("command", ""), doc)
            else:
                self.print("Unknown command: " + cmd)

    # -- time ----------------------------------------------------------------

    def now(self):
        if not self.time:
            return 0
        return int(self.time["unix"] + (time.time() - self.time["at"]))

    def stratum(self):
        return self.time["stratum"] if self.time else 16

    def time_answer(self):
        return dict(valid=self.time is not None, unix=self.now(), tz=self.tz,
                    source=self.time["source"] if self.time else "none", stratum=self.stratum(), ageMin=0,
                    fromPhone=0, fromMesh=0, refused=0, answers=0, caughtUpMin=0)

    # -- the API -------------------------------------------------------------

    def api(self, command, d):
        other = self.mesh.other(self)
        if command == "status":
            return self.answer(True, dict(address=self.address, state=3, uptime=100, stationary=False, role="client",
                                          firmware=self.mesh.firmware, protocol=self.mesh.protocol_for(self),
                                          frequency=869.525, region="eu868", unix=self.now()))
        if command == "nodes":
            heard = [a for a in sorted(self.heard)]
            page = []
            for addr in heard[d.get("offset", 0):d.get("offset", 0) + 4]:
                n = self.mesh.nodes[addr]
                entry = dict(address=addr, hops=1, rssi=-80, snr=7.5, lastHeard=3, stationary=False, backbone=False)
                if n.time:
                    entry["stratum"] = n.stratum()
                page.append(entry)
            return self.answer(True, dict(nodes=page, count=len(heard), offset=d.get("offset", 0)))
        if command == "announce":
            self.answer(True, dict(announced=True))
            return self.mesh.announce(self)
        if command == "settings":
            return self.answer(True, dict(name=self.address.split("@")[0], encryptDirect=self.encrypt))
        if command == "send":
            return self.send(d)
        if command == "sos":
            mid = self.new_id()
            self.answer(True, dict(id=mid, text="SOS test", repeats=3))
            return other.receive(self.address, "SOS test", "svet", emergency=True)
        if command == "security":
            peer = d.get("address", "")
            if d.get("request"):
                self.keys.add(peer)
                self.event(dict(type="key", peer=peer, event="learned"))
            out = dict(address=peer, haveKey=peer in self.keys, ownFingerprint="abcd")
            if peer in self.keys:
                out["code"] = self.mesh.code_for(self.address, peer)
            return self.answer(True, out)
        if command in ("channels", "addChannel", "removeChannel"):
            name = str(d.get("name", "")).lstrip("#")
            if command == "addChannel":
                self.channels[name] = d.get("key") or "K" * 22
            elif command == "removeChannel":
                if name not in self.channels:
                    return self.answer(False, error="Unknown channel: " + name)
                del self.channels[name]
            return self.answer(True, dict(channels=[dict(name=n, key=k) for n, k in self.channels.items()], max=8, maxLength=380))
        if command in ("priorities", "setPriorities"):
            if command == "setPriorities":
                new = dict(self.defaults) if d.get("reset") else dict(self.prio)
                for k in self.defaults:
                    if k in d:
                        lo = 64 if k == "direct" else 1
                        if not lo <= int(d[k]) <= 254:
                            return self.answer(False, error="Priorities are 1-254")
                        new[k] = int(d[k])
                self.prio = new
            return self.answer(True, dict(self.prio, default=self.prio == self.defaults, important=200, min=1, max=254,
                                          directMin=64, capMin=64, capMax=254, capped=0))
        if command in ("waypoints", "sendWaypoint", "deleteWaypoint"):
            return self.waypoint_command(command, d)
        if command == "packetLog":
            return self.packet_log_command(d)
        if command in ("neighbourInfo", "askNeighbours"):
            return self.neighbour_command(command, d)
        if command in ("quickMessages", "setQuickMessages", "sendQuick"):
            return self.quick_command(command, d)
        if command == "probe":
            self.answer(True, dict(started=True, seconds=20))
            return self.event(dict(type="probe", timestamp=1, nodes=[dict(address=other.address, rssiThere=-81, snrThere=7,
                                                                          rssiHere=-79, snrHere=8, backbone=False)]))
        if command == "trace":
            tid = self.new_id()
            self.answer(True, dict(id=tid, target=d.get("target")))
            return self.event(dict(type="trace", id=tid, target=d.get("target"), success=not self.mesh.lose_traces,
                                   there=[], back=[]))
        if command == "rangeTest":
            count = int(d.get("count", 20))
            self.answer(True, dict(active=True, target=d.get("target"), count=count, interval=d.get("interval", 30)))
            answered = 0 if self.mesh.lose_traces else count
            return self.event(dict(type="rangeTest", target=d.get("target"), stopped=False, sent=count, answered=answered,
                                   count=count, lossPercent=100 - 100 * answered // count, minRssi=-85, maxRssi=-78))
        if command in ("admins", "addAdmin", "removeAdmin"):
            addr = d.get("address")
            if command == "addAdmin":
                self.admins.append(addr)
            elif command == "removeAdmin":
                if addr not in self.admins:
                    return self.answer(False, error="Not on the list: " + str(addr))
                self.admins.remove(addr)
            return self.answer(True, dict(admins=list(self.admins), max=8))
        if command == "admin":
            tag = self.new_id() & 0xFFFF
            self.answer(True, dict(tag=tag, to=d.get("to")))
            target = self.mesh.nodes[d.get("to")]
            allowed = self.address in target.admins or self.mesh.admin_ignores_list
            reply = dict(success=True, address=target.address) if allowed else {"err": "not allowed"}
            return self.event(dict(type="adminReply", **{"from": target.address}, tag=tag, reply=reply))
        if command in ("blocked", "block", "unblock"):
            addr = d.get("address")
            if command == "block":
                self.blocked.append(addr)
            elif command == "unblock" and addr in self.blocked:
                self.blocked.remove(addr)
            return self.answer(True, dict(blocked=list(self.blocked)))
        if command in ("board", "setBoard"):
            b = self.board
            if command == "setBoard":
                for k in ("enabled", "language", "maxAgeDays"):
                    if k in d:
                        b[k] = d[k]
                if "delete" in d:
                    b["posts"] = [p for p in b["posts"] if p["id"] != d["delete"]]
            return self.answer(True, dict(enabled=b["enabled"], language=b["language"], maxAgeDays=b["maxAgeDays"],
                                          count=len(b["posts"]), max=40, offset=0, answered=0, refused=0,
                                          posts=[dict(p, age=1) for p in reversed(b["posts"])]))
        if command in ("archive", "setArchive"):
            a = self.archive
            if command == "setArchive":
                for k in ("enabled", "scope", "language"):
                    if k in d:
                        a[k] = d[k]
            found = [m for m in a["messages"] if not d.get("find") or d["find"].lower() in m["text"].lower()]
            return self.answer(True, dict(enabled=a["enabled"], scope=a["scope"], language=a["language"], count=len(a["messages"]),
                                          total=len(found), offset=0, messages=list(reversed(found))))
        if command in ("time", "setTime"):
            if command == "setTime":
                if "tz" in d:
                    self.tz = d["tz"]
                if "unix" in d:
                    if not 1767225600 <= d["unix"] <= 4102444800:
                        return self.answer(False, error="Not a time between 2026 and 2100")
                    self.time = dict(unix=d["unix"], at=time.time(), source="phone", stratum=1)
            return self.answer(True, self.time_answer())
        if command == "reboot":
            self.answer(True, dict(rebooting=True))
            self.time = None
            if self.mesh.quick_not_kept:
                self.quick = list(self.quick_defaults)
            if self.mesh.wp_not_kept:
                self.waypoints = {}
            self.print("=== RealMesh Node Starting ===")
            self.events = False
            self.echo = True
            self.print("=== RealMesh Node Ready ===")
            return
        return self.answer(False, error="Unknown command: " + command)

    # -- waypoints and neighbour info (0.15.0) ---------------------------------

    def waypoint_command(self, command, d):
        if command == "sendWaypoint":
            lat, lon = d.get("lat"), d.get("lon")
            if not isinstance(lat, (int, float)) or not -90 <= lat <= 90:
                return self.answer(False, error="lat must be a number from -90 to 90")
            if not isinstance(lon, (int, float)) or not -180 <= lon <= 180:
                return self.answer(False, error="lon must be a number from -180 to 180")
            name, note = str(d.get("name", "")).strip(), str(d.get("note", "")).strip()
            if lat == 0 and lon == 0:
                return self.answer(False, error="No position (0, 0)")
            if not name:
                return self.answer(False, error="A waypoint needs a name")
            if len(name.encode()) > 30:
                return self.answer(False, error="Name longer than 30 bytes")
            if ";" in name:
                return self.answer(False, error="Name cannot hold ';'")
            if len(note.encode()) > 100:
                return self.answer(False, error="Note longer than 100 bytes")
            wid = d.get("id") or (max([k[1] for k in self.waypoints if k[0] == self.address] or [0]) + 1)
            mine = [k for k in self.waypoints if k[0] == self.address]
            if (self.address, wid) not in self.waypoints and len(mine) >= 8:
                return self.answer(False, error="At most 8 own waypoints: delete one first")
            w = dict(id=wid, author=self.address, lat=round(lat, 7), lon=round(lon, 7), name=name, note=note,
                     icon=d.get("icon", "-"), expires=0, to=d.get("to", ""), ageSec=0)
            self.waypoints[(self.address, wid)] = w
            mid = self.new_id()
            self.answer(True, dict(messageId=mid, waypoint=w))
            self.event(dict(w, type="waypoint", deleted=False, timestamp=1))
            if not self.mesh.wp_lost:
                other = self.mesh.other(self)
                got = dict(w, to=w["to"] if w["to"] else "")
                if w["to"] == other.address:
                    got["to"] = other.address
                other.got_waypoint(got, deleted=False)
            return
        if command == "deleteWaypoint":
            key = (self.address, d.get("id"))
            if key not in self.waypoints:
                return self.answer(False, error="No own waypoint with that id")
            w = self.waypoints.pop(key)
            self.answer(True, dict(messageId=self.new_id(), id=d.get("id")))
            self.event(dict(w, type="waypoint", deleted=True, timestamp=1))
            if not self.mesh.wp_no_delete:
                self.mesh.other(self).got_waypoint(w, deleted=True)
            return
        return self.answer(True, dict(waypoints=list(self.waypoints.values()), max=32, maxOwn=8, maxName=30,
                                      maxNote=100))

    def got_waypoint(self, w, deleted):
        key = (w["author"], w["id"])
        if deleted:
            if self.waypoints.pop(key, None) is None:
                return
        else:
            self.waypoints[key] = dict(w)
        self.event(dict(w, type="waypoint", deleted=deleted, timestamp=1))

    def own_neighbours(self):
        other = self.mesh.other(self)
        return dict(backbone=False, neighbours=[dict(address=other.address, snr=7.5, rssi=-80, ageMin=0)])

    def neighbour_command(self, command, d):
        if command == "askNeighbours":
            address = d.get("address", "")
            if "@" not in address:
                return self.answer(False, error="invalid address, use name@subdomain")
            self.answer(True, dict(messageId=self.new_id(), address=address))
            other = self.mesh.other(self)
            if address == other.address:
                other.neighbour_question(self)
            return
        if isinstance(d.get("on"), bool):
            self.nb_on = d["on"]
        return self.answer(True, dict(self.own_neighbours(), on=self.nb_on, answered=self.nb_answered,
                                      refused=self.nb_refused))

    def neighbour_question(self, asker):
        now = time.time()
        if not self.nb_on or (asker.address in self.nb_asked and now - self.nb_asked[asker.address] < 60
                              and not self.mesh.nb_no_guard):
            self.nb_refused += 1
            return
        self.nb_asked[asker.address] = now
        self.nb_answered += 1
        if not self.mesh.nb_silent:
            asker.event(dict(self.own_neighbours(), type="neighbours", **{"from": self.address}, timestamp=1))

    def quick_command(self, command, d):
        if command == "setQuickMessages":
            if d.get("reset"):
                new = list(self.quick_defaults)
            else:
                texts = d.get("texts")
                if not isinstance(texts, list):
                    return self.answer(False, error="texts must be a list")
                new = [str(t).strip() for t in texts]
                if not new:
                    return self.answer(False, error="At least one text is needed")
                if len(new) > 8:
                    return self.answer(False, error="At most 8 texts")
                for t in new:
                    if not t:
                        return self.answer(False, error="Empty text")
                    if len(t.encode("utf-8")) > 60:
                        return self.answer(False, error="Text longer than 60 bytes")
            if not self.mesh.quick_not_saved:
                self.quick = new
        elif command == "sendQuick":
            i = d.get("index")
            if not isinstance(i, int) or not 0 <= i < len(self.quick):
                return self.answer(False, error=f"index must be 0-{len(self.quick) - 1}")
            text, to = self.quick[i], d.get("to", "")
            mid = self.new_id()
            self.answer(True, dict(id=mid, index=i, text=text, to=to))
            if not self.mesh.quick_no_event:
                self.event(dict(type="quickSent", id=mid, index=i, text=text, to=to, button=False, timestamp=1))
            if not self.mesh.quick_lost:
                self.mesh.other(self).receive(self.address, text, "direct" if to else "svet", encrypted=bool(to))
            return
        return self.answer(True, dict(texts=self.quick, default=self.quick == self.quick_defaults, max=8, maxBytes=60))

    def send(self, d):
        to, text = d.get("address", ""), d.get("message", "")
        other = self.mesh.other(self)
        limit = self.MAX_ENCRYPTED if "@" in to and self.encrypt else self.MAX_LENGTH
        if len(text.encode("utf-8")) > limit:
            return self.answer(False, error=f"Not sent: message too long (max {limit} bytes)")
        mid = self.new_id()
        public, channel = to in ("svet", "@"), to.startswith("#")
        self.answer(True, dict(id=mid, to=to, channel="svet" if public else to if channel else "direct", status="queued"))
        self.log_packet("T", "DATA", mid, self.address, to)
        if public or channel:
            other.log_packet("R", "DATA", mid, self.address, to)
        else:
            if not self.mesh.log_missing_rx:
                other.log_packet("R", "DATA", mid, self.address, to)
            other.log_packet("T", "ACK", other.new_id(), other.address, self.address)
            self.log_packet("R", "ACK", other.next_id, other.address, self.address)
        if public:
            other.receive(self.address, text, "svet")
        elif channel:
            if to[1:] in other.channels and other.channels[to[1:]] == self.channels.get(to[1:]):
                other.receive(self.address, text, to)
        else:
            other.receive(self.address, text, "direct", important=bool(d.get("important")),
                          encrypted=self.encrypt and not self.mesh.plain_dm)
            status = "failed" if self.mesh.drop_delivery else "delivered"
            self.event(dict(type="delivery", id=mid, to=to, status="relayed"))
            self.event(dict(type="delivery", id=mid, to=to, status=status))

    def log_packet(self, direction, kind, mid, frm, to, reason=None):
        p = self.plog
        if direction == "R":
            p["rx"] += 1
        elif direction == "T":
            p["tx"] += 1
        else:
            p["drop"] += 1
        if not p["on"] and not self.mesh.log_off_ignored:
            return
        p["last"] += 1
        e = dict(seq=p["last"], ageMs=0, dir=direction, type=kind, typeCode=dict(DATA=1, ACK=4).get(kind, 0), id=mid,
                 part=0, hops=1 if direction == "R" else 0, maxHops=7, len=40, prio=128, to=to)
        e["from"] = frm
        if direction == "R":
            e.update(rssi=-80, snr=7.5)
        if reason:
            e["reason"] = reason
        p["ring"] = (p["ring"] + [e])[-48:]

    def packet_log_command(self, d):
        p = self.plog
        if isinstance(d.get("on"), bool):
            p["on"] = d["on"]
        if d.get("clear") and not self.mesh.log_not_cleared:
            p["ring"] = []
        limit = max(1, min(20, int(d.get("limit", 10))))
        ring = p["ring"]
        oldest = ring[0]["seq"] if ring else p["last"] + 1
        out = dict(lastSeq=p["last"], oldestSeq=oldest, on=p["on"], capacity=48, received=p["rx"], sent=p["tx"],
                   dropped=p["drop"], drops={"duplicate": 0, "own echo": 0, "invalid": 0, "blocked": 0,
                                             "filtered": 0, "queue full": 0, "send failed": 0})
        if "since" in d:
            since = max(0, int(d["since"]))
            entries = [e for e in ring if e["seq"] > since][:limit]
            out["lost"] = 0 if since >= p["last"] else max(0, oldest - since - 1)
            out["more"] = bool(entries) and entries[-1]["seq"] < p["last"]
        else:
            entries = ring[-limit:]
        out["entries"] = [dict(e) for e in entries]
        return self.answer(True, out)

    def receive(self, sender, text, channel, important=False, encrypted=False, emergency=False):
        if self.mesh.corrupt:
            text = text[:-1] + "?"
        if channel == "svet" and self.archive["enabled"]:
            self.archive["messages"].append(dict(id=self.archive["next"], author=sender, text=text, age=0))
            self.archive["next"] += 1
        if channel == "direct" and self.board_command(sender, text):
            return
        if sender in self.blocked and not self.mesh.block_ignored:
            return
        ev = {"type": "message", "id": self.new_id(), "from": sender, "message": text, "channel": channel,
              "hops": 1, "rssi": -80, "snr": 7.5, "timestamp": 1}
        if emergency:
            ev["emergency"] = True
        elif important and not self.mesh.lose_importance:
            ev["important"] = True
        if encrypted:
            ev["encrypted"] = True
        self.event(ev)

    def board_command(self, sender, text):
        word, _, rest = text.partition(" ")
        reply = None
        if self.board["enabled"]:
            b = self.board
            if word == "post":
                topic = rest.split(" ", 1)[0] if rest.startswith("#") else ""
                body = rest.split(" ", 1)[1] if topic else rest
                b["posts"].append(dict(id=b["next"], author=sender, topic=topic.lstrip("#"), text=body))
                reply = f"Posted #{b['next']}"
                b["next"] += 1
            elif word == "list":
                reply = " | ".join(f"#{p['id']} {p['author']}: {p['text'][:30]}" for p in reversed(b["posts"])) or "Empty"
            elif word == "read":
                p = next((p for p in b["posts"] if str(p["id"]) == rest.strip()), None)
                reply = f"#{p['id']} {p['author']}: {p['text']}" if p else "No such post"
        if reply is None and self.archive["enabled"] and word == "find":
            hits = [m for m in self.archive["messages"] if rest.lower() in m["text"].lower()]
            reply = " | ".join(f"#{m['id']} {m['author']}: {m['text']}" for m in hits) or "Nothing found"
        if reply is None:
            return False
        self.mesh.other(self).receive(self.address, reply, "direct", encrypted=True)
        return True


class FakeMesh:
    def __init__(self, firmware="0.16.0", speed=0.02, **faults):
        self.firmware = firmware
        self.speed = speed
        self.nodes = {}
        self.order = []
        # Faults the script must notice
        self.drop_delivery = faults.get("drop_delivery", False)
        self.lose_traces = faults.get("lose_traces", False)
        self.plain_dm = faults.get("plain_dm", False)
        self.corrupt = faults.get("corrupt", False)
        self.block_ignored = faults.get("block_ignored", False)
        self.admin_ignores_list = faults.get("admin_ignores_list", False)
        self.lose_importance = faults.get("lose_importance", False)
        self.silent_api = faults.get("silent_api", False)
        self.protocol_b = faults.get("protocol_b")
        self.no_mesh_time = faults.get("no_mesh_time", False)
        self.quick_not_saved = faults.get("quick_not_saved", False)
        self.quick_no_event = faults.get("quick_no_event", False)
        self.quick_lost = faults.get("quick_lost", False)
        self.quick_not_kept = faults.get("quick_not_kept", False)
        self.wp_lost = faults.get("wp_lost", False)
        self.wp_not_kept = faults.get("wp_not_kept", False)
        self.wp_no_delete = faults.get("wp_no_delete", False)
        self.nb_silent = faults.get("nb_silent", False)
        self.nb_no_guard = faults.get("nb_no_guard", False)
        self.log_missing_rx = faults.get("log_missing_rx", False)
        self.log_not_cleared = faults.get("log_not_cleared", False)
        self.log_off_ignored = faults.get("log_off_ignored", False)

    def port(self, name, sub):
        n = FakeNode(self, name, sub)
        self.nodes[n.address] = n
        self.order.append(n)
        # Nodes announce on start: the others hear them
        for other in self.order:
            if other is not n:
                other.heard.add(n.address)
                n.heard.add(other.address)
        return n.port

    def other(self, node):
        return next(n for n in self.order if n is not node)

    def protocol_for(self, node):
        if self.protocol_b is not None and node is self.order[-1]:
            return self.protocol_b
        return 4

    def code_for(self, a, b):
        return "-".join(sorted([a, b])).upper()[:12]

    def announce(self, node):
        for other in self.order:
            if other is node:
                continue
            other.heard.add(node.address)
            if node.time and not self.no_mesh_time and node.stratum() + 1 < other.stratum():
                other.time = dict(unix=node.now(), at=time.time(), source="mesh", stratum=node.stratum() + 1)
