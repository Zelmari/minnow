#!/usr/bin/env python3
"""Uses Minnow like a person would, in a real Seaside session with two monitors.

`run` starts it in a virtual machine. It clicks, types, unplugs monitors and asks
Seaside what happened, and leaves pictures to look at in ~/minnow-test/pictures.
"""

import json
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import time
import zlib

HERE = Path(__file__).resolve().parent
PICTURES = HERE / "pictures"
SEASIDE_CONFIG = Path.home() / ".config/seaside/config.toml"
FIRST, SECOND = "Virtual-1", "Virtual-2"
SCALE = 1.5  # of the second monitor
A, B, C, ENTER, ESCAPE, TAB = 30, 48, 46, 28, 1, 15
QUOKKA = 16, 22, 24, 37, 37, 30
APP = Path.home() / ".local/share/applications/minnow-test.desktop"

results = []
children = []


def run(*command, check=True):
    done = subprocess.run([str(part) for part in command], capture_output=True, text=True,
                          timeout=15)
    if check and done.returncode:
        raise AssertionError(f"{' '.join(map(str, command))}: {done.stderr or done.stdout}")
    return done.stdout


def seaside(*command):
    reply = json.loads(run("seasidectl", *command).splitlines()[-1])
    assert reply["ok"], reply
    return reply.get("result", {})


def start(*command, **options):
    process = subprocess.Popen(command, stderr=subprocess.DEVNULL,
                               **{"stdout": subprocess.DEVNULL, **options})
    children.append(process)
    return process


def wait(what, condition, seconds=5):
    end = time.monotonic() + seconds
    while True:
        value = condition()
        if value:
            return value
        assert time.monotonic() < end, f"waited {seconds} s for {what}"
        time.sleep(0.05)


def check(function):
    """Runs a check at once. Later ones still run if it fails."""
    name = function.__name__.replace("_", " ")
    began = time.monotonic()
    try:
        note = function() or ""
        results.append(True)
        print(f"PASS {name} ({time.monotonic() - began:.1f} s) {note}", flush=True)
    except Exception as error:  # a check may fail in any way
        results.append(False)
        print(f"FAIL {name}: {type(error).__name__}: {error}", flush=True)
        for monitor in (FIRST, SECOND):
            run("grim", "-o", monitor, PICTURES / f"failed-{len(results)}-{monitor}.png",
                check=False)
        uinput("key", ESCAPE)


# ---------------------------------------------------------------------- Seaside

def monitors():
    return {output["connector"]: output for output in seaside("outputs")["outputs"]
            if output["enabled"]}


def windows():
    return {window["title"]: window for window in seaside("windows")["windows"]
            if window["mapped"]}


def focused():
    focus = seaside("focus").get("window_id")
    return next((title for title, window in windows().items() if window["id"] == focus), None)


def foot(title, workspace, script="sleep 900"):
    seaside("workspace", workspace)
    start("foot", "-T", title, "sh", "-c", script)
    wait(f"the window {title}", lambda: focused() == title)


def configure(**values):
    """Changes the test's own part of Seaside's config, which it reads again at once."""
    new = SEASIDE_CONFIG.with_suffix(".new")
    new.write_text(f"""
[wallpaper]
path = "{HERE}/stripes.png"
[render.blur]
enabled = {str(values.get("blur", True)).lower()}
[[monitors.output]]
match = "connector:{SECOND}"
scale = {SCALE}
""")
    new.rename(SEASIDE_CONFIG)
    time.sleep(0.5)
    problem = seaside("status").get("last_error")
    assert not problem, problem


def stripes(path):
    """A wallpaper with sharp edges, on which blur is easy to see."""
    width, height = 960, 540
    row = b"\0" + b"".join(b"\xf0\xc0\x40" if x // 6 % 2 else b"\x20\x60\xa0"
                           for x in range(width))

    def chunk(kind, data):
        return (struct.pack(">I", len(data)) + kind + data +
                struct.pack(">I", zlib.crc32(kind + data)))
    path.write_bytes(b"\x89PNG\r\n\x1a\n" +
                     chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)) +
                     chunk(b"IDAT", zlib.compress(row * height)) + chunk(b"IEND", b""))


# --------------------------------------------------------------------- Pictures

