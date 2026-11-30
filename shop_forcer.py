"""Standalone practice tool (separate from PB Tracker): live-patches
Spelunky's own shop item-pool generator (see shop_patch.py for how/why)
so every shop in the game only ever offers a chosen 4-item set.

Both the "SHOPMOD" watermark and the item-order panel are rendered
in-process via a Direct3D9 hook (see overlay/overlay.cpp, injected via
overlay_inject.py) instead of as separate Tkinter windows. An earlier
version embedded a Tk panel as a Win32 child window of Spelunky's own
window (SetParent) - that turned out to be fundamentally fragile: Tk
wasn't designed to live inside a foreign process's window tree, and it
would silently stop rendering on focus changes in every display mode
(fullscreen, borderless, and genuine windowed alike), not just the
expected exclusive-fullscreen DWM limitation. Rendering everything
through the same D3D hook as the watermark sidesteps that whole class
of bug, and also means the panel is visible under every capture method
just like the watermark is.

The DLL owns live UI state (which variant/order the player has chosen,
driven by mouse input on the in-game panel) and publishes it through
shared memory (see overlay_state.py); this process only ever reads that
and applies it to the game's own memory via shop_patch - the reverse of
how the old Tk panel worked, where this process owned the UI directly.

Single-instance: launching the exe while it's already running signals
the running copy to quit instead of starting a second one, so the exe
itself acts as an on/off toggle (see main()).
"""

import ctypes
import json
import os
import sys
import threading
import time

from spawn_item import find_pid
import overlay_inject
import overlay_state
import shop_patch
import tray_icon

OVERLAY_DLL_PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)), "overlay", "shopmod_overlay.dll")
ASSETS_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "assets")
ICON_PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)), "icon.ico")
# Request: "itll come packaged in a single exe for github right" - yes
# (see Shopmod.spec: exclude_binaries=False, a onefile build), which
# matters here specifically. ASSETS_DIR/OVERLAY_DLL_PATH/ICON_PATH above
# are fine being __file__-relative even when frozen, since PyInstaller's
# onefile mode re-extracts those bundled, READ-ONLY resources fresh into
# a temp _MEIPASS dir every run - but that temp dir gets wiped when the
# exe closes, so anything we WRITE there (like PB saves) would vanish
# every time. SAVE_DIR instead resolves to wherever the actual Shopmod
# .exe file itself lives (a real, stable location the user controls),
# falling back to this script's own directory when run unfrozen (dev
# mode) - same pattern every PyInstaller onefile app needs for writable
# data.
SAVE_DIR = os.path.dirname(sys.executable) if getattr(sys, "frozen", False) else os.path.dirname(os.path.abspath(__file__))
PB_SAVE_PATH = os.path.join(SAVE_DIR, "endless_pb.json")

# A shop's items get picked once, at level-load time, from whatever is
# in memory at that exact instant - sync_to_level has to win a race
# against that, not just eventually catch up. At the old 0.5s interval,
# a level transition landing early in a poll gap let the next level's
# shop get generated (and permanently baked in - reverting afterwards
# doesn't un-bake it) before we'd caught up and reverted - confirmed
# live: a 1-3 shop still forced minutes after the raw level counter
# had already read 3 and the underlying bytes had already reverted.
# 0.05s matches pb_tracker's own POLL_INTERVAL_SECONDS, already proven
# safe for reading this same game's memory this often.
POLL_SECONDS = 0.05
# find_pid()/is_injected() each do a full process/module enumeration -
# not worth doing 20x/second just to catch a pid change or a missing
# overlay DLL, neither of which is a race against level-load timing -
# so only sync_to_level (the one actually racing that) runs every fast
# tick; these two run every Nth tick, same real-world cadence as the
# old flat 0.5s poll.
PROCESS_CHECK_EVERY_N_TICKS = 10

MUTEX_NAME = "ShopmodSingleInstanceMutex"
QUIT_EVENT_NAME = "ShopmodQuitEvent"
ERROR_ALREADY_EXISTS = 183

PROCESS_TERMINATE = 0x0001
MISSING_GAME_TICKS_TO_QUIT = 2  # 1s debounce (at the throttled process-check cadence) against a one-off find_pid() miss


