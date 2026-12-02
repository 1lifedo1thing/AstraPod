#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Verify stock 2.0.5 idle/paused Play/Pause behaviour (rows 1-4) headlessly.

Usage: stock_play_idle_sim.py ROCKBOXUI ROCKBOX_ZIP OUTPUT_DIR
"""

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from zipfile import ZipFile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/tests"))
from ui_music_fixture import build_tagcache, create_fixture, install_sim_codecs  # noqa: E402
from ui_stock_walk_sim import CONFIG, Sim  # noqa: E402


ACTIVITIES = (
    "ACTIVITY_MAINMENU",
    "ACTIVITY_WPS",
    "ACTIVITY_DATABASEBROWSER",
    "ACTIVITY_PLAYLISTBROWSER",
    "ACTIVITY_PLAYLISTVIEWER",
)


class State:
    def __init__(self, binary, pid):
        expressions = {
            "status": "&'playback.c'::play_status",
            "track": "&'playlist.c'::current_playlist.index",
            "amount": "&'playlist.c'::current_playlist.amount",
            "shuffle": "&'playlist.c'::current_playlist.shuffle_mode",
            "activity": "&'activity.c'::current_activity[0]",
            "depth": "&'activity.c'::current_activity_top",
            "sel": "&'browser.c'::browser_lists.selected_item",
            "pv_sel": "&'viewer.c'::viewer.selected_track",
            "special": "&'browser.c'::tc.special_entry_count",
        }
        args = ["gdb", "-nx", "-batch", str(binary)]
        for expr in (*expressions.values(), *ACTIVITIES):
            args += ["-ex", f"p/x (unsigned long)({expr})"]
        out = subprocess.check_output(args, text=True)
        offsets = re.findall(r"^\$\d+ = (0x[0-9a-f]+)$", out, re.M)
        if len(offsets) != len(expressions) + len(ACTIVITIES):
            raise RuntimeError(out)
        self.activities = dict(
            zip(ACTIVITIES, (int(x, 16) for x in offsets[len(expressions):]))
        )
        maps = Path(f"/proc/{pid}/maps").read_text().splitlines()
        base = next(
            int(line.split("-", 1)[0], 16)
            for line in maps
            if line.endswith(str(binary)) and line.split()[2] == "00000000"
        )
        self.address = dict(
            zip(expressions, (base + int(x, 16) for x in offsets))
        )
        self.mem = os.open(f"/proc/{pid}/mem", os.O_RDONLY)

    def get(self, field, offset=0, size=4):
        raw = os.pread(self.mem, size, self.address[field] + offset)
        assert len(raw) == size, field
        return int.from_bytes(raw, sys.byteorder, signed=True)

    def activity(self):
        return self.get("activity", 4 * max(0, self.get("depth") - 1))

    def close(self):
        os.close(self.mem)


def wait_for(predicate, label, limit=6):
    until = time.monotonic() + limit
    while time.monotonic() < until:
        if predicate():
            return
        time.sleep(0.025)
    raise AssertionError(label)


def press(sim, key, hold=4):
    sim.key(key, hold=hold)
    sim.settle(quiet=0.18, limit=0.8)


def move(sim, amount):
    for _ in range(abs(amount)):
        press(sim, "down" if amount > 0 else "up")


def run_case(binary, root, output, name, fn):
    sim = Sim(binary, root, output, name, name)
    try:
        wait_for(lambda: bool(sim.seen), f"{name}: simulator did not draw", limit=12)
        time.sleep(1.5)
        sim.settle(quiet=0.35, limit=2.0)
        state = State(binary, sim.process.pid)
        try:
            fn(sim, state)
        finally:
            state.close()
    finally:
        sim.close()
        sim.process.wait()


def make_empty_fixture(root, resource_zip, config):
    root.mkdir(parents=True)
    rockbox = root / ".rockbox"
    with ZipFile(resource_zip) as resources:
        for name in resources.namelist():
            if name == ".rockbox/tagnavi.config" or name.startswith(
                (".rockbox/fonts/", ".rockbox/langs/", ".rockbox/codepages/",
                 ".rockbox/docs/", ".rockbox/games/")
            ):
                resources.extract(name, root)
        resources.extract(".rockbox/themes/stock-art.bin", root)
    (rockbox / "config.cfg").write_text(config, encoding="utf-8")


def add_short_track(fixture):
    short_dir = fixture / "Short"
    short_dir.mkdir(exist_ok=True)
    short_mp3 = short_dir / "short.mp3"
    subprocess.run([
        "ffmpeg", "-nostdin", "-hide_banner", "-loglevel", "error",
        "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=44100:duration=1.2",
        "-c:a", "libmp3lame", str(short_mp3),
    ], check=True)
    (fixture / "Playlists" / "00 Short.m3u8").write_text(
        "#EXTM3U\n/Short/short.mp3\n", encoding="utf-8"
    )


def test_empty_library(sim, st):
    menu = st.activities["ACTIVITY_MAINMENU"]
    assert st.activity() == menu and st.get("status") == 0
    press(sim, "play")
    time.sleep(0.4)
    assert st.activity() == menu, "empty library PLAY left Main Menu"
    assert st.get("status") == 0, "empty library PLAY started playback"
    print("PASS row 1: empty library Main Menu PLAY is no-op", flush=True)


def test_row1_and_row3(sim, st):
    menu = st.activities["ACTIVITY_MAINMENU"]
    wps = st.activities["ACTIVITY_WPS"]
    assert st.activity() == menu and st.get("status") == 0

    # Row 3 while stopped: Settings and Extras are no-ops.
    move(sim, 4)
    press(sim, "select")  # Extras
    press(sim, "play")
    time.sleep(0.35)
    assert st.activity() == menu and st.get("status") == 0, "Extras stopped PLAY acted"
    press(sim, "menu")

    move(sim, 1)
    press(sim, "select")  # Settings
    press(sim, "play")
    time.sleep(0.35)
    assert st.activity() == menu and st.get("status") == 0, "Settings stopped PLAY acted"
    press(sim, "menu")

    # Row 1: Main Menu stopped -> starts All Songs (18 music tracks, not book/podcast) + WPS.
    move(sim, -5)
    press(sim, "play")
    wait_for(lambda: st.activity() == wps and st.get("status") == 1,
             "Main Menu stopped PLAY did not start Now Playing")
    assert st.get("amount") == 18, ("expected 18 All Songs", st.get("amount"))
    assert st.get("track") == 0, ("expected track 0", st.get("track"))
    assert st.get("shuffle") == 0, ("expected unshuffled", st.get("shuffle"))
    print("PASS row 1: Main Menu stopped PLAY starts All Songs + WPS", flush=True)

    # Row 3 while playing/paused on Main, Settings, Extras: toggle in place.
    press(sim, "menu")
    wait_for(lambda: st.activity() == menu, "MENU did not return to Main Menu")
    press(sim, "play")
    wait_for(lambda: st.get("status") == 3, "Main Menu PLAY did not pause")
    assert st.activity() == menu
    press(sim, "play")
    wait_for(lambda: st.get("status") == 1, "Main Menu PLAY did not resume")
    assert st.activity() == menu

    move(sim, 5)
    press(sim, "select")  # Settings
    press(sim, "play")
    wait_for(lambda: st.get("status") == 3, "Settings PLAY did not pause")
    assert st.activity() == menu
    press(sim, "play")
    wait_for(lambda: st.get("status") == 1, "Settings PLAY did not resume")
    assert st.activity() == menu
    press(sim, "menu")

    move(sim, -1)
    press(sim, "select")  # Extras
    press(sim, "play")
    wait_for(lambda: st.get("status") == 3, "Extras PLAY did not pause")
    assert st.activity() == menu
    press(sim, "play")
    wait_for(lambda: st.get("status") == 1, "Extras PLAY did not resume")
    assert st.activity() == menu
    print("PASS row 3: Settings & Extras stopped/playing/paused", flush=True)


def test_row1_music_menu(sim, st):
    menu = st.activities["ACTIVITY_MAINMENU"]
    wps = st.activities["ACTIVITY_WPS"]
    assert st.activity() == menu and st.get("status") == 0
    press(sim, "select")  # Music
    press(sim, "play")
    wait_for(lambda: st.activity() == wps and st.get("status") == 1,
             "Music Menu stopped PLAY did not start Now Playing")
    assert st.get("amount") == 18, ("Music Menu All Songs count", st.get("amount"))
    assert st.get("shuffle") == 1, ("Shuffle=Songs not honoured", st.get("shuffle"))
    print("PASS row 1: Music Menu stopped PLAY honours Shuffle=Songs + WPS", flush=True)


def test_row1_videos_menu(sim, st):
    menu = st.activities["ACTIVITY_MAINMENU"]
    wps = st.activities["ACTIVITY_WPS"]
    assert st.activity() == menu and st.get("status") == 0
    move(sim, 1)
    press(sim, "select")  # Videos
    press(sim, "play")
    wait_for(lambda: st.activity() == wps and st.get("status") == 1,
             "Videos Menu stopped PLAY did not start Now Playing")
    assert st.get("amount") == 18, ("Videos Menu All Songs count", st.get("amount"))
    print("PASS row 1: Videos Menu stopped PLAY starts All Songs + WPS", flush=True)


def wait_screen(sim, st, activity, label, limit=6):
    wait_for(lambda: st.activity() == activity, label, limit=limit)
    sim.settle(quiet=0.35, limit=1.5)


def move_sel_to(sim, st, field, target):
    for _ in range(abs(target - st.get(field)) * 2 + 6):
        cur = st.get(field)
        if cur == target:
            return
        press(sim, "down" if target > cur else "up")
    if st.get(field) != target:
        raise AssertionError(f"{field} {st.get(field)} != {target}")


def move_browser_to(sim, st, target):
    move_sel_to(sim, st, "sel", target)


def test_row2_media_lists(sim, st):
    wps = st.activities["ACTIVITY_WPS"]
    db = st.activities["ACTIVITY_DATABASEBROWSER"]
    pl = st.activities["ACTIVITY_PLAYLISTBROWSER"]
    pv = st.activities["ACTIVITY_PLAYLISTVIEWER"]

    press(sim, "select")  # Music menu

    # 1. Songs (row 6): stopped -> play 3rd song in list context, Playing -> pause, Paused -> play 4th song.
    move(sim, 6)
    press(sim, "select")  # Songs
    wait_screen(sim, st, db, "Songs did not open")
    move_browser_to(sim, st, 2)
    press(sim, "play")
    wait_for(lambda: st.activity() == wps and st.get("status") == 1,
             "Songs stopped PLAY did not open WPS")
    sim.settle(quiet=0.25, limit=1.0)
    assert st.get("amount") == 18, ("Songs list amount", st.get("amount"))
    assert st.get("track") == 2, (
        "Songs should start at highlighted track 2",
        st.get("track"), st.get("sel"), st.get("special"),
    )

    press(sim, "menu")
    wait_screen(sim, st, db, "MENU did not return to Songs")
    press(sim, "play")
    wait_for(lambda: st.get("status") == 3, "Songs playing PLAY did not pause in place")
    assert st.activity() == db, "Songs pause changed screen"
    move_browser_to(sim, st, 3)
    press(sim, "play")
    wait_for(lambda: st.activity() == wps and st.get("status") == 1,
             "Songs paused PLAY did not play new highlighted song")
    sim.settle(quiet=0.25, limit=1.0)
    assert st.get("track") == 3, ("Songs paused PLAY should start track 3", st.get("track"))
    press(sim, "menu")
    wait_screen(sim, st, db, "MENU did not return to Songs")
    press(sim, "play")  # Pause
    wait_for(lambda: st.get("status") == 3, "did not pause before leaving Songs")
    press(sim, "menu")  # Back to Music menu
    print("PASS row 2: Songs (stopped, playing->pause, paused->new song)", flush=True)

    # 2. Albums (row 4): paused -> highlight first album (past All Songs) -> plays 3-track album + WPS.
    move(sim, -2)
    press(sim, "select")  # Albums
    wait_screen(sim, st, db, "Albums did not open")
    move_browser_to(sim, st, 1)  # Past All Songs -> Aurora Sessions (3 tracks)
    press(sim, "play")
    wait_for(lambda: st.activity() == wps and st.get("status") == 1,
             "Albums paused PLAY did not open WPS")
    sim.settle(quiet=0.25, limit=1.0)
    assert st.get("amount") == 3, ("Album track count", st.get("amount"))
    press(sim, "menu")
    wait_screen(sim, st, db, "MENU did not return to Albums")
    press(sim, "play")  # Pause
    wait_for(lambda: st.get("status") == 3, "Albums pause failed")
    press(sim, "menu")  # Back to Music menu
    print("PASS row 2: Albums (paused -> plays album + WPS)", flush=True)

    # 3. Artists (row 3): paused -> highlight Aurora Duo (past All Albums) -> plays 6 tracks + WPS.
    move(sim, -1)
    press(sim, "select")  # Artists
    wait_screen(sim, st, db, "Artists did not open")
    move_browser_to(sim, st, 1)  # Past All Albums -> Aurora Duo (2 albums = 6 tracks)
    press(sim, "play")
    wait_for(lambda: st.activity() == wps and st.get("status") == 1,
             "Artists paused PLAY did not open WPS")
    sim.settle(quiet=0.25, limit=1.0)
    assert st.get("amount") == 6, ("Artist track count", st.get("amount"))
    press(sim, "menu")
    wait_screen(sim, st, db, "MENU did not return to Artists")
    press(sim, "play")  # Pause
    wait_for(lambda: st.get("status") == 3, "Artists pause failed")
    press(sim, "menu")  # Back to Music menu
    print("PASS row 2: Artists (paused -> plays artist + WPS)", flush=True)

    # 4. Genres (row 7): paused -> highlight Ambient (past All Artists) -> plays 3 tracks + WPS.
    move(sim, 4)
    press(sim, "select")  # Genres
    wait_screen(sim, st, db, "Genres did not open")
    move_browser_to(sim, st, 1)  # Past All Artists -> Ambient (3 tracks)
    press(sim, "play")
    wait_for(lambda: st.activity() == wps and st.get("status") == 1,
             "Genres paused PLAY did not open WPS")
    sim.settle(quiet=0.25, limit=1.0)
    assert st.get("amount") == 3, ("Genre track count", st.get("amount"))
    press(sim, "menu")
    wait_screen(sim, st, db, "MENU did not return to Genres")
    press(sim, "play")  # Pause
    wait_for(lambda: st.get("status") == 3, "Genres pause failed")
    press(sim, "menu")  # Back to Music menu
    print("PASS row 2: Genres (paused -> plays genre + WPS)", flush=True)

    # 5. Audiobooks (row 9): paused -> highlight book -> plays 3-track audiobook + WPS.
    move(sim, 2)
    press(sim, "select")  # Audiobooks
    wait_screen(sim, st, db, "Audiobooks did not open")
    press(sim, "play")
    wait_for(lambda: st.activity() == wps and st.get("status") == 1,
             "Audiobooks paused PLAY did not open WPS")
    sim.settle(quiet=0.25, limit=1.0)
    assert st.get("amount") == 3, ("Audiobook track count", st.get("amount"))
    press(sim, "menu")
    wait_screen(sim, st, db, "MENU did not return to Audiobooks")
    press(sim, "play")  # Pause
    wait_for(lambda: st.get("status") == 3, "Audiobooks pause failed")
    press(sim, "menu")  # Back to Music menu
    print("PASS row 2: Audiobooks (paused -> plays audiobook + WPS)", flush=True)

    # 6. Playlists (row 2): paused -> highlight Fixture Mix -> plays 12-track playlist + WPS,
    #    and inside playlist viewer: paused -> plays highlighted track + WPS.
    move(sim, -7)
    press(sim, "select")  # Playlists
    wait_screen(sim, st, pl, "Playlists did not open")
    # Rows: 0=Genius, 1=00 Short, 2=Fixture Mix, 3=夜曲选集, 4=On-The-Go
    move_browser_to(sim, st, 2)
    press(sim, "play")
    wait_for(lambda: st.activity() == wps and st.get("status") == 1,
             "Playlists paused PLAY did not open WPS")
    sim.settle(quiet=0.25, limit=1.0)
    assert st.get("amount") == 12, ("Fixture Mix count", st.get("amount"))
    press(sim, "menu")
    wait_screen(sim, st, pl, "MENU did not return to Playlists")
    move_browser_to(sim, st, 2)
    press(sim, "select")  # Enter Fixture Mix playlist viewer
    wait_screen(sim, st, pv, "Playlist viewer did not open")
    press(sim, "play")  # Playing -> pause in place
    wait_for(lambda: st.get("status") == 3, "Playlist viewer pause failed")
    assert st.activity() == pv
    move_sel_to(sim, st, "pv_sel", 1)  # Highlight 2nd track in Fixture Mix
    press(sim, "play")  # Paused -> play 2nd track + open WPS
    wait_for(lambda: st.activity() == wps and st.get("status") == 1,
             "Playlist viewer paused PLAY did not open WPS")
    assert st.get("track") == 1, ("Playlist viewer track index", st.get("track"))
    print("PASS row 2: Playlists & Playlist Viewer (paused -> plays item + WPS)", flush=True)


def test_row4_eof_repeat_off(sim, st):
    menu = st.activities["ACTIVITY_MAINMENU"]
    wps = st.activities["ACTIVITY_WPS"]
    pl = st.activities["ACTIVITY_PLAYLISTBROWSER"]

    press(sim, "select")  # Music
    move(sim, 2)
    press(sim, "select")  # Playlists
    wait_screen(sim, st, pl, "Playlists did not open for EOF test")
    move_browser_to(sim, st, 1)  # 00 Short (1.2 s single track)
    press(sim, "play")
    wait_for(lambda: st.activity() == wps and st.get("status") == 1,
             "Short playlist did not start")
    assert st.get("amount") == 1, ("Short playlist amount", st.get("amount"))

    # Wait for natural end of queue with Repeat=Off.
    wait_for(lambda: st.get("status") == 0, "Short playlist did not reach EOF", limit=10)
    sim.settle(quiet=0.25, limit=1.0)
    assert st.get("amount") == 1, "expected finished playlist still loaded"

    # Unwind to Main Menu, then check Settings is a no-op (does NOT replay track 0!).
    for _ in range(3):
        if st.activity() == menu:
            break
        press(sim, "menu")
    press(sim, "menu")  # Out of Music -> Main Menu
    move(sim, 5)
    press(sim, "select")  # Settings
    press(sim, "play")
    time.sleep(0.5)
    assert st.get("status") == 0, "EOF Settings PLAY replayed finished playlist!"
    assert st.activity() == menu, "EOF Settings PLAY changed screen!"
    press(sim, "menu")  # Back to Main Menu

    # On Main Menu after EOF, short PLAY starts All Songs (18 tracks) + opens Now Playing!
    press(sim, "play")
    wait_for(lambda: st.activity() == wps and st.get("status") == 1,
             "EOF Main Menu PLAY did not start All Songs + WPS")
    assert st.get("amount") == 18, ("EOF Main Menu should start All Songs (18), got", st.get("amount"))
    print("PASS row 4: EOF (Repeat=Off) -> Settings no-op, Main Menu starts All Songs", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ("binary", "zip", "output"):
        parser.add_argument(arg, type=lambda p: Path(p).resolve())
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    base_cfg = CONFIG + """\
animations: off
native theme: fruit-company
repeat: off
shuffle: off
list wraparound: off
"""
    with tempfile.TemporaryDirectory(prefix="stock-play-idle-") as tmp:
        tmp_path = Path(tmp)

        empty = tmp_path / "empty"
        make_empty_fixture(empty, args.zip, base_cfg)
        run_case(args.binary, empty, args.output, "empty", test_empty_library)

        fixture = tmp_path / "fixture"
        create_fixture(fixture, args.zip, base_cfg)
        with ZipFile(args.zip) as resources:
            resources.extract(".rockbox/themes/stock-art.bin", fixture)
        install_sim_codecs(args.binary, fixture)
        build_tagcache(args.binary, fixture, args.output / "tagcache.log")
        (fixture / ".rockbox/config.cfg.new").unlink(missing_ok=True)
        add_short_track(fixture)

        for name, extra_cfg, fn in (
            ("row1-row3", "", test_row1_and_row3),
            ("row1-music-shuffle", "shuffle: on\n", test_row1_music_menu),
            ("row1-videos", "", test_row1_videos_menu),
            ("row2-media", "", test_row2_media_lists),
            ("row4-eof", "", test_row4_eof_repeat_off),
        ):
            disk = tmp_path / name
            shutil.copytree(fixture, disk)
            (disk / ".rockbox/config.cfg").write_text(
                base_cfg + extra_cfg, encoding="utf-8"
            )
            run_case(args.binary, disk, args.output, name, fn)

    print("ALL stock_play_idle_sim CHECKS PASSED", flush=True)


if __name__ == "__main__":
    main()