class Picture:
    def __init__(self, monitor):
        data = subprocess.run(["grim", "-t", "ppm", "-o", monitor, "-"], capture_output=True,
                              check=True, timeout=10).stdout
        header = re.match(rb"P6\s(\d+)\s(\d+)\s255\s", data)
        self.width, self.height = int(header[1]), int(header[2])
        self.data = data[header.end():]

    def row(self, y, left=0, right=None):
        right = self.width if right is None else right
        return self.data[(y * self.width + left) * 3:(y * self.width + right) * 3]

    def find(self, color):
        """The box around everything with exactly this color: left, top, right, bottom."""
        run_of = bytes.fromhex(color[1:]) * 12
        found = None
        for y in range(self.height):
            row = self.row(y)
            at = row.find(run_of)
            if at < 0:
                continue
            left, right = at // 3, (row.rfind(run_of) + len(run_of)) // 3
            found = ((min(found[0], left), found[1], max(found[2], right), y + 1) if found
                     else (left, y, right, y + 1))
        return found


def save(name, *names):
    for monitor in names or (FIRST, SECOND):
        run("grim", "-o", monitor, PICTURES / f"{name}-{monitor}.png")


# ----------------------------------------------------------------------- Minnow

def tree(window=None):
    text = run("minnowctl", "tree", *([window] if window else []), check=False)
    if not text:
        return []
    reply = json.loads(text)
    return reply["windows"] if isinstance(reply, dict) else reply


def elements(node, name):
    if node.get("id") == name:
        yield node
    for child in node.get("children", []):
        yield from elements(child, name)


def texts(node):
    return [node["text"]] if node.get("text") else [
        text for child in node.get("children", []) for text in texts(child)]


def on_bar(monitor, name):
    bar = next(window for window in tree("bar") if window["monitor"] == monitor)
    return list(elements(bar["elements"], name))


def button(monitor, name, text):
    return next((node for node in on_bar(monitor, name) if text in texts(node)), None)


def is_open(window):
    return bool(tree(window))


# ------------------------------------------------------------- Mouse and keyboard

pointer = None


def uinput(*action):
    pointer.stdin.write(" ".join(map(str, action)) + "\n")
    pointer.stdin.flush()
    assert pointer.stdout.readline() == "done\n"


def point(monitor, x, y):
    position = monitors()[monitor]["position"]
    uinput("to", round(position["x"] + x), round(position["y"] + y))
    time.sleep(0.1)


def click(monitor, x, y, which="left"):
    point(monitor, x, y)
    uinput("click", which)


def click_bar(monitor, node, which="left"):
    click(monitor, node["x"] + node["width"] / 2, node["y"] + node["height"] / 2, which)


def click_inside(monitor, window, color, node):
    """A popup can be anywhere, so its color in the picture tells where it is."""
    root = tree(window)[0]["elements"]
    scale = monitors()[monitor]["scale"]
    left, top, *_ = wait(f"the color of {window}", lambda: Picture(monitor).find(color))
    click(monitor, left / scale + node["x"] - root["x"] + node["width"] / 2,
          top / scale + node["y"] - root["y"] + node["height"] / 2)


# ----------------------------------------------------------------------- Checks

def bars_fit_both_monitors():
    def shown():
        bars = {window["monitor"]: window for window in tree("bar")}
        return bars if len(bars) == 2 and bars[SECOND]["scale"] == SCALE else None
    bars = wait("a bar on both monitors", shown, 10)
    for name, monitor in monitors().items():
        wide = round(monitor["mode"]["width"] / monitor["scale"])
        assert (bars[name]["width"], bars[name]["height"]) == (wide, 36), bars[name]
    foot("one", 1, f"while read -r title <{HERE}/title; do "
                   "printf '\\033]0;%s\\007' \"$title\"; done")
    foot("two", 1)
    second = next(space["id"] for space in seaside("workspaces")["workspaces"]
                  if space["output_id"] == monitors()[SECOND]["id"])
    foot("three", second)
    wait("three windows in the taskbar", lambda: len(on_bar(SECOND, "window")) == 3)
    time.sleep(0.5)
    save("1-bars")