def _load_endless_pb():
    """(Best-depth-per-area, best-Olmec-clear-time-ms) from disk, or
    (all zeros, 0) if missing/corrupt (fresh install, or a user who
    deletes the save file - never a reason to crash the whole
    controller).

    Request: "add a final time pb if olmec is beating ... saving the
    final timer time to pb" - the save file grew a second field
    (olmec_time_ms) alongside the plain depth list it used to be. A
    bare list (the old format) still loads fine, just with
    olmec_time_ms defaulting to 0 (no record), so existing users don't
    lose their saved depth PBs on this update."""
    try:
        with open(PB_SAVE_PATH, "r", encoding="utf-8") as f:
            data = json.load(f)
        if isinstance(data, dict):
            values = data.get("depth", [])
            olmec_time_ms = int(data.get("olmec_time_ms") or 0)
        else:
            values = data
            olmec_time_ms = 0
        # Request: "add an extra area for endless mode called 'random'" -
        # ENDLESS_AREA_COUNT grew from 5 to 6 for it; pad (never truncate)
        # an older save file instead of requiring an exact length match,
        # so existing users don't lose their saved PBs on this update.
        if isinstance(values, list) and len(values) <= overlay_state.ENDLESS_AREA_COUNT:
            values = [int(v) for v in values]
            values += [0] * (overlay_state.ENDLESS_AREA_COUNT - len(values))
            return values, olmec_time_ms
    except Exception:
        pass
    return [0] * overlay_state.ENDLESS_AREA_COUNT, 0


def _save_endless_pb(values, olmec_time_ms):
    try:
        with open(PB_SAVE_PATH, "w", encoding="utf-8") as f:
            json.dump({"depth": values, "olmec_time_ms": olmec_time_ms}, f)
    except Exception:
        pass  # best-effort - never block the controller on a disk write failing


def _kill_process(pid):
    if pid is None:
        return
    k32 = ctypes.windll.kernel32
    h = k32.OpenProcess(PROCESS_TERMINATE, False, pid)
    if h:
        k32.TerminateProcess(h, 0)
        k32.CloseHandle(h)


class App:
    def __init__(self, request_quit):
        self.pm = None
        self.base = None
        self.last_pid = None
        self.order = list(shop_patch.VARIANTS["Any% Shop"])
        self._practice_mode = False

        # Lets the watchdog trigger the exact same shutdown path as the
        # tray icon/taskbar close/relaunch-toggle (see main()) when it
        # notices Spelunky itself has closed - the two processes'
        # lifetimes are linked both ways: this one for "game closed ->
        # close Shopmod too", shutdown() below for the reverse
        # ("Shopmod closed -> kill the game too").
        self._request_quit = request_quit
        self._game_present = False
        self._missing_game_ticks = 0

        self.panel_state = overlay_state.PanelStateReader()
        self.panel_state.set_assets_dir(ASSETS_DIR)

        # Request: "how do pbs get stored... will it save across closing
        # and opening the exe" - previously in-memory only on the DLL
        # side. Loaded once here and re-seeded on every reconnect (see
        # _reconnect_and_apply) in case the DLL itself got reinjected and
        # lost its own in-memory best-depth array - see overlay_state.h's
        # own comment for the full seed/publish scheme.
        self._endless_pb, self._endless_olmec_time_ms = _load_endless_pb()

        self._stop = threading.Event()
        self._reconnect_and_apply()
        self._watchdog_thread = threading.Thread(target=self._watchdog_loop, daemon=True)
        self._watchdog_thread.start()

    def _apply_current_order(self):
        if self.pm is None or self._practice_mode:
            return
        try:
            shop_patch.sync_to_level(self.pm, self.base, self.order)
        except Exception:
            self.pm = None

    def _reconnect_and_apply(self):
        try:
            self.pm, self.base = shop_patch.connect()
            if not self._practice_mode:
                shop_patch.sync_to_level(self.pm, self.base, self.order)
            self.last_pid = find_pid()
            try:
                overlay_inject.inject(self.last_pid, OVERLAY_DLL_PATH)
            except Exception:
                pass  # watermark/panel are best-effort - never block shop forcing on them
            self.panel_state.set_endless_best_depth_seed(self._endless_pb)
            self.panel_state.set_endless_best_olmec_time_ms_seed(self._endless_olmec_time_ms)
        except SystemExit:
            self.pm = None
        except Exception:
            self.pm = None

    def _watchdog_loop(self):
        tick = 0
        while not self._stop.is_set():
            time.sleep(POLL_SECONDS)
            tick += 1

            new_order = self.panel_state.poll_order()
            if new_order and all(new_order):
                self.order = new_order

            # Practice mode wants vanilla, un-forced shops - restore once
            # on the edge into practice mode, then skip sync_to_level
            # entirely until it's switched back off.
            practice_mode = self.panel_state.is_practice_mode()
            if practice_mode != self._practice_mode:
                self._practice_mode = practice_mode
                if practice_mode and self.pm is not None:
                    try:
                        shop_patch.restore_vanilla(self.pm, self.base)
                    except Exception:
                        self.pm = None

            # The timing-critical part - runs every fast tick, using
            # whatever connection the last (throttled) process check
            # established. See sync_to_level/shop_patch for why this is
            # the part that actually needs to win a race.
            if self.pm is not None and not self._practice_mode:
                try:
                    shop_patch.sync_to_level(self.pm, self.base, self.order)
                except Exception:
                    self.pm = None

            if tick % PROCESS_CHECK_EVERY_N_TICKS != 0:
                continue

            # Endless PB persistence - same cadence as the other throttled
            # checks below, since a new record is a rare event, not a
            # race against level-load timing like sync_to_level above.
            # Merging via max() per-area (never just overwriting with
            # whatever the DLL currently reports) guards against a real
            # edge case: right after a reconnect, shared memory can still
            # read all-zeros for a moment before the DLL's own merge/
            # publish has actually ticked even once - taking that at face
            # value would silently wipe a real saved record back to 0.
            current = self.panel_state.get_endless_best_depth()
            merged = [max(c, s) for c, s in zip(current, self._endless_pb)]
            # Request: "add a final time pb if olmec is beating ...
            # saving the final timer time to pb" - lower is better here
            # (a real fastest-time PB), unlike depth above, and 0 means
            # "no record yet" on either side, so it's excluded from the
            # min() rather than always winning.
            current_olmec_time_ms = self.panel_state.get_endless_best_olmec_time_ms()
            candidates = [t for t in (current_olmec_time_ms, self._endless_olmec_time_ms) if t > 0]
            merged_olmec_time_ms = min(candidates) if candidates else 0
            if merged != self._endless_pb or merged_olmec_time_ms != self._endless_olmec_time_ms:
                self._endless_pb = merged
                self._endless_olmec_time_ms = merged_olmec_time_ms
                _save_endless_pb(merged, merged_olmec_time_ms)

            pid = find_pid()
            if pid is None:
                if self._game_present:
                    self._missing_game_ticks += 1
                    if self._missing_game_ticks >= MISSING_GAME_TICKS_TO_QUIT:
                        # Spelunky closed or crashed on its own - close
                        # Shopmod too instead of idling with nothing to
                        # attach to. (Was briefly changed mid-session, at
                        # request, to stay alive and keep polling instead
                        # - useful for repeatedly restarting Spelunky
                        # during testing without relaunching shop_forcer
                        # by hand each time - but that was never meant to
                        # replace this real feature for the shipped tool;
                        # reverted back to the original two-way-linked
                        # lifetime per "why isnt the exe closing when
                        # spelunky closes. this was a feature we already
                        # had implemented".)
                        self._game_present = False
                        self.pm = None
                        self.last_pid = None
                        self._request_quit()
                        return
                else:
                    self.pm = None
                    self.last_pid = None
                continue
            self._missing_game_ticks = 0
            self._game_present = True
            if self.pm is None or pid != self.last_pid:
                self._reconnect_and_apply()
                continue
            try:
                # Covers the overlay DLL going missing without the game
                # process itself restarting (e.g. an external unload).
                if not overlay_inject.is_injected(pid):
                    overlay_inject.inject(pid, OVERLAY_DLL_PATH)
            except Exception:
                pass

    def shutdown(self):
        self._stop.set()
        pid_to_kill = self.last_pid
        if self.pm is not None:
            try:
                shop_patch.restore_vanilla(self.pm, self.base)
            except Exception:
                pass
        if self.last_pid is not None:
            try:
                # Unload the overlay DLL so a later toggle-on re-injects
                # fresh and re-hooks whatever device is live then -
                # otherwise is_injected() would see the (possibly
                # stale/orphaned) DLL still loaded and skip reinjecting.
                overlay_inject.unload(self.last_pid)
            except Exception:
                pass
        # The two processes' lifetimes are linked both ways (see
        # __init__'s _request_quit note) - this is a no-op if Spelunky
        # already closed on its own and triggered this same shutdown
        # (pid_to_kill is already None by then).
        _kill_process(pid_to_kill)

    def run(self):
        self._watchdog_thread.join()


