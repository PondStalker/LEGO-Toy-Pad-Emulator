"""LEGO Toy Pad: the PC app for the legopad GoldHEN plugin (LEGO Dimensions on a PS4, no Toy Pad needed). By PondStalker.

Pick toys and put them on the left, middle or right part of the pad. How it talks to the PS4 (GoldHEN's FTP, only in your own network):
  app -> /data/legopad/pad.txt     "<1-7>=<pad>|<tag file>|<name>" per toy (pad 1 middle, 2 left, 3 right), then "end"
  app -> /data/legopad/tags/*.bin  the toys (made once, never written over: the game saves vehicle upgrades in them)
  plugin -> /data/legopad/state.txt  lights, what is on, connected or not
The window is ui/index.html in an Edge/Chrome app window, served by link.py on this PC only.
Needs only Python 3. Options: --no-window (server only), --port N
"""
import ftplib
import io
import os
import queue
import re
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import toys  # noqa: E402
import link  # noqa: E402
from link import Say  # noqa: E402

INI = os.path.join(link.MINE or HERE, "settings.ini")
UI = os.path.join(HERE, "ui")
DIR = "/data/legopad"
PLUGIN = (0, 12)                 # the plugin in this zip: an older one on the PS4 gets a message
RUNNING = "/mnt/sandbox"             # the PS4 keeps one folder per running app here
GAME = "CUSA01176_"
PORT = 47614
ROOM = {1: 1, 2: 3, 3: 3}            # like the real pad
PADS = {1: "middle", 2: "left", 3: "right"}


def lamp(text):
    """"mode,r,g,b,x,x,x" -> 7 numbers; anything odd = light off"""
    return [min(int(x), 255) for x in text.split(",")] if re.fullmatch(r"\d{1,3}(,\d{1,3}){6}", text, re.A) else [0] * 7