def workspace_buttons_switch():
    for monitor in (FIRST, SECOND):
        numbers = [texts(node)[0] for node in on_bar(monitor, "workspace")]
        assert numbers, "no workspaces"
        before = monitors()[monitor]["workspace_id"]
        for number in [*(other for other in numbers if int(other) != before)][:2] + [str(before)]:
            click_bar(monitor, button(monitor, "workspace", number))
            wait(f"workspace {number} on {monitor}",
                 lambda n=number: monitors()[monitor]["workspace_id"] == int(n))
    return f"{len(numbers)} buttons on {SECOND}"


def taskbar_follows_titles_and_focuses():
    (HERE / "title").write_text("Résumé 日本語 🎉\n")
    wait("the new title", lambda: button(SECOND, "window", "Résumé 日本語 🎉"))
    save("2-title")
    (HERE / "title").write_text("one\n")
    for monitor, title in ((FIRST, "one"), (SECOND, "two"), (SECOND, "three"), (FIRST, "two")):
        wait(f"the button of {title}", lambda t=title: button(monitor, "window", t))
        click_bar(monitor, button(monitor, "window", title))
        wait(f"the focus on {title}", lambda t=title: focused() == t)


def tray_menu_on_the_scaled_monitor():
    global tray_output
    tray_output = HERE / "tray.txt"
    start(str(HERE / "tray-app"), stdout=tray_output.open("w"))
    icon = wait("the tray icon", lambda: on_bar(SECOND, "tray"))[0]
    wait("the window of the tray app", lambda: "Tray app" in windows())
    click_bar(SECOND, icon, "right")
    entries = wait("the menu", lambda: is_open("menu") and
                   list(elements(tree("menu")[0]["elements"], "entry")))
    assert [texts(entry) for entry in entries] == [["Open the window"], ["Say hello"]], entries
    time.sleep(0.3)
    save("3-menu", SECOND)
    click_inside(SECOND, "menu", "#28283a", entries[1])
    wait("the click", lambda: "clicked 3" in tray_output.read_text())
    wait("the end of the menu", lambda: not is_open("menu"))
    # A click elsewhere closes it too.
    click_bar(SECOND, on_bar(SECOND, "tray")[0], "right")
    wait("the menu again", lambda: is_open("menu"))
    time.sleep(0.3)
    click(SECOND, 300, 500)
    wait("the end of the menu after a click elsewhere", lambda: not is_open("menu"))


def wrong_token_changes_nothing():
    click_bar(FIRST, button(FIRST, "window", "one"))
    wait("the focus on one", lambda: focused() == "one")
    click_bar(FIRST, on_bar(FIRST, "tray")[0], "middle")
    # It says so after Seaside has answered.
    wait("the click", lambda: "used a wrong token" in tray_output.read_text())
    assert focused() == "one", f"the focus is on {focused()}"
    assert not windows()["Tray app"]["attention"], "the window wants attention"


def tray_click_brings_the_window_forward():
    click_bar(FIRST, button(FIRST, "window", "one"))
    wait("the focus on one", lambda: focused() == "one")
    click_bar(FIRST, on_bar(FIRST, "tray")[0])
    wait("the click", lambda: "activate" in tray_output.read_text())
    lines = tray_output.read_text().split("\n")
    assert "token" in lines, f"the program got no token: {lines}"
    wait("Seaside to react", lambda: focused() == "Tray app" or windows()["Tray app"]["attention"])
    return "focused" if focused() == "Tray app" else "only marked as wanting attention"


def clipboard_panel_slides_in_and_copies():
    for text in ("first text", "second text"):
        subprocess.run(["wl-copy", text], check=True, timeout=5, stdout=subprocess.DEVNULL,
                       stderr=subprocess.DEVNULL)
        time.sleep(0.2)
    click_bar(FIRST, on_bar(FIRST, "history-button")[0])
    places = []
    end = time.monotonic() + 1.2
    while time.monotonic() < end:
        place = Picture(FIRST).find("#2a2a3c")
        places.append(place[0] if place else None)
    save("4-clipboard", FIRST)
    entries = list(elements(tree("history")[0]["elements"], "copied"))
    entry = next(entry for entry in entries if "first text" in texts(entry))
    click_inside(FIRST, "history", "#2a2a3c", entry)
    wait("the copied text", lambda: run("wl-paste", "-n", check=False) == "first text")
    run("minnowctl", "call", "history")
    wait("the end of the panel", lambda: not is_open("history"))
    return f"left edge while it opened: {places}"


