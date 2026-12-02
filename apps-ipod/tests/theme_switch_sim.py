#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Verify Fruit Company <-> Scrim runtime switching and persistence headlessly.

Usage: theme_switch_sim.py BUILD_DIR
"""
import os
import shutil
import signal
import sys
import tempfile
import time
from pathlib import Path
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/tests"))
from ui_stock_walk_sim import Sim  # noqa: E402


def make_root(build, dest, theme):
    rockbox = dest / ".rockbox"
    rockbox.mkdir(parents=True)
    resources = build / "simdisk/.rockbox"
    for name in ("fonts", "codepages", "themes"):
        src = resources / name
        if src.exists():
            shutil.copytree(src, rockbox / name)
    for name in ("tagnavi.config",):
        src = resources / name
        if src.exists():
            shutil.copyfile(src, rockbox / name)
    (rockbox / "config.cfg").write_text(
        "start in screen: root\n"
        "root menu order: settings,database,files,plugins\n"
        "backlight timeout: off\n"
        "voice menus: off\n"
        "animations: off\n"
        "show icons: on\n"
        f"native theme: {theme}\n"
    )


def wait_ready(sim, limit=12.0):
    until = time.monotonic() + limit
    while time.monotonic() < until:
        if sim.seen:
            break
        time.sleep(0.05)
    assert sim.seen, "simulator did not draw"
    time.sleep(1.5)
    sim.settle(quiet=0.35, limit=2.0)


def press(sim, key, count=1, pause=0.06):
    for _ in range(count):
        sim.key(key, hold=4)
        time.sleep(pause)
    sim.settle(quiet=0.25, limit=1.2)


def save_shot(sim, path):
    assert sim.seen, "no frame captured"
    Image.frombytes("RGB", (320, 240), sim.seen[-1][1]).save(path)


def kill_hard(sim):
    """Terminate without clean shutdown to simulate Menu+Select or power loss."""
    sim.running = False
    sim.poller.join(timeout=2)
    sim.process.send_signal(signal.SIGKILL)
    sim.process.wait(timeout=5)
    sim.log.close()
    sim.state.close()


def rows_equal(path_a, path_b):
    """Compare the list area (below the status bar) pixel-for-pixel."""
    a = Image.open(path_a).convert("RGB").crop((0, 36, 320, 240))
    b = Image.open(path_b).convert("RGB").crop((0, 36, 320, 240))
    return a.tobytes() == b.tobytes()


def is_dark_body(path):
    """True when the list area uses Scrim's dark background rather than white."""
    raw = Image.open(path).convert("RGB").crop((0, 40, 320, 240)).tobytes()
    total = len(raw) // 3
    dark = sum(
        1 for i in range(0, len(raw), 3)
        if raw[i] < 32 and raw[i + 1] < 32 and raw[i + 2] < 32
    )
    return dark > total * 0.7


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    build = Path(sys.argv[1]).resolve()
    binary = build / "rockboxui"
    assert binary.is_file(), f"missing {binary}"

    with tempfile.TemporaryDirectory(prefix="podbox-theme-switch-") as tmp:
        work = Path(tmp)
        shots = work / "shots"
        shots.mkdir()

        # 1. Cold Scrim Home reference (rows + icons).
        cold_root = work / "cold_scrim"
        make_root(build, cold_root, "scrim")
        sim = Sim(binary, cold_root, shots, "cold_scrim", "cold_scrim")
        try:
            wait_ready(sim)
            cold_home = shots / "cold_scrim_home.png"
            save_shot(sim, cold_home)
            assert is_dark_body(cold_home), "cold Scrim Home is not dark"
        finally:
            sim.close()

        # 2. Boot Fruit Company -> switch to Scrim -> must unwind to Scrim Home,
        #    match cold Scrim Home pixels (including icons), flush config.cfg.new
        #    immediately, and survive SIGKILL.
        fc_root = work / "fc_to_scrim"
        make_root(build, fc_root, "fruit-company")
        sim = Sim(binary, fc_root, shots, "fc_switch", "fc_switch")
        try:
            wait_ready(sim)
            fc_home = shots / "fc_home.png"
            save_shot(sim, fc_home)
            assert not is_dark_body(fc_home), "Fruit Company Home should be light"

            # Fruit Company Home: Music, Videos, Photos, Podcasts, Extras, Settings
            press(sim, "down", 5)
            press(sim, "select")
            # Fruit Company Settings -> bottom row is Advanced Settings
            press(sim, "down", 17)
            press(sim, "select")
            # AstraPod Settings: Sound, Playback, Recording, Library, Theme Settings
            press(sim, "down", 4)
            press(sim, "select")
            # Theme Settings: Native theme is row 0
            press(sim, "select")
            # Native theme list: Scrim (0), Classic (1), Fruit Company (2), Ultra (3)
            press(sim, "up", 2)
            press(sim, "select")
            time.sleep(0.5)
            sim.settle(quiet=0.35, limit=2.0)

            after_switch = shots / "after_fc_to_scrim.png"
            save_shot(sim, after_switch)
            assert is_dark_body(after_switch), "theme did not switch to Scrim"
            assert rows_equal(cold_home, after_switch), (
                "Fruit Company -> Scrim did not unwind to Scrim Home or icons differ"
            )

            cfg_new = fc_root / ".rockbox/config.cfg.new"
            assert cfg_new.is_file(), "config.cfg.new was not flushed on theme change"
            assert "fruit-company" not in cfg_new.read_text(), (
                f"config.cfg.new still contains fruit-company:\n{cfg_new.read_text()}"
            )
            kill_hard(sim)
        finally:
            if sim.process.poll() is None:
                sim.close()

        # Reboot after hard kill: must come back in Scrim, not Fruit Company.
        sim = Sim(binary, fc_root, shots, "after_kill", "after_kill")
        try:
            wait_ready(sim)
            after_reboot = shots / "after_hard_reset.png"
            save_shot(sim, after_reboot)
            assert rows_equal(cold_home, after_reboot), (
                "player did not stay in Scrim after hard reset"
            )
            cfg = (fc_root / ".rockbox/config.cfg").read_text()
            assert "fruit-company" not in cfg, (
                f"config.cfg still has fruit-company after reboot:\n{cfg}"
            )

            # 3. Switch Scrim -> Fruit Company (confirm Yes) -> must persist immediately
            #    and survive SIGKILL.
            # Scrim Home (with root menu order above): Settings is row 0.
            press(sim, "select")
            # Settings -> Theme Settings (row 4)
            press(sim, "down", 4)
            press(sim, "select")
            # Theme Settings -> Native theme (row 0)
            press(sim, "select")
            # Native theme -> Fruit Company (row 2)
            press(sim, "down", 2)
            press(sim, "select")
            # Fruit Company confirmation dialog: Select = Yes
            press(sim, "select")
            time.sleep(0.5)
            sim.settle(quiet=0.35, limit=2.0)

            back_fc = shots / "back_to_fc.png"
            save_shot(sim, back_fc)
            assert not is_dark_body(back_fc), "did not switch back to Fruit Company"
            cfg_new = fc_root / ".rockbox/config.cfg.new"
            assert cfg_new.is_file(), "config.cfg.new not flushed for Fruit Company"
            assert "native theme: fruit-company" in cfg_new.read_text(), (
                f"config.cfg.new missing fruit-company:\n{cfg_new.read_text()}"
            )
            kill_hard(sim)
        finally:
            if sim.process.poll() is None:
                sim.close()

        sim = Sim(binary, fc_root, shots, "reboot_fc", "reboot_fc")
        try:
            wait_ready(sim)
            reboot_fc = shots / "reboot_fc.png"
            save_shot(sim, reboot_fc)
            assert not is_dark_body(reboot_fc), (
                "player did not stay in Fruit Company after hard reset"
            )
        finally:
            sim.close()

    print("PASS: Fruit Company <-> Scrim switch, menu unwind, icons, and hard-reset persistence")


if __name__ == "__main__":
    main()