def main():
    k32 = ctypes.windll.kernel32
    k32.CreateMutexW(None, False, MUTEX_NAME)
    already_running = k32.GetLastError() == ERROR_ALREADY_EXISTS

    if already_running:
        # EVENT_MODIFY_STATE = 0x2
        quit_event = k32.OpenEventW(0x2, False, QUIT_EVENT_NAME)
        if quit_event:
            k32.SetEvent(quit_event)
            k32.CloseHandle(quit_event)
        sys.exit(0)

    quit_event = k32.CreateEventW(None, True, False, QUIT_EVENT_NAME)
    app = App(request_quit=lambda: k32.SetEvent(quit_event))

    def watch_quit():
        k32.WaitForSingleObject(quit_event, 0xFFFFFFFF)
        app.shutdown()

    threading.Thread(target=watch_quit, daemon=True).start()

    try:
        # Gives the exe a visible presence outside Task Manager and an
        # obvious way to close it (right-click -> Exit, or double-click
        # the icon) - routed through the same quit_event as launching
        # the exe a second time, so it's the exact same shutdown path.
        tray_icon.run_in_background(
            ICON_PATH, "Shopmod - right-click to exit",
            on_exit=lambda: k32.SetEvent(quit_event),
        )
    except Exception:
        pass  # best-effort - never block shop forcing on the tray icon

    app.run()


if __name__ == "__main__":
    main()