def volume_follows_and_changes():
    run("pw-cli", "create-node", "adapter", "{ factory.name = support.null-audio-sink "
        "node.name = minnow-test node.description = Test media.class = Audio/Sink "
        "object.linger = true priority.session = 5000 audio.position = [ FL FR ] }")
    volume = lambda: run("wpctl", "get-volume", "@DEFAULT_AUDIO_SINK@", check=False).strip()
    shown = lambda: {texts(on_bar(monitor, "volume")[0])[0] for monitor in (FIRST, SECOND)}
    wait("the sound output",
         lambda: "node.name = \"minnow-test\"" in run("wpctl", "inspect", "@DEFAULT_AUDIO_SINK@",
                                                      check=False))
    run("wpctl", "set-volume", "@DEFAULT_AUDIO_SINK@", "0.4")
    wait("the volume in both bars", lambda: shown() == {"40%"})
    node = on_bar(SECOND, "volume")[0]
    click_bar(SECOND, node)
    wait("silence", lambda: volume() == "Volume: 0.40 [MUTED]")
    wait("silence in the bars", lambda: shown() == {"Muted"})
    click_bar(SECOND, on_bar(SECOND, "volume")[0])
    wait("sound", lambda: volume() == "Volume: 0.40")
    uinput("wheel", 2)
    wait("more volume", lambda: volume() == "Volume: 0.50")
    wait("more volume in the bars", lambda: shown() == {"50%"})


def launcher_starts_an_app():
    script = HERE / "quokka"
    script.write_text(f"#!/bin/sh\nprintf %s \"$XDG_ACTIVATION_TOKEN\" >{HERE}/token\n"
                      "exec foot -T launched\n")
    script.chmod(0o755)
    APP.parent.mkdir(parents=True, exist_ok=True)
    APP.write_text(f"[Desktop Entry]\nType=Application\nName=Quokka viewer\n"
                   f"Icon=utilities-terminal\nExec={script}\n")
    click_bar(FIRST, on_bar(FIRST, "launcher-button")[0])
    wait("the launcher", lambda: is_open("launcher"))
    time.sleep(0.4)
    uinput("key", *QUOKKA)
    wait("only this app", lambda: [texts(app) for app in elements(
        tree("launcher")[0]["elements"], "app")] == [["Quokka viewer"]])
    time.sleep(0.3)
    save("5-launcher", FIRST)
    uinput("key", ENTER)
    wait("its window", lambda: focused() == "launched")
    wait("the end of the launcher", lambda: not is_open("launcher"))
    assert (HERE / "token").read_text(), "the program got no token"


def popup_takes_the_keyboard():
    seaside("workspace", 1)
    typed = HERE / "typed.txt"
    foot("typing", 1, f"cat >{typed}")
    search = on_bar(FIRST, "search-button")[0]
    click_bar(FIRST, search)
    wait("the popup", lambda: is_open("search"))
    time.sleep(0.4)
    uinput("key", A, B, C)
    wait("the typed text", lambda: run("minnowctl", "call", "typed").strip() == "abc|")
    save("5-search", FIRST)
    uinput("key", ENTER)
    wait("Enter", lambda: run("minnowctl", "call", "typed").strip() == "abc|abc")
    uinput("key", ESCAPE)
    wait("the end of the popup", lambda: not is_open("search"))
    wait("the focus back on the window", lambda: focused() == "typing")
    uinput("key", C, B, A, ENTER)
    wait("the keys in the window", lambda: typed.read_text() == "cba\n")
    click_bar(FIRST, search)
    wait("the popup again", lambda: is_open("search"))
    time.sleep(0.4)
    click(FIRST, 700, 800)
    wait("the end of the popup after a click elsewhere", lambda: not is_open("search"))


def switcher_shows_pictures_and_goes_back():
    """The picture of a window on another workspace is the only magenta on the screen."""
    foot("switch-far", 2, "printf '\\033[48;2;255;0;255m\\033[2J'; sleep 900")
    foot("switch-near", 1)
    run("minnowctl", "call", "switcher")
    wait("the switcher", lambda: is_open("switcher"))
    wait("the picture of the far window", lambda: Picture(FIRST).find("#ff00ff"), 10)
    save("6-switcher", FIRST)
    uinput("key", TAB, ENTER)
    wait("the focus on the far window", lambda: focused() == "switch-far")
    wait("the end of the switcher", lambda: not is_open("switcher"))
    seaside("workspace", 1)