class Core:
    """Everything that touches the PS4 runs on one thread, in the order it was clicked."""

    def __init__(self, ini=INI):
        self.toys = toys.catalog()
        self.by_key = {e["key"]: e for e in self.toys}
        self.by_file = {e["file"]: e for e in self.toys}
        self.slots = {}                               # number on the pad 1-7 -> (pad, key)
        self.loaded = self.game = self.awake = False
        self.online = None                            # None = not tried yet
        self.plugin = ""
        self.told = ""                  # the old plugin version we already told about
        self.lights = [[0, 0, 0, 0, 0, 0, 0]] * 3
        self.seen, self.marks = {}, {}                # what the plugin says is on / number -> True (it is on), False (not accepted), None (wait)
        self.since, self.old = 0, None                # when something was last put on or off / state.txt left over from before this game start
        self.tags = set()
        self.msg = {"n": 0, "text": "", "kind": "ok"}
        self.cond = threading.Condition()
        self.rev = 0
        self.link = link.Link(ini, self.changed)      # the connect screen
        self.link.go = self.new_address
        self.renew = False                            # another address was typed in
        self.jobs = queue.Queue()
        self.f = None
        self.windows = lambda: 1
        self.raw = None
        self.looked = self.tried = self.looks = 0
        threading.Thread(target=self._worker, daemon=True).start()

    def changed(self):
        with self.cond:
            self.rev += 1
            self.cond.notify_all()

    def say(self, text, kind="ok"):
        self.msg = {"n": self.msg["n"] + 1, "text": text, "kind": kind}
        self.changed()

    # ---- PS4
    def connect(self):
        f = link.open_ftp(self.link.host, self.link.port, 5)
        try:
            if not link.is_ps4(f):
                raise Say("Something answered at %s but its not a PS4 with GoldHEN" % self.link.host)
        except Exception:
            f.close()
            raise
        self.f = f
        for d in (DIR, DIR + "/tags"):
            try:
                f.mkd(d)
            except ftplib.error_perm:
                pass
        self.tags = set()                             # files that were looked at and are whole
        if not self.loaded:
            self.slots = self.read_pad()
            self.loaded = True
        self.online = True
        self.looked = 0
        self.raw = None

    def new_address(self):
        self.renew = True
        self.jobs.put((None, ()))

    def drop(self):
        try:
            self.f.close()
        except (OSError, AttributeError):
            pass
        self.f = None
        self.looks = 0
        self.online = self.game = self.awake = False

    def names(self, path):
        return link.names(self.f, path)

    def read(self, path):
        return link.read(self.f, path)

    def read_or(self, path):
        try:
            return self.read(path)
        except ftplib.error_perm:
            return b""

    def read_pad(self):
        out = {}
        for line in self.read_or(DIR + "/pad.txt").decode("utf-8", "replace").splitlines():
            m = re.match(r"([1-7])=([1-3])\|([^|]+)\|", line)
            if m and m[3] in self.by_file:
                out[int(m[1])] = (int(m[2]), self.by_file[m[3]]["key"])
        return out

    def write_pad(self, slots):
        for _, key in slots.values():                 # a toy's file first (only when it isn't there yet)
            e = self.by_key[key]
            if e["file"] in self.tags:                 # (looked at already)
                continue
            path = DIR + "/tags/" + e["file"]
            data = toys.make(e["id"], toys.serial(key))
            there = self.read_or(path)
            if len(there) != 180:
                if there:                              # damaged? Keep it, never write over it
                    self.f.rename(path, path + ".old")
                self.f.storbinary("STOR " + path, io.BytesIO(data))
                if self.read(path) != data:
                    raise RuntimeError("the toy didnt get there right")
            self.tags.add(e["file"])
        text = "".join("%d=%d|%s|%s\n" % (n, pad, self.by_key[key]["file"], self.by_key[key]["name"][:40]) for n, (pad, key) in sorted(slots.items())) + "end\n"
        self.f.storbinary("STOR " + DIR + "/pad.txt", io.BytesIO(text.encode("utf-8")))

    def look(self):
        """Quiet look, 3 times a second: lights; every 3 s: is the game on."""
        now = time.time()
        was = self.game, self.awake, self.lights, self.plugin, self.marks
        ran = self.game
        if now - self.looked > 3:
            self.looked = now
            self.game = any(os.path.basename(n).startswith(GAME) for n in self.names(RUNNING))
        if self.game:
            raw = self.read_or(DIR + "/state.txt")
            if not ran and self.looks:                 # the game was just started: this is still from last time
                self.old = raw
            if raw != self.raw and raw != self.old and raw.endswith(b"end\n"):
                self.raw = raw
                v = dict(x.split("=", 1) for x in raw.decode("utf-8", "replace").splitlines() if "=" in x)
                self.plugin = v.get("ver", "")
                old = re.fullmatch(r"(\d+)\.(\d+)", self.plugin)
                if old and (int(old[1]), int(old[2])) < PLUGIN and self.told != self.plugin:
                    self.told = self.plugin
                    self.say('Plugin is outdated, check your zip and replace the old version', "warn")
                self.seen = {n: v["toy%d" % n].rpartition("|")[0] for n in range(1, 10) if "toy%d" % n in v}
                self.awake = v.get("awake", "0") != "0"
                self.lights = [lamp(v.get("light%d" % i, "")) for i in (1, 2, 3)]
        else:
            self.awake, self.raw, self.lights, self.seen = False, None, [[0] * 7] * 3, {}
            self.looks += 1
        self.mark()
        if was != (self.game, self.awake, self.lights, self.plugin, self.marks):
            self.changed()

    def mark(self):
        """Does the plugin have everything we put on? A change takes it a second or two."""
        self.marks = {}
        if not self.awake:
            return
        for n, (pad, key) in self.slots.items():
            self.marks[n] = True if self.seen.get(n) == "%d|%s" % (pad, self.by_key[key]["file"]) else None if time.time() - self.since < 4 else False

    def _worker(self):
        while True:
            try:
                fn, args = self.jobs.get(timeout=0.3)
            except queue.Empty:
                fn, args = None, ()
            if self.renew:                             # another address was typed in
                self.renew = False
                self.drop()
                self.loaded = False
                self.slots, self.tried = {}, 0
            if not self.link.on:
                if fn:
                    self.say("Connect to your PS4 first", "warn")
                continue
            if not fn and (not self.windows() or (not self.f and time.time() - self.tried < 5)):
                continue
            again = 2                                  # a connection that went stale gets one fresh try
            while again:
                again -= 1
                fresh = not self.f
                try:
                    if fresh:
                        self.tried = time.time()
                        self.connect()
                        self.link.up()
                        self.changed()
                    if fn:
                        fn(*args)
                    else:
                        self.look()
                    again = 0
                except Say as ex:
                    if self.f:
                        self.say(str(ex), "warn")
                    else:                              # it isn't a PS4
                        self.drop()
                        self.link.down(str(ex))
                    again = 0
                except (OSError, EOFError, ftplib.Error) as ex:
                    was = self.online
                    self.drop()
                    print("ftp:", repr(ex), flush=True)
                    if fresh or not again:
                        again = 0
                        self.link.down()
                        if fn:
                            self.say("Didnt work, the PS4 is off", "err")
                        elif was or self.rev < 2:
                            self.changed()
                except Exception as ex:
                    if self.link.busy:
                        self.drop()
                        self.link.down()
                    self.say("Didnt work: %s" % ex, "err")
                    print("error:", repr(ex), flush=True)
                    again = 0

    # ---- clicks in the window
    def do_put(self, key, pad):
        e = self.by_key.get(key)
        if not e or pad not in ROOM:
            raise Say("That toy isnt in the list")
        s = dict(self.slots)
        mine = next((n for n, v in s.items() if v[1] == key), None)
        if mine and s[mine][0] == pad:
            return
        there = [n for n, v in s.items() if v[0] == pad]
        if len(there) >= ROOM[pad]:
            if pad != 1:
                raise Say("No room, the %s side already has 3 toys" % PADS[pad])
            for n in there:                            # the middle holds one: the new toy takes its place
                del s[n]
        if not mine:
            free = sorted((n for n in range(1, 8) if n not in s), key=lambda n: (n in there, n))   # not the number that was just taken off
            if not free:
                raise Say("No room, the pad already has 7 toys")
            mine = free[0]
        s[mine] = (pad, key)
        self.change(s)

    def change(self, s):
        self.write_pad(s)
        self.slots, self.since = s, time.time()
        self.mark()
        self.changed()

    def do_off(self, key):
        s = {n: v for n, v in self.slots.items() if key and v[1] != key}
        if s != self.slots:
            self.change(s)

    def command(self, name, a):
        if self.link.command(name, a):
            return
        if name == "put":
            self.jobs.put((self.do_put, (str(a.get("key")), a.get("pad"))))
        elif name == "off":
            self.jobs.put((self.do_off, (str(a.get("key")),)))
        elif name == "alloff":
            self.jobs.put((self.do_off, (None,)))

    def state(self):
        return {"link": self.link.state(), "online": self.online, "game": self.game, "awake": self.awake, "lights": self.lights, "msg": self.msg,
                "slots": [{"n": n, "pad": p, "key": k, "ok": self.marks.get(n)} for n, (p, k) in sorted(self.slots.items())]}


# ---------------------------------------------------------------- start
def boot(core):
    return {"toys": [{k: e[k] for k in ("key", "name", "world", "kind", "does")} for e in core.toys]}


def main(argv):
    got = link.start(argv, Core, "legopad", UI, boot, PORT, "1240,820")
    if not got:
        return
    core, srv, window = got
    core.windows = lambda: srv.windows or time.time() - srv.last_seen < 5
    while not link.closed(srv, window):
        time.sleep(1)


if __name__ == "__main__":
    link.run(main, sys.argv[1:])
