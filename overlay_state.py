"""Python mirror of overlay/overlay_state.h - the shared-memory protocol
between the injected overlay DLL (owns live UI state: the player's
chosen variant/item order, driven by mouse input on the in-game panel -
see overlay/overlay.cpp) and this controller (owns actual game-memory
patching - see shop_patch.py). One-directional: the DLL writes, we only
ever read and react.

Keep this struct layout byte-for-byte in sync with overlay_state.h.
"""

import ctypes
import mmap

PANEL_SHM_NAME = "ShopmodPanelSHM"
PANEL_MAGIC = 0x53484D31

VARIANT_COUNT = 2
ITEMS_PER_VARIANT = 4
ITEM_NAME_LEN = 16
ENDLESS_AREA_COUNT = 6  # must match overlay_state.h's own ENDLESS_AREA_COUNT


class PanelState(ctypes.Structure):
    _pack_ = 1
    _fields_ = [
        ("magic", ctypes.c_uint32),
        ("generation", ctypes.c_uint32),
        ("assets_dir", ctypes.c_char * 260),
        ("variant_name", ctypes.c_char * 32),
        ("item_ids", (ctypes.c_char * ITEM_NAME_LEN) * ITEMS_PER_VARIANT),
        ("practice_mode", ctypes.c_uint8),
        ("debug_last_spawn_result", ctypes.c_int32),
        ("endless_best_depth_seed", ctypes.c_int32 * ENDLESS_AREA_COUNT),
        ("endless_best_depth", ctypes.c_int32 * ENDLESS_AREA_COUNT),
        ("endless_best_olmec_time_ms_seed", ctypes.c_int64),
        ("endless_best_olmec_time_ms", ctypes.c_int64),
    ]


class PanelStateReader:
    """Opens (creating if needed) the named shared-memory block and lets
    the controller seed assets_dir and poll for DLL-published updates."""

    def __init__(self):
        self._mm = mmap.mmap(-1, ctypes.sizeof(PanelState), tagname=PANEL_SHM_NAME)
        self._state = PanelState.from_buffer(self._mm)
        self._last_generation = None

    def set_assets_dir(self, path):
        self._state.assets_dir = path.encode("mbcs")[:259]

    def poll_order(self):
        """Returns a list of item-name strings if the DLL published a new
        order/variant since the last call, else None."""
        if self._state.magic != PANEL_MAGIC:
            return None
        if self._state.generation == self._last_generation:
            return None
        self._last_generation = self._state.generation
        return [self._state.item_ids[i].value.decode("ascii", errors="ignore")
                for i in range(ITEMS_PER_VARIANT)]

    def is_practice_mode(self):
        if self._state.magic != PANEL_MAGIC:
            return False
        return bool(self._state.practice_mode)

    def debug_last_spawn_result(self):
        return self._state.debug_last_spawn_result

    def set_endless_best_depth_seed(self, values):
        """Called once per connect/reinject with whatever was loaded from
        disk - the DLL merges this into its own live best-depth array via
        max(), so a previous session's PBs carry over without needing any
        ready/consumed handshake."""
        for i in range(min(len(values), ENDLESS_AREA_COUNT)):
            self._state.endless_best_depth_seed[i] = values[i]

    def get_endless_best_depth(self):
        """Current live best-depth-per-area, as published by the DLL
        (already merged with whatever seed was last set)."""
        return list(self._state.endless_best_depth)

    def set_endless_best_olmec_time_ms_seed(self, value):
        """Same one-way seed scheme as set_endless_best_depth_seed, for
        the fastest-Olmec-clear time (ms). 0 means no record yet."""
        self._state.endless_best_olmec_time_ms_seed = value

    def get_endless_best_olmec_time_ms(self):
        """Current live best Olmec-clear time (ms), as published by the
        DLL. 0 means no record yet."""
        return self._state.endless_best_olmec_time_ms