def tooltip_appears():
    clock = on_bar(SECOND, "clock")[0]
    below = lambda: Picture(SECOND).row(round((36 + 20) * SCALE), 1200)
    point(SECOND, 600, 400)
    before = below()
    point(SECOND, clock["x"] + clock["width"] / 2, clock["y"] + clock["height"] / 2)
    wait("the tooltip", lambda: below() != before)
    time.sleep(0.3)
    save("6-tooltip", SECOND)
    point(SECOND, 600, 400)
    wait("the end of the tooltip", lambda: below() == before)


def fullscreen_windows_cover_everything():
    seaside("workspace", 1)
    bar = lambda: Picture(FIRST).row(18)
    before = bar()
    seaside("window", "toggle-fullscreen")
    wait("the window over the bar", lambda: len(set(zip(*[iter(bar())] * 3))) == 1)
    run("minnowctl", "call", "history")
    time.sleep(0.8)
    assert Picture(FIRST).find("#2a2a3c") is None, "the panel is above the fullscreen window"
    save("7-fullscreen", FIRST)
    seaside("window", "toggle-fullscreen")
    wait("the panel after it", lambda: Picture(FIRST).find("#2a2a3c"))
    run("minnowctl", "call", "history")
    wait("the bar again", lambda: bar() == before)


def blur_follows_the_setting():
    # Between the taskbar and the buttons on the right there is only the bar.
    def edges():
        row = Picture(FIRST).row(18, 1200, 1500)
        return max(abs(row[at] - row[at + 3]) for at in range(0, len(row) - 3, 3))
    blurred = wait("a blurred bar", lambda: (edges() + 1) * (edges() < 12)) - 1
    configure(blur=False)
    sharp = wait("a sharp bar", lambda: edges() * (edges() > 40))
    save("8-no-blur", FIRST)
    configure()
    wait("a blurred bar again", lambda: edges() < 12)
    save("8-blur", FIRST)
    return f"largest step between two pixels: {blurred} with blur, {sharp} without"


def bars_follow_monitors():
    pid = minnow_pid()
    for _ in range(3):
        host("monitor", 2, "off")
        wait("one bar", lambda: [bar["monitor"] for bar in tree("bar")] == [FIRST], 10)
        host("monitor", 2, "on")
        wait("two bars", lambda: len(tree("bar")) == 2, 10)
    bars = {bar["monitor"]: bar for bar in tree("bar")}
    assert (bars[SECOND]["width"], bars[SECOND]["scale"]) == (1280, SCALE), bars[SECOND]
    click_bar(SECOND, button(SECOND, "window", "one"))
    wait("the focus on one", lambda: focused() == "one")
    assert minnow_pid() == pid, "Minnow restarted"
    time.sleep(0.5)
    save("9-monitors")


def nothing_wakes_up_while_idle():
    point(FIRST, 900, 900)
    # Until services which nothing reads have stopped, and until Seaside has forgotten
    # the activation token of the last click. Each one wakes it once, after 30 s.
    time.sleep(32)
    if (second := time.time() % 60) > 48:
        time.sleep(61 - second)  # the clock changes in between
    numbers = {}
    measured = {name: subprocess.Popen(
        [sys.executable, HERE / "measure", "--settle", "0", "--seconds", "10", "--pid", str(pid)],
        stdout=subprocess.PIPE, text=True) for name, pid in
        (("minnow", minnow_pid()), ("seaside", int(run("pgrep", "-xo", "seaside"))))}
    for name, process in measured.items():
        numbers[name] = json.loads(process.communicate(timeout=20)[0])
    print(json.dumps(numbers), flush=True)
    for name, number in numbers.items():
        assert number["wakeups_per_minute"] == 0, f"{name} woke up"
    return f"{numbers['minnow']['private_kib']} KiB"


def programs(pattern):
    return set(run("pgrep", "-xf", pattern, check=False).split())


