// Shared-memory protocol between the injected overlay DLL (owns live UI
// state - the player's chosen variant/item order, driven by mouse input
// on the in-game panel) and the external Python controller (owns actual
// game-memory patching - see shop_patch.py). One-directional: the DLL
// writes, Python only ever reads and reacts by calling
// shop_patch.sync_to_level with whatever order it last saw here.
//
// This exact layout (field order, sizes, 1-byte packing) is mirrored in
// Python via ctypes.Structure with _pack_ = 1 - keep both in sync.

#pragma once

#define PANEL_SHM_NAME "ShopmodPanelSHM"
#define PANEL_MAGIC 0x53484D31u // "1MHS" little-endian - sanity check only

// Request: "add a third shop, exactly the same as shop 1 except with
// gloves" - shop 3. Shop 4 ("no i want a new shop with an always wrapped
// present including: jetpack, mystery box, bomb box, compass") added
// mystery_box and bumped this to 4.
#define VARIANT_COUNT 4
#define ITEMS_PER_VARIANT 4
#define ITEM_NAME_LEN 16

// All items that can ever appear in a slot (jetpack/cape toggle in
// place via double-click, so both must be loadable even though only
// one occupies a slot at a time; vlads_cape likewise - a 10-rapid-click
// easter egg on the jetpack/cape slot, see OnMouseDown).
static const char* ITEM_NAMES[] = {
    "jetpack", "teleporter", "compass", "bomb_box", "mattock", "cape", "vlads_cape", "climbing_gloves", "mystery_box",
};
#define ITEM_COUNT 9

// Must match overlay.cpp's own AREA_COUNT enum value (6 areas: Dwelling/
// Jungle/Ice Caves/Temple/Hell/Random) - kept as a separate macro here
// since this header doesn't share overlay.cpp's AreaType enum.
#define ENDLESS_AREA_COUNT 6

#pragma pack(push, 1)
struct PanelState {
    uint32_t magic;
    uint32_t generation;
    char assets_dir[260];
    char variant_name[32];
    char item_ids[ITEMS_PER_VARIANT][ITEM_NAME_LEN];
    uint8_t practice_mode; // 1 while practice mode is active - shops should run vanilla, not forced, while this is set
    int32_t debug_last_spawn_result; // temporary - CallSpawnEntity's return value, for diagnosing the mattock/paste spawn issue
    // Endless-mode PB persistence (request: "will it save across closing
    // and opening the exe" - previously in-memory only). Two one-way
    // channels, same shared block: the controller writes
    // endless_best_depth_seed once per connect/reinject (whatever it
    // loaded from disk), and the DLL merges it into its own live
    // g_endlessBestDepth via max() every frame - no ready/consumed flags
    // needed, since the merge is idempotent and the DLL's own value only
    // ever climbs during play anyway. The DLL publishes its current live
    // best back out via endless_best_depth whenever it actually updates
    // (not every frame - this only changes when a new depth record is
    // set), and the controller persists that to disk on change.
    int32_t endless_best_depth_seed[ENDLESS_AREA_COUNT];
    int32_t endless_best_depth[ENDLESS_AREA_COUNT];
    // Request: "add a final time pb if olmec is beating, making the PB
    // 7-99. and saving the final timer time to pb" - same seed/live
    // one-way-merge scheme as endless_best_depth above, but for the real
    // in-game clock (globalState+0x445940/+0x445944/+0x445948 - minutes/
    // seconds/fractional-ms, same fields pb_tracker's own game_reader.py
    // already reads) at the moment Olmec is actually beaten at depth 99.
    // Milliseconds; 0 means "no record yet" (an actual 0ms clear is not
    // physically possible). Lower is better (a real PB, fastest-time
    // sense), so the merge is min(), not max() - everything else here
    // uses max() because depth only ever climbs.
    int64_t endless_best_olmec_time_ms_seed;
    int64_t endless_best_olmec_time_ms;
};
#pragma pack(pop)