def only_launched_programs_outlive_minnow():
    own, launched = "sleep 700[12]", "sleep 7003|foot -T kept sleep 7004|sleep 7004"
    scopes = "app-minnow-sh-*.scope"

    def begin():
        run("minnowctl", "call", "programs")
        wait("programs of the config", lambda: len(programs(own)) == 2)

    wait("Minnow", lambda: is_open("bar"))
    begin()
    wait("launched programs", lambda: len(programs(launched)) == 3 and "kept" in windows())
    kept = programs(launched)
    unit = wait("their scope", lambda: run("systemctl", "--user", "list-units", "--plain",
                                           "--no-legend", scopes)).split()[0]
    group = run("systemctl", "--user", "show", "-P", "ControlGroup", unit).strip()
    members = Path("/sys/fs/cgroup" + group, "cgroup.procs")
    wait(f"all of {kept} in the scope", lambda: set(members.read_text().split()) == kept)

    def ends(how, *command):
        before = minnow_pid()
        run(*command)
        wait(f"the end of the programs after a {how}", lambda: not programs(own))
        assert programs(launched) == kept, f"a {how} ended launched programs"
        return before

    crashed = ends("crash", "kill", "-SEGV", str(minnow_pid()))
    wait("a new Minnow", lambda: minnow_pid() not in (0, crashed) and is_open("bar"))
    begin()
    wait("more launched programs", lambda: len(programs(launched)) == 6)
    kept = programs(launched)
    ends("restart", "systemctl", "--user", "restart", "minnow")
    wait("Minnow again", lambda: minnow_pid() != 0 and is_open("bar"))
    begin()
    wait("even more launched programs", lambda: len(programs(launched)) == 9)
    kept = programs(launched)
    ends("stop", "systemctl", "--user", "stop", "minnow")
    run("kill", *kept)
    wait("the end of the scopes", lambda: not run(
        "systemctl", "--user", "list-units", "--all", "--plain", "--no-legend", scopes))
    run("systemctl", "--user", "start", "minnow")
    wait("Minnow for the last check", lambda: minnow_pid() != 0 and is_open("bar"))
    run("minnowctl", "call", "leave", check=False)
    wait("the end of Minnow", lambda: minnow_pid() == 0)
    time.sleep(0.5)
    assert len(programs(launched)) == 1, "it ended with Minnow, which had just launched it"
    run("kill", *programs(launched))
    run("systemctl", "--user", "start", "minnow")
    wait("Minnow for the next check", lambda: minnow_pid() != 0 and is_open("bar"))


def scopes(pattern):
    """The scopes of the user that are there, each with its processes."""
    names = [line.split()[0] for line in run("systemctl", "--user", "list-units", "--plain",
                                             "--no-legend", pattern).splitlines()]
    return {name: processes_of(name) for name in names}


def processes_of(unit):
    group = run("systemctl", "--user", "show", "-P", "ControlGroup", unit).strip()
    try:
        return set(Path("/sys/fs/cgroup" + group, "cgroup.procs").read_text().split())
    except FileNotFoundError:
        return set()


def seconds_to(verb):
    began = time.monotonic()
    run("systemctl", "--user", verb, "minnow")
    return time.monotonic() - began


def late_writes_outlive_minnow():
    folder, place = HERE / "real", HERE / "drive"
    folder.mkdir(exist_ok=True)
    place.mkdir(exist_ok=True)
    note = folder / "note"
    quick = seconds_to("restart")
    assert quick < 1, f"a restart took {quick:.1f} s without a reason"
    drive = subprocess.Popen(["sudo", "-n", HERE / "dead-drive", folder, place], text=True,
                             stdin=subprocess.PIPE, stdout=subprocess.PIPE)

    def tell(line):
        drive.stdin.write(line + "\n")
        drive.stdin.flush()

    def writers():
        return scopes("minnow-drive-*.scope")

    def launched_scopes():  # not those of apps that earlier checks have launched
        return scopes("app-minnow-sleep-*.scope")

    def restart():
        took = seconds_to("restart")
        # Systemd would wait for 12 s before it kills what is left.
        assert took < 5, f"the restart took {took:.1f} s"
        return took

    def crash():
        before = minnow_pid()
        run("systemctl", "--user", "reset-failed", "minnow")  # it counts all starts
        run("kill", "-SEGV", before)
        wait("a new Minnow", lambda: minnow_pid() not in (0, before))

    def ends_while_writing(text, end, left_before):
        """Saves a text, ends Minnow before the drive answers, and looks for the text."""
        tell("hang")
        wait("Minnow", lambda: is_open("bar"))
        run("minnowctl", "call", "save", text)
        # After a second, the writer leaves the service. If Minnow ends sooner, it does then.
        early = wait("the scope of the writer", writers) if left_before else None
        took = end()
        late = writers()
        assert len(late) == 1 and all(len(all_of) == 1 for all_of in late.values()), \
            f"writers: {late}"
        assert early in (None, late), f"writers: {early}, then {late}"
        launched = programs("sleep 7005")
        assert len(launched) == 1, f"launched programs: {launched}"
        assert list(launched_scopes().values()) == [launched]
        wait("only Minnow in the service",
             lambda: processes_of("minnow.service") == {str(minnow_pid())})
        assert not note.exists() or note.read_text() != text, "the drive did not hang"
        tell("answer")
        wait("the text", lambda: note.exists() and note.read_text() == text)
        wait("the end of the writer", lambda: not writers())
        run("kill", *launched)
        wait("the end of the program", lambda: not launched_scopes())
        return took

    try:
        assert drive.stdout.readline() == "ready\n"
        first = ends_while_writing("first", restart, left_before=False)
        second = ends_while_writing("second", restart, left_before=True)
        ends_while_writing("third", crash, left_before=True)
    finally:
        drive.stdin.close()
        drive.wait(timeout=10)
        run("pkill", "-xf", "sleep 7005", check=False)
    wait("Minnow", lambda: is_open("bar"))
    stop = seconds_to("stop")
    assert stop < 1, f"the end took {stop:.1f} s"
    left = writers() | launched_scopes()
    assert not left, f"scopes that were left: {left}"
    run("systemctl", "--user", "start", "minnow")
    wait("Minnow for the next check", lambda: minnow_pid() != 0 and is_open("bar"))
    return f"restart {first:.2f} s and {second:.2f} s, without a drive {quick:.2f} s, " \
           f"stop {stop:.2f} s"


def minnow_ends_cleanly():
    before = set(windows())
    run("systemctl", "--user", "stop", "minnow")
    result = run("systemctl", "--user", "show", "minnow", "-p", "Result", "-p", "NRestarts")
    assert result.split() == ["Result=success", "NRestarts=0"] or \
        sorted(result.split()) == ["NRestarts=0", "Result=success"], result
    assert set(windows()) == before, f"windows closed too: {before - set(windows())}"


def minnow_pid():
    return int(run("systemctl", "--user", "show", "minnow", "-p", "MainPID", "--value"))


def host(*words):
    """Asks `run`, outside of the virtual machine, to do something."""
    print("HOST", *words, flush=True)
    assert sys.stdin.readline().strip() == "ok"


# In this order. The first one opens the windows for the others.
CHECKS = (
    bars_fit_both_monitors, workspace_buttons_switch, taskbar_follows_titles_and_focuses,
    tray_menu_on_the_scaled_monitor, wrong_token_changes_nothing,
    tray_click_brings_the_window_forward, clipboard_panel_slides_in_and_copies,
    volume_follows_and_changes, launcher_starts_an_app, popup_takes_the_keyboard,
    switcher_shows_pictures_and_goes_back, tooltip_appears,
    fullscreen_windows_cover_everything, blur_follows_the_setting, bars_follow_monitors,
    nothing_wakes_up_while_idle, only_launched_programs_outlive_minnow,
    late_writes_outlive_minnow, minnow_ends_cleanly,
)


def main():
    global pointer
    PICTURES.mkdir(exist_ok=True)
    os.mkfifo(HERE / "title")
    stripes(HERE / "stripes.png")
    configure()
    pointer = subprocess.Popen(["sudo", "-n", sys.executable, HERE / "uinput.py"], text=True,
                               stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    try:
        assert pointer.stdout.readline() == "ready\n"
        run("systemctl", "--user", "start", "minnow")
        for function in CHECKS:
            if len(sys.argv) == 1 or function.__name__ in sys.argv[1:]:
                check(function)
    finally:
        pointer.stdin.close()
        for child in children:
            child.terminate()
        run("pkill", "-xf", "foot -T (launched|kept sleep 7004)", check=False)
        run("pw-cli", "destroy", "minnow-test", check=False)
        APP.unlink(missing_ok=True)
        print(run("journalctl", "--user", "-u", "minnow", "-b", "-o", "cat", "--since",
                  time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(began)), check=False),
              flush=True)
    print(f"{sum(results)} of {len(results)} checks passed", flush=True)
    return 0 if all(results) else 1


began = time.time()
sys.exit(main())
