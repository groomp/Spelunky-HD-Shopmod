// In-process Direct3D9 overlay for Spelunky.exe. Injected via LoadLibrary
// into the game's own process (see overlay_inject.py). Two pieces:
//
//  1. The "SHOPMOD" watermark - hooks IDirect3DDevice9::EndScene through
//     its vtable (the same technique ReShade/overlay tools use) so it's
//     drawn as part of the actual rendered frame, visible under every
//     capture method including true exclusive-fullscreen D3D9 and OBS's
//     hook-based Game Capture.
//
//  2. The item-order panel - originally a separate Tkinter window
//     reparented into the game's own window (SetParent). That turned out
//     to be fundamentally fragile: Tk wasn't designed to live inside a
//     foreign process's window tree, and it would silently stop
//     rendering on focus changes in EVERY display mode (fullscreen,
//     borderless, and genuine windowed alike) - not just the expected
//     exclusive-fullscreen DWM limitation. So the panel is rendered here
//     too, the same way as the watermark, with its own mouse-driven
//     drag/click handling via the game's own WndProc (see below).
//
// Shared memory (PanelState, see overlay_state.h) is how this DLL tells
// the external Python controller (which still owns the actual shop
// memory patching) what item order/variant the player has chosen: this
// DLL owns live UI state and pushes it out; Python only ever reads.
//
// A dummy device's vtable is NOT shared with the game's real device on
// this system (tested empirically - installed cleanly but never
// fired), so instead we read the game's own global IDirect3DDevice9*
// pointer directly: Spelunky.exe stores it at (module base + 0x14619C)
// once at device-creation time and keeps using it for the rest of the
// process's life (confirmed via Ghidra - that address is dereferenced
// for CreateTexture calls throughout the game's own rendering code).
// Hooking off the real pointer's own vtable is guaranteed correct, no
// sharing assumption required.
//
// Re-hooking after the game recreates its device (observed on tab-in)
// needs a live trigger, not just a one-shot hook at startup. An earlier
// version used an independent timer thread for this, but that raced
// with the game's own render thread calling through the vtable
// mid-rewrite and crashed the game three times (confirmed via Windows
// Error Reporting - faults landed inside this DLL). Subclassing the
// game's own WndProc instead means our re-check runs on the SAME
// thread that pumps messages and renders - never concurrently with the
// thing it's protecting, so no race is possible. That same WndProc
// subclass now also drives all of the panel's mouse interaction.

#include <windows.h>
#include <windowsx.h>
#include <d3d9.h>
#include <gdiplus.h>
#include <mmsystem.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <memory>
#include <string>
#include <intrin.h>

#include "overlay_state.h"

#pragma comment(lib, "d3d9.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "winmm.lib")

static const uintptr_t DEVICE_PTR_OFFSET = 0x14619C;

// Top-level panel mode - cycled via arrows flanking the watermark text
// (see DrawWatermark/DrawWatermarkArrows): right arrow advances,
// left arrow goes back, wrapping around. Three fully separate modes -
// only one's own panel/click-handling/draw calls are active at a time
// (see DrawPanel, OnMouseDown, OnMouseMove), so boss-practice's Olmec/
// Yama icons and endless-area's buttons never show or respond together
// the way they used to when endless mode lived inside practice mode's
// own panel.
enum PanelMode {
    MODE_SHOP = 0,
    MODE_PRACTICE = 1,
    MODE_ENDLESS = 2,
    MODE_COUNT = 3,
};
static PanelMode g_mode = MODE_SHOP;

// "F3 (or Insert) to hide the UI". Gates every visible element WE add
// (watermark text/arrows, panel, endless HUD/PB label, death-screen hint) -
// see HookedEndScene's draw order. Does NOT gate InstallMoneyHudXHook: that
// one is the whole point of the anti-cheat money-shift trick (see its
// own comment) and has to keep running even with everything else hidden -
// it's also a one-time code patch rather than a per-frame draw, so there's
// nothing to gate per-frame anyway.
static bool g_uiHidden = false;

// Toggled by polling GetAsyncKeyState every frame (see TickUiHiddenHotkey,
// called from HookedEndScene) instead of hooking WM_KEYDOWN in
// HookedWndProc - confirmed live that a WM_KEYDOWN hook never fires for
// this game at all ("F3 does nothing in any mode"), same underlying
// cause already documented on HookedWndProc itself for gamepad input:
// this engine reads its own keyboard state directly too (DirectInput-
// style), not through the Win32 message queue, so window messages for
// key presses just never arrive here regardless of focus/subclassing.
// GetAsyncKeyState queries the global keyboard state directly, sidestepping
// window-message routing (and focus) entirely.
static bool g_f3PrevDown = false;
static bool g_insertPrevDown = false;
static void TickUiHiddenHotkey() {
    bool f3Down = (GetAsyncKeyState(VK_F3) & 0x8000) != 0;
    bool insertDown = (GetAsyncKeyState(VK_INSERT) & 0x8000) != 0;
    if ((f3Down && !g_f3PrevDown) || (insertDown && !g_insertPrevDown)) {
        g_uiHidden = !g_uiHidden;
    }
    g_f3PrevDown = f3Down;
    g_insertPrevDown = insertDown;
}
static const char* ShopModeWatermarkText() {
    switch (g_mode) {
        case MODE_PRACTICE: return "Practice Mode";
        case MODE_ENDLESS: return "Endless Mode";
        default: return "1-2 Shopmod";
    }
}

// Arms when practice mode should grant its item loadout (jetpack,
// compass, teleporter, 16 bombs) on the next Running frame - see
// GrantPracticeLoadout/TickPracticeMode further down.
static bool g_equipPending = false;

// Set when practice mode is switched on - "switching to practice mode
// should instantly restart the run to 1-1 with items equipped", handled
// on the next TickPracticeMode call (game thread). See WarpToLevelOne.
static bool g_forceWarpToStart = false;
static int32_t g_forceWarpTarget = 0; // which level g_forceWarpToStart warps to - 0 (1-1) or OLMEC_LEVEL
// Set when a warp is triggered while actually dead (screenState==3/30 -
// death tally/death itself) - clicking a boss icon then landed the
// player back in the level, but still dead, since the plain warp recipe
// (WarpToLevelViaSpecsButton) never did whatever the OUTER-based recipe
// (WarpToLevel, used for the normal auto-death-respawn) does to actually
// come back alive. Consumed once, by the g_forceWarpToStart handler.
static bool g_forceWarpNeedsRevive = false;

// Settledness tracker - see TickPracticeMode's own comment and
// WarpSettling(). -1/0xFFFFFFFF sentinels guarantee the very first tick
// always counts as "changed", never accidentally starting pre-stable.
static int32_t g_lastStableScreenState = -1;
static int32_t g_lastStableSubState = -1;
static int32_t g_lastStableLevel = -1;
static uint32_t g_lastStablePlayerEntity = 0xFFFFFFFF;
static int g_stableFrameCount = 0;

// Sticky "still recovering from a death" flag, maintained every tick by
// TickPracticeMode (see its own comment) - replaces a point-in-time
// IsCurrentlyDead() snapshot, which could miss the window: "End
// Adventure" turned out to kill the player via a DIFFERENT entry point
// (screenState briefly hits 0xf first, not seen in a normal death) with
// its own longer, messier cascade, so a click landing at the "wrong"
// instant could read back as already-alive when the player was actually
// still mid-recovery. Set the moment death is observed via ANY of its
// known signatures (3, 30, or entity-null-while-0), cleared only once
// we're confirmed fully alive AND stable - sticky across however many
// frames/intermediate states a given death cascade takes, instead of
// depending on catching one exact frame.
static bool g_playerIsDead = false;

// Which level the most recently triggered warp (toggle-to-1-1, death, or
// a boss-icon click) actually targeted - GrantPracticeLoadout reads this
// to decide which extra floor item (if any) to drop for that level.
static int32_t g_lastWarpTarget = 0;

// ---------------------------------------------------------------------
// Endless area practice: pick an area (Mines/Jungle/Ice Caves/Temple/
// Hell), warp to its first level, and loop forever within that same
// area instead of ever advancing to the next one - level field values
// are a single sequential counter across the whole game (0 = 1-1, 3 =
// 1-4, 4 = 2-1, ... confirmed via OLMEC_LEVEL=15/YAMA_LEVEL=19 already
// established this session, each exactly one past its own area's last
// normal level), so completing an area's last level normally advances
// into the next area's first - intercepted the same way door-exits
// already are, just overriding the field back to the area's own start
// instead of letting it advance.
// ---------------------------------------------------------------------
enum AreaId {
    AREA_MINES = 0,
    AREA_JUNGLE = 1,
    AREA_ICE_CAVES = 2,
    AREA_TEMPLE = 3,
    AREA_HELL = 4,
    // Request: "add an extra area for endless mode called 'random' and
    // it just randomly picks one of the 5 areas... make the world number
    // 7" - NOT a real, generatable area (no AREA_START/AREA_END entry is
    // ever actually read for this index - see g_endlessActiveRealArea's
    // own comment), just a 6th SELECTOR entry with its own PB bucket.
    // AREA_COUNT_REAL below is the bound used anywhere an actual real
    // area needs picking (level generation, the random roll itself).
    AREA_RANDOM = 5,
    AREA_COUNT = 6,
};
static const int32_t AREA_COUNT_REAL = 5; // AREA_MINES..AREA_HELL - excludes AREA_RANDOM
// Request: "im only getting jungle levels... it just stays as the first
// area type you get" - the C runtime's shared rand()/srand() turned out
// to be a bad fit: Spelunky almost certainly reseeds that same global
// state for its own (deterministic, seed-based) level generation, so
// our "random" picks were actually riding on the game's own RNG
// sequence rather than varying independently. A small self-contained
// xorshift32, with its own state nothing else touches, sidesteps that
// entirely. Seeded once in MainThread.
static uint32_t g_rngState = 1;
static void SeedRandom(uint32_t seed) {
    g_rngState = seed ? seed : 1; // xorshift32 can't start at 0 (would stay 0 forever)
}
static uint32_t NextRandom() {
    uint32_t x = g_rngState;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    g_rngState = x;
    return x;
}
// Request: "id like to play with the probabilities of level spawns in
// random. mines and jungle and ice caves have the same probability,
// temple slightly rarer than that, and hell rarest" / "make the
// probabilities a little tighter while keeping a similar
// proportionality" - Mines/Jungle/Ice Caves ~21.3% each, Temple 19%,
// Hell 17% (weights out of 300). This is exactly the original 150-total
// weights' deviations from a flat 20%-each baseline, scaled down by
// half (150-total: +4/+4/+4/-3/-9 in weight units off a 30-each
// baseline; here, off a 60-each baseline: +4/+4/+4/-3/-9 again, just
// expressed at 2x the total weight) - preserves the exact same gap
// RATIO between tiers while roughly halving the actual spread (22.67%
// -> 14% was an 8.67-point range; 21.3% -> 17% is a 4.3-point range).
// Replaces the uniform `NextRandom() % AREA_COUNT_REAL` every
// area-reroll site used before. Verified against a 2M-roll standalone
// simulation of this exact RNG+weight table, not just reasoned about -
// see the "verify_random_weights.py"-style script from that check if
// this ever needs re-validating after another tweak.
// Was {64, 64, 64, 57, 51} / 300 (21.3/21.3/21.3/19/17%). Request: "lower
// the hell odds by 3%" -> Hell 17% - 3% = 14%; the other 4 areas scale up
// to fill the freed 3%, keeping the same shape (Mines=Jungle=Ice Caves,
// Temple slightly rarer) at clean round percentages: 22/22/22/20/14%.
static const int32_t AREA_RANDOM_WEIGHTS[AREA_COUNT_REAL] = {66, 66, 66, 60, 42}; // Mines, Jungle, Ice Caves, Temple, Hell
static const int32_t AREA_RANDOM_WEIGHT_TOTAL = 300; // sum of AREA_RANDOM_WEIGHTS - kept separate so it's never silently stale if the weights above change
static int32_t PickWeightedRandomArea() {
    int32_t roll = static_cast<int32_t>(NextRandom() % AREA_RANDOM_WEIGHT_TOTAL);
    int32_t cumulative = 0;
    for (int32_t i = 0; i < AREA_COUNT_REAL; i++) {
        cumulative += AREA_RANDOM_WEIGHTS[i];
        if (roll < cumulative) return i;
    }
    return AREA_COUNT_REAL - 1; // unreachable unless the weights above stop summing to AREA_RANDOM_WEIGHT_TOTAL
}
// Request: "do you know how to force level flags types such as specs
// does... For jungles, i want to be able to force black market, haunted
// castle, and worm. for ice caves, i want to force mothership and worm.
// for mines, flooded mines, and for temple - city of gold... implement
// this as a low chance" - offsets confirmed via
// tools/decompile_wanted_level.log (cross-checked by name against
// SpecsHD's own "Level Flags" panel labels). These are read DURING the
// level-generation pass itself (confirmed via decompile of
// FUN_004dd760's room-layout body), same timing class as the shop_type/
// level-number overrides already written at this same call site, so
// they're set at the same point.
static const uintptr_t FLAG_FLOODED_MINES = 0x4405F3;  // Mines variant
static const uintptr_t FLAG_HAUNTED_CASTLE = 0x4405F7; // Jungle variant
static const uintptr_t FLAG_BLACK_MARKET = 0x4405FF;   // Jungle variant
static const uintptr_t FLAG_MOTHERSHIP = 0x440602;     // Ice Caves variant
static const uintptr_t FLAG_CITY_OF_GOLD = 0x440604;   // Temple variant
static const uintptr_t FLAG_WORM = 0x440606;           // Jungle OR Ice Caves variant
static void MaybeForceLevelVariant(int32_t area, uint32_t globalState) {
    // Clear every variant flag first - nothing else in the normal level-
    // transition recipe (CallResetFlagsFunction resets an unrelated
    // per-player array, not these) is known to clear these, so a flag
    // set on one level could otherwise silently carry over into the next.
    *reinterpret_cast<uint8_t*>(globalState + FLAG_FLOODED_MINES) = 0;
    *reinterpret_cast<uint8_t*>(globalState + FLAG_HAUNTED_CASTLE) = 0;
    *reinterpret_cast<uint8_t*>(globalState + FLAG_BLACK_MARKET) = 0;
    *reinterpret_cast<uint8_t*>(globalState + FLAG_MOTHERSHIP) = 0;
    *reinterpret_cast<uint8_t*>(globalState + FLAG_CITY_OF_GOLD) = 0;
    *reinterpret_cast<uint8_t*>(globalState + FLAG_WORM) = 0;

    // Resolution 2200 (not 100) - Jungle's area weight is 22%, and
    // "1.5% black market" means 1.5% OVERALL (area% * within-area%),
    // needing an exact within-Jungle chance of 1.5/22 = 3/44 = 150/2200 -
    // not expressible as a whole percent of 100.
    uint32_t roll = NextRandom() % 2200;
    if (area == AREA_JUNGLE) {
        // Overall odds (area 22% * these): black market 1.5%, worm 3.3%, castle 2.2%.
        // Request: "bump worm in jungle to 15%" (within-Jungle, same
        // convention as worm/mothership below - black market untouched).
        if (roll < 150) { // 150/2200 = 3/44 -> 22% * 3/44 = 1.5% overall
            *reinterpret_cast<uint8_t*>(globalState + FLAG_BLACK_MARKET) = 1;
        } else if (roll < 480) { // +330/2200 = 15%
            *reinterpret_cast<uint8_t*>(globalState + FLAG_WORM) = 1;
        } else if (roll < 700) { // +220/2200 = 10%
            *reinterpret_cast<uint8_t*>(globalState + FLAG_HAUNTED_CASTLE) = 1;
        }
    } else if (area == AREA_ICE_CAVES) {
        // Production (ACTIVE NOW): "15% chance it becomes a worm variant,
        // 15% chance it becomes a mothership" (70% plain). Request: "bump
        // worm and mothership to 15% each" (up from 10% each).
        if (roll < 330) { // 15%
            *reinterpret_cast<uint8_t*>(globalState + FLAG_WORM) = 1;
        } else if (roll < 660) { // +15%
            *reinterpret_cast<uint8_t*>(globalState + FLAG_MOTHERSHIP) = 1;
        }
    } else if (area == AREA_TEMPLE) {
        // Production (ACTIVE NOW): "20% chance a city of gold variant" (80% plain).
        if (roll < 440) { // 20%
            *reinterpret_cast<uint8_t*>(globalState + FLAG_CITY_OF_GOLD) = 1;
        }
    } else if (area == AREA_MINES) {
        // Production (ACTIVE NOW): "10% chance flooded mines" (90% plain).
        if (roll < 220) { // 10%
            *reinterpret_cast<uint8_t*>(globalState + FLAG_FLOODED_MINES) = 1;
        }
    }
    // AREA_HELL: no variant requested - flags just stay cleared above.
}
static const int32_t AREA_START[AREA_COUNT] = {0, 4, 8, 12, 16, -1}; // [AREA_RANDOM] is a placeholder, never actually read
// Last NORMAL (non-boss) level of each area, as a warp-target value -
// Temple and Hell's 4th "level slot" is the boss arena itself
// (Olmec=15, Yama=19), which endless mode must never actually enter, so
// their own AREA_END deliberately points one level short of the boss
// (14, 18) - the loop wraps back to AREA_START after the 3rd normal
// level instead of after beating the boss. Confirmed live this was
// wrong at 15/19: the loop only wrapped AFTER actually reaching and
// beating the boss fight, not before it as intended.
static const int32_t AREA_END[AREA_COUNT] = {3, 7, 11, 14, 18, -1}; // [AREA_RANDOM] placeholder, never read
static const char* AREA_NAMES[AREA_COUNT] = {"Mines", "Jungle", "Ice Caves", "Temple", "Hell", "Random"};
// All-caps, matching the native level-transition banner's own styling
// ("MINES 1-2", "TEMPLE 4-3") - see SetEndlessBannerText.
static const char* AREA_NAMES_UPPER[AREA_COUNT] = {"MINES", "JUNGLE", "ICE CAVES", "TEMPLE", "HELL", "RANDOM"};
// for display only ("Mines" = world 1, etc.) - Request: "make the world
// number 7" for Random, deliberately non-sequential (not 6) so it reads
// as its own distinct thing rather than "the next area after Hell".
static const int32_t AREA_WORLD_NUM[AREA_COUNT] = {1, 2, 3, 4, 5, 7};

// Request: "make random the first endless mode option" - the selector
// shows one area at a time, cycled via SwitchEndlessArea's arrows; this
// is purely a DISPLAY order, kept separate from the AreaId enum values
// above (which stay as they are - AREA_START/END/AREA_COUNT_REAL math
// elsewhere all assumes Mines..Hell are the contiguous 0..4 real areas,
// so renumbering the enum itself to put Random at 0 would break that).
static const int32_t AREA_DISPLAY_ORDER[AREA_COUNT] = {
    AREA_RANDOM, AREA_MINES, AREA_JUNGLE, AREA_ICE_CAVES, AREA_TEMPLE, AREA_HELL
};
static int32_t AreaDisplaySlot(int32_t area) {
    for (int i = 0; i < AREA_COUNT; i++) {
        if (AREA_DISPLAY_ORDER[i] == area) return i;
    }
    return 0;
}

static bool g_endlessMode = false;
static int32_t g_endlessArea = AREA_RANDOM; // Request: "make random the first endless mode option"
// Request: "selecting a new area in endless mode while paused... you
// are still playing mines but the pbs start counting for jungle even
// though youre not in jungle yet" - g_endlessArea is the SELECTOR's
// pending choice (used for display/preview and the +0x44734C
// redirect-target for the next reset/death - see EngageEndlessArea's
// own comment on deferred warps), while g_endlessActiveArea is
// whichever area is ACTUALLY being played/counted right now. They only
// get synced together at the moment a warp genuinely happens -
// immediately in EngageEndlessArea when allowWarp is true, or at the
// death/Quick-Restart edge (see g_endlessLevelsCompleted's own reset
// site) for the deferred case. Everything that counts/attributes live
// progress (the door-exit loop-back check and PB record below) uses
// this, not g_endlessArea.
static int32_t g_endlessActiveArea = AREA_MINES;
// Request: "add an extra area for endless mode called 'random' and it
// just randomly picks one of the 5 areas" - g_endlessActiveArea (the PB
// bucket/"what's actually being counted" above) can now be AREA_RANDOM
// itself, but AREA_START/AREA_END have no real entry for that index -
// this holds whichever REAL area (0..AREA_COUNT_REAL-1) actually got
// rolled, and is what level generation (warp targets, the door-exit
// loop-back check, the +0x44734C redirect) reads instead. Equals
// g_endlessActiveArea whenever that isn't AREA_RANDOM. Rolled once, at
// the same point g_endlessActiveArea itself gets set (EngageEndlessArea
// when allowWarp is true) - not re-rolled on every subsequent death/
// Quick-Restart within the same attempt, same as every other area
// already sticks with one target across deaths.
static int32_t g_endlessActiveRealArea = AREA_MINES;
// Request: "also make the world number 7" - the native Pro HUD's own
// world-digit display (see InstallEndlessHudDigitHooks) is raw hand-
// patched assembly that does "MOV EAX,[this]; INC EAX" - previously
// pointed straight at g_endlessArea (so it only ever showed area+1,
// 1..5). Random's world number (7) doesn't follow that same "+1"
// pattern at all, so this holds AREA_WORLD_NUM[g_endlessArea]-1 instead,
// kept in sync wherever g_endlessArea changes, letting that same raw
// INC produce the correct final number for any area, sequential or not.
static int32_t g_endlessWorldNumMinusOne = 0;
// How many door-exits have happened since entering endless mode for the
// CURRENT attempt - 0 means still on the area's own first level. Display
// level = AREA_WORLD_NUM-1 + this count (so Mines: 0->1-1, 3->1-4, 4->1-5,
// ...), uniformly handling both normal in-area progress and looped-past-
// the-end counting with the same single counter.
static int32_t g_endlessLevelsCompleted = 0;
// Furthest g_endlessLevelsCompleted ever reached per area, across deaths
// within this play session (in-memory only for now - not yet saved to
// disk across game restarts).
static int32_t g_endlessBestDepth[AREA_COUNT] = {0, 0, 0, 0, 0};

// Forward declaration - full definition (and the reverse-engineering
// notes behind it) is further down, near the other global_state-writing
// helpers; EngageEndlessArea below needs to call it before that point.
static void SetEndlessBannerText(uint32_t globalState);
// Forward declaration - full definition is near CallInnerWarpFunction/
// CallResetFlagsFunction further down (it calls both); EngageEndlessArea
// and others need it before that point. See its own comment near the
// definition.
static void ContinueRandomRunPastEnding(uintptr_t moduleBase, uint32_t globalState);

// Olmec practice sub-mode: toggled via the Olmec icon shown in place of
// the item panel while in practice mode (see DrawOlmecIcon). While on,
// death/reset warps to Olmec instead of 1-1.
static bool g_olmecMode = false;
static const int32_t OLMEC_LEVEL = 0xF; // confirmed via specs.dll's own "Olmec" level-select button
static const int32_t YAMA_LEVEL = 0x13; // 5-4 - confirmed the same way: specs.dll's "Hell" world's own "Yama" button
// Request: "make yama at 7-50, and olmec at 7-99. yama exit leads to 7-51,
// olmec ends the game" - two fixed capstone depths within world-7 Random
// mode's own virtual level counter (see g_endlessLevelsCompleted), checked
// at the door-exit handler right below where every other depth gets a
// freshly-rolled real area instead.
static const int32_t RANDOM_YAMA_DEPTH = 50;
static const int32_t RANDOM_OLMEC_DEPTH = 99;
// Request: "add a final time pb if olmec is beating, making the PB
// 7-99. and saving the final timer time to pb" - fastest real clock
// time (ms) a depth-99 Olmec clear has ever been reached in, merged
// with g_state->endless_best_olmec_time_ms_seed in TickPracticeMode the
// same way g_endlessBestDepth is. 0 means no record yet.
static int64_t g_endlessBestOlmecTimeMs = 0;
// Which boss death/reset returns to while boss-practice mode is engaged -
// set directly by whichever of the two boss icons (Olmec/Yama, shown
// side by side - see DrawBossIcons) was last clicked.
static int32_t g_bossTarget = 0; // set to OLMEC_LEVEL/YAMA_LEVEL on first use
static bool g_olmecFastForwarding = false; // set by TickPracticeMode, read by HookedEndScene to blank the screen

// Was two live-tunable in-panel sliders - removed per request ("remove
// the settle and blank frames sliders") once good values were found by
// hand; kept as plain fixed values so RunLevelLoadBurst/TickPracticeMode
// (which still read them) don't need their own changes.
static int g_burstSettleTicks = 8;
static int g_settleBlankFrames = 35;

// Visual cover for the post-warp settle drift RunLevelLoadBurst's own
// tick-burst can't accelerate - live capture (tools/camera_warp_probe.py)
// showed the player entity's own x/y keep changing for ~2-3 REAL seconds
// after the burst already returned, and neither more burst ticks nor a
// real-time Sleep-paced wait inside the burst (tried and reverted) fixed
// it; confirmed NOT vanilla behavior either (plain Quick Restart doesn't
// show this), so it's specific to our own warp recipe somehow, not just
// something to wait out. Request: "keeping the screen dark until after
// the settle ticks might help" - let real frames actually play out (so
// whatever drives the drift, evidently tied to real elapsed/render time
// rather than tick count, can actually progress), just hidden behind a
// plain blackout (see HookedEndScene) instead of shown raw. Armed by
// RunLevelLoadBurst right after it hands control back; cleared once the
// entity's own position holds steady for several consecutive REAL
// frames - checked every frame in TickPracticeMode, not inside any
// burst. UPDATE: the "stable for N frames" exit doesn't work - the
// entity sits frozen at the raw spawn point for ~1.1s BEFORE the real
// drift even starts, which already reads as "stable" and released the
// blanking too early. Fixed duration instead (see TickPracticeMode),
// using its own live-tunable slider (g_settleBlankFrames) - a flat 5s
// cap was way more than the actual ~0.5s of movement needed covering.
// Also force-locks sub_state for the duration (request: "inputs should
// be locked during this time"), reusing the same field Olmec/Yama's own
// intro lock uses to block player input/control.
static bool g_settleBlanking = false;
static int g_settleBlankingFrameCount = 0;

// Switching directly from Olmec to Yama (or back) crashes - confirmed
// via a Windows crash dump: STATUS_INVALID_CRUNTIME_PARAMETER inside
// _itow_s/_xtow_s, almost certainly the HUD's world/level number text
// formatting choking on some bit of per-world state our warp recipe
// doesn't touch (the real "go to world X level Y" dispatcher writes
// nothing extra for either Olmec's or Yama's own command, so it's not a
// single missing flag we can just copy in). Routing through 1-1 first -
// a target this mod has been warping to constantly all session without
// issue - avoids whatever specific Olmec<->Yama transition triggers it,
// without needing to find the exact field.
static bool g_pendingBossWarpAfterReset = false;
static int32_t g_pendingBossWarpTarget = 0;
// Request: "add a return to 1-1 button" - same bounce-through-1-1
// mechanism as the pair above, see its own check site (near
// g_pendingBossWarpAfterReset's) and ClickReturnTo1x1.
static bool g_pendingReturnTo1x1 = false;

// Was a function-local static inside TickPracticeMode - moved to file
// scope so OnMouseDown can also see it (see its own guard against
// clicking during the death-reset settle window right below).
static DWORD g_lastWarpTick = 0;
// Tracks the previous frame's screenState purely to edge-detect a fresh
// door-exit (screenState newly becoming 11), as opposed to it merely
// still reading 11 on a later frame - see TickPracticeMode's door-exit
// gate for why this needs to be a true edge-trigger (zero latency) rather
// than any kind of wait. -1 is a sentinel no real screenState ever is.
static int32_t g_lastDoorExitScreenState = -1;
// Temporary diagnostics (not part of the shipped feature) - counts how
// many times each branch actually ran, read externally via pymem, so we
// don't have to rely on catching a transient value through external
// polling (screenState==11 only exists for a single frame - these
// persist). Also records the live level field read live and at the
// moment the door-exit branch runs, to compare against what banner vs
// HUD end up showing.
static int32_t g_diagDoorExitBranchRuns = 0;
static int32_t g_diagDeathResets = 0;
static int32_t g_diagLastExitingLevel = -1;
static int32_t g_diagLastBurstMs = -1; // temporary - how long the single-burst Olmec/Yama lock-skip actually took
static int32_t g_diagLastBurstTicks = -1;

// Practice mode: instant level warp. global_state is a pointer stored
// at this static offset (same as shop_patch.py's GLOBAL_STATE_OFFSET).
//
// This entire mechanism was rebuilt from scratch by reverse-engineering
// exactly what Specs HD's own level-select grid does (ghidra_specs_proj,
// specs.dll FUN_100663c0), instead of guessing at a hand-rolled
// outer+inner call combo with manual sub-state fixups (the earlier
// approach, which caused a cascade of bugs: double-advancing levels,
// getting stuck in a loading loop, and - worst - forcibly writing
// +0x445BE0, a field that lives INSIDE the persisted save blob
// (global_state+0x4459c8..+0x4466a0) and turned out to be the "journal
// pages unlocked" counter, which is why Yang's intro journal kept
// reappearing even across full game restarts).
//
// The real recipe, lifted directly from specs.dll's decompiled "Next
// Level" / per-level-button handlers:
//   1. Call FUN_00464ee0 (INNER_WARP_FN_RVA) exactly ONCE, ESI-implicit
//      convention (ESI = global_state).
//   2. To land on a SPECIFIC level (e.g. 1-1 on death), overwrite
//      +0x4405d4 with the target level index AFTER that call (specs'
//      own level-select buttons do this - 0 = world 1-1, confirmed by
//      specs' own "Mines" world header having its first level button
//      set this field to 0). To just advance naturally (door exit),
//      don't touch +0x4405d4 at all - leave whatever the engine already
//      precomputed there alone.
//   3. Set +0x58 (screen_state) = 1 (Loading1) and nothing else - no
//      sub_state/+0x54/+0xC0 fixups, no +0x445BE0 write. The engine's
//      own normal per-frame state machine drives the rest from there,
//      exactly like a real door transition would.
//
// MUST be called synchronously on the game's own thread (i.e. from
// inside HookedEndScene below) - an earlier attempt called the inner
// function via CreateRemoteThread from an external Python process
// instead, which races against the game's own main thread still running
// its own frame logic concurrently; confirmed live that this alone
// corrupts state badly enough to crash later, even with a cooldown
// preventing any literal re-entrancy.
static const uintptr_t GLOBAL_STATE_STATIC_OFFSET = 0x15446C;
// Camera object pointer - found the same way as global_state, via
// decompiling specs.dll's own pointer-resolve function (FUN_1006e690):
// DAT_1010aa20 = *(moduleBase + 0x154510), a separate static slot from
// global_state's own 0x15446C. camera_x/camera_y live at +0x0/+0x4 on
// the object itself (specs.dll FUN_10069bf0's own "camera_x"/"camera_y"
// drag-floats).
static const uintptr_t CAMERA_STATIC_OFFSET = 0x154510;

typedef HRESULT(STDMETHODCALLTYPE* EndScene_t)(IDirect3DDevice9*);
static EndScene_t oEndScene = nullptr;

struct Vertex {
    float x, y, z, rhw;
    DWORD color;
    float u, v;
};
static const DWORD FVF = D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1;

// ---------------------------------------------------------------------
// Text-to-texture rendering (used for the watermark and all panel text)
// ---------------------------------------------------------------------

// Renders white-on-black text into memDC/returns per-pixel coverage
// (0..255) as a standalone grayscale buffer - letting callers composite
// it as alpha however they like (e.g. with a shadow pass underneath)
// instead of fighting over the same RGB channel GDI text drawing uses.
static void RenderGlyphCoverage(HDC memDC, HFONT font, const wchar_t* text, int w, int h,
                                 int offsetX, int offsetY, uint8_t* outCoverage) {
    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(memDC, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HBITMAP oldBmp = (HBITMAP)SelectObject(memDC, dib);
    HFONT oldFont = (HFONT)SelectObject(memDC, font);
    memset(bits, 0, (size_t)w * h * 4);

    SetBkMode(memDC, TRANSPARENT);
    SetTextColor(memDC, RGB(255, 255, 255));
    RECT rect = {offsetX, offsetY, w, h};
    DrawTextW(memDC, text, -1, &rect, DT_LEFT | DT_TOP | DT_SINGLELINE);

    uint32_t* px = (uint32_t*)bits;
    for (int i = 0; i < w * h; i++) {
        outCoverage[i] = (uint8_t)((px[i] >> 16) & 0xFF); // R==G==B for white-on-black text
    }

    SelectObject(memDC, oldFont);
    SelectObject(memDC, oldBmp);
    DeleteObject(dib);
}

// General-purpose text texture: measures the text, renders it (optional
// drop shadow), and uploads a premultiplied-alpha D3D9 texture sized
// exactly to fit. Caller owns the returned texture (Release() it).
static IDirect3DTexture9* CreateTextTexture(IDirect3DDevice9* device, const wchar_t* text,
                                             int fontHeight, int fontWeight, bool shadow,
                                             int* outW, int* outH, bool extraBold = false) {
    HDC screenDC = GetDC(nullptr);
    HFONT font = CreateFontW(
        fontHeight, 0, 0, 0, fontWeight, FALSE, FALSE, FALSE,
        ANSI_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Consolas");
    HDC memDC = CreateCompatibleDC(screenDC);
    HFONT oldFont = (HFONT)SelectObject(memDC, font);

    SIZE sz;
    GetTextExtentPoint32W(memDC, text, (int)wcslen(text), &sz);
    SelectObject(memDC, oldFont);

    const int SHADOW_OFFSET = shadow ? 3 : 0;
    const int PAD = 6;
    int w = sz.cx + PAD * 2 + SHADOW_OFFSET;
    int h = sz.cy + PAD * 2 + SHADOW_OFFSET;

    auto mainCoverage = std::make_unique<uint8_t[]>((size_t)w * h);
    RenderGlyphCoverage(memDC, font, text, w, h, PAD, PAD, mainCoverage.get());

    // FW_HEAVY (900) is already GDI's heaviest standard weight - this
    // thickens strokes further by 1px via a cheap max-filter dilation
    // (poor man's faux-bold), for callers that still want bolder than
    // that.
    if (extraBold) {
        auto dilated = std::make_unique<uint8_t[]>((size_t)w * h);
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                uint8_t best = mainCoverage[y * w + x];
                if (x + 1 < w) best = max(best, mainCoverage[y * w + x + 1]);
                if (x > 0) best = max(best, mainCoverage[y * w + x - 1]);
                if (y + 1 < h) best = max(best, mainCoverage[(y + 1) * w + x]);
                if (y > 0) best = max(best, mainCoverage[(y - 1) * w + x]);
                dilated[y * w + x] = best;
            }
        }
        mainCoverage = std::move(dilated);
    }

    std::unique_ptr<uint8_t[]> shadowCoverage;
    if (shadow) {
        shadowCoverage = std::make_unique<uint8_t[]>((size_t)w * h);
        RenderGlyphCoverage(memDC, font, text, w, h, PAD + SHADOW_OFFSET, PAD + SHADOW_OFFSET, shadowCoverage.get());
    }

    auto bits = std::make_unique<uint32_t[]>((size_t)w * h);
    for (int i = 0; i < w * h; i++) {
        float a_main = mainCoverage[i] / 255.0f;
        float a_out = a_main;
        if (shadow) {
            float a_shadow = (shadowCoverage[i] / 255.0f) * 0.75f;
            a_out = a_main + a_shadow * (1.0f - a_main);
        }
        uint8_t premulWhite = (uint8_t)(a_main * 255.0f + 0.5f);
        uint8_t aOut = (uint8_t)(a_out * 255.0f + 0.5f);
        bits[i] = ((uint32_t)aOut << 24) | ((uint32_t)premulWhite << 16) |
                  ((uint32_t)premulWhite << 8) | premulWhite;
    }

    IDirect3DTexture9* tex = nullptr;
    HRESULT hr = device->CreateTexture(w, h, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tex, nullptr);
    if (SUCCEEDED(hr) && tex) {
        D3DLOCKED_RECT locked;
        tex->LockRect(0, &locked, nullptr, 0);
        for (int y = 0; y < h; y++) {
            memcpy((uint8_t*)locked.pBits + (size_t)y * locked.Pitch,
                   (uint8_t*)bits.get() + (size_t)y * w * 4, (size_t)w * 4);
        }
        tex->UnlockRect(0);
    }

    DeleteObject(font);
    DeleteDC(memDC);
    ReleaseDC(nullptr, screenDC);

    *outW = w;
    *outH = h;
    return tex;
}

// Draws a premultiplied-alpha text/sprite-style texture as a screen-space
// quad. premultipliedAlpha selects the matching blend factors.
static void DrawTexturedQuad(IDirect3DDevice9* device, IDirect3DTexture9* tex,
                              int x, int y, int w, int h, bool premultipliedAlpha, DWORD tint = 0xFFFFFFFF) {
    if (!tex) return;
    device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    device->SetRenderState(D3DRS_SRCBLEND, premultipliedAlpha ? D3DBLEND_ONE : D3DBLEND_SRCALPHA);
    device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    device->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
    device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    device->SetRenderState(D3DRS_LIGHTING, FALSE);
    device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    device->SetRenderState(D3DRS_FOGENABLE, FALSE);
    device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);

    device->SetTexture(0, tex);
    device->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
    device->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
    device->SetFVF(FVF);
    device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
    device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    device->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
    device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
    device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
    device->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
    device->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    device->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);

    const float hx = (float)x - 0.5f;
    const float hy = (float)y - 0.5f;
    Vertex verts[4] = {
        {hx,            hy,            0.0f, 1.0f, tint, 0.0f, 0.0f},
        {hx + w,        hy,            0.0f, 1.0f, tint, 1.0f, 0.0f},
        {hx,            hy + h,        0.0f, 1.0f, tint, 0.0f, 1.0f},
        {hx + w,        hy + h,        0.0f, 1.0f, tint, 1.0f, 1.0f},
    };
    device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, verts, sizeof(Vertex));
}

// Covers the whole back buffer in solid black - used to hide the visual
// fast-motion blur during the Olmec cutscene fast-forward (see
// g_olmecFastForwarding) instead of showing it sped up.
static void DrawFullScreenBlackout(IDirect3DDevice9* device) {
    D3DVIEWPORT9 vp;
    device->GetViewport(&vp);

    device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    device->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
    device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    device->SetRenderState(D3DRS_LIGHTING, FALSE);
    device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    device->SetRenderState(D3DRS_FOGENABLE, FALSE);
    device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    device->SetTexture(0, nullptr);
    device->SetFVF(FVF);
    device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
    device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
    device->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    device->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);

    const DWORD black = D3DCOLOR_ARGB(255, 0, 0, 0);
    const float w = (float)vp.Width, h = (float)vp.Height;
    Vertex verts[4] = {
        {-0.5f,      -0.5f,      0.0f, 1.0f, black, 0.0f, 0.0f},
        {w - 0.5f,   -0.5f,      0.0f, 1.0f, black, 0.0f, 0.0f},
        {-0.5f,      h - 0.5f,   0.0f, 1.0f, black, 0.0f, 0.0f},
        {w - 0.5f,   h - 0.5f,   0.0f, 1.0f, black, 0.0f, 0.0f},
    };
    device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, verts, sizeof(Vertex));
}

// Draws an opaque, axis-aligned solid-color rectangle - used to fully
// paint over the native level-title banner so our own persistent
// replacement is the only thing readable at that spot, rather than the
// two overlapping whenever the native one flashes up.
static void DrawSolidRect(IDirect3DDevice9* device, int x, int y, int w, int h, DWORD color) {
    device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    device->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
    device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    device->SetRenderState(D3DRS_LIGHTING, FALSE);
    device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    device->SetRenderState(D3DRS_FOGENABLE, FALSE);
    device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    device->SetTexture(0, nullptr);
    device->SetFVF(FVF);
    device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
    device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
    device->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    device->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);

    const float fx = (float)x - 0.5f, fy = (float)y - 0.5f;
    const float fw = (float)w, fh = (float)h;
    Vertex verts[4] = {
        {fx,      fy,      0.0f, 1.0f, color, 0.0f, 0.0f},
        {fx + fw, fy,      0.0f, 1.0f, color, 0.0f, 0.0f},
        {fx,      fy + fh, 0.0f, 1.0f, color, 0.0f, 0.0f},
        {fx + fw, fy + fh, 0.0f, 1.0f, color, 0.0f, 0.0f},
    };
    device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, verts, sizeof(Vertex));
}

// Draws a texture as a flat-colored silhouette: the texture's own alpha
// channel is kept as the shape mask, but its COLOR channels are
// replaced entirely by a solid color (SELECTARG2/diffuse), instead of
// modulating (multiplying) the texture's own colors by a tint - a white
// modulate tint is a no-op on color (multiplying by 1.0 changes
// nothing), which is why an earlier version of this just drew extra
// full-color copies of the sprite instead of an actual white silhouette.
static void DrawTextureSilhouette(IDirect3DDevice9* device, IDirect3DTexture9* tex,
                                   int x, int y, int w, int h, DWORD color, bool premultipliedAlpha) {
    device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    device->SetRenderState(D3DRS_SRCBLEND, premultipliedAlpha ? D3DBLEND_ONE : D3DBLEND_SRCALPHA);
    device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    device->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
    device->SetRenderState(D3DRS_LIGHTING, FALSE);
    device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    device->SetTexture(0, tex);
    device->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
    device->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
    device->SetFVF(FVF);
    device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
    device->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
    device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
    device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
    device->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
    device->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    device->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);

    const float hx = (float)x - 0.5f;
    const float hy = (float)y - 0.5f;
    Vertex verts[4] = {
        {hx,       hy,       0.0f, 1.0f, color, 0.0f, 0.0f},
        {hx + w,   hy,       0.0f, 1.0f, color, 1.0f, 0.0f},
        {hx,       hy + h,   0.0f, 1.0f, color, 0.0f, 1.0f},
        {hx + w,   hy + h,   0.0f, 1.0f, color, 1.0f, 1.0f},
    };
    device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, verts, sizeof(Vertex));
}

// Cheap "poor man's outline" for a sprite: draws a solid-color
// silhouette of the sprite offset in 8 directions, underneath wherever
// the caller draws the real sprite on top - the offset copies' edges
// poke out past the real sprite's edges just enough to form a thin
// ring, while the centre gets fully covered by the normal draw.
static void DrawTextureOutline(IDirect3DDevice9* device, IDirect3DTexture9* tex,
                                int x, int y, int w, int h, int thickness, DWORD color, bool premultipliedAlpha) {
    static const int DX[8] = {-1, 1, 0, 0, -1, -1, 1, 1};
    static const int DY[8] = {0, 0, -1, 1, -1, 1, -1, 1};
    for (int i = 0; i < 8; i++) {
        DrawTextureSilhouette(device, tex, x + DX[i] * thickness, y + DY[i] * thickness, w, h, color, premultipliedAlpha);
    }
}

// Flat-colored quad (panel background, hover highlight) - no texture.
static void DrawColorQuad(IDirect3DDevice9* device, int x, int y, int w, int h, DWORD color) {
    device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    device->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
    device->SetRenderState(D3DRS_LIGHTING, FALSE);
    device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    device->SetTexture(0, nullptr);
    device->SetFVF(FVF);
    device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
    device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);

    const float hx = (float)x - 0.5f;
    const float hy = (float)y - 0.5f;
    Vertex verts[4] = {
        {hx,            hy,            0.0f, 1.0f, color, 0.0f, 0.0f},
        {hx + w,        hy,            0.0f, 1.0f, color, 1.0f, 0.0f},
        {hx,            hy + h,        0.0f, 1.0f, color, 0.0f, 1.0f},
        {hx + w,        hy + h,        0.0f, 1.0f, color, 1.0f, 1.0f},
    };
    device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, verts, sizeof(Vertex));
}

// ---------------------------------------------------------------------
// Watermark
// ---------------------------------------------------------------------

static IDirect3DTexture9* g_watermarkTex = nullptr;
static int g_watermarkW = 0, g_watermarkH = 0;
static int g_watermarkX = 0, g_watermarkY = 0; // last drawn position - read by the arrow hit-test rects below
static PanelMode g_watermarkLastMode = MODE_SHOP; // detects the mode change so the text texture gets regenerated

// Raised from the original 50 to make room for the endless PB label
// drawn just under this text (see DrawEndlessPbLabel) - at 50 its own
// bottom edge was only ~50px above the backbuffer's bottom, nowhere near
// enough room for another line of text below it without running off
// screen. Applies to every mode uniformly (not just while the PB label
// is actually showing) so the watermark doesn't jump position when
// switching modes.
static const int WATERMARK_BOTTOM_MARGIN = 115;

static void DrawWatermark(IDirect3DDevice9* device) {
    if (!g_watermarkTex || g_watermarkLastMode != g_mode) {
        if (g_watermarkTex) {
            g_watermarkTex->Release();
            g_watermarkTex = nullptr;
        }
        const char* text = ShopModeWatermarkText();
        std::wstring wtext(text, text + strlen(text));
        g_watermarkTex = CreateTextTexture(device, wtext.c_str(), 64, FW_HEAVY, true, &g_watermarkW, &g_watermarkH);
        g_watermarkLastMode = g_mode;
    }
    if (!g_watermarkTex) return;

    IDirect3DSurface9* backbuffer = nullptr;
    if (FAILED(device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &backbuffer)) || !backbuffer) {
        return;
    }
    D3DSURFACE_DESC desc;
    backbuffer->GetDesc(&desc);
    backbuffer->Release();

    int x = ((int)desc.Width - g_watermarkW) / 2;
    int y = (int)desc.Height - g_watermarkH - WATERMARK_BOTTOM_MARGIN;
    g_watermarkX = x;
    g_watermarkY = y;

    IDirect3DStateBlock9* stateBlock = nullptr;
    device->CreateStateBlock(D3DSBT_ALL, &stateBlock);
    DrawTexturedQuad(device, g_watermarkTex, x, y, g_watermarkW, g_watermarkH, true);
    if (stateBlock) {
        stateBlock->Apply();
        stateBlock->Release();
    }
}

// Anti-cheat money watermark - NOT a mod-drawn overlay (an earlier,
// wrong attempt covered the real digits with a black box and redrew our
// own font over them - rejected per "i want to use the vanilla game UI
// just shifted", and rightly so: a different font is the opposite of
// sneaky). This instead patches the REAL game code that draws the gold
// counter, so the vanilla rendering itself just lands further right -
// pixel-identical to normal, just offset.
//
// Found via Ghidra: FUN_004b5a80 (the money/timer HUD draw routine,
// confirmed live by cross-referencing every function touching the money
// field at globalState+0x44592c) ends with the text already formatted
// (__itow_s) and about to be drawn:
//   004b5ca7: FLD dword ptr [0x00535b28]   <- native X position
//   004b5cad: MOV EDI,ESI
//   004b5caf: FSTP dword ptr [ESP]         <- stored as FUN_004ebd90's X arg
//   004b5cb3: CALL FUN_004ebd90            <- the actual draw call
// _DAT_00535b28 is a SHARED layout constant (confirmed 23 other call
// sites across the HUD all reference the same address for their own,
// unrelated X positions) - patching that data value directly would shift
// every one of them, not just the money counter. Patching the CODE at
// this one call site instead (steal the 6-byte FLD, replay it then add
// our own shift, jump back) only affects this exact draw.
static bool g_moneyHudXHookInstalled = false;
// Calibrated empirically via a live-tune hotkey (since this axis' units
// are NOT 1:1 with backbuffer pixels - 50 or even 500 units reads very
// differently on screen than you'd expect from a "pixels" name). 1.0f is
// the smallest nonzero step and was already enough to be visible as a
// deliberate shift without looking broken.
static float g_moneyHudXShift = 1.0f;

// _DAT_00535b28 as seen in Ghidra is an absolute VA under the default
// 0x00400000 preferred image base. The live process is ASLR-relocated
// (confirmed via scratchpad_money_hook.log: live bytes were 28 5B EC 00,
// i.e. runtime address 0x00EC5B28, not 0x00535B28 - same delta the loader
// applies to every other absolute reference, same as how
// GLOBAL_STATE_STATIC_OFFSET/DEVICE_PTR_OFFSET elsewhere in this file are
// stored as RVAs-from-0x400000 and rebuilt via moduleBase + offset, not as
// raw Ghidra literals). Must do the same here instead of hardcoding the
// Ghidra VA directly.
static const uintptr_t MONEY_HUD_DATA_RVA = 0x00535b28 - 0x00400000;

static void RestoreMoneyHudXHook(uintptr_t moduleBase) {
    if (!g_moneyHudXHookInstalled) return;
    g_moneyHudXHookInstalled = false;
    uint8_t expected[6] = {0xD9, 0x05, 0, 0, 0, 0};
    { uint32_t a = static_cast<uint32_t>(moduleBase + MONEY_HUD_DATA_RVA); memcpy(expected + 2, &a, 4); }
    uint8_t* hookAddr = reinterpret_cast<uint8_t*>(moduleBase + 0xB5CA7);
    DWORD oldProtect;
    if (VirtualProtect(hookAddr, 6, PAGE_EXECUTE_READWRITE, &oldProtect)) {
        memcpy(hookAddr, expected, 6);
        DWORD unused;
        VirtualProtect(hookAddr, 6, oldProtect, &unused);
    }
}

static void InstallMoneyHudXHook(uintptr_t moduleBase) {
    if (g_moneyHudXHookInstalled) return;
    g_moneyHudXHookInstalled = true;

    const uintptr_t HOOK_RVA = 0xB5CA7;
    const uintptr_t RESUME_RVA = 0xB5CAD; // hook + 6 (stolen instruction length)
    uint8_t* hookAddr = reinterpret_cast<uint8_t*>(moduleBase + HOOK_RVA);
    uintptr_t resumeAddr = moduleBase + RESUME_RVA;
    uint32_t dataAddr = static_cast<uint32_t>(moduleBase + MONEY_HUD_DATA_RVA);

    uint8_t expected[6] = {0xD9, 0x05, 0, 0, 0, 0};
    memcpy(expected + 2, &dataAddr, 4);
    if (memcmp(hookAddr, expected, 6) != 0) {
        g_moneyHudXHookInstalled = false;
        FILE* f = fopen("C:\\Users\\spala\\Desktop\\Claude\\Autotrader\\shop_forcer\\scratchpad_money_hook.log", "a");
        if (f) {
            fprintf(f, "bail: bytes at %p were %02X %02X %02X %02X %02X %02X (expected D9 05 %02X %02X %02X %02X)\n",
                    (void*)hookAddr, hookAddr[0], hookAddr[1], hookAddr[2], hookAddr[3], hookAddr[4], hookAddr[5],
                    expected[2], expected[3], expected[4], expected[5]);
            fclose(f);
        }
        return; // different game build than expected - bail out, don't risk corrupting unrelated code
    }

    void* cave = VirtualAlloc(nullptr, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!cave) {
        g_moneyHudXHookInstalled = false;
        return;
    }
    uint8_t* c = reinterpret_cast<uint8_t*>(cave);
    int off = 0;

    // FLD dword ptr [dataAddr] - replay the stolen instruction unchanged
    c[off++] = 0xD9; c[off++] = 0x05;
    { uint32_t a = dataAddr; memcpy(c + off, &a, 4); off += 4; }

    // FADD dword ptr [&g_moneyHudXShift] - add our shift, still on the FPU stack
    c[off++] = 0xD8; c[off++] = 0x05;
    { uint32_t a = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&g_moneyHudXShift)); memcpy(c + off, &a, 4); off += 4; }

    // JMP resumeAddr
    c[off] = 0xE9;
    int32_t rel = static_cast<int32_t>(resumeAddr - (reinterpret_cast<uintptr_t>(c) + off + 5));
    memcpy(c + off + 1, &rel, 4);
    off += 5;

    DWORD oldProtect;
    if (VirtualProtect(hookAddr, 6, PAGE_EXECUTE_READWRITE, &oldProtect)) {
        hookAddr[0] = 0xE9;
        int32_t hookRel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(cave) - (reinterpret_cast<uintptr_t>(hookAddr) + 5));
        memcpy(hookAddr + 1, &hookRel, 4);
        DWORD unused;
        VirtualProtect(hookAddr, 6, oldProtect, &unused);
        FILE* f = fopen("C:\\Users\\spala\\Desktop\\Claude\\Autotrader\\shop_forcer\\scratchpad_money_hook.log", "a");
        if (f) {
            fprintf(f, "installed: hookAddr=%p cave=%p shift=%.1f\n", (void*)hookAddr, cave, g_moneyHudXShift);
            fclose(f);
        }
    }
}

// Reminder text shown only on the death/tally screen while boss-practice
// OR endless mode is on, since the real buttons there ("Quick Restart" /
// "Continue Adventure") now do something different from their normal
// meaning (see ApplyLockedItems' +0x44734C write) with no change to
// their actual on-screen labels - those are rendered by a part of the
// game's own UI this mod doesn't touch, so this draws a separate line
// explaining the current mapping instead of trying to relabel the real
// buttons. Takes a plain target name (boss name or area name) rather
// than a boss-specific int so both modes can share the same cache/draw
// code.
static IDirect3DTexture9* g_deathHintTex = nullptr;
static int g_deathHintW = 0, g_deathHintH = 0;
static char g_deathHintTargetName[32] = ""; // which target the cached text names

static void DrawDeathScreenHint(IDirect3DDevice9* device, const char* targetName) {
    if (!g_deathHintTex || strcmp(g_deathHintTargetName, targetName) != 0) {
        if (g_deathHintTex) {
            g_deathHintTex->Release();
            g_deathHintTex = nullptr;
        }
        char buf[128];
        snprintf(buf, sizeof(buf), "Quick Restart -> %s   |   Continue -> 1-1", targetName);
        std::wstring wtext(buf, buf + strlen(buf));
        g_deathHintTex = CreateTextTexture(device, wtext.c_str(), 32, FW_HEAVY, true, &g_deathHintW, &g_deathHintH);
        strcpy_s(g_deathHintTargetName, targetName);
    }
    if (!g_deathHintTex) return;

    IDirect3DSurface9* backbuffer = nullptr;
    if (FAILED(device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &backbuffer)) || !backbuffer) {
        return;
    }
    D3DSURFACE_DESC desc;
    backbuffer->GetDesc(&desc);
    backbuffer->Release();

    int x = ((int)desc.Width - g_deathHintW) / 2;
    int y = 50;

    IDirect3DStateBlock9* stateBlock = nullptr;
    device->CreateStateBlock(D3DSBT_ALL, &stateBlock);
    DrawTexturedQuad(device, g_deathHintTex, x, y, g_deathHintW, g_deathHintH, true);
    if (stateBlock) {
        stateBlock->Apply();
        stateBlock->Release();
    }
}

// OFF per explicit user instruction - this box was sitting directly on
// top of (blocking) the real native persistent level readout the user
// is actually trying to get working (a Pro-HUD element under the
// timer, separate from the transient transition banner - confirmed live
// via a screenshot taken with this box off: a plain dark panel sits
// there in completely vanilla, non-endless gameplay). Re-enabling this
// was my own mistake, not something asked for - don't flip it back on
// without being told to.
static const bool ENDLESS_HUD_VISIBLE = false;

// Endless-area HUD - shown continuously (not just on death) while
// g_endlessMode is on, since the whole point is a running "how deep am
// I" readout, not just a one-off reminder like the boss death hint.
// Virtual level is purely a display convention (see g_endlessLevelsCompleted's
// own comment) - 1 + levelsCompleted within the area's own world number.
static IDirect3DTexture9* g_endlessHudTex = nullptr;
static int g_endlessHudW = 0, g_endlessHudH = 0;
static int32_t g_endlessHudArea = -1;
static int32_t g_endlessHudLevelsCompleted = -1;

// Vertical position - up on the HUD itself (level with the money/timer
// readout in the top-right corner) rather than down at the native level-
// transition banner's own spot (where this sat before): measured off a
// live capture of that money/timer row's white text, y=109..168 on a
// 1180px-tall backbuffer, center ~138.5, i.e. 0.117 of backbuffer
// height. Expressed as a fraction of the backbuffer's own dimensions
// (not a hardcoded pixel row) so it still lands in the right spot at
// whatever resolution the game is actually running - same convention
// PANEL_X/Y use their own live-capture measurements for. Horizontally
// still right-anchored flush to the edge, same as the money/timer
// readout it now sits level with (and as the transition banner did too).
static const float ENDLESS_HUD_Y_FRACTION = 0.117f;
static const int ENDLESS_HUD_Y_NUDGE = 38; // moved lower per user feedback (10, then 50, then up 12 to 38)
static const int ENDLESS_HUD_RIGHT_MARGIN = 200; // moved left 200px per user feedback

static void DrawEndlessHud(IDirect3DDevice9* device, int32_t area, int32_t levelsCompleted) {
    if (!g_endlessHudTex || g_endlessHudArea != area || g_endlessHudLevelsCompleted != levelsCompleted) {
        if (g_endlessHudTex) {
            g_endlessHudTex->Release();
            g_endlessHudTex = nullptr;
        }
        char buf[64];
        snprintf(buf, sizeof(buf), "Endless %s %d-%d",
                 AREA_NAMES[area], AREA_WORLD_NUM[area], levelsCompleted + 1);
        std::wstring wtext(buf, buf + strlen(buf));
        g_endlessHudTex = CreateTextTexture(device, wtext.c_str(), 34, FW_HEAVY, true, &g_endlessHudW, &g_endlessHudH);
        g_endlessHudArea = area;
        g_endlessHudLevelsCompleted = levelsCompleted;
    }
    if (!g_endlessHudTex) return;

    IDirect3DSurface9* backbuffer = nullptr;
    if (FAILED(device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &backbuffer)) || !backbuffer) {
        return;
    }
    D3DSURFACE_DESC desc;
    backbuffer->GetDesc(&desc);
    backbuffer->Release();

    // Opaque bar hugging the text with padding, right-anchored flush to
    // the backbuffer edge rather than centered - this is what blocks the
    // native money/timer readout it now sits level with, so only one
    // "what's going on up here" readout is visible at a time instead of
    // the two overlapping.
    const int BAR_PAD_X = 24, BAR_PAD_Y = 14;
    int centerY = (int)(desc.Height * ENDLESS_HUD_Y_FRACTION) + ENDLESS_HUD_Y_NUDGE;
    int textY = centerY - g_endlessHudH / 2;
    int barW = g_endlessHudW + BAR_PAD_X * 2;
    int barX = (int)desc.Width - ENDLESS_HUD_RIGHT_MARGIN - barW;
    int barY = textY - BAR_PAD_Y;
    int barH = g_endlessHudH + BAR_PAD_Y * 2;
    int textX = barX + BAR_PAD_X;

    IDirect3DStateBlock9* stateBlock = nullptr;
    device->CreateStateBlock(D3DSBT_ALL, &stateBlock);
    DrawSolidRect(device, barX, barY, barW, barH, D3DCOLOR_ARGB(255, 0, 0, 0));
    DrawTexturedQuad(device, g_endlessHudTex, textX, textY, g_endlessHudW, g_endlessHudH, true);
    if (stateBlock) {
        stateBlock->Apply();
        stateBlock->Release();
    }
}

// Mode-switch arrows flanking the watermark text - clicking either one
// toggles between "SHOPMOD v0.1" (shop-forcing panel visible) and
// "Practice Mode" (panel hidden, instant warp-on-exit active instead).
// Only two modes exist, so left and right do the same thing; drawn as
// a pair to match the existing shop-variant switcher's own visual
// language (see LeftArrowRect/RightArrowRect). Sized to match the
// panel's own arrows (ARROW_TRI_W/ARROW_TRI_H, defined further down)
// rather than the watermark text's own (much taller) height.
static const int WATERMARK_ARROW_GAP = 14;
static const int WATERMARK_ARROW_W = 18, WATERMARK_ARROW_H = 25;
static RECT WatermarkLeftArrowRect() {
    int cy = g_watermarkY + (g_watermarkH - WATERMARK_ARROW_H) / 2;
    RECT r = {g_watermarkX - WATERMARK_ARROW_GAP - WATERMARK_ARROW_W, cy,
              g_watermarkX - WATERMARK_ARROW_GAP, cy + WATERMARK_ARROW_H};
    return r;
}
static RECT WatermarkRightArrowRect() {
    int cy = g_watermarkY + (g_watermarkH - WATERMARK_ARROW_H) / 2;
    int x0 = g_watermarkX + g_watermarkW + WATERMARK_ARROW_GAP;
    RECT r = {x0, cy, x0 + WATERMARK_ARROW_W, cy + WATERMARK_ARROW_H};
    return r;
}

// ---------------------------------------------------------------------
// Shared memory with the Python controller (see overlay_state.h)
// ---------------------------------------------------------------------

static HANDLE g_shm = nullptr;
static PanelState* g_state = nullptr;

static void InitSharedMemory() {
    g_shm = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(PanelState), PANEL_SHM_NAME);
    if (g_shm) {
        g_state = (PanelState*)MapViewOfFile(g_shm, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(PanelState));
    }
}

static void PushPanelState() {
    if (g_state) {
        g_state->generation++;
    }
}

// ---------------------------------------------------------------------
// Panel UI state and layout
// ---------------------------------------------------------------------

// Request: "add a third shop, exactly the same as shop 1 except with
// gloves" - same jetpack/teleporter/compass core as "Any% Shop", with
// bomb_box (the one slot not part of that core trio) swapped for
// climbing_gloves.
static const char* VARIANT_NAMES[VARIANT_COUNT] = {"Any% Shop", "No TP Any% Shop", "Gloves Any% Shop", "Mystery Box Shop"};
static const char* VARIANT_DEFAULT_ITEMS[VARIANT_COUNT][ITEMS_PER_VARIANT] = {
    {"jetpack", "teleporter", "compass", "bomb_box"},
    {"jetpack", "bomb_box", "mattock", "compass"},
    {"jetpack", "teleporter", "compass", "climbing_gloves"},
    {"jetpack", "mystery_box", "bomb_box", "compass"},
};
static const char* CAPE_TOGGLE_PARTNER(const char* name) {
    if (strcmp(name, "jetpack") == 0) return "cape";
    if (strcmp(name, "cape") == 0) return "jetpack";
    if (strcmp(name, "vlads_cape") == 0) return "jetpack"; // 2-click resolution undoes the 10-click easter egg
    return nullptr;
}

static int g_variantIdx = 0;
static char g_orders[VARIANT_COUNT][ITEMS_PER_VARIANT][ITEM_NAME_LEN];

static void InitPanelDefaults() {
    for (int v = 0; v < VARIANT_COUNT; v++) {
        for (int i = 0; i < ITEMS_PER_VARIANT; i++) {
            strcpy_s(g_orders[v][i], VARIANT_DEFAULT_ITEMS[v][i]);
        }
    }
}

static void PublishPanelState() {
    if (!g_state) return;
    strcpy_s(g_state->variant_name, VARIANT_NAMES[g_variantIdx]);
    for (int i = 0; i < ITEMS_PER_VARIANT; i++) {
        strcpy_s(g_state->item_ids[i], g_orders[g_variantIdx][i]);
    }
    g_state->practice_mode = (g_mode != MODE_SHOP) ? 1 : 0;
    PushPanelState();
}

// Layout (screen pixels, backbuffer space). No background box and no
// title row anymore - this is meant to read as part of the game's own
// HUD (health/bombs/ropes), not a separate floating panel, so it sits
// directly below those (measured off a live capture: they bottom out
// around y=165) at a similarly compact scale, with nothing boxing it
// in or labeling it as ours.
// PANEL_X aligned to the HUD's own heart icon - measured directly off
// a live capture (its red pixels start at x~202; the icon's own
// outline pushes its true left edge a few px earlier).
static const int PANEL_PAD = 10;
static const int ARROW_W = 34;
static const int ICON_W = 90, ICON_H = 78;
static const int SPRITE_MAX = 54;
static const int PANEL_W = PANEL_PAD * 2 + ARROW_W * 2 + ICON_W * ITEMS_PER_VARIANT;
static const int PANEL_H = ICON_H;
// Centered under the HUD's health/bomb/rope row. The earlier 330
// estimate was based on a capture where the rope counter was cut off
// at the crop edge (so its true right edge, and the row's true center,
// were both underestimated) - shifted right to compensate.
static const int HUD_ROW_CENTER_X = 400;
static const int PANEL_X = HUD_ROW_CENTER_X - PANEL_W / 2, PANEL_Y = 175;
static const int ROW_Y = PANEL_Y;
static const int ROW_X = PANEL_X + PANEL_PAD + ARROW_W;

static RECT LeftArrowRect() {
    RECT r = {PANEL_X + PANEL_PAD, ROW_Y, PANEL_X + PANEL_PAD + ARROW_W, ROW_Y + ICON_H};
    return r;
}
static RECT RightArrowRect() {
    int x0 = ROW_X + ICON_W * ITEMS_PER_VARIANT;
    RECT r = {x0, ROW_Y, x0 + ARROW_W, ROW_Y + ICON_H};
    return r;
}
static RECT SlotRect(int slot) {
    int x0 = ROW_X + slot * ICON_W;
    RECT r = {x0, ROW_Y, x0 + ICON_W, ROW_Y + ICON_H};
    return r;
}

// Olmec and Yama icons, shown side by side in the same panel bounds the
// item-order row above would use (the two are never shown at the same
// time - the item panel is hidden in practice mode, and vice versa).
static RECT OlmecIconRect() {
    RECT r = {PANEL_X, PANEL_Y, PANEL_X + PANEL_W / 2, PANEL_Y + PANEL_H};
    return r;
}
static RECT YamaIconRect() {
    RECT r = {PANEL_X + PANEL_W / 2, PANEL_Y, PANEL_X + PANEL_W, PANEL_Y + PANEL_H};
    return r;
}

// Request: "when youre on a boss in practice mode add a return to 1-1
// button under the bosses face" - see DrawReturnTo1x1Button/
// ReturnTo1x1ButtonRect/ClickReturnTo1x1.
static bool g_hoverReturnTo1x1 = false;
static IDirect3DTexture9* g_returnTo1x1Tex = nullptr;
static int g_returnTo1x1W = 0, g_returnTo1x1H = 0;

// centered under the WHOLE boss icon
// row (both faces share PANEL_X..PANEL_X+PANEL_W), not just whichever
// one is currently engaged, so its position never jumps when switching
// between Olmec and Yama. Only shown/clickable while g_olmecMode is
// true (see DrawPanel/OnMouseDown/OnMouseMove). Unlike the watermark
// text (whose width changes with g_mode), this button's text is fixed,
// so g_returnTo1x1W/H are set once at texture creation and this rect is
// fully computable any time, no per-frame position caching needed.
static const int RETURN_TO_1X1_GAP = 40; // request: "move the return to 1-1 some pixels down" (was 12)
static RECT ReturnTo1x1ButtonRect() {
    int x = PANEL_X + (PANEL_W - g_returnTo1x1W) / 2;
    int y = PANEL_Y + PANEL_H + RETURN_TO_1X1_GAP;
    RECT r = {x, y, x + g_returnTo1x1W, y + g_returnTo1x1H};
    return r;
}

// Request: "add the following icons. jetpack teleporter mattock paste
// ... clicking once makes them black and white ... selected ... full
// color and added to the players loadout." Four toggleable loadout
// icons, drawn in a row below the boss icons. ON = full color = granted
// every warp; OFF = grayscale = not granted. Indices match
// LOADOUT_JETPACK..LOADOUT_PASTE below.
//
// Request: "move the icons ... visible and usable only when warping to
// olmec" - gated (both drawing and click/hover handling) on g_olmecMode
// && g_bossTarget == OLMEC_LEVEL specifically, not Yama or plain
// practice - see DrawPanel/OnMouseDown/OnMouseMove.
// Request: "include the compass as a item down there too. remember its
// a passive like paste" - same worn-flag mechanism as paste/jetpack, not
// a held item, so it just joins this same toggle array.
enum LoadoutItem { LOADOUT_JETPACK = 0, LOADOUT_TELEPORTER = 1, LOADOUT_MATTOCK = 2, LOADOUT_PASTE = 3, LOADOUT_COMPASS = 4, LOADOUT_COUNT = 5 };
struct LoadoutToggle {
    const char* assetName;
    bool enabled;
};
// Defaults: jetpack/teleporter/compass on, mattock/paste off (paste
// default flipped per request: "it should be OFF by default"; compass
// defaults on to match its old always-forced behavior, now togglable
// instead of permanent).
static LoadoutToggle g_loadoutToggles[LOADOUT_COUNT] = {
    {"jetpack", true},
    {"teleporter", true},
    {"mattock", false},
    {"paste", false},
    {"compass", true},
};
static IDirect3DTexture9* g_loadoutTexColor[LOADOUT_COUNT] = {};
static IDirect3DTexture9* g_loadoutTexGray[LOADOUT_COUNT] = {};
static int g_loadoutTexW[LOADOUT_COUNT] = {}, g_loadoutTexH[LOADOUT_COUNT] = {};
static bool g_loadoutTexLoadAttempted[LOADOUT_COUNT] = {};
static bool g_hoverLoadout[LOADOUT_COUNT] = {};

// Originally Olmec-only per an earlier request - turned out to hide
// paste's own icon for Yama entirely ("theres no item loadout icons for
// yama even though there should be"), making it impossible to see or
// toggle. Active for either boss, then request: "include the same item
// icons and functionality from olmec/yama to practice mode" - extended
// to all of Practice Mode (g_olmecMode is itself only ever reachable
// while g_mode is already MODE_PRACTICE, so this covers both the plain
// and boss-practice sub-states with one check).
static bool LoadoutIconsActive() { return g_mode == MODE_PRACTICE; }

// Request: "the icons go under the 'practice mode' text on the bottom
// middle" - positioned off g_watermarkX/Y/W/H (the actual on-screen
// rect of that text, set every frame by DrawWatermark, which always
// runs earlier in the same frame - see HookedEndScene's draw order)
// rather than the boss-icon panel further up, same way
// DrawEndlessPbLabel already anchors itself to that text.
static const int LOADOUT_H = 80;
static const int LOADOUT_ICON_SLOT_W = 90;
static RECT LoadoutIconRect(int i) {
    int totalW = LOADOUT_ICON_SLOT_W * LOADOUT_COUNT;
    int startX = g_watermarkX + g_watermarkW / 2 - totalW / 2;
    int y = g_watermarkY + g_watermarkH + 10;
    RECT r = {startX + i * LOADOUT_ICON_SLOT_W, y, startX + (i + 1) * LOADOUT_ICON_SLOT_W, y + LOADOUT_H};
    return r;
}

// Endless-area selector: one area name at a time, cycled with the same
// left/right-arrow convention the shop panel's own variant switcher uses
// (LeftArrowRect/RightArrowRect + SwitchVariant) - literally the same
// two rects, reused here since Practice/Endless/Shop never show at the
// same time. The name itself is drawn centered in the middle span
// between them (ROW_X..ROW_X+ICON_W*ITEMS_PER_VARIANT), where the shop
// panel's own item slots would otherwise sit.
static RECT EndlessNameRect() {
    RECT r = {ROW_X, PANEL_Y, ROW_X + ICON_W * ITEMS_PER_VARIANT, PANEL_Y + PANEL_H};
    return r;
}

// The game's own Olmec-cutscene trigger check, as a patchable CMP
// instruction at Spelunky.exe+0xBE66D: "83 B9 D4 05 44 00 XX" decodes to
// CMP dword ptr [ECX+0x4405D4], XX (sign-extended) - i.e. it's comparing
// our own well-known level field against a small constant to decide
// whether to play the cutscene. Found by reverse-engineering specs.dll's
// own "Disable Olmec Cutscene" checkbox (FUN_10069bf0): checking it
// leaves the last byte as 0x99 (a negative value no real level index
// ever equals, so the comparison can never be true again); vanilla's own
// byte is whatever's on disk, read back and cached the first time this
// runs so it can be restored later.
//
// REMOVED FOR GOOD: 0x4be66d (CMP [ECX+0x4405d4],0x10 / JNZ past the
// SpawnEntity calls) is the EXACT comparison that gates Olmec's own
// boss/arena spawn - confirmed via direct disassembly, not just the
// decompiler's guess. Patching its immediate to make the comparison
// always-false (what this used to do) skips the spawn along with the
// cutscene, every time - there is no separate "cosmetic cutscene" bit to
// neuter here. specs.dll masked this during earlier testing because its
// own UI tick rewrites this same byte back to vanilla every frame
// whenever ITS checkbox is unchecked, silently fighting our patch back -
// so this looked like it worked whenever specs.dll happened to be loaded
// and broke reproducibly whenever it wasn't (or once specs' panel wasn't
// actively ticking). Our own warp recipe (forcing sub_state=0 and +0x54
// =0x16 directly in WarpToLevelViaSpecsButton) already skips the ~12s
// lock-in cutscene on its own, with the byte left untouched at vanilla -
// confirmed live, repeatedly, in a process with specs.dll never loaded
// at all. No patch needed.
static bool PtInRect(const RECT& r, int x, int y) {
    return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}


// ---------------------------------------------------------------------
// Sprite loading (GDI+ decodes the PNGs; assets_dir comes from Python
// via shared memory, since that's where the already-extracted sprite
// files live - see shop_forcer.py's ASSETS_DIR).
// ---------------------------------------------------------------------

struct Sprite {
    IDirect3DTexture9* tex = nullptr;
    int w = 0, h = 0;
};
static Sprite g_sprites[ITEM_COUNT];
static bool g_gdiplusStarted = false;
static ULONG_PTR g_gdiplusToken = 0;

static int ItemIndex(const char* name) {
    for (int i = 0; i < ITEM_COUNT; i++) {
        if (strcmp(name, ITEM_NAMES[i]) == 0) return i;
    }
    return -1;
}

// UI sounds - the real game's own menu-navigation clips (extracted from
// its allsounds.wad, same WAD-as-concatenated-files trick as the sprite
// extraction), played fire-and-forget via the plain Win32 PlaySound API
// (SND_ASYNC - doesn't block the render thread) rather than pulling in
// a real audio engine for two short one-shot clips.
static void PlayUiSound(const wchar_t* filenameNoExt) {
    if (!g_state) return;
    wchar_t wdir[MAX_PATH] = {0};
    MultiByteToWideChar(CP_ACP, 0, g_state->assets_dir, -1, wdir, MAX_PATH);
    wchar_t wpath[MAX_PATH];
    swprintf_s(wpath, L"%s\\%s.wav", wdir, filenameNoExt);
    PlaySoundW(wpath, NULL, SND_FILENAME | SND_ASYNC | SND_NODEFAULT);
}
static void PlayConfirmSound() { PlayUiSound(L"sfx_confirm"); }
static void PlaySecretSound() { PlayUiSound(L"sfx_secret"); } // the game's own "secret found" jingle
static void PlayToggleSound() { PlayUiSound(L"sfx_toggle"); } // the pause menu's "return to main menu" click
static void PlayWarpSound() { PlayUiSound(L"sfx_warp"); } // the game's own "shop_bells.wav" - boss-warp click

static IDirect3DTexture9* LoadPngTexture(IDirect3DDevice9* device, const wchar_t* filenameNoExt, int* outW, int* outH,
                                          bool grayscale = false) {
    if (!g_state) return nullptr;
    if (!g_gdiplusStarted) {
        Gdiplus::GdiplusStartupInput input;
        Gdiplus::GdiplusStartup(&g_gdiplusToken, &input, nullptr);
        g_gdiplusStarted = true;
    }

    wchar_t wdir[MAX_PATH] = {0};
    MultiByteToWideChar(CP_ACP, 0, g_state->assets_dir, -1, wdir, MAX_PATH);
    wchar_t wpath[MAX_PATH];
    swprintf_s(wpath, L"%s\\%s.png", wdir, filenameNoExt);

    Gdiplus::Bitmap bmp(wpath);
    if (bmp.GetLastStatus() != Gdiplus::Ok) {
        return nullptr;
    }
    int w = (int)bmp.GetWidth();
    int h = (int)bmp.GetHeight();
    if (w <= 0 || h <= 0) return nullptr;

    Gdiplus::BitmapData bmpData;
    Gdiplus::Rect rect(0, 0, w, h);
    if (bmp.LockBits(&rect, Gdiplus::ImageLockModeRead, PixelFormat32bppARGB, &bmpData) != Gdiplus::Ok) {
        return nullptr;
    }

    IDirect3DTexture9* tex = nullptr;
    HRESULT hr = device->CreateTexture(w, h, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tex, nullptr);
    if (SUCCEEDED(hr) && tex) {
        D3DLOCKED_RECT locked;
        tex->LockRect(0, &locked, nullptr, 0);
        for (int y = 0; y < h; y++) {
            uint8_t* dstRow = (uint8_t*)locked.pBits + (size_t)y * locked.Pitch;
            uint8_t* srcRow = (uint8_t*)bmpData.Scan0 + (size_t)y * bmpData.Stride;
            if (!grayscale) {
                memcpy(dstRow, srcRow, (size_t)w * 4);
            } else {
                // Request: toggled-off loadout icons render "black and
                // white" - true per-pixel luminance (not just a gray
                // tint), computed once here at load time and cached as
                // its own texture, rather than needing a pixel shader.
                for (int x = 0; x < w; x++) {
                    uint8_t b = srcRow[x * 4 + 0], g = srcRow[x * 4 + 1], r = srcRow[x * 4 + 2], a = srcRow[x * 4 + 3];
                    uint8_t lum = (uint8_t)((r * 30 + g * 59 + b * 11) / 100);
                    dstRow[x * 4 + 0] = lum;
                    dstRow[x * 4 + 1] = lum;
                    dstRow[x * 4 + 2] = lum;
                    dstRow[x * 4 + 3] = a;
                }
            }
        }
        tex->UnlockRect(0);
    }
    bmp.UnlockBits(&bmpData);

    *outW = w;
    *outH = h;
    return tex;
}

static void LoadSprite(IDirect3DDevice9* device, int itemIdx) {
    if (g_sprites[itemIdx].tex) return;
    wchar_t wname[64];
    MultiByteToWideChar(CP_ACP, 0, ITEM_NAMES[itemIdx], -1, wname, 64);
    g_sprites[itemIdx].tex = LoadPngTexture(device, wname, &g_sprites[itemIdx].w, &g_sprites[itemIdx].h);
}

// The OS-level cursor does not render at all in this game's
// exclusive-mode rendering (confirmed via GetCursorInfo showing no
// active cursor handle, and SetCursor/ShowCursor having no visible
// effect however applied), so a plain generic pointer has to be our own
// draw call too - this traces the classic Windows arrow cursor's
// silhouette (hotspot at the tip, vertex 0) as a filled fan, in white
// with a black outline (a slightly larger black copy drawn first).
static const POINT ARROW_SHAPE[] = {
    {0, 0}, {0, 16}, {4, 12}, {7, 19}, {9, 18}, {6, 11}, {12, 11},
};
static const int ARROW_SHAPE_COUNT = sizeof(ARROW_SHAPE) / sizeof(ARROW_SHAPE[0]);

static void DrawArrowFan(IDirect3DDevice9* device, int x, int y, float scale, DWORD color) {
    Vertex verts[ARROW_SHAPE_COUNT];
    for (int i = 0; i < ARROW_SHAPE_COUNT; i++) {
        verts[i] = {(float)x + ARROW_SHAPE[i].x * scale - 0.5f,
                    (float)y + ARROW_SHAPE[i].y * scale - 0.5f,
                    0.0f, 1.0f, color, 0.0f, 0.0f};
    }
    device->SetTexture(0, nullptr);
    device->SetFVF(FVF);
    device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
    device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
    device->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, ARROW_SHAPE_COUNT - 2, verts, sizeof(Vertex));
}

static void DrawCursorArrow(IDirect3DDevice9* device, int x, int y) {
    device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    device->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
    device->SetRenderState(D3DRS_LIGHTING, FALSE);
    device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);

    const float scale = 1.6f;
    DrawArrowFan(device, x, y, scale * 1.2f, D3DCOLOR_ARGB(255, 0, 0, 0));
    DrawArrowFan(device, x, y, scale, D3DCOLOR_ARGB(255, 255, 255, 255));
}

// Full filled triangles (not text glyphs) for the variant-switch
// arrows - drawn as flat-colored geometry, same technique as the
// cursor arrow's fan (DrawArrowFan) above, just 3 points instead of a
// fan since a single solid triangle needs nothing more.
static const int ARROW_TRI_W = 18, ARROW_TRI_H = 25;

static void DrawTriangleArrow(IDirect3DDevice9* device, int x, int y, int w, int h, bool pointLeft, DWORD color) {
    float x0 = (float)x - 0.5f, y0 = (float)y - 0.5f;
    Vertex verts[3];
    if (pointLeft) {
        verts[0] = {x0 + w, y0,        0.0f, 1.0f, color, 0.0f, 0.0f};
        verts[1] = {x0,     y0 + h / 2.0f, 0.0f, 1.0f, color, 0.0f, 0.0f};
        verts[2] = {x0 + w, y0 + h,    0.0f, 1.0f, color, 0.0f, 0.0f};
    } else {
        verts[0] = {x0,     y0,        0.0f, 1.0f, color, 0.0f, 0.0f};
        verts[1] = {x0 + w, y0 + h / 2.0f, 0.0f, 1.0f, color, 0.0f, 0.0f};
        verts[2] = {x0,     y0 + h,    0.0f, 1.0f, color, 0.0f, 0.0f};
    }
    device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    device->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
    device->SetRenderState(D3DRS_LIGHTING, FALSE);
    device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    device->SetTexture(0, nullptr);
    device->SetFVF(FVF);
    device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
    device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
    device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, verts, sizeof(Vertex));
}

// Plain solid/translucent rect, untextured - same state setup as
// DrawTriangleArrow, just a quad instead of a triangle. Used for the
// burst-settle slider's track/fill/handle.
static void DrawFilledRect(IDirect3DDevice9* device, int x, int y, int w, int h, DWORD color) {
    float x0 = (float)x - 0.5f, y0 = (float)y - 0.5f;
    Vertex verts[4] = {
        {x0,     y0,     0.0f, 1.0f, color, 0.0f, 0.0f},
        {x0 + w, y0,     0.0f, 1.0f, color, 0.0f, 0.0f},
        {x0,     y0 + h, 0.0f, 1.0f, color, 0.0f, 0.0f},
        {x0 + w, y0 + h, 0.0f, 1.0f, color, 0.0f, 0.0f},
    };
    device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    device->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
    device->SetRenderState(D3DRS_LIGHTING, FALSE);
    device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    device->SetTexture(0, nullptr);
    device->SetFVF(FVF);
    device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
    device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
    device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, verts, sizeof(Vertex));
}

static int g_watermarkHoverArrow = -1; // -1 none, 0 left, 1 right - set from OnMouseMove below

static void DrawWatermarkArrows(IDirect3DDevice9* device) {
    if (!g_watermarkTex) return; // no position computed yet this session
    const DWORD color = D3DCOLOR_ARGB(255, 255, 255, 255);
    const DWORD glowTint = D3DCOLOR_ARGB(160, 255, 200, 60);
    const float GLOW_SCALE = 1.3f;

    RECT leftArrow = WatermarkLeftArrowRect();
    RECT rightArrow = WatermarkRightArrowRect();
    {
        int ax = leftArrow.left, ay = leftArrow.top;
        if (g_watermarkHoverArrow == 0) {
            int gw = (int)(WATERMARK_ARROW_W * GLOW_SCALE), gh = (int)(WATERMARK_ARROW_H * GLOW_SCALE);
            DrawTriangleArrow(device, ax - (gw - WATERMARK_ARROW_W) / 2, ay - (gh - WATERMARK_ARROW_H) / 2,
                               gw, gh, true, glowTint);
        }
        DrawTriangleArrow(device, ax, ay, WATERMARK_ARROW_W, WATERMARK_ARROW_H, true, color);
    }
    {
        int ax = rightArrow.left, ay = rightArrow.top;
        if (g_watermarkHoverArrow == 1) {
            int gw = (int)(WATERMARK_ARROW_W * GLOW_SCALE), gh = (int)(WATERMARK_ARROW_H * GLOW_SCALE);
            DrawTriangleArrow(device, ax - (gw - WATERMARK_ARROW_W) / 2, ay - (gh - WATERMARK_ARROW_H) / 2,
                               gw, gh, false, glowTint);
        }
        DrawTriangleArrow(device, ax, ay, WATERMARK_ARROW_W, WATERMARK_ARROW_H, false, color);
    }
}

// ---------------------------------------------------------------------
// Mouse interaction (driven from HookedWndProc, see below - runs on the
// game's own thread, same one that renders, so no synchronization is
// needed with the draw routine below).
// ---------------------------------------------------------------------

struct DragState {
    bool active = false;
    int slot = -1;
    int grabDX = 0; // mouse_x - slot's left edge at press time
};
static DragState g_drag;
static int g_hoverSlot = -1;
static int g_hoverArrow = -1; // -1 none, 0 left, 1 right
static bool g_hoverOlmecIcon = false;
static bool g_hoverYamaIcon = false;
static POINT g_mouse = {-1, -1};
static DWORD g_lastClickTime = 0;
static POINT g_lastClickPos = {-10000, -10000};

// Rapid-click tracking for the slot's item: 2 clicks toggles
// jetpack<->cape, 10 toggles it to Vlad's Cape instead. Counts every
// click landing on the same slot within GetDoubleClickTime() of the
// previous one, but doesn't act on any of them as they happen - acting
// per-click meant every pair within a longer run (clicks 2&3, 4&5...)
// re-toggled it right back, so a 10-click run just flickered between
// jetpack and cape instead of ever reaching Vlad's Cape. Resolved once
// instead, based on the final count, the moment clicking actually
// stops - see ResolveRapidClickIfQuiet(), polled once per rendered
// frame from DrawPanel since a quiet mouse produces no further
// messages at all to react to.
static int g_rapidClickSlot = -1;
static int g_rapidClickCount = 0;
static bool g_rapidClickPending = false;
static const int VLADS_CAPE_CLICK_THRESHOLD = 10;

static void SwitchVariant(int direction) {
    g_variantIdx = (g_variantIdx + direction + VARIANT_COUNT) % VARIANT_COUNT;
    PublishPanelState();
    PlayConfirmSound();
}

static void ToggleCape(int slot) {
    const char* partner = CAPE_TOGGLE_PARTNER(g_orders[g_variantIdx][slot]);
    if (!partner) return;
    strcpy_s(g_orders[g_variantIdx][slot], partner);
    PublishPanelState();
    PlayToggleSound();
}

// Olmec and Yama are shown side by side now (no more swap-via-double-
// click), so each icon's click is unambiguous - no need to defer and
// wait for a possible second click the way the item slots' rapid-click
// resolver does.
// Checked at the moment a warp is triggered, so the resulting warp knows
// whether it needs to actually revive the player (see
// g_forceWarpNeedsRevive). Just reads the sticky g_playerIsDead flag
// (maintained every tick by TickPracticeMode) rather than taking its own
// point-in-time snapshot - a snapshot could land on an intermediate frame
// of a death cascade that doesn't happen to match any specific "dead"
// signature yet (confirmed live: "End Adventure" kills the player via a
// different, longer, messier entry point than a normal death, and a
// click during it could still read back as "already alive" with the old
// per-call check, resulting in the exact "spawns in alive-looking but
// still dead, then our own auto-death-handler has to catch and fix it a
// second time" behavior this is meant to avoid).
static bool IsCurrentlyDead() {
    return g_playerIsDead;
}

static void ClickBossIcon(int32_t targetLevel) {
    bool switchingBosses = g_olmecMode && g_bossTarget != targetLevel;
    // Request: "every time you click the boss warp button it 'resets'
    // the run" - previously only did the full reset recipe
    // (WarpToLevel, which clears bombs/ropes/held-item back to
    // defaults - see its own comment) when actually dead; otherwise it
    // used the lighter WarpToLevelViaSpecsButton, which just changes the
    // level and leaves everything else (including a previously-granted
    // held item like paste) exactly as it was. Always forcing the full
    // reset here means a loadout change actually takes effect on the
    // very next warp, not just "whenever you next happen to die".
    bool needsRevive = true;
    // Request: "make paste default on for Yama but not olmec" - only
    // applied when the TARGET actually changes (or boss-practice wasn't
    // even engaged yet), not on every click. Originally ran unconditionally,
    // which meant re-clicking the SAME boss you're already on (e.g. just
    // to reset/retry) silently discarded a manual toggle every time -
    // "why is paste getting deselected on every warp".
    bool isFirstBossSelect = !g_olmecMode;
    if (switchingBosses || isFirstBossSelect) {
        g_loadoutToggles[LOADOUT_PASTE].enabled = (targetLevel == YAMA_LEVEL);
    }
    g_bossTarget = targetLevel;
    g_olmecMode = true; // engages boss-practice (death/reset warps to this boss, not 1-1)
    g_endlessMode = false; // mutually exclusive with endless-area mode
    if (switchingBosses) {
        // Bounce through 1-1 first - see g_pendingBossWarpAfterReset.
        // Only the FIRST warp (this one) needs the revive recipe - by
        // the time the second half fires (the real target, once 1-1 has
        // settled), the player is already alive again.
        g_forceWarpToStart = true;
        g_forceWarpTarget = 0;
        g_forceWarpNeedsRevive = needsRevive;
        g_pendingBossWarpAfterReset = true;
        g_pendingBossWarpTarget = targetLevel;
    } else {
        g_forceWarpToStart = true;
        g_forceWarpTarget = targetLevel;
        g_forceWarpNeedsRevive = needsRevive;
    }
    PlayWarpSound();
}

// Request: "when youre on a boss in practice mode add a return to 1-1
// button under the bosses face" - drops out of boss-practice back to
// a genuine fresh plain-practice run, without needing to cycle the
// top-level panel mode away and back. g_mode is already MODE_PRACTICE
// throughout (this button is only reachable from there), so there's no
// mode-switch to do - just a warp to 1-1.
//
// IMPORTANT: g_olmecMode deliberately stays TRUE here, same as
// ClickBossIcon's own "switchingBosses" bounce-through-1-1 - confirmed
// live that clearing it before the warp dispatches gets ProcessForceWarp
// to pick RunLevelLoadBurst (single-phase) instead of
// RunOlmecTransitionBurst (two-phase), which got stuck at the death/
// Game-Over tally screen leaving an active boss arena this way (same
// failure as the reverted "Shop Mode forces a warp" attempt - see
// SwitchMode's own comment). g_pendingReturnTo1x1's own check site
// (near g_pendingBossWarpAfterReset's) clears g_olmecMode for real once
// we've actually, safely landed at 1-1.
static void ClickReturnTo1x1() {
    g_forceWarpToStart = true;
    g_forceWarpTarget = 0;
    g_forceWarpNeedsRevive = true;
    g_pendingReturnTo1x1 = true;
    PlayConfirmSound();
}

// Endless-area button click: mutually exclusive with boss-practice mode
// (clicking an area exits Olmec/Yama mode and vice versa - ClickBossIcon
// below is updated to clear g_endlessMode). Always a plain warp straight
// to the area's own first level - no bounce-through-1-1 needed since
// we're never switching between two already-active special targets here
// the way Olmec<->Yama can.
// Sets the engaged-area state (g_endlessMode/g_endlessArea/counter reset)
// unconditionally - this alone is what makes the HUD/selector/PB label
// display, so it must never be skipped just because a warp isn't safe to
// fire right now (see SwitchMode's own comment - a missing/dead player
// entity when switching INTO Endless Mode was leaving the HUD not
// showing at all, not just un-warped, since the two were bundled
// together before). allowWarp gates only the actual in-game warp.
static void EngageEndlessArea(int32_t area, bool allowWarp) {
    g_olmecMode = false;
    g_endlessMode = true;
    g_endlessArea = area;
    // Request: "also make the world number 7" - kept in sync with the
    // SELECTOR (not whatever real area Random might roll below), so the
    // native HUD digit hook always shows the bucket's own world number.
    g_endlessWorldNumMinusOne = AREA_WORLD_NUM[area] - 1;
    // Request: "you are still playing mines but the pbs start counting
    // for jungle" - only actually switch what's being counted (and reset
    // the attempt counter) when a warp is really happening right now.
    // Selecting a new area while paused (allowWarp=false) just updates
    // the pending selection/preview - g_endlessActiveArea (and the
    // in-progress counter) stays on whatever's actually being played
    // until the deferred warp genuinely lands (see the death-edge
    // handler's own matching sync).
    if (allowWarp) {
        g_endlessActiveArea = area;
        // Request: "add an extra area for endless mode called 'random'
        // and it just randomly picks one of the 5 areas" - rolled once
        // here, right as the attempt actually starts, same as every
        // other area already commits to one target for the whole
        // attempt (not re-rolled on each subsequent death - see the
        // death-edge sync's own comment).
        g_endlessActiveRealArea = (area == AREA_RANDOM) ? (PickWeightedRandomArea()) : area;
        g_endlessLevelsCompleted = 0;
        g_forceWarpToStart = true;
        g_forceWarpTarget = AREA_START[g_endlessActiveRealArea];
        // Request: "switching to endless mode is not starting a fresh
        // run. i still have my loadout from practice mode" - same exact
        // bug SwitchMode's practice-entry had (IsCurrentlyDead() only
        // picked the full revive recipe when actually dead, so warping
        // in alive just moved the same live entity/stats over). Same
        // fix, including the same pregame-lobby exception (screenState
        // ==22 - see SwitchMode's own comment for why) since this goes
        // through the identical g_forceWarpToStart/WarpToLevel recipe.
        uintptr_t moduleBaseForRevive = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
        uint32_t globalStateForRevive = *reinterpret_cast<uint32_t*>(moduleBaseForRevive + GLOBAL_STATE_STATIC_OFFSET);
        int32_t screenStateForRevive = globalStateForRevive ? *reinterpret_cast<int32_t*>(globalStateForRevive + 0x58) : 0;
        g_forceWarpNeedsRevive = (screenStateForRevive != 22);
    }
    uintptr_t moduleBase = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    uint32_t globalState = *reinterpret_cast<uint32_t*>(moduleBase + GLOBAL_STATE_STATIC_OFFSET);
    if (globalState) {
        SetEndlessBannerText(globalState);
    }
}

static void ClickAreaButton(int32_t area, bool allowWarp) {
    EngageEndlessArea(area, allowWarp);
    // Request: "scrolling on the arrow keys in menu selector should have
    // the same sound effect as scrolling loadouts in shopmod" - matches
    // SwitchVariant's own PlayConfirmSound() (shop variant scrolling),
    // instead of the boss-warp click sound this used before.
    PlayConfirmSound();
}

// Cycles the endless-area selector one step (direction = +1 or -1,
// wrapping) and engages the newly-selected area, same as clicking used
// to do back when all 5 were shown as separate buttons - just reached
// via the arrows one at a time now instead. allowWarp lets the selector
// itself stay changeable while paused (see OnMouseDown's own comment) -
// EngageEndlessArea's own redirect-target write (the +0x44734C field,
// updated unconditionally every frame once g_endlessMode is true) picks
// up the new area on its own the next time a real reset/death fires,
// with no explicit immediate warp needed when allowWarp is false.
static void SwitchEndlessArea(int direction, bool allowWarp) {
    int nextSlot = (AreaDisplaySlot(g_endlessArea) + direction + AREA_COUNT) % AREA_COUNT;
    ClickAreaButton(AREA_DISPLAY_ORDER[nextSlot], allowWarp);
}

static void ResolveRapidClickIfQuiet() {
    if (!g_rapidClickPending) return;
    if ((GetTickCount() - g_lastClickTime) < GetDoubleClickTime()) return; // still clicking
    g_rapidClickPending = false;
    int slot = g_rapidClickSlot;
    int count = g_rapidClickCount;
    g_rapidClickCount = 0;
    if (slot < 0 || slot >= ITEMS_PER_VARIANT) return;
    if (count >= VLADS_CAPE_CLICK_THRESHOLD) {
        const char* cur = g_orders[g_variantIdx][slot];
        if (strcmp(cur, "jetpack") == 0 || strcmp(cur, "cape") == 0) {
            strcpy_s(g_orders[g_variantIdx][slot], "vlads_cape");
            PublishPanelState();
            PlaySecretSound();
        }
    } else if (count >= 2) {
        ToggleCape(slot);
    }
}

// True if there's no active run to warp around in yet (main menu,
// char select, etc.) - a valid player entity only exists once a run has
// actually started. Toggling practice mode on from the main menu crashed
// (confirmed) because the forced warp-to-1-1 ran its reset/warp recipe
// against game state that doesn't represent a real run yet.
static bool NoActiveRun() {
    uintptr_t moduleBase = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    uint32_t globalState = *reinterpret_cast<uint32_t*>(moduleBase + GLOBAL_STATE_STATIC_OFFSET);
    if (!globalState) return true;
    uint32_t playerEntity = *reinterpret_cast<uint32_t*>(globalState + 0x440684); // PLAYER1_ENTITY_PTR_OFFSET (declared later in the file)
    return playerEntity == 0;
}

// True if a warp (ours or a death-reset) is still settling. Death tally
// (3) and death itself (30) used to be blocked here too - the whole
// reason this function exists was the null-player-entity crash, which is
// now fixed at its actual root (InstallCameraNullEntityFix), so clicking
// a boss icon WHILE dead/on the tally screen no longer needs to be
// blocked for that reason. The leftover playerEntity==0 check was ALSO
// still blocking it in practice - confirmed live that dying kills the
// player entity itself for a couple of real seconds before the tally
// screen even appears (the death animation), well before screenState
// ever reaches 3/30, so that check alone kept the whole death window
// blocked regardless of the screenState changes above. Removed - the
// real fix covers this case directly now, so this check was never doing
// anything except redundantly reintroducing the exact restriction this
// change was meant to lift. What's left blocked is for a different,
// still-valid reason: sub_state != 0 means still locked in a cutscene -
// not about the crash, just about not firing a second warp while one is
// still actively in progress.
//
// TESTING: 1/2 (loading) temporarily un-blocked as an explicit check, to
// find out live whether firing a second warp while the game is actively
// loading level data is actually safe or not - unlike the death case,
// this risk (two loads overlapping) is NOT something
// InstallCameraNullEntityFix covers. In practice the stability
// requirement below still naturally keeps most of loading blocked
// anyway (it's inherently unstable, changing every frame until it
// settles), so this mostly affects the tail end of a load.
//
// STABLE_FRAMES_REQUIRED: see TickPracticeMode's tracker - "ending the
// adventure" needs this on top of the subState check, since it passes
// through states that otherwise look momentarily fine (sub_state==0,
// even a non-null player entity for a frame or two) in the middle of a
// much longer multi-second cascade. A real stale cutscene lock (sub_state
// staying nonzero for a while) is still caught by the explicit check,
// since a stable-but-nonzero sub_state is never safe regardless of how
// long it's held.
static bool WarpSettling() {
    if (g_olmecFastForwarding) return true;
    uintptr_t moduleBase = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    uint32_t globalState = *reinterpret_cast<uint32_t*>(moduleBase + GLOBAL_STATE_STATIC_OFFSET);
    if (!globalState) return true;
    int32_t subState = *reinterpret_cast<int32_t*>(globalState + 0x5C);
    const int STABLE_FRAMES_REQUIRED = 6; // ~0.1s at 60fps
    return subState != 0 || g_stableFrameCount < STABLE_FRAMES_REQUIRED;
}

// REMOVED: a warp-while-paused/journal-open mechanism lived here
// (DeferIfPaused), across several attempts - none actually fixed the
// real bug. Confirmed (by the user) that the stuck pause/journal overlay
// is PURELY VISUAL: the character is controllable while it's still on
// screen, meaning screenState has already correctly reached Running and
// the actual game logic is fine - every attempt here was manipulating
// screenState/sub_state, which was never the right layer to fix a
// leftover UI draw call. The real fix needs whatever flag controls "is
// the pause/journal overlay still being drawn", which is a separate,
// not-yet-located rendering-side flag, not anything in this function.
//
// Properly closing it would require replicating the pause menu's own
// multi-condition exit sequence (confirmed: opening pause sets
// sub_state=0x1d specifically, and the real exit transition writes
// screenState=1/sub_state=0x16 only once sub_state==0x1d AND a fade
// value has moved past a threshold) - but those exact output values
// (screenState=1, sub_state=0x16) are precisely what was tried before
// and caused the 100%-reliable null-player-entity crash. Rather than
// risk that again, warping is simply blocked entirely while any menu
// overlay is open (see InMenuOverlay) - the player closes it normally
// first, which sidesteps the whole broken transition rather than trying
// to drive it ourselves.
static bool InMenuOverlay() {
    uintptr_t moduleBase = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    uint32_t globalState = *reinterpret_cast<uint32_t*>(moduleBase + GLOBAL_STATE_STATIC_OFFSET);
    if (!globalState) return false;
    int32_t screenState = *reinterpret_cast<int32_t*>(globalState + 0x58);
    // 22 = the pregame lobby (character select) - confirmed live. Not a
    // stuck-overlay risk like pause/journal: the player already has full
    // camera/character control there, same as Running, it just uses its
    // own distinct screenState value instead of 0. 3/30 = death tally and
    // death itself - normal game-flow states, not a toggleable menu that
    // can get stuck, so not a reason to block clicking here (the actual
    // crash this used to guard against is fixed at its root now - see
    // InstallCameraNullEntityFix). 1/2 = loading - TESTING (see
    // WarpSettling's own comment) whether firing a second warp mid-load
    // is actually safe; allowed through here too since both checks have
    // to agree for a click to go through.
    if (screenState == 22 || screenState == 3 || screenState == 30 ||
        screenState == 1 || screenState == 2) return false;
    return screenState != 0;
}

// Advances/rewinds the top-level panel mode (direction = +1 or -1,
// wrapping). Leaving MODE_PRACTICE or MODE_ENDLESS clears that mode's
// own engaged sub-state so it isn't left armed for next time it's
// re-entered; entering either one instantly restarts the run (same
// "jump straight in" behavior practice mode has always had), unless a
// menu overlay is open (see InMenuOverlay's comment - warping into that
// leaves it stuck on screen with no safe fix found) or there's no
// active run yet to restart.
static void SwitchMode(int direction) {
    PanelMode oldMode = g_mode;
    g_mode = (PanelMode)(((int)oldMode + direction + MODE_COUNT) % MODE_COUNT);
    // Request: "practice mode loadout is jetpack teleporter compass
    // bombbox always" - plain Practice Mode has its OWN fixed loadout,
    // entirely separate from the boss-practice icons/g_loadoutToggles
    // (see ApplyLockedItems' g_olmecMode branch vs its plain-Practice-
    // Mode branch). g_loadoutToggles is now ONLY ever read while
    // g_olmecMode is true, so leaving boss mode doesn't need to touch it
    // at all - whatever it's left at simply stops being consulted.
    bool wasSpecialMode = g_olmecMode || g_endlessMode;
    if (oldMode == MODE_PRACTICE) g_olmecMode = false;
    if (oldMode == MODE_ENDLESS) g_endlessMode = false;
    // Request: "i have hell selected in endless mode, i switch to
    // shopmod, and i reset in shopmod im still in hell instead of the
    // mines" - the Quick-Restart-target field (+0x44734C) only ever gets
    // written WHILE g_olmecMode/g_endlessMode is true (see
    // ApplyLockedItems); but ApplyLockedItems itself never even runs
    // during Shop Mode (TickPracticeMode returns before reaching it
    // there), so its own reset-to-0 fallback can't fix this on its own.
    // A one-time explicit write here, the instant we actually leave a
    // special mode, is simplest and sufficient - this field doesn't need
    // continuous reinforcement, it's just a "where to go next" pointer
    // nothing else touches asynchronously.
    if (wasSpecialMode && !g_olmecMode && !g_endlessMode) {
        uintptr_t moduleBase = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
        uint32_t globalState = *reinterpret_cast<uint32_t*>(moduleBase + GLOBAL_STATE_STATIC_OFFSET);
        if (globalState) {
            *reinterpret_cast<int32_t*>(globalState + 0x44734C) = 0;
        }
    }

    if (g_mode == MODE_ENDLESS) {
        // Auto-engage the area the selector is already showing, instead
        // of leaving g_endlessMode false until the player scrolls the
        // selector at least once just to make the HUD catch up to what's
        // already on screen (confirmed live: the endless HUD simply
        // didn't appear right after switching modes, since DrawEndlessHud
        // is gated on g_endlessMode). This part must NOT be skipped just
        // because a warp isn't safe right now (e.g. switching modes while
        // dead/no run active, where NoActiveRun() is true) - that was the
        // actual bug: engaging and warping were bundled into one call
        // that silently did nothing at all when the warp half wasn't
        // safe, instead of still showing the HUD. The warp itself is
        // still gated for safety; only the display state isn't.
        bool canWarp = !NoActiveRun() && !InMenuOverlay();
        EngageEndlessArea(g_endlessArea, canWarp);
    } else if (g_mode != MODE_SHOP) {
        // FINAL: "just remove it" - confirmed live that even the PLAIN
        // case (no boss involved at all) gets the exact same
        // screenState-stuck-at-4 symptom, ruling out the boss-arena
        // theory entirely. Most likely cause: the instant g_mode flips
        // to MODE_SHOP, PublishPanelState's "practice_mode" flag goes
        // false, which wakes the EXTERNAL shop_forcer.py controller
        // (polls every ~50ms) to resume writing shop-forcing memory -
        // uncoordinated with and possibly during the burst's own blind
        // fast-forward ticking, regardless of whether a boss was ever
        // involved. Shop Mode force-warping is abandoned for good - not
        // attempting again without a real investigation first.
        if (!NoActiveRun() && !InMenuOverlay()) {
            g_forceWarpToStart = true; // instantly restart to 1-1
            g_forceWarpTarget = 0;
            // Request: "warping to practice mode is not starting a new
            // fresh run" - IsCurrentlyDead() only picked the full
            // revive recipe when actually dead; warping in while still
            // alive took the lighter WarpToLevelViaSpecsButton path
            // instead, which just moves the SAME live entity/stats over
            // rather than resetting the run. Always full reset now,
            // same precedent as ClickBossIcon's own "needsRevive = true
            // // always full reset now" - EXCEPT from the pregame lobby
            // (screenState==22): confirmed live ("switching to practice
            // mode in the pregame lobby goes to 0-4 with 100%
            // consistency") that firing the full/outer-warp recipe
            // directly from there corrupts the level timer/HUD. The
            // lobby isn't a real run yet (InMenuOverlay's own comment:
            // full camera/character control, but not an actual level),
            // so the outer warp's "extensive per-run resets" apparently
            // doesn't fully apply cleanly from there. The existing
            // screenState==22 handler in TickPracticeMode already warps
            // straight out of the lobby via the same full recipe
            // separately and has always been fine - this is specifically
            // about NOT firing a second, immediate, undebounced one from
            // this click handler on top of it. Falls back to the lighter
            // WarpToLevelViaSpecsButton path from the lobby, same as
            // before this session's change.
            uintptr_t moduleBase = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
            uint32_t globalState = *reinterpret_cast<uint32_t*>(moduleBase + GLOBAL_STATE_STATIC_OFFSET);
            int32_t screenState = globalState ? *reinterpret_cast<int32_t*>(globalState + 0x58) : 0;
            g_forceWarpNeedsRevive = (screenState != 22);
        }
    }
    PublishPanelState(); // let the Python controller know (shops should run vanilla outside shop mode)
    // Request: "switching from shopmod to practice mode to endless mode
    // doesnt have the sfx" - unified with SwitchVariant/ClickAreaButton's
    // own PlayConfirmSound(), instead of the previous PlayWarpSound()
    // (entering Endless with an active warp) / PlayToggleSound()
    // (every other case) split - one consistent scroll/switch sound
    // across every arrow-driven control now.
    PlayConfirmSound();
}

static void OnMouseDown(int x, int y) {
    if (PtInRect(WatermarkLeftArrowRect(), x, y)) {
        SwitchMode(-1);
        return;
    }
    if (PtInRect(WatermarkRightArrowRect(), x, y)) {
        SwitchMode(1);
        return;
    }
    if (g_mode == MODE_PRACTICE) {
        if (LoadoutIconsActive()) {
            for (int i = 0; i < LOADOUT_COUNT; i++) {
                if (PtInRect(LoadoutIconRect(i), x, y)) {
                    g_loadoutToggles[i].enabled = !g_loadoutToggles[i].enabled;
                    // Request: "only one of teleporter and mattock can be
                    // selected at once" - paste explicitly excluded from
                    // this per request ("paste isnt a 'held' item so it
                    // doesnt need to disable the teleporter or mattock"):
                    // it's granted once per warp (see GrantPracticeLoadout),
                    // not forced continuously, so it doesn't actually
                    // compete for the held_item slot the way these two do.
                    if (g_loadoutToggles[i].enabled) {
                        if (i == LOADOUT_TELEPORTER) g_loadoutToggles[LOADOUT_MATTOCK].enabled = false;
                        else if (i == LOADOUT_MATTOCK) g_loadoutToggles[LOADOUT_TELEPORTER].enabled = false;
                    }
                    PlayToggleSound();
                    return;
                }
            }
        }
        // Ignore boss-icon clicks while a warp is still settling - a
        // click landing there (e.g. dying and immediately clicking the
        // other boss) collided with the still-in-progress death-reset
        // warp and crashed (confirmed via Windows crash dumps). The
        // fast-forward loop also calls the game's own per-frame tick
        // hundreds of times in a row from inside our render hook, which
        // almost certainly pumps Windows messages internally like any
        // classic game loop would, so a click during THAT window could
        // additionally be dispatched and handled reentrantly, calling
        // back into this same function mid-loop - none of this code's
        // state is safe to mutate reentrantly either.
        if (!WarpSettling() && !InMenuOverlay()) {
            if (PtInRect(OlmecIconRect(), x, y)) {
                ClickBossIcon(OLMEC_LEVEL);
            } else if (PtInRect(YamaIconRect(), x, y)) {
                ClickBossIcon(YAMA_LEVEL);
            } else if (g_olmecMode && PtInRect(ReturnTo1x1ButtonRect(), x, y)) {
                ClickReturnTo1x1();
            }
        }
        return; // item panel is hidden/inert outside shop mode
    }
    if (g_mode == MODE_ENDLESS) {
        // Request: "i should be able to change the area while paused in
        // endless mode. it just wont warp until i reset, or die" -
        // InMenuOverlay() used to gate the whole selector, blocking
        // changes entirely while paused (it exists to stop an immediate
        // WARP from firing into a menu overlay - see its own comment,
        // "leaves it stuck on screen with no safe fix found"). Letting
        // the selector itself update regardless, and only using
        // InMenuOverlay() to decide whether to ALSO fire the immediate
        // warp, keeps that original danger avoided while no longer
        // blocking the selection change itself.
        if (!WarpSettling()) {
            bool allowWarp = !InMenuOverlay();
            if (PtInRect(LeftArrowRect(), x, y)) {
                SwitchEndlessArea(-1, allowWarp);
            } else if (PtInRect(RightArrowRect(), x, y)) {
                SwitchEndlessArea(1, allowWarp);
            }
        }
        return; // item panel is hidden/inert outside shop mode
    }

    RECT leftArrow = LeftArrowRect();
    RECT rightArrow = RightArrowRect();
    if (PtInRect(leftArrow, x, y)) {
        SwitchVariant(-1);
        return;
    }
    if (PtInRect(rightArrow, x, y)) {
        SwitchVariant(1);
        return;
    }

    for (int slot = 0; slot < ITEMS_PER_VARIANT; slot++) {
        RECT r = SlotRect(slot);
        if (PtInRect(r, x, y)) {
            DWORD now = GetTickCount();
            bool withinRapidWindow = (now - g_lastClickTime) < GetDoubleClickTime();
            g_lastClickTime = now;
            g_lastClickPos = {x, y};

            // No pixel-proximity requirement (unlike a strict double-
            // click check) - repeatedly clicking the same icon can
            // drift a few pixels without it feeling like a different
            // click. The actual toggle/Vlad's-Cape decision happens
            // later, once clicking stops - see ResolveRapidClickIfQuiet.
            if (withinRapidWindow && g_rapidClickSlot == slot) {
                g_rapidClickCount++;
            } else {
                g_rapidClickCount = 1;
                g_rapidClickSlot = slot;
            }
            g_rapidClickPending = true;

            if (g_rapidClickCount >= 2) {
                return; // mid rapid-click run - don't also start a drag
            }
            g_drag.active = true;
            g_drag.slot = slot;
            g_drag.grabDX = x - r.left;
            return;
        }
    }
}

static void OnMouseMove(int x, int y) {
    g_mouse = {x, y};

    g_watermarkHoverArrow = -1;
    if (PtInRect(WatermarkLeftArrowRect(), x, y)) g_watermarkHoverArrow = 0;
    else if (PtInRect(WatermarkRightArrowRect(), x, y)) g_watermarkHoverArrow = 1;

    if (g_mode == MODE_PRACTICE) {
        g_hoverOlmecIcon = PtInRect(OlmecIconRect(), x, y);
        g_hoverYamaIcon = PtInRect(YamaIconRect(), x, y);
        g_hoverReturnTo1x1 = g_olmecMode && PtInRect(ReturnTo1x1ButtonRect(), x, y);
        bool loadoutActive = LoadoutIconsActive();
        for (int i = 0; i < LOADOUT_COUNT; i++) {
            g_hoverLoadout[i] = loadoutActive && PtInRect(LoadoutIconRect(i), x, y);
        }
        return; // item panel is hidden/inert outside shop mode
    }
    if (g_mode == MODE_ENDLESS) {
        g_hoverArrow = -1;
        if (PtInRect(LeftArrowRect(), x, y)) g_hoverArrow = 0;
        else if (PtInRect(RightArrowRect(), x, y)) g_hoverArrow = 1;
        return; // item panel is hidden/inert outside shop mode
    }

    g_hoverSlot = -1;
    for (int slot = 0; slot < ITEMS_PER_VARIANT; slot++) {
        if (PtInRect(SlotRect(slot), x, y)) {
            g_hoverSlot = slot;
            break;
        }
    }
    g_hoverArrow = -1;
    if (PtInRect(LeftArrowRect(), x, y)) g_hoverArrow = 0;
    else if (PtInRect(RightArrowRect(), x, y)) g_hoverArrow = 1;

    if (!g_drag.active) return;
    int dragLeft = x - g_drag.grabDX;
    int dragCenter = dragLeft + ICON_W / 2;
    int targetVisual = (dragCenter - ROW_X) / ICON_W;
    if (targetVisual < 0) targetVisual = 0;
    if (targetVisual >= ITEMS_PER_VARIANT) targetVisual = ITEMS_PER_VARIANT - 1;
    if (targetVisual != g_drag.slot) {
        char tmp[ITEM_NAME_LEN];
        strcpy_s(tmp, g_orders[g_variantIdx][g_drag.slot]);
        if (targetVisual > g_drag.slot) {
            for (int i = g_drag.slot; i < targetVisual; i++) {
                strcpy_s(g_orders[g_variantIdx][i], g_orders[g_variantIdx][i + 1]);
            }
        } else {
            for (int i = g_drag.slot; i > targetVisual; i--) {
                strcpy_s(g_orders[g_variantIdx][i], g_orders[g_variantIdx][i - 1]);
            }
        }
        strcpy_s(g_orders[g_variantIdx][targetVisual], tmp);
        g_drag.slot = targetVisual;
    }
}

static void OnMouseUp(int x, int y) {
    if (g_drag.active) {
        g_drag.active = false;
        g_drag.slot = -1;
        PublishPanelState();
    }
}

// ---------------------------------------------------------------------
// Practice mode: instant level warp, skipping the tally screen + fade.
// See GLOBAL_STATE_STATIC_OFFSET's own comment above for the recipe
// this follows (lifted directly from specs.dll). Must run here (inside
// HookedEndScene, on the game's own thread) and never via a separate
// thread.
// ---------------------------------------------------------------------

// FUN_00464ee0 - specs.dll's own level-regen call (ESI-implicit: ESI
// must hold global_state). Confirmed identical to the function specs'
// "Next Level"/level-select buttons call (ghidra_specs_proj, FUN_10070910
// resolves to this exact address via its own live function pointer).
static const uintptr_t INNER_WARP_FN_RVA = 0x64EE0;
static void CallInnerWarpFunction(uintptr_t moduleBase, uint32_t globalState) {
    uintptr_t target = moduleBase + INNER_WARP_FN_RVA;
    __asm {
        mov esi, globalState
        mov eax, target
        call eax
    }
}

// FUN_004649e0 ("outer" - the function the game's OWN normal door-exit
// code calls, which itself calls the inner function above as its own
// last step after first resetting a separate, earlier batch of
// per-run/per-level bookkeeping). Specs never needs this: its level
// buttons are a level-BROWSING tool that's never meant to carry a
// session through to a real run-ending event (death/End Adventure) -
// its own "Reset Run" button is how a Specs session ends, not death.
// We DO need it for the death path specifically: calling the inner
// function alone on an actual death reliably crashed later (confirmed
// live, repeatedly) - this extra per-run finalization is what that case
// was missing. Door exits never go through a real run-ending event, so
// they don't need it (see TickPracticeMode below). __stdcall, EAX
// preloaded with global_state, one real stack parameter (push 0,
// matching the real call site's own FUN_004649e0('\0')).
static const uintptr_t OUTER_WARP_FN_RVA = 0x649E0;
static void CallOuterWarpFunction(uintptr_t moduleBase, uint32_t globalState) {
    uintptr_t target = moduleBase + OUTER_WARP_FN_RVA;
    __asm {
        mov eax, globalState
        push 0
        mov ecx, target
        call ecx
    }
}

// FUN_00409dd0 - found by decompiling the game's OWN real "warp to
// level" command handler (a network-sync/cheat-code dispatcher in
// FUN_004b2340 that handles commands like "go to world 1 level 1" by
// literally doing: call this, set +0x58=1/+0x5c=0/+0x54=0x16, call outer,
// call inner, then set +0x4405d4 to the target level). Register-implicit
// EAX=global_state, no stack params, same convention as the other two.
// Resets a small 4-entry per-player array (offsets ~+0x2c0-ish) - exact
// meaning not confirmed, but it's part of the REAL recipe so it's
// included rather than guessed away.
static const uintptr_t RESET_FLAGS_FN_RVA = 0x9DD0;
static void CallResetFlagsFunction(uintptr_t moduleBase, uint32_t globalState) {
    uintptr_t target = moduleBase + RESET_FLAGS_FN_RVA;
    __asm {
        mov eax, globalState
        mov ecx, target
        call ecx
    }
}

// Request: "make yama at 7-50, and olmec at 7-99" / "okay just make
// olmec advance to next level like yama does, no cutscene." - the real
// recipe for picking a fresh random next level and resuming world-7
// Random's progression, shared between BOTH capstones' redirect (depth
// 50 -> 51 and depth 99 -> 100), fired identically and unconditionally
// the instant screenState freshly reads 18 (see the screenState==18
// watch in TickPracticeMode) - before either boss's own cutscene gets a
// chance to render even one frame. Runs the exact same CallResetFlags/
// screenState=1,subState=0,+0x54=0x16/CallInnerWarp sequence the
// ordinary door-exit handler uses, then overrides the level field
// afterward - identical pattern, just triggered from this different
// detection point. (An earlier "let Olmec's real ending play, then a
// Continue button warps past it" design was tried and dropped after 5
// variations all crashed at the same point, tied to something about
// Olmec's own structurally dynamic arena rather than timing or recipe -
// this plain, immediate redirect is what both capstones use now.)
static void ContinueRandomRunPastEnding(uintptr_t moduleBase, uint32_t globalState) {
    g_endlessActiveRealArea = PickWeightedRandomArea();
    CallResetFlagsFunction(moduleBase, globalState);
    *reinterpret_cast<int32_t*>(globalState + 0x58) = 1;
    *reinterpret_cast<int32_t*>(globalState + 0x5C) = 0;
    *reinterpret_cast<int32_t*>(globalState + 0x54) = 0x16;
    CallInnerWarpFunction(moduleBase, globalState);
    *reinterpret_cast<int32_t*>(globalState + 0x4405D4) = AREA_START[g_endlessActiveRealArea];
    g_endlessLevelsCompleted++;
    if (g_endlessLevelsCompleted > g_endlessBestDepth[g_endlessActiveArea]) {
        g_endlessBestDepth[g_endlessActiveArea] = g_endlessLevelsCompleted;
        if (g_state) {
            g_state->endless_best_depth[g_endlessActiveArea] = g_endlessBestDepth[g_endlessActiveArea];
        }
    }
    SetEndlessBannerText(globalState);
}

// SpawnEntity (base+0x70AB0) - the game's own entity constructor, same
// one spawn_item.py already uses successfully from outside the process,
// and the one specs.dll's own "Spawn##Jetpack"-style buttons call too.
// __fastcall(ecx=global_state, edx=0, float x, float y, int classId,
// bool purchasable). Used here only for plain floor-drop items (mattock/
// bomb paste) that the player picks up manually - NOT for the
// auto-equipped jetpack/compass/teleporter, which turned out to need
// direct stats-struct field writes instead (see ApplyLockedItems) since
// a spawned item sitting on the ground doesn't auto-equip reliably.
static const uintptr_t SPAWN_ENTITY_RVA = 0x70AB0;

// Confirmed live: calling SpawnEntity directly, inline, from inside our
// EndScene hook creates a real entity with correct type/position data
// (verified by reading it back at the exact pointer returned) - but it
// never shows up in the active entity list the game actually walks for
// rendering/updates, so it's a real object that's simply invisible and
// inert. Running this same call from a separate thread was tried as a
// fix (matching how the proven-working external spawn_item.py tool calls
// it) but crashed the game - reverted. Needs the real registration step
// found via decompiling SpawnEntity's own classId-specific branch rather
// than guessed around.
static int32_t CallSpawnEntity(uintptr_t moduleBase, uint32_t globalState, float x, float y, int32_t classId, int32_t purchasable) {
    uintptr_t target = moduleBase + SPAWN_ENTITY_RVA;
    int32_t result = 0;
    __asm {
        mov ecx, globalState
        xor edx, edx
        push purchasable
        push classId
        push y
        push x
        mov eax, target
        call eax
        mov result, eax
    }
    if (g_state) g_state->debug_last_spawn_result = result; // temporary - see overlay_state.h
    return result; // the spawned entity's pointer
}

// Player 1 entity pointer and per-player stats struct, both fixed
// offsets off global_state - confirmed via specs.dll's own player-stats
// panel (FUN_100687d0: FUN_10067c70(*(global_state+0x440684),
// global_state+0x440694, ...) for "Player 1"). Bombs lives at
// statsStruct+0x10.
static const uintptr_t PLAYER1_ENTITY_PTR_OFFSET = 0x440684;
static const uintptr_t PLAYER1_STATS_OFFSET = 0x440694;
static const uintptr_t STATS_BOMBS_OFFSET = 0x10;
static const uintptr_t STATS_HELD_ITEM_OFFSET = 0x88;
// Confirmed via Ghidra decompile of specs.dll's own Players-tab panel -
// this field is labeled "Held Item Metadata" right next to "Held Item"
// (FUN_10093ba0/FUN_10095f90 calls at param_2+0x88 and +0x8c). Mattock's
// durability turned out to live here: forcing held_item=510 alone snaps
// it on the first swing, but forcing held_meta=99 alongside it (both
// every frame, same as teleporter needs) keeps it working properly -
// confirmed live.
static const uintptr_t STATS_HELD_META_OFFSET = 0x8C;
// Single-byte "worn" flags, found via specs.dll's own Players-tab
// checkbox assembly (FUN_10067c70: LEA EAX,[EBX+0x70]/+0x71/+0x72 for
// Compass/Parachute/Jetpack, where EBX is this same stats struct
// pointer) - matches the same byte range the real per-run reset
// function (OUTER_WARP_FN_RVA) zeroes for every player slot.
static const uintptr_t STATS_COMPASS_WORN_OFFSET = 0x70;
static const uintptr_t STATS_JETPACK_WORN_OFFSET = 0x72;
// Request: "paste is not a held item its a passive item" - confirmed
// via a clean live byte-diff (shop_forcer.py and the mod's own held_item
// forcing both paused first, to rule out contamination): picking up a
// real paste item in a real level changed exactly ONE byte, offset
// 0x7d, 0->1 - held_item/held_meta never moved at all. Same simple
// "worn" checkbox pattern as Compass/Jetpack above, just further along
// the same byte-flag cluster (Climbing Gloves/Pitcher's Mitt/Spring
// Shoes/Spike Shoes/Spectacles/Kapala/Udjat Eye/Book of the Dead sit in
// the gap between 0x72 and 0x7d per specs.dll's own Players-tab label
// order - see decompile_specs_level_item.log). The entire
// held_item/held_meta/priority-window mechanism this was built on
// before was solving a problem that didn't actually exist - paste never
// needed to compete with teleporter/mattock for the held-item slot at
// all.
static const uintptr_t STATS_PASTE_WORN_OFFSET = 0x7D;

// Wanted Level - global, not per-player (specs.dll FUN_10069bf0).
static const uintptr_t WANTED_LEVEL_OFFSET = 0x44060C;

enum ItemClassId {
    ITEM_CLASS_TELEPORTER = 519,
    ITEM_CLASS_MATTOCK = 510,
    ITEM_CLASS_BOMB_PASTE = 508,
};

// Direct field writes, not SpawnEntity - confirmed (via the user's own
// use of specs.dll's Players tab) that Held Item just takes the class id
// directly (519 = teleporter), and Compass/Jetpack are plain worn-flag
// bytes, not world entities that need to be walked over to pick up. This
// replaces the earlier SpawnEntity-based approach, which spawned the
// items correctly but left them sitting on the ground uncollected.
//
// Bombs is a one-time grant (see g_equipPending/GrantPracticeLoadout
// below) - the player should be free to spend them normally afterward.
// Held item/compass/jetpack are NOT one-time: confirmed live that only
// compass actually stuck after a single write, while held item and
// jetpack got silently cleared again shortly after level start - this is
// exactly why specs.dll calls its equivalent checkboxes "Locked?" rather
// than just letting you set a value once.
//
// Called EVERY frame, unconditionally - not gated on a player entity
// existing, and not just during Running. The first attempt only wrote
// these once a player entity pointer was already valid, which still
// left held_item reading back as 0 - the strong implication is that the
// entity reads its owning stats struct once, at construction time,
// DURING the loading transition, before this process ever sees a valid
// entity pointer for the new level. Writing unconditionally the whole
// time (matching how specs.dll's own always-running UI loop would do
// it) means the value is already sitting there correctly whenever that
// construction happens, however early it is.
static void ApplyLockedItems(uint32_t globalState) {
    // UPDATE: the original attempt at writing ITEM_CLASS_BOMB_PASTE here
    // (held_item read back as 0) wasn't a real rejection - it was a
    // one-off write, never reinforced every frame, so the game's own
    // periodic clear (same thing that affects teleporter/mattock) just
    // undid it before the next read. Reinforcing it continuously, same
    // as everything else here, works fine - confirmed live.
    //
    // Request: jetpack/teleporter now only forced while their loadout
    // icon is toggled on (see g_loadoutToggles) - skipping the write
    // entirely when off, rather than forcing 0, so an item the player
    // naturally picks up isn't fought every single frame.
    //
    // Mattock was ALSO tried here as a direct held_item class-id write,
    // same as teleporter - first attempt (held_item alone, one-off, not
    // reinforced every frame) snapped it on the very first swing. Turned
    // out to be two separate mistakes, not a real limitation: (1) this
    // field needs continuous every-frame reinforcement just like
    // teleporter already gets (the game itself quietly clears it back to
    // 0 otherwise - confirmed live testing a one-off write), and (2) the
    // durability actually lives in the NEXT field over, "Held Item
    // Metadata" (see STATS_HELD_META_OFFSET) - forcing held_meta=99
    // alongside held_item every frame is what actually keeps it intact,
    // confirmed live. GrantPracticeLoadout's old floor-spawn fallback
    // for mattock is gone now that this works; CallSpawnEntity from
    // inside our own DLL produces an invisible/inert entity anyway (see
    // its own comment) so it was never actually functional to begin
    // with. Teleporter/mattock are mutually exclusive at the click-
    // handler level (see OnMouseDown) since they share this one
    // held_item slot. Paste ALSO works via this same field/meta
    // combination, but per request ("paste isnt a 'held' item so it
    // doesnt need to disable the teleporter or mattock") it's granted
    // once per warp instead of forced every frame here - see
    // GrantPracticeLoadout.
    //
    // UPDATE: "but now paste isnt working at all" - a single uncontested
    // frame wasn't enough for the pickup to actually register before
    // teleporter's own continuous reinforcement (right here, next frame)
    // stomped held_item back to 519. g_pasteGrantFramesRemaining (set by
    // GrantPracticeLoadout) gives paste a short window of real frames
    // where it wins over teleporter/mattock, instead of just one.
    //
    // Request: "include the same item icons and functionality from
    // olmec/yama to practice mode" - boss-practice and plain-practice
    // share the exact same toggleable icons/functionality now (no
    // g_olmecMode split). Compass joins as a passive worn-flag, same
    // mechanism as paste/jetpack (see its own comment on
    // STATS_PASTE_WORN_OFFSET) - request: "include the compass as a item
    // down there too. remember its a passive like paste".
    //
    // UPDATE: "the practice mode loadout is persisting in endless mode.
    // the endless mode loadout is jetpack teleporter compass bombbox is
    // shouldnt be affected by practice mode" - applying the toggle-driven
    // block with no mode gating at all (tried first) let Endless inherit
    // whatever was toggled in Practice, which was never asked for -
    // Endless keeps its OWN fixed, independent loadout instead, same as
    // before Practice Mode got icons.
    if (g_mode == MODE_PRACTICE) {
        if (g_loadoutToggles[LOADOUT_TELEPORTER].enabled) {
            *reinterpret_cast<int32_t*>(globalState + PLAYER1_STATS_OFFSET + STATS_HELD_ITEM_OFFSET) = ITEM_CLASS_TELEPORTER;
        } else if (g_loadoutToggles[LOADOUT_MATTOCK].enabled) {
            *reinterpret_cast<int32_t*>(globalState + PLAYER1_STATS_OFFSET + STATS_HELD_ITEM_OFFSET) = ITEM_CLASS_MATTOCK;
            *reinterpret_cast<int32_t*>(globalState + PLAYER1_STATS_OFFSET + STATS_HELD_META_OFFSET) = 99;
        }
        if (g_loadoutToggles[LOADOUT_JETPACK].enabled) {
            *reinterpret_cast<uint8_t*>(globalState + PLAYER1_STATS_OFFSET + STATS_JETPACK_WORN_OFFSET) = 1;
        }
        if (g_loadoutToggles[LOADOUT_PASTE].enabled) {
            *reinterpret_cast<uint8_t*>(globalState + PLAYER1_STATS_OFFSET + STATS_PASTE_WORN_OFFSET) = 1;
        }
        if (g_loadoutToggles[LOADOUT_COMPASS].enabled) {
            *reinterpret_cast<uint8_t*>(globalState + PLAYER1_STATS_OFFSET + STATS_COMPASS_WORN_OFFSET) = 1;
        }
    } else if (g_mode == MODE_ENDLESS) {
        *reinterpret_cast<int32_t*>(globalState + PLAYER1_STATS_OFFSET + STATS_HELD_ITEM_OFFSET) = ITEM_CLASS_TELEPORTER;
        *reinterpret_cast<uint8_t*>(globalState + PLAYER1_STATS_OFFSET + STATS_JETPACK_WORN_OFFSET) = 1;
        *reinterpret_cast<uint8_t*>(globalState + PLAYER1_STATS_OFFSET + STATS_COMPASS_WORN_OFFSET) = 1;
    }
    // Wanted Level - found the same way (specs.dll FUN_10069bf0's "Wanted
    // Level" drag-int at global_state+0x44060c). Also zeroed by the outer
    // warp function's per-run reset, so it needs the same every-frame
    // reapplication as the items above. 99 so angry shopkeepers show up
    // to practice against.
    //
    // Request: "aggro from practice mode is carrying over to shopmod
    // even though it should be a fresh run" - this used to be
    // unconditional (every mode, including Shop), so leftover wanted
    // heat from Practice/Endless kept getting re-forced even after
    // switching to a genuinely fresh Shop run. Scoped to the same two
    // modes the rest of this function's forcing already applies to.
    if (g_mode == MODE_PRACTICE || g_mode == MODE_ENDLESS) {
        *reinterpret_cast<int32_t*>(globalState + WANTED_LEVEL_OFFSET) = 99;
    }

    // The vanilla death-recovery code (confirmed via decompiling the
    // screenState==30 handler) copies THIS field directly into the
    // active level field once it's done processing a death - it's
    // literally "which level Quick Restart/death takes you back to",
    // persistent across the whole run, normally left at 1-1. Keeping it
    // pointed at the current boss while boss-practice mode is on means
    // the game's OWN unmodified death/restart sequence naturally returns
    // there on its own - no need to intercept or race against that
    // sequence at all, which every previous attempt at this ended up
    // doing (and which kept causing edge cases like the "End Adventure"
    // cascade).
    if (g_olmecMode) {
        *reinterpret_cast<int32_t*>(globalState + 0x44734C) = g_bossTarget;
    } else if (g_endlessMode) {
        // Same mechanism, same reasoning - Quick Restart naturally
        // returns to the area's own start instead of 1-1, with the
        // vanilla death screen left completely alone (see the isDeath
        // branch below). Uses g_endlessActiveRealArea, not g_endlessArea
        // - the latter can now be AREA_RANDOM, which has no real
        // AREA_START entry (see g_endlessActiveRealArea's own comment).
        *reinterpret_cast<int32_t*>(globalState + 0x44734C) = AREA_START[g_endlessActiveRealArea];
    } else {
        // Request: "i have hell selected in endless mode, i switch to
        // shopmod, and i reset in shopmod im still in hell instead of
        // the mines" - this field was previously left untouched outside
        // boss-practice/endless mode, meaning it just kept whatever the
        // last-engaged special mode pointed it at forever, even after
        // switching away to plain Shop/Practice. Reset back to vanilla
        // 1-1 whenever neither special mode is active, so Quick Restart/
        // death outside them behaves normally again.
        *reinterpret_cast<int32_t*>(globalState + 0x44734C) = 0;
    }
}

// Overrides the NATIVE level-transition banner ("AREA WORLD-LEVEL", e.g.
// "MINES 1-2") so it reads the virtual/looped level instead of resetting
// to display 1-1 every time endless mode loops back to the area's own
// start. Reverse-engineered this session:
//   - global_state+0xC6 is a 0x80-wchar buffer the game writes the fully
//     composed banner string into (confirmed live: reads back as literal
//     text like "TEMPLE 4-3" - the exact level number is already baked
//     into whichever localized string got resolved, not formatted here).
//     Populated by FUN_00470290 (world-name lookup via FUN_00462f80, the
//     generic localized-string-table lookup) only at specific transition
//     moments, not every frame.
//   - FUN_004b9390(rendererObj, bannerText) is what the game calls right
//     after populating it - rendererObj is *(global_state+0x4C). It
//     first resets a fade/visibility timer at
//     *(rendererObj+0x131BA0)+0x16818 to 0 (this is what actually makes
//     the banner widget start showing again - skipping this and only
//     touching the text left the widget simply not drawing anything at
//     all, confirmed live: the override text never appeared), THEN makes
//     its own copy of the text into rendererObj+0x131A9C (a wcsncat_s
//     onto a cleared buffer, not a pointer back to global_state+0xC6) -
//     that renderer-owned copy is what's actually drawn every frame for
//     the banner's ~1-2s visible duration.
//
// Two earlier versions of this tried to only intervene around the
// moments WE know the virtual level changed (area engaged, door exit,
// death respawn): first by watching global_state+0xC6 for a native
// change and patching over it reactively (never fired at all for
// endless mode's loop-back transitions specifically - those skip the
// outer-warp call a normal door exit doesn't need, so FUN_004698e0's own
// refresh never triggered), then by proactively writing our own text at
// those moments and reapplying it for a fixed ~90-frame window
// afterward (the native refresh still runs on its own schedule
// regardless, and intermittently won that race, or fought our writes
// mid-window as visible flicker). Both were trying to out-guess exactly
// when the native code would next touch these buffers. The actual fix
// (see PinEndlessBannerTextEveryFrame) is to stop guessing: pin the TEXT
// unconditionally, every single frame, for as long as endless mode is
// on. The native code can still reset the fade/visibility TIMER
// whenever it wants (nothing here touches that, so the widget's own
// show/hide animation is untouched) - it just never gets the content to
// say anything but ours. SetEndlessBannerText (below) is only for the
// one thing the per-frame pin doesn't cover: resetting that timer at
// the moments a transition actually starts, so the banner visibly
// reappears for the new attempt instead of sitting quietly in whatever
// fade state it was already in.
// DISABLED: two separate attempts at this (see the history in the big
// comment above) each made the NATIVE banner visibly glitchy rather than
// just showing the wrong number - confirmed live by the user twice, the
// second time described as "very messed up". There's also at least one
// more native level-display element (a persistent small HUD readout,
// separate from the transient banner - user-reported, not yet located)
// that correctly tracks the real level 1-1..1-4 and was never even
// targeted by this. Rather than attempt a third blind patch over native
// widget internals this session, this is turned off entirely - native
// banner/HUD behave exactly as vanilla, unglitched, and
// ENDLESS_HUD_VISIBLE's own separately-drawn readout (which can't glitch
// the native widgets since it doesn't touch their state) is the one
// actually showing virtual levels past 4 for now.
static const bool ENDLESS_BANNER_OVERRIDE_ENABLED = false;

static void WriteEndlessBannerTextOnly(uint32_t globalState) {
    char buf[64];
    snprintf(buf, sizeof(buf), "%s %d-%d", AREA_NAMES_UPPER[g_endlessArea],
             AREA_WORLD_NUM[g_endlessArea], g_endlessLevelsCompleted + 1);
    std::wstring wtext(buf, buf + strlen(buf));
    wchar_t ourText[0x80] = {0};
    wcsncpy_s(ourText, 0x80, wtext.c_str(), wtext.size());

    wchar_t* bannerBuf = reinterpret_cast<wchar_t*>(globalState + 0xC6);
    wcsncpy_s(bannerBuf, 0x80, ourText, 0x80);

    uint32_t renderer = *reinterpret_cast<uint32_t*>(globalState + 0x4C);
    if (!renderer) return;
    wchar_t* rendererBuf = reinterpret_cast<wchar_t*>(renderer + 0x131A9C);
    wcsncpy_s(rendererBuf, 0x80, ourText, 0x80);
}

// Resets the banner widget's own fade/visibility timer - only needed at
// the specific moments a transition actually starts (area engaged, door
// exit, death respawn - see call sites), not every frame; the timer
// should progress on its own in between so the fade animation actually
// plays, rather than being held at "just started" forever.
static void SetEndlessBannerText(uint32_t globalState) {
    if (!ENDLESS_BANNER_OVERRIDE_ENABLED) return;
    WriteEndlessBannerTextOnly(globalState);
    uint32_t renderer = *reinterpret_cast<uint32_t*>(globalState + 0x4C);
    if (!renderer) return;
    uint32_t fadeOwner = *reinterpret_cast<uint32_t*>(renderer + 0x131BA0);
    if (fadeOwner) {
        *reinterpret_cast<int32_t*>(fadeOwner + 0x16818) = 0;
    }
}

// Called every frame while g_endlessMode is on (see TickPracticeMode).
// The native game's own delayed banner refresh (FUN_004698e0, part of
// the normal per-frame loading-state progression a level transition goes
// through) still runs on its own schedule and overwrites both text
// buffers with the vanilla value whenever IT decides a transition is
// happening - confirmed live, an earlier version that only reapplied
// our text for a fixed ~90-frame window after each of our own triggers
// still lost that race intermittently, and also fought the native
// writes mid-window (visible as flicker) rather than cleanly winning.
// Simplest fix: keep the text buffer pinned to ours unconditionally,
// every single frame, for as long as endless mode is engaged - the
// native code can still reset the fade/visibility TIMER whenever it
// wants (this never touches that, so the widget's own show/hide
// animation is untouched), it just never gets to make the CONTENT say
// anything but ours.
static void PinEndlessBannerTextEveryFrame(uint32_t globalState) {
    if (!ENDLESS_BANNER_OVERRIDE_ENABLED || !g_endlessMode) return;
    WriteEndlessBannerTextOnly(globalState);
}

// Current HP, found live via memscan.py (scanned the player entity for
// 4 at full health, narrowed to 3 after taking one hit) - confirmed
// stable at this single offset.
static const uintptr_t PLAYER_HP_OFFSET = 0x140;

static void GrantPracticeLoadout(uintptr_t moduleBase, uint32_t globalState) {
    uint32_t playerEntity = *reinterpret_cast<uint32_t*>(globalState + PLAYER1_ENTITY_PTR_OFFSET);
    if (!playerEntity) return;

    // Health otherwise carries over across a forced warp - confirmed
    // live - which isn't wanted for a fresh attempt; always start full.
    // Unconditional (not gated on g_endlessMode/g_olmecMode): this
    // function only ever runs as a result of a deliberate mod-driven
    // warp (mode switch, area switch, boss click, quick restart) - never
    // during plain shop-mode/vanilla play, so there's no case where this
    // would fire unwanted.
    *reinterpret_cast<int32_t*>(playerEntity + PLAYER_HP_OFFSET) = 4;

    *reinterpret_cast<int32_t*>(globalState + PLAYER1_STATS_OFFSET + STATS_BOMBS_OFFSET) = 16;

    // Mattock moved to a direct held_item/held_meta write in
    // ApplyLockedItems (confirmed working there, every frame) -
    // CallSpawnEntity from inside our own DLL produces an invisible/
    // inert entity anyway (never shows up in the game's own active
    // entity list - see CallSpawnEntity's own comment), so the old
    // floor-spawn path was never actually functional for it.
    //
    // Paste doesn't need a one-time grant here at all, same as jetpack -
    // it's a simple worn-flag ApplyLockedItems already forces every
    // frame (see STATS_PASTE_WORN_OFFSET). The old held_item/held_meta/
    // priority-window dance that used to live here was solving a
    // held-item-slot race that paste was never actually part of.

    g_equipPending = false;
}

// FUN_004673a0 - the real per-frame game tick (confirmed: it calls
// SteamAPI_RunCallbacks() as its very first line, then dispatches by
// screen_state). Calling it directly, repeatedly, instead of patching or
// hand-replicating any individual piece of state, lets the REAL vanilla
// Olmec cutscene (camera pan, control lock, the actual SpawnEntity calls
// in FUN_004bdec0) run to completion for real - just compressed into a
// tight loop within a single one of our own rendered frames instead of
// ~12 real seconds. Nothing is faked or guessed at here, which is the
// whole point: the direct-replication approach (hand-writing the same
// fields specs.dll's onLevelStartOlmec does) kept hitting real walls -
// a manually spawned entity never registered into the active entity
// list the game actually walks, and moving the spawn call to its own
// thread (to match how the proven-reliable external spawn_item.py tool
// calls it) crashed the game outright. No parameters, no implicit
// registers - a plain call.
static const uintptr_t MAIN_TICK_RVA = 0x673A0;
static void CallMainTick(uintptr_t moduleBase) {
    uintptr_t target = moduleBase + MAIN_TICK_RVA;
    __asm {
        mov eax, target
        call eax
    }
}

// The REAL warp-to-level recipe, lifted directly from the game's own
// code - not reverse-engineered guesswork. Found by decompiling
// FUN_004b2340, a command dispatcher (network-sync/cheat-code handler)
// that includes commands like "go to world 1 level 1": for every one of
// those commands, it does exactly this sequence, then sets +0x4405d4 to
// a hardcoded target level matching the command (0 for "world 1 level
// 1"). This is the actual mechanism the shipped game uses to teleport to
// an arbitrary level - both of tonight's earlier hand-built sequences
// (screen_state=3 with sub_state=0x12, and specs' own screen_state=1
// with nothing else) were guesses that each got part of this right and
// part wrong, which is why one crashed on death and the other re-
// triggered Yang's intro journal. This one is neither guess.
static void WarpToLevel(uintptr_t moduleBase, uint32_t globalState, bool setTarget, int32_t targetLevel) {
    CallResetFlagsFunction(moduleBase, globalState);
    *reinterpret_cast<int32_t*>(globalState + 0x58) = 1;
    *reinterpret_cast<int32_t*>(globalState + 0x5C) = 0;
    *reinterpret_cast<int32_t*>(globalState + 0x54) = 0x16;
    CallOuterWarpFunction(moduleBase, globalState);
    CallInnerWarpFunction(moduleBase, globalState);
    if (setTarget) {
        *reinterpret_cast<int32_t*>(globalState + 0x4405D4) = targetLevel;
    }
}

// Same family as the door-exit recipe in TickPracticeMode below (reset-
// flags + sub_state=0 + 0x54=0x16 + screen_state=1 + inner), which has
// been reliable across many normal-level transitions all session - but
// critically still WITHOUT the outer call, which is what interfered with
// Olmec's one-time spawn/wake-up trigger (confirmed via a live entity
// scan: outer's extensive per-run resets left zero of his setup entities
// in the world). An earlier version of this dropped the reset-flags/
// sub_state/+0x54 writes entirely to mirror specs' own bare button
// recipe, which turned out to be insufficient for a NORMAL level entry
// (1-1 got stuck in Loading1 indefinitely) even though it happened to be
// fine for Olmec's own heavier custom room. This restores those three
// writes - still no outer - which should make both work.
static void WarpToLevelViaSpecsButton(uintptr_t moduleBase, uint32_t globalState, int32_t targetLevel) {
    // REVERTED: tried using sub_state=0x16 instead of 0 here specifically
    // when warping while paused, to mimic the pause menu's own "Resume"
    // exit transition (which calls FUN_004bdec0 again via that exact
    // sub_state value) and fix the pause UI staying stuck after a warp.
    // All testing immediately after this change started hitting a NEW,
    // 100%-reliable crash (null player-entity pointer dereferenced by the
    // vanilla camera-follow code, FUN_00465aa0) across every scenario
    // tested - strongly suggesting this specific change destabilized the
    // engine's own state machine well beyond just the pause case. Back to
    // always using 0 until the pause-stuck issue can be revisited more
    // carefully, in isolation.
    CallResetFlagsFunction(moduleBase, globalState);
    *reinterpret_cast<int32_t*>(globalState + 0x58) = 1;
    *reinterpret_cast<int32_t*>(globalState + 0x5C) = 0;
    *reinterpret_cast<int32_t*>(globalState + 0x54) = 0x16;
    CallInnerWarpFunction(moduleBase, globalState);
    *reinterpret_cast<int32_t*>(globalState + 0x4405D4) = targetLevel;
}

// ROOT-CAUSE FIX for the null-player-entity crash (0xc0000005 at a
// confirmed, always-identical fault offset across every crash dump
// collected this session - "warp while a menu is open", "switch bosses
// right after dying", and "die anywhere in a normal adventure run" all
// produced the exact same crash). Decompiling the crash site inside the
// vanilla per-frame misc/camera-update function (FUN_00465aa0) found the
// real cause: it already searches all 4 player slots for a valid entity
// if slot 0 is null (normal single-player cases never need this - player
// 1 always exists - but the real recipe's "outer" per-run reset,
// something we must use for crash-avoidance on death, briefly leaves ALL
// 4 slots null at once during an instant warp, something that can never
// happen in unmodded play). The fallback loop has a latent bug: if EVERY
// slot comes back null, it still leaves the index pointing at the
// original (null) slot, which the code then dereferences unconditionally
// a few lines later - the exact crash. A transient all-null window is
// otherwise harmless (confirmed live: even normal, un-modded door exits
// briefly show a null player entity for ~10-150ms while the next one
// constructs) - it only turns fatal if this specific code happens to run
// during that exact window, which our heavier warp recipes make far more
// likely to hit than a normal transition would.
//
// Fixed with a minimal inline hook at the exact dereference (0x466090 -
// confirmed via a Windows crash dump's fault offset, and independently
// via decompiling the surrounding function), not by trying to prevent
// the null window itself (which would mean rewriting how the warp/reset
// recipes work, risking all the same instability every other attempt at
// changing those caused this session). The patched site becomes:
//   MOV EAX, [EDI+EBP*4+0x440684]   (relocated, unchanged)
//   TEST EAX, EAX
//   JZ <0x4660c3>                   (skip the whole unsafe block if every
//                                    player slot really is null - jumps to
//                                    the same place the vanilla code falls
//                                    through to right after it anyway)
//   JMP <0x466097>                  (otherwise resume normal execution)
// This changes nothing about ANY normal frame (the jump is only ever
// taken in the exact case that currently crashes), and only affects this
// one function - not Olmec's setup, not the camera object, not anything
// else sharing nearby offsets.
static bool g_cameraNullFixInstalled = false;

static void InstallCameraNullEntityFix(uintptr_t moduleBase) {
    if (g_cameraNullFixInstalled) return;
    g_cameraNullFixInstalled = true;

    const uintptr_t HOOK_RVA = 0x66090;
    const uintptr_t SKIP_RVA = 0x660C3;   // vanilla fallthrough right after the unsafe block
    const uintptr_t RETURN_RVA = 0x66097; // right after the relocated 7-byte instruction

    uint8_t* hookAddr = reinterpret_cast<uint8_t*>(moduleBase + HOOK_RVA);
    uintptr_t skipAddr = moduleBase + SKIP_RVA;
    uintptr_t returnAddr = moduleBase + RETURN_RVA;

    // Confirm the bytes we're about to overwrite are exactly what we
    // expect before touching anything - if this ever doesn't match (a
    // different game build, a patch, antivirus tampering), bail out
    // rather than risk corrupting unrelated code.
    static const uint8_t expected[7] = {0x8B, 0x84, 0xAF, 0x84, 0x06, 0x44, 0x00};
    if (memcmp(hookAddr, expected, sizeof(expected)) != 0) {
        return;
    }

    void* cave = VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!cave) return;
    uint8_t* c = reinterpret_cast<uint8_t*>(cave);

    // Relocated original instruction (7 bytes) - absolute/register-based
    // addressing, safe to copy verbatim to a new location.
    memcpy(c, expected, 7);
    int off = 7;

    // TEST EAX, EAX
    c[off++] = 0x85; c[off++] = 0xC0;

    // JZ rel32 -> skipAddr
    c[off] = 0x0F; c[off + 1] = 0x84;
    int32_t jzRel = static_cast<int32_t>(skipAddr - (reinterpret_cast<uintptr_t>(c) + off + 6));
    memcpy(c + off + 2, &jzRel, 4);
    off += 6;

    // JMP rel32 -> returnAddr
    c[off] = 0xE9;
    int32_t jmpRel = static_cast<int32_t>(returnAddr - (reinterpret_cast<uintptr_t>(c) + off + 5));
    memcpy(c + off + 1, &jmpRel, 4);

    // Patch the hook site: JMP rel32 -> cave, padded to the original
    // 7-byte instruction's length with 2 NOPs.
    DWORD oldProtect;
    if (VirtualProtect(hookAddr, 7, PAGE_EXECUTE_READWRITE, &oldProtect)) {
        hookAddr[0] = 0xE9;
        int32_t hookRel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(cave) - (reinterpret_cast<uintptr_t>(hookAddr) + 5));
        memcpy(hookAddr + 1, &hookRel, 4);
        hookAddr[5] = 0x90;
        hookAddr[6] = 0x90;
        DWORD unused;
        VirtualProtect(hookAddr, 7, oldProtect, &unused);
    }
}

// The native "Pro HUD" persistent level readout (a small icon + plain
// "W-L" text under the timer row, distinct from the big transient
// level-transition banner - see the banner override code's own history
// above) was tracked down this session via Cheat Engine's "find out what
// accesses this address" on the live level field (globalState+0x4405D4),
// cross-referenced against Ghidra's list of functions that also touch the
// Pro HUD flag (globalState+0x4405c8). It lives inside the same big
// function that assembles the Pro HUD timer/par-time text, at two tiny,
// self-contained spots:
//   World digit  (RVA 0xB5939): FILD dword [esi+0x4405D4]; ... computes
//                (level * 0.25) truncated to int, formatted via an
//                itoa-style call.
//   Level digit  (RVA 0xB598B): MOV EAX,[EAX+0x4405D4]; ... computes
//                level MOD 4 (with the sign-corrected AND trick), mapping
//                a result of 0 to 4, then formats that.
// Neither value is ever cached anywhere in memory - both are rebuilt into
// a stack-local buffer fresh every single frame straight from the live
// level field and immediately handed to the formatter, which is exactly
// why extensive memory-value scanning earlier this session (for the
// displayed digits, as both ints and, by extension, any cached form)
// never found a stable address holding them: there isn't one.
// This matters for endless mode because the real level field (written by
// TickPracticeMode's door-exit handler) must stay within the engaged
// area's own normal 0-3 range for level generation to stay correct - it
// can never actually hold a warp-target for "1-5" (there is no such
// level). So showing "1-5", "1-6", ... requires decoupling the DISPLAY
// from that field's real value, without touching level generation at all.
// Each hook steals the 6-byte instruction at its site (both happen to be
// exactly 6 bytes - enough room for a 5-byte relative JMP plus 1 NOP) and
// redirects to a small executable cave that either replays the original
// instruction unchanged (not in endless mode - zero behavioral change for
// every other case, including normal single-player and boss-practice
// mode) or substitutes our own virtual world/level numbers, built to land
// back in the native code with the exact same register and stack state
// the original instruction would have produced, so everything downstream
// (the itoa-style formatting, the draw call) runs completely unmodified.
static bool g_endlessHudDigitHooksInstalled = false;

// Unlike InstallCameraNullEntityFix's cave (fully self-contained: just a
// TEST/JZ/JMP with no outside references), these two caves embed absolute
// addresses of THIS DLL's own globals (g_endlessMode and friends) so the
// patched game code can check/read them every frame. That means - unlike
// the camera fix - they are NOT safe to just leave in place across an
// unload: once FreeLibrary unmaps this DLL, those addresses go invalid,
// and the very next frame (this runs unconditionally, every frame,
// whenever Pro HUD's level text is built) would dereference freed memory
// and crash. So, unlike the camera fix, this one DOES need an explicit
// revert, called from RestoreHook() below before FreeLibrary runs -
// writing the original bytes straight back, since they're fixed known
// constants (no need to have stored them separately).
static void RestoreEndlessHudDigitHooks(uintptr_t moduleBase) {
    if (!g_endlessHudDigitHooksInstalled) return;
    g_endlessHudDigitHooksInstalled = false;

    static const uint8_t worldExpected[6] = {0xDB, 0x86, 0xD4, 0x05, 0x44, 0x00};
    static const uint8_t sublevelExpected[6] = {0x8B, 0x80, 0xD4, 0x05, 0x44, 0x00};
    uint8_t* worldHookAddr = reinterpret_cast<uint8_t*>(moduleBase + 0xB5939);
    uint8_t* sublevelHookAddr = reinterpret_cast<uint8_t*>(moduleBase + 0xB598B);

    DWORD oldProtect;
    if (VirtualProtect(worldHookAddr, 6, PAGE_EXECUTE_READWRITE, &oldProtect)) {
        memcpy(worldHookAddr, worldExpected, 6);
        DWORD unused;
        VirtualProtect(worldHookAddr, 6, oldProtect, &unused);
    }
    if (VirtualProtect(sublevelHookAddr, 6, PAGE_EXECUTE_READWRITE, &oldProtect)) {
        memcpy(sublevelHookAddr, sublevelExpected, 6);
        DWORD unused;
        VirtualProtect(sublevelHookAddr, 6, oldProtect, &unused);
    }
}

static void InstallEndlessHudDigitHooks(uintptr_t moduleBase) {
    if (g_endlessHudDigitHooksInstalled) return;
    g_endlessHudDigitHooksInstalled = true;

    const uintptr_t WORLD_HOOK_RVA = 0xB5939;
    const uintptr_t WORLD_RESUME_NORMAL_RVA = 0xB593F;   // hook + 6 (stolen instruction length)
    const uintptr_t WORLD_RESUME_OVERRIDE_RVA = 0xB5955; // native "push 0xa" that starts the format call

    const uintptr_t SUBLEVEL_HOOK_RVA = 0xB598B;
    const uintptr_t SUBLEVEL_RESUME_NORMAL_RVA = 0xB5991;   // hook + 6
    const uintptr_t SUBLEVEL_RESUME_OVERRIDE_RVA = 0xB59B2; // native "call" that formats the value

    uint8_t* worldHookAddr = reinterpret_cast<uint8_t*>(moduleBase + WORLD_HOOK_RVA);
    uint8_t* sublevelHookAddr = reinterpret_cast<uint8_t*>(moduleBase + SUBLEVEL_HOOK_RVA);
    uintptr_t worldResumeNormal = moduleBase + WORLD_RESUME_NORMAL_RVA;
    uintptr_t worldResumeOverride = moduleBase + WORLD_RESUME_OVERRIDE_RVA;
    uintptr_t sublevelResumeNormal = moduleBase + SUBLEVEL_RESUME_NORMAL_RVA;
    uintptr_t sublevelResumeOverride = moduleBase + SUBLEVEL_RESUME_OVERRIDE_RVA;

    // Confirm both sites are exactly what we expect before touching
    // anything - if a different game build ever changes these, bail out
    // rather than risk corrupting unrelated code (same discipline as
    // InstallCameraNullEntityFix above).
    static const uint8_t worldExpected[6] = {0xDB, 0x86, 0xD4, 0x05, 0x44, 0x00};
    static const uint8_t sublevelExpected[6] = {0x8B, 0x80, 0xD4, 0x05, 0x44, 0x00};
    if (memcmp(worldHookAddr, worldExpected, 6) != 0) return;
    if (memcmp(sublevelHookAddr, sublevelExpected, 6) != 0) return;

    void* cave = VirtualAlloc(nullptr, 128, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!cave) return;
    uint8_t* c = reinterpret_cast<uint8_t*>(cave);
    int off = 0;

    auto emitJmpRel32 = [&](uintptr_t target) {
        c[off] = 0xE9;
        int32_t rel = static_cast<int32_t>(target - (reinterpret_cast<uintptr_t>(c) + off + 5));
        memcpy(c + off + 1, &rel, 4);
        off += 5;
    };

    // ---- World digit cave ----
    uint8_t* worldCave = c + off;
    // CMP BYTE [&g_endlessMode], 0
    c[off++] = 0x80; c[off++] = 0x3D;
    { uint32_t a = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&g_endlessMode)); memcpy(c + off, &a, 4); off += 4; }
    c[off++] = 0x00;
    // JE normal (rel32, patched once we know the label's offset)
    c[off++] = 0x0F; c[off++] = 0x84;
    int worldJeRelPos = off; off += 4;
    // endless path: SUB ESP,8 ; MOV EAX,[&g_endlessWorldNumMinusOne] ;
    // INC EAX ; JMP worldResumeOverride
    // Request: "also make the world number 7" - was [&g_endlessArea]
    // (so this could only ever show area+1, 1..5) - now reads a value
    // we keep as AREA_WORLD_NUM[g_endlessArea]-1, so the same INC
    // produces the correct number for any area, including Random's
    // non-sequential 7 (see g_endlessWorldNumMinusOne's own comment).
    c[off++] = 0x83; c[off++] = 0xEC; c[off++] = 0x08;
    c[off++] = 0xA1; // MOV EAX, [addr] (absolute, no ModRM needed for this form)
    { uint32_t a = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&g_endlessWorldNumMinusOne)); memcpy(c + off, &a, 4); off += 4; }
    c[off++] = 0x40; // INC EAX
    emitJmpRel32(worldResumeOverride);
    // normal path (JE target): relocated original FILD, then JMP back
    int worldNormalLabel = off;
    { int32_t rel = static_cast<int32_t>(worldNormalLabel - (worldJeRelPos + 4)); memcpy(c + worldJeRelPos, &rel, 4); }
    memcpy(c + off, worldExpected, 6); off += 6;
    emitJmpRel32(worldResumeNormal);

    // ---- Sublevel digit cave ----
    uint8_t* sublevelCave = c + off;
    // CMP BYTE [&g_endlessMode], 0
    c[off++] = 0x80; c[off++] = 0x3D;
    { uint32_t a = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&g_endlessMode)); memcpy(c + off, &a, 4); off += 4; }
    c[off++] = 0x00;
    // JE normal
    c[off++] = 0x0F; c[off++] = 0x84;
    int sublevelJeRelPos = off; off += 4;
    // endless path: MOV EAX,[&g_endlessLevelsCompleted] ; INC EAX ;
    // PUSH 0xA ; PUSH 3 ; LEA EDX,[ESP+0x40] ; PUSH EDX ; PUSH EAX ;
    // JMP sublevelResumeOverride
    // (replicates the exact push sequence the native "value != 0" branch
    // takes, so the stack is byte-for-byte what the format call expects -
    // see this function's own comment above for the derivation.)
    c[off++] = 0xA1;
    { uint32_t a = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&g_endlessLevelsCompleted)); memcpy(c + off, &a, 4); off += 4; }
    c[off++] = 0x40; // INC EAX
    c[off++] = 0x6A; c[off++] = 0x0A; // PUSH 0xA
    c[off++] = 0x6A; c[off++] = 0x03; // PUSH 3
    c[off++] = 0x8D; c[off++] = 0x54; c[off++] = 0x24; c[off++] = 0x40; // LEA EDX,[ESP+0x40]
    c[off++] = 0x52; // PUSH EDX
    c[off++] = 0x50; // PUSH EAX
    emitJmpRel32(sublevelResumeOverride);
    // normal path (JE target): relocated original MOV, then JMP back
    int sublevelNormalLabel = off;
    { int32_t rel = static_cast<int32_t>(sublevelNormalLabel - (sublevelJeRelPos + 4)); memcpy(c + sublevelJeRelPos, &rel, 4); }
    memcpy(c + off, sublevelExpected, 6); off += 6;
    emitJmpRel32(sublevelResumeNormal);

    // Patch both hook sites: JMP rel32 -> cave, padded to the stolen
    // 6-byte instruction's length with 1 NOP.
    DWORD oldProtect;
    if (VirtualProtect(worldHookAddr, 6, PAGE_EXECUTE_READWRITE, &oldProtect)) {
        worldHookAddr[0] = 0xE9;
        int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(worldCave) - (reinterpret_cast<uintptr_t>(worldHookAddr) + 5));
        memcpy(worldHookAddr + 1, &rel, 4);
        worldHookAddr[5] = 0x90;
        DWORD unused;
        VirtualProtect(worldHookAddr, 6, oldProtect, &unused);
    }
    if (VirtualProtect(sublevelHookAddr, 6, PAGE_EXECUTE_READWRITE, &oldProtect)) {
        sublevelHookAddr[0] = 0xE9;
        int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(sublevelCave) - (reinterpret_cast<uintptr_t>(sublevelHookAddr) + 5));
        memcpy(sublevelHookAddr + 1, &rel, 4);
        sublevelHookAddr[5] = 0x90;
        DWORD unused;
        VirtualProtect(sublevelHookAddr, 6, oldProtect, &unused);
    }
}

// The transient level-transition banner ("MINES 1-3") was deliberately
// left fully vanilla earlier this session after two attempts to rewrite
// its text both caused visible glitching (see ENDLESS_BANNER_OVERRIDE_ENABLED
// and its own long history, still in this file, disabled). Now that the
// persistent HUD digit is confirmed correct, the banner showing the real,
// wrapping (1-1..1-4) level instead of the virtual ever-climbing one is
// the one remaining mismatch - but given the proven fragility of trying
// to RE-TEXT it against the game's own native refresh timing, this takes
// the safer route the user explicitly OK'd as a fallback: suppress the
// banner outright in endless mode (leave it simply not appearing) rather
// than risk a third glitchy rewrite attempt.
//
// FUN_00470290 (populates the banner text buffer) is always immediately
// followed by a call to FUN_004b9390 (resets the fade/visibility timer
// and actually copies the text into the renderer's own display buffer -
// see that function's own long-established notes) - skipping ONLY this
// second call means the banner's text buffer may still get populated,
// but nothing ever makes it visible or resets its timer, so it simply
// doesn't show. There are two call sites in FUN_004698e0 (live-confirmed
// via disassembly - likely one for a normal door-exit, one for another
// entry path such as revival); both get hooked, sharing one stub, since
// neither needs anything site-specific - they just conditionally forward
// to the exact same original target either way.
static bool g_bannerSuppressHookInstalled = false;

static void RestoreBannerSuppressHook(uintptr_t moduleBase) {
    if (!g_bannerSuppressHookInstalled) return;
    g_bannerSuppressHookInstalled = false;

    const uintptr_t CALL_SITE_1_RVA = 0x69C6A;
    const uintptr_t CALL_SITE_2_RVA = 0x6A0EF;
    const uintptr_t TARGET_RVA = 0xB9390; // FUN_004b9390

    uint8_t* site1 = reinterpret_cast<uint8_t*>(moduleBase + CALL_SITE_1_RVA);
    uint8_t* site2 = reinterpret_cast<uint8_t*>(moduleBase + CALL_SITE_2_RVA);
    uintptr_t target = moduleBase + TARGET_RVA;

    DWORD oldProtect;
    for (uint8_t* site : {site1, site2}) {
        if (VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &oldProtect)) {
            site[0] = 0xE8;
            int32_t rel = static_cast<int32_t>(target - (reinterpret_cast<uintptr_t>(site) + 5));
            memcpy(site + 1, &rel, 4);
            DWORD unused;
            VirtualProtect(site, 5, oldProtect, &unused);
        }
    }
}

static void InstallBannerSuppressHook(uintptr_t moduleBase) {
    if (g_bannerSuppressHookInstalled) return;
    g_bannerSuppressHookInstalled = true;

    const uintptr_t CALL_SITE_1_RVA = 0x69C6A;
    const uintptr_t CALL_SITE_2_RVA = 0x6A0EF;
    const uintptr_t TARGET_RVA = 0xB9390; // FUN_004b9390

    uint8_t* site1 = reinterpret_cast<uint8_t*>(moduleBase + CALL_SITE_1_RVA);
    uint8_t* site2 = reinterpret_cast<uint8_t*>(moduleBase + CALL_SITE_2_RVA);
    uintptr_t target = moduleBase + TARGET_RVA;

    // Confirm both sites really are CALL rel32 targeting FUN_004b9390
    // before touching anything - bail rather than risk corrupting
    // unrelated code if a different game build ever changes this.
    for (uint8_t* site : {site1, site2}) {
        if (site[0] != 0xE8) return;
        int32_t rel;
        memcpy(&rel, site + 1, 4);
        uintptr_t actualTarget = reinterpret_cast<uintptr_t>(site) + 5 + rel;
        if (actualTarget != target) return;
    }

    void* cave = VirtualAlloc(nullptr, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!cave) return;
    uint8_t* c = reinterpret_cast<uint8_t*>(cave);
    int off = 0;

    // CMP BYTE [&g_endlessMode], 0
    c[off++] = 0x80; c[off++] = 0x3D;
    { uint32_t a = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&g_endlessMode)); memcpy(c + off, &a, 4); off += 4; }
    c[off++] = 0x00;
    // JNE skip (short - skip's offset below is only a few bytes ahead)
    int jneOpPos = off;
    c[off++] = 0x75; off++; // rel8 placeholder
    // CALL target (original FUN_004b9390)
    c[off] = 0xE8;
    { int32_t rel = static_cast<int32_t>(target - (reinterpret_cast<uintptr_t>(c) + off + 5)); memcpy(c + off + 1, &rel, 4); }
    off += 5;
    // skip: RET
    int skipLabel = off;
    c[jneOpPos + 1] = static_cast<uint8_t>(skipLabel - (jneOpPos + 2));
    c[off++] = 0xC3;

    DWORD oldProtect;
    for (uint8_t* site : {site1, site2}) {
        if (VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &oldProtect)) {
            site[0] = 0xE8;
            int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(c) - (reinterpret_cast<uintptr_t>(site) + 5));
            memcpy(site + 1, &rel, 4);
            DWORD unused;
            VirtualProtect(site, 5, oldProtect, &unused);
        }
    }
}

// Fast-forwards an Olmec/Yama transition (loading -> circle/iris reveal
// -> cutscene lock) in one continuous burst, from wherever it's called
// to the moment the lock clears - so no intermediate frame, whatever
// phase it's in, is ever rendered. Shared by both trigger points that
// need it: the direct icon-click warp (g_forceWarpToStart handling) and
// Quick Restart (which doesn't go through that flag at all - it's the
// game's own native restart button, only observable by watching
// screenState leave the death screen).
static void RunOlmecTransitionBurst(uintptr_t moduleBase, uint32_t globalState) {
    // Request: "i dont want it to clear the selected item loadouts on
    // warp" - forcing the full reset recipe on every boss-warp click
    // (see ClickBossIcon) clears bombs/ropes/held-item to vanilla
    // defaults, and this burst then ticks through the entire loading/
    // fade/lock window with NO real frames in between - meaning no
    // chance for ApplyLockedItems' normal every-frame reinforcement to
    // run before whatever reads those fields at entity-construction
    // time does (see ApplyLockedItems' own comment on why that timing
    // matters). Calling it once right here, before ticking starts,
    // makes sure the chosen loadout is already sitting there correctly
    // for the whole burst, not just once a real frame resumes after it.
    //
    // Paste's old race condition here (mashing the boss warp button
    // losing the grant about half the time) was a symptom of the whole
    // held_item/priority-window approach being the wrong mechanism to
    // begin with - now that it's a plain worn-flag ApplyLockedItems
    // forces every frame regardless of entity/timing (see
    // STATS_PASTE_WORN_OFFSET), there's no race left to close here.
    ApplyLockedItems(globalState);
    DWORD burstStart = GetTickCount();
    int ticksRun = 0;
    const int MAX_BURST_TICKS = 3000; // safety cap, well above any real transition duration
    while (ticksRun < MAX_BURST_TICKS) {
        int32_t lvl = *reinterpret_cast<int32_t*>(globalState + 0x4405D4);
        int32_t ss = *reinterpret_cast<int32_t*>(globalState + 0x58);
        int32_t sub = *reinterpret_cast<int32_t*>(globalState + 0x5C);
        if (ss == 0 && lvl == g_bossTarget + 1 && sub != 0) break; // reached the lock
        CallMainTick(moduleBase);
        ticksRun++;
    }
    while (ticksRun < MAX_BURST_TICKS) {
        CallMainTick(moduleBase);
        ticksRun++;
        if (*reinterpret_cast<int32_t*>(globalState + 0x5C) == 0) break; // lock cleared
    }
    g_diagLastBurstMs = static_cast<int32_t>(GetTickCount() - burstStart);
    g_diagLastBurstTicks = ticksRun;
}

// Fast-forwards an ORDINARY (non-boss) level transition - loading plus
// the brief settle flicker between leaving one level and the next
// becoming fully playable - in one continuous burst, so none of it is
// ever rendered. Unlike RunOlmecTransitionBurst, there's no cutscene
// lock to wait for here: confirmed live via tools/door_exit_fade_probe.py
// that sub_state clears again almost immediately on an ordinary door
// exit (same tick our own tally-screen skip fires), well before the
// next level even starts loading - a plain level has nothing resembling
// Olmec/Yama's ~2.5s reveal cutscene. So this just ticks until the
// level is actually playable (screenState==0, entity exists) and stays
// that way for several consecutive ticks - a single screenState==0
// reading can still be a one-tick flicker before it drops back into
// loading again (also confirmed live: 0 -> 2 -> 0 before it really
// settles).
// expectedTarget: the WRITE-TARGET value just passed to WarpToLevel/
// WarpToLevelViaSpecsButton (0 for 1-1, etc.), or -1 when this burst is
// just riding out a NATURAL door-exit advance with no specific forced
// target to verify. Request: "beating 0-4 takes me to 1-1... a whole
// extra level to play" - confirmed live via tools/watch_lobby_warp.py
// that switching into Practice Mode from a truly fresh pregame lobby
// landed on a fully playable, fully real level sitting at the live
// field's raw WRITE-TARGET value (0) instead of the settled "+1" value
// every other confirmed-arrived check in this file uses (e.g.
// RunOlmecTransitionBurst's own "lvl == g_bossTarget + 1", and the
// bounce-through-1-1 code's "level == 1"). This function's stability
// check never verified it was WHICH level that just became playable -
// only that screenState==0 and an entity exists - so a stale pre-write
// level value settling into a real, playable (but wrong) level before
// our target write took effect was accepted as "arrived" and handed
// back to real rendering, letting the player walk through and exit an
// entire extra level before ever reaching the actually-intended one.
// Requiring lvl == expectedTarget + 1 too (skipped when -1) closes that
// gap the same way Olmec/Yama's own burst already does.
static void RunLevelLoadBurst(uintptr_t moduleBase, uint32_t globalState, int32_t expectedTarget = -1) {
    // Same fix as RunOlmecTransitionBurst's own comment - reassert the
    // chosen loadout before ticking starts, so a reset-then-burst warp
    // doesn't lose it to the burst having no real frames to run
    // ApplyLockedItems' normal reinforcement in.
    ApplyLockedItems(globalState);
    DWORD burstStart = GetTickCount();
    int ticksRun = 0;
    const int MAX_BURST_TICKS = 3000;
    int stableTicks = 0;
    // Guessing a fixed number of extra ticks here (6, then 60) didn't
    // remove the camera jump either way - live-tunable via the in-panel
    // slider now instead (see g_burstSettleTicks), clamped to at least 1
    // so the loop always runs long enough to actually reach the playable
    // state at least once.
    int requiredStableTicks = g_burstSettleTicks < 1 ? 1 : g_burstSettleTicks;
    while (ticksRun < MAX_BURST_TICKS && stableTicks < requiredStableTicks) {
        int32_t ss = *reinterpret_cast<int32_t*>(globalState + 0x58);
        int32_t lvl = *reinterpret_cast<int32_t*>(globalState + 0x4405D4);
        uint32_t ent = *reinterpret_cast<uint32_t*>(globalState + PLAYER1_ENTITY_PTR_OFFSET);
        bool levelOk = (expectedTarget < 0) || (lvl == expectedTarget + 1);
        stableTicks = (ss == 0 && ent != 0 && levelOk) ? (stableTicks + 1) : 0;
        CallMainTick(moduleBase);
        ticksRun++;
    }
    g_diagLastBurstMs = static_cast<int32_t>(GetTickCount() - burstStart);
    g_diagLastBurstTicks = ticksRun;

    // Arm the post-warp blanking (see g_settleBlanking's own comment) -
    // real frames from here on actually render (and Present), just
    // covered in black for a fixed duration to clear the drift.
    g_settleBlanking = true;
    g_settleBlankingFrameCount = 0;
}

// Request: "switching to shopmode does not warp at all" - this used to
// live inline inside TickPracticeMode, AFTER its own "if (g_mode ==
// MODE_SHOP) return;" early-out, so a warp requested by switching INTO
// Shop Mode (see SwitchMode's own request/comment) got flagged but never
// actually consumed/processed - TickPracticeMode bailed out before ever
// reaching this code. Extracted into its own self-contained function
// (computes its own moduleBase/globalState/screenState) so it can be
// called BEFORE that early-out instead, covering every mode uniformly.
// Returns true if a pending warp was just processed, so the caller can
// bail out for the rest of this frame, same as the original inline
// early-return did.
static bool ProcessForceWarp() {
    if (!g_forceWarpToStart) return false;
    uintptr_t moduleBase = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    uint32_t globalState = *reinterpret_cast<uint32_t*>(moduleBase + GLOBAL_STATE_STATIC_OFFSET);
    if (!globalState) return false;
    int32_t screenState = *reinterpret_cast<int32_t*>(globalState + 0x58);
    g_forceWarpToStart = false;
    if (g_forceWarpNeedsRevive) {
        // Triggered while actually dead - needs the full/outer
        // recipe (same one the normal auto-death-respawn uses) to
        // actually come back alive, not just change the level field.
        g_forceWarpNeedsRevive = false;
        WarpToLevel(moduleBase, globalState, true, g_forceWarpTarget);
    } else {
        // Request: "its just a regular mines level but 0-4 which
        // leads to 1-1" - this specific trigger (clicking straight
        // into Practice Mode from the pregame lobby, screenState==22
        // at click time - see SwitchMode's own comment) is the one
        // confirmed-live case of a real extra level on the very
        // first warp of a session. Same double-warp workaround as
        // the other lobby trigger site (TickPracticeMode's own
        // screenState==22 handler) - scoped tightly to just this
        // combination so every OTHER g_forceWarpToStart trigger
        // through this shared handler (endless engage, boss-switch
        // bounce, already-mid-run practice switches) is untouched.
        if (g_mode == MODE_PRACTICE && screenState == 22) {
            WarpToLevelViaSpecsButton(moduleBase, globalState, g_forceWarpTarget);
            RunLevelLoadBurst(moduleBase, globalState);
        }
        WarpToLevelViaSpecsButton(moduleBase, globalState, g_forceWarpTarget);
    }
    g_lastWarpTarget = g_forceWarpTarget;
    g_equipPending = true;
    g_lastWarpTick = GetTickCount();

    // Boss warp: the circle/iris reveal (confirmed live - an
    // expanding mask, ~2.5s) plays during the LOADING transition
    // right after this warp fires, well before the per-frame
    // "inLock" check below ever sees screenState==0/subState!=0 -
    // skipping it means fast-forwarding from THIS exact moment, not
    // waiting for a later frame to notice the lock has already
    // started. Runs the same shape of burst as the lock-skip below
    // (phase 1: tick until the lock condition is actually reached;
    // phase 2: tick until it clears again), all in one continuous
    // call so no intermediate frame - loading, fade, or cutscene -
    // is ever rendered in between.
    if (g_olmecMode) {
        // Covers both a real boss transition AND the bounce-through-1-1
        // case (g_pendingReturnTo1x1/g_pendingBossWarpAfterReset both
        // keep g_olmecMode true through here on purpose - see their own
        // comments) - this is the one burst type proven safe for a warp
        // that's leaving an active boss arena.
        RunOlmecTransitionBurst(moduleBase, globalState);
    } else if (g_mode == MODE_PRACTICE) {
        // Same request applied to the plain-practice case - e.g.
        // switching into Practice Mode itself warps to 1-1 (see
        // SwitchMode), and that transition's loading/settle should
        // be skipped too, same as a death-triggered one above. (Shop
        // Mode never reaches here - force-warping it was abandoned for
        // good, see SwitchMode's own FINAL comment.)
        RunLevelLoadBurst(moduleBase, globalState, g_lastWarpTarget);
    }
    return true;
}

// Request: "aggro from practice mode is carrying over to shopmod" /
// "it broke" - this used to live deep inside TickPracticeMode, AFTER its
// own Shop Mode early-return, same bug class as ProcessForceWarp. Once
// SwitchMode fires the Shop-mode-from-boss warp, g_mode flips to
// MODE_SHOP IMMEDIATELY (before the bounce-through-1-1 even starts) - so
// by the time this detector needed to run (on a LATER frame, once the
// burst has actually landed at 1-1), TickPracticeMode was bailing out at
// "if (g_mode == MODE_SHOP) return;" every single frame before ever
// reaching it. g_pendingReturnTo1x1 stayed armed forever, g_olmecMode
// never got cleared, and the game was left stuck with g_olmecMode=true
// while g_mode=MODE_SHOP - an inconsistent combination nothing else in
// this file expects, which is almost certainly what left screenState
// stuck at 4 instead of progressing to 0 (confirmed live: level read
// back correctly as 1 - the bounce itself worked - but screenState never
// moved across two separate reads a few seconds apart). The
// ClickReturnTo1x1 button never showed this because it never changes
// g_mode away from MODE_PRACTICE, so the equivalent check (further down,
// unchanged) kept running every frame same as always. Extracted here,
// before the Shop Mode early-return, exactly like ProcessForceWarp.
static void ProcessPendingReturnTo1x1() {
    if (!g_pendingReturnTo1x1) return;
    uintptr_t moduleBase = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    uint32_t globalState = *reinterpret_cast<uint32_t*>(moduleBase + GLOBAL_STATE_STATIC_OFFSET);
    if (!globalState) return;
    int32_t screenState = *reinterpret_cast<int32_t*>(globalState + 0x58);
    if (screenState != 0) return;
    int32_t level = *reinterpret_cast<int32_t*>(globalState + 0x4405D4);
    uint32_t playerEntity = *reinterpret_cast<uint32_t*>(globalState + PLAYER1_ENTITY_PTR_OFFSET);
    if (level == 1 && playerEntity != 0) {
        g_pendingReturnTo1x1 = false;
        g_olmecMode = false;
    }
}

static void TickPracticeMode() {
    // Request: "will it save across closing and opening the exe" - merge
    // in whatever the controller last loaded from disk (see
    // overlay_state.h's own comment). Runs unconditionally, before the
    // Shop Mode early-return below, so a reinjected DLL picks up last
    // session's PBs immediately rather than waiting for the player to
    // first leave Shop Mode. Pure shared-memory/local-array work, no
    // game-memory access needed, so it's cheap enough to just do every
    // frame rather than bother with a one-time consumed flag.
    if (g_state) {
        for (int i = 0; i < AREA_COUNT; i++) {
            if (g_state->endless_best_depth_seed[i] > g_endlessBestDepth[i]) {
                g_endlessBestDepth[i] = g_state->endless_best_depth_seed[i];
            }
        }
        // Request: "add a final time pb if olmec is beating ... saving
        // the final timer time to pb" - same seed-merge scheme as above,
        // but lower is better (a real fastest-time PB) and 0 means "no
        // record yet" on either side, so it's excluded rather than
        // always winning like max() would.
        int64_t seedOlmecTimeMs = g_state->endless_best_olmec_time_ms_seed;
        if (seedOlmecTimeMs > 0 && (g_endlessBestOlmecTimeMs == 0 || seedOlmecTimeMs < g_endlessBestOlmecTimeMs)) {
            g_endlessBestOlmecTimeMs = seedOlmecTimeMs;
        }
    }
    // Request: "switching to shopmode does not warp at all" - moved
    // before the Shop Mode early-return below (see ProcessForceWarp's
    // own comment) so a warp requested via switching INTO Shop Mode
    // actually gets processed instead of being silently dropped.
    if (ProcessForceWarp()) return;
    // Request: "aggro from practice mode is carrying over to shopmod" /
    // "it broke" - must also run before the Shop Mode early-return (see
    // ProcessPendingReturnTo1x1's own comment).
    ProcessPendingReturnTo1x1();
    if (g_mode == MODE_SHOP) return;
    uintptr_t moduleBase = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    uint32_t globalState = *reinterpret_cast<uint32_t*>(moduleBase + GLOBAL_STATE_STATIC_OFFSET);
    if (!globalState) return;

    // Runs every real frame (not inside any burst) regardless of
    // anything else below, so it keeps tracking even across a mode
    // switch mid-settle - see g_settleBlanking's own comment.
    if (g_settleBlanking) {
        g_settleBlankingFrameCount++;
        // Tried also force-locking sub_state here for the "inputs should
        // be locked during this time" request - froze the whole game
        // solid (confirmed live), so it clearly isn't a generic "player
        // locked" flag safe to force on a regular level the way it is
        // for Olmec/Yama. Reverted; input-lock for regular levels still
        // needs a different mechanism, not attempted again yet.
        //
        // A "stable for N frames" early-exit doesn't work here - live
        // capture showed the entity sits COMPLETELY FROZEN at the raw
        // spawn point for the first ~1.1s before the actual jump/drift
        // even starts, which already looks "stable" by any such check
        // and was releasing the blanking before the real movement even
        // began (confirmed live: "i dont notice your change at all").
        // Fixed duration instead, live-tunable via its own in-panel
        // slider (g_settleBlankFrames) rather than another guessed
        // constant.
        if (g_settleBlankingFrameCount >= g_settleBlankFrames) {
            g_settleBlanking = false;
        }
    }

    int32_t screenState = *reinterpret_cast<int32_t*>(globalState + 0x58);

    // Request/bug report: "yama exit wrongly ended the game" / "olmec sent
    // me to level 7-100 and crashed instead of just using the exit as a
    // vanilla exit ending" - yama_ending_probe.log proved a REAL boss win
    // (either one) never goes through the normal door-exit/
    // screenState==11 path at all: it jumps directly 1 -> 18, skipping 11
    // entirely, the instant a boss arena is actually cleared - this is
    // NOT specific to the true last level the way the original
    // clearedForcedOlmec attempt assumed (that code never fired - Olmec's
    // own real win hits this exact same 1->18 jump too, confirmed live,
    // which is why it was wrongly redirected into a normal continuation
    // instead of ending). The settled level value at the moment of the
    // jump is what actually distinguishes them: 20 (YAMA_LEVEL+1, same
    // "+1 once settled" convention AREA_END's own fix established) for
    // Yama, 16 (OLMEC_LEVEL+1) for Olmec. Only Yama's depth-50 capstone
    // wants to continue to 7-51 - redirect that one back into a normal
    // continuation before the game's own ending flow can act on it;
    // Olmec's depth-99 capstone is left completely untouched here so its
    // real win plays out exactly like a vanilla exit/ending, nothing
    // forced.
    if (g_endlessMode && g_endlessActiveArea == AREA_RANDOM) {
        static int32_t lastEndingWatchScreenState = -999;
        bool justEnteredEnding = (screenState == 18 && lastEndingWatchScreenState != 18);
        int32_t curLevel = *reinterpret_cast<int32_t*>(globalState + 0x4405D4);
        lastEndingWatchScreenState = screenState;
        // Request: "olmec ends the game" - settled: 6 straight attempts
        // to redirect AWAY from Olmec's own win-transition (immediate,
        // delayed/click-triggered, pinned-stage, heavier-reset recipe,
        // and finally a bare unconditional redirect identical to Yama's
        // own always-reliable one) all crashed at the exact same point,
        // regardless of timing, recipe, or whether we drew anything at
        // all - something inherent to Olmec's own structurally dynamic
        // arena (he IS the floor/room, unlike Yama's more conventional
        // fight), not our code. Decision: leave Olmec's real win-
        // transition completely untouched - whatever the real,
        // unmodified game does (its own ending/credits, or back to the
        // main menu) plays out exactly as vanilla, ending that Random
        // run; re-entering Endless > Random afterward is its own already-
        // reliable flow. Only Yama's depth-50 capstone still redirects
        // (curLevel == YAMA_LEVEL + 1 = 20) - Olmec's (16) is deliberately
        // excluded here.
        bool isYamaEnding = (curLevel == YAMA_LEVEL + 1);
        if (justEnteredEnding && isYamaEnding) {
            ContinueRandomRunPastEnding(moduleBase, globalState);
            screenState = *reinterpret_cast<int32_t*>(globalState + 0x58);
        } else if (justEnteredEnding && !isYamaEnding) {
            // Request: "add a final time pb if olmec is beating, making
            // the PB 7-99. and saving the final timer time to pb" -
            // RANDOM_OLMEC_DEPTH (99) is one past g_endlessLevelsCompleted
            // (98, set when Olmec's level was entered - see the
            // nextDepth logic below) since nothing increments it further
            // for this ending (left deliberately untouched otherwise, per
            // the comment above), so the depth achievement has to be
            // recorded explicitly here rather than falling out of the
            // normal per-door-exit bestDepth check. g_endlessBestDepth
            // always stores a levelsCompleted-style value (display is
            // always best+1 - see DrawEndlessPbLabel/every other write
            // site) - bug report: "beating olmec made pb 7-100 not 7-99"
            // was storing RANDOM_OLMEC_DEPTH (99) directly instead of
            // olmecAchievedLevelsCompleted (98), displaying 99+1=100.
            // The real clock fields (minutes/seconds/fractional-ms) are
            // the exact same ones pb_tracker's own game_reader.py already
            // reads for splits.
            int32_t olmecAchievedLevelsCompleted = RANDOM_OLMEC_DEPTH - 1;
            if (olmecAchievedLevelsCompleted > g_endlessBestDepth[g_endlessActiveArea]) {
                g_endlessBestDepth[g_endlessActiveArea] = olmecAchievedLevelsCompleted;
                if (g_state) {
                    g_state->endless_best_depth[g_endlessActiveArea] = olmecAchievedLevelsCompleted;
                }
            }
            int32_t totalMinutes = *reinterpret_cast<int32_t*>(globalState + 0x445940);
            int32_t totalSeconds = *reinterpret_cast<int32_t*>(globalState + 0x445944);
            double totalMsFrac = *reinterpret_cast<double*>(globalState + 0x445948);
            int64_t totalTimeMs = static_cast<int64_t>(totalMinutes) * 60000
                                 + static_cast<int64_t>(totalSeconds) * 1000
                                 + static_cast<int64_t>(totalMsFrac);
            if (totalTimeMs > 0 && (g_endlessBestOlmecTimeMs == 0 || totalTimeMs < g_endlessBestOlmecTimeMs)) {
                g_endlessBestOlmecTimeMs = totalTimeMs;
                if (g_state) {
                    g_state->endless_best_olmec_time_ms = totalTimeMs;
                }
            }
        }
    }

    // General settledness tracker, read by WarpSettling(). "Ending the
    // adventure" (quitting out via the pause menu) turned out to trigger
    // a much longer, messier cascade than a normal death - several
    // seconds of screenState/level/entity all changing together, with
    // entity pointers briefly going non-null and null again mid-cascade,
    // not just one clean death->respawn step. Enumerating every specific
    // state combination this and future cascades can pass through would
    // be endless whack-a-mole, so instead: track how many consecutive
    // frames this EXACT (screenState, sub_state, level, playerEntity)
    // tuple has held completely unchanged. A click is only let through
    // once that's held steady for a while, regardless of what the
    // specific values are - a transient look-alike mid-cascade won't
    // have been stable long enough to pass.
    {
        int32_t subStateNow = *reinterpret_cast<int32_t*>(globalState + 0x5C);
        int32_t levelNow = *reinterpret_cast<int32_t*>(globalState + 0x4405D4);
        uint32_t playerEntityNow = *reinterpret_cast<uint32_t*>(globalState + 0x440684);

        if (screenState == g_lastStableScreenState && subStateNow == g_lastStableSubState &&
            levelNow == g_lastStableLevel && playerEntityNow == g_lastStablePlayerEntity) {
            if (g_stableFrameCount < 1000000) g_stableFrameCount++;
        } else {
            g_stableFrameCount = 0;
            g_lastStableScreenState = screenState;
            g_lastStableSubState = subStateNow;
            g_lastStableLevel = levelNow;
            g_lastStablePlayerEntity = playerEntityNow;
        }

        // g_playerIsDead: sticky across the whole cascade, however many
        // frames/intermediate states it takes - see its own comment.
        //
        // The REAL bug, found live with auto-captured screenshots after
        // several wrong guesses below: screenState==3 ALONE is NOT a death
        // signal - it fires just from being near/walking into a door
        // (confirmed live: a screenshot taken the instant screenState read
        // 3 showed the player standing fully alive, 3 hearts, right next
        // to an open door). This branch had been treating 3 as always
        // equivalent to 30 (the real, unambiguous "Game Over" screen,
        // separately confirmed live via screenshot) this whole time (code
        // that predates this session's work) - resetting
        // g_endlessLevelsCompleted on ordinary door interactions, not just
        // real deaths. Exactly the "HUD drops to one level behind the
        // banner" / "counter never climbs past 1" symptoms reported live,
        // and almost certainly the original motivation for the two wrong
        // attempts below, neither of which were addressing a real death.
        //
        // The fix: DrawEndlessHud's own death-screen-hint code (further
        // down in this file) already solved this exact ambiguity
        // correctly - "a real death also kills the player entity itself,
        // which a normal, alive door exit never does". Reusing that same
        // proven (screenState==3 && playerEntity==0) check here instead
        // of either dropping 3 outright or guessing at a timing gate.
        //
        // (Kept for context - both were solving the wrong problem:
        // first attempt gated the ambiguous screenState==0+null-entity
        // case on g_stableFrameCount reaching 20; second attempt tied it
        // to a frames-since-door-exit counter instead. Neither touched
        // the real bug, which was screenState==3 itself being treated as
        // death regardless of whether the player entity was gone.)
        if ((screenState == 3 && playerEntityNow == 0) || screenState == 30) {
            if (!g_playerIsDead && g_endlessMode) {
                // Just died - reset the virtual-level counter for the
                // next attempt right away, rather than waiting to detect
                // landing exactly back at the area's own start. That
                // used to be the reset condition, but it only fires on a
                // Quick Restart specifically (redirected to AREA_START -
                // see ApplyLockedItems); Continue Adventure always lands
                // on 1-1 regardless of area, which never matched for any
                // area but Mines - confirmed live: the counter just kept
                // climbing straight through the death into the next
                // attempt whenever that happened. Resetting on the death
                // edge instead fires unconditionally, however the player
                // ends up respawning. Best-depth is already kept current
                // continuously via the door-exit branch below, so nothing
                // is lost by resetting the live counter here.
                g_endlessLevelsCompleted = 0;
                // Request: "pbs start counting for jungle even though
                // youre not in jungle yet" - this death/reset edge is
                // exactly the deferred-warp moment (see EngageEndlessArea's
                // own comment) - sync the actually-active/counted area to
                // whatever's now selected, right as the attempt counter
                // itself resets.
                g_endlessActiveArea = g_endlessArea;
                // Request: "it just stays as the first area type you
                // get. it should be random areas mixed in" - re-roll on
                // EVERY attempt (every death/Quick-Restart), not just the
                // first time Random gets engaged - matches
                // EngageEndlessArea's own unconditional re-roll for the
                // not-paused click case. Harmless no-op for every other
                // area (just reassigns the same value it already is).
                g_endlessActiveRealArea = (g_endlessArea == AREA_RANDOM) ? (PickWeightedRandomArea()) : g_endlessArea;
                g_diagDeathResets++;
            }
            g_playerIsDead = true;
        } else if (screenState == 0 && subStateNow == 0 && playerEntityNow != 0 && g_stableFrameCount >= 6) {
            if (g_playerIsDead && g_endlessMode && levelNow == AREA_START[g_endlessActiveRealArea]) {
                // Landed back at the area's own start (Quick Restart) -
                // refresh the native banner/HUD text for the new attempt.
                // If Continue Adventure was picked instead (lands on
                // 1-1, not necessarily this area's own start), this just
                // doesn't fire - same accepted "Continue Adventure ->
                // 1-1" asymmetry boss-practice mode already has; the
                // counter itself is already correctly reset above either
                // way.
                SetEndlessBannerText(globalState);
            }
            g_playerIsDead = false;
        }
    }

    ApplyLockedItems(globalState); // every frame, every state - see its own comment for why
    PinEndlessBannerTextEveryFrame(globalState);

    // "Continue Adventure" (the death screen's other option, alongside
    // Quick Restart) takes the slow route back into a run - through the
    // pregame lobby/character-select (screenState==22), not landing
    // directly in a level the way Quick Restart's own vanilla behavior
    // always has. While in boss-practice mode, skip that detour entirely
    // and warp straight to 1-1 the instant the lobby shows up - the same
    // "land directly in a level, no lobby stop" experience Quick Restart
    // itself provides, just via Continue Adventure instead. Gated on the
    // same cooldown as every other warp trigger here so it only fires
    // once per lobby visit, not every frame while sitting there.
    // Request: "End Adventure" (quitting out via the pause menu) lands
    // here too, same as Continue Adventure - extended from g_olmecMode
    // only to all of plain practice mode, with the same fade skip our
    // other practice-mode warps already get.
    if (g_mode == MODE_PRACTICE && screenState == 22 && GetTickCount() - g_lastWarpTick >= 4000) {
        // Request: "switching to practice mode in the pregame lobby goes
        // to 0-4 with 100% consistency" - this fires unconditionally the
        // very first tick g_mode reads MODE_PRACTICE while still sitting
        // in the lobby (g_lastWarpTick starts at 0, so the >=4000ms
        // cooldown is already satisfied the instant the game boots
        // straight into Practice Mode from a fresh lobby visit - not
        // just the Continue/End Adventure return case this was written
        // for). Same fix as SwitchMode's own click handler: the heavy
        // WarpToLevel recipe's "extensive per-run resets" corrupts a HUD
        // counter when run from here. WarpToLevelViaSpecsButton still
        // gets out of the lobby straight into 1-1, just without that.
        // Request: "its just a regular mines level but 0-4 which leads
        // to 1-1" - confirmed live (tools/watch_lobby_warp.py) this is a
        // real, fully playable extra level, not a HUD glitch, and it
        // ONLY ever happens on the very first warp fired from a truly
        // untouched, fresh-boot lobby - every other warp in this mod
        // (mid-run, Olmec/Yama, deaths) has never shown it. Checking for
        // lvl == target+1 (RunLevelLoadBurst's expectedTarget) didn't
        // help either - the field just never settles to that on its own
        // no matter how long it ticks. Pragmatic fix instead of chasing
        // the exact native mechanism: fire the SAME warp a second time
        // once the first one has landed on (and the burst below has
        // fast-forwarded past) whatever level it lands on - a second
        // call now sees a normal, already-once-set field, same as every
        // other already-proven-working warp in this mod, and lands
        // correctly. The player never sees either intermediate level.
        WarpToLevelViaSpecsButton(moduleBase, globalState, 0);
        RunLevelLoadBurst(moduleBase, globalState);
        WarpToLevelViaSpecsButton(moduleBase, globalState, 0);
        g_lastWarpTarget = 0;
        g_equipPending = true;
        g_lastWarpTick = GetTickCount();
        if (!g_olmecMode) {
            RunLevelLoadBurst(moduleBase, globalState, 0);
        }
        return;
    }

    if (screenState == 0 && g_equipPending) {
        GrantPracticeLoadout(moduleBase, globalState); // one-time bomb grant
    }

    // Second half of the Olmec<->Yama switch bounce-through (see
    // g_pendingBossWarpAfterReset / ClickBossIcon) - once the 1-1 warp
    // has actually landed, immediately re-warp to the real boss target.
    // Processed on this same tick (g_forceWarpToStart is handled further
    // down, before the warp cooldown gate), so there's no extra visible
    // frame of standing on 1-1. Also waits for the player entity to
    // actually exist, not just level==1 - screenState/level can read
    // back as settled a few frames before the entity itself is valid
    // again, and firing straight into another warp during that gap risks
    // the same null-entity crash WarpSettling() guards clicks against.
    if (screenState == 0 && g_pendingBossWarpAfterReset) {
        int32_t level = *reinterpret_cast<int32_t*>(globalState + 0x4405D4);
        uint32_t playerEntity = *reinterpret_cast<uint32_t*>(globalState + PLAYER1_ENTITY_PTR_OFFSET);
        if (level == 1 && playerEntity != 0) {
            g_pendingBossWarpAfterReset = false;
            g_forceWarpToStart = true;
            g_forceWarpTarget = g_pendingBossWarpTarget;
        }
    }

    // Reverted back to computing this purely from live state every frame
    // (no "armed by the icon click" flag) - that broke re-entry via
    // death/reset, which warps back to the boss through a different code
    // path than ClickBossIcon and never re-armed it, so the blackout only
    // ever worked the first time. sub_state != 0 (rather than a
    // hardcoded ==32) is the generic "still in the intro lock" signal -
    // Olmec and Yama turned out to use different lock values (Yama's
    // cutscene kept playing audibly behind the blackout because the
    // ==32 check never matched it), and the warp recipe already forces
    // sub_state to exactly 0 right before the level starts, so any
    // non-zero reading here is unambiguously the real lock, whatever its
    // value. EXTRA_TICKS_PAST_CLEAR keeps fast-forwarding a short burst
    // of SIMULATED ticks past the exact moment it clears (not extra real
    // frames) so the camera's final settle motion happens inside the
    // fast-forwarded time too, not in view right as it's revealed.
    if (g_olmecMode) {
        int32_t level = *reinterpret_cast<int32_t*>(globalState + 0x4405D4);
        int32_t subState = *reinterpret_cast<int32_t*>(globalState + 0x5C);
        static bool wasInLock = false;
        static bool wasDeathScreen = false;
        static bool wasHpPositive = true;
        static bool wasEntityAlive = true;
        static int hpDeathDelayFrames = 0;
        const int HP_DEATH_DELAY_FRAMES = 14; // a few real, rendered frames of the hit itself before warping away - request: "add a few frames of delay on the normal deaths" (4), then "add like 10 frames more" (+10)

        // Per explicit request: skip the Game Over screen AND the
        // circular fade-OUT that plays on the way into it, not just the
        // screen itself. Triggering on screenState reaching 30 (as this
        // used to) is too late - the fade-out has already fully played
        // by the time screenState settles there. Two independent early
        // signals, each covering a death case the other can't see:
        //
        //  1. Entity destroyed outright (e.g. crushing) - live capture
        //     via death_timer_probe.py (tools/) proved the entity
        //     pointer goes null, and the HUD timer freezes, in the SAME
        //     frame, while screenState is STILL 0 - screenState doesn't
        //     reach 3 until ALMOST TWO FULL SECONDS LATER, and 30 isn't
        //     reached for another 1.3s after that. So (screenState==3
        //     && playerEntity==0), the trigger this used to be, was
        //     sitting on ~2s of pure unnecessary latency for this case.
        //     The real earliest signal is just the entity pointer's own
        //     non-null -> null edge while screenState==0 (entityDestroyedEdge
        //     below) - screenState==3 is kept only as a fallback in case
        //     some death path is ever caught already-null on first read
        //     (e.g. right at mode-engage).
        //  2. Entity survives (e.g. killed by an enemy/fall) - the
        //     entity pointer stays non-null straight through the death,
        //     so case 1 never fires; HP hitting 0 or below is the
        //     earliest signal here instead, and it fires well before
        //     screenState itself changes at all. Only ever read while
        //     the entity exists, so this can't be the earlier HP-based
        //     bug (that flag got stuck because it was updated only
        //     "if (playerEntity)", so an entity destroyed the same
        //     frame HP would hit 0 never flipped it - here that case is
        //     entirely case 1's job, and GrantPracticeLoadout resetting
        //     HP to 4 on every warp keeps this self-correcting for the
        //     next life either way).
        //
        // Whichever fires first wins. screenState==30 is also still
        // checked directly as a fallback in case some death path skips
        // 3 and lands straight on 30. Since this check runs every frame
        // before this frame's own Present (same as every other burst in
        // this file), catching any of these edges here and immediately
        // warping away means neither the fade-out nor the Game Over
        // screen is ever actually rendered. Same full revive-and-warp
        // recipe the manual g_forceWarpNeedsRevive path already uses,
        // then the usual loading/fade-in/lock skip on top.
        uint32_t playerEntityNow = *reinterpret_cast<uint32_t*>(globalState + PLAYER1_ENTITY_PTR_OFFSET);
        bool entityDestroyedEdge = wasEntityAlive && playerEntityNow == 0 && screenState == 0;
        wasEntityAlive = (playerEntityNow != 0);
        bool isDeathScreen = (screenState == 3 && playerEntityNow == 0) || screenState == 30;
        bool hpDeathEdge = false;
        if (playerEntityNow != 0) {
            int32_t hpNow = *reinterpret_cast<int32_t*>(playerEntityNow + PLAYER_HP_OFFSET);
            hpDeathEdge = wasHpPositive && hpNow <= 0;
            wasHpPositive = hpNow > 0;
        }
        if (hpDeathEdge) {
            hpDeathDelayFrames = HP_DEATH_DELAY_FRAMES;
        }
        // Counts down across real, rendered frames (this is NOT a tick
        // burst - TickPracticeMode only runs once per actual frame, so
        // decrementing here just lets that many normal frames play out
        // before the warp below fires), reaching zero on the frame the
        // warp should actually happen.
        bool hpDeathDelayElapsed = false;
        if (hpDeathDelayFrames > 0) {
            hpDeathDelayFrames--;
            hpDeathDelayElapsed = (hpDeathDelayFrames == 0);
        }
        if (!wasDeathScreen && (isDeathScreen || hpDeathDelayElapsed || entityDestroyedEdge)) {
            WarpToLevel(moduleBase, globalState, true, g_bossTarget);
            RunOlmecTransitionBurst(moduleBase, globalState);
            level = *reinterpret_cast<int32_t*>(globalState + 0x4405D4);
            subState = *reinterpret_cast<int32_t*>(globalState + 0x5C);
            screenState = *reinterpret_cast<int32_t*>(globalState + 0x58);
            playerEntityNow = *reinterpret_cast<uint32_t*>(globalState + PLAYER1_ENTITY_PTR_OFFSET);
            isDeathScreen = (screenState == 3 && playerEntityNow == 0) || screenState == 30;
            wasHpPositive = true; // fresh life after the warp/revive
            hpDeathDelayFrames = 0;
        }
        wasDeathScreen = isDeathScreen;

        // Fallback safety net - kept from before the above existed
        // above existed (catches the lock on its own if some other,
        // still-unidentified path reaches it without either of the two
        // known triggers firing first).
        bool inLock = (screenState == 0 && level == g_bossTarget + 1 && subState != 0);
        if (inLock) {
            RunOlmecTransitionBurst(moduleBase, globalState);
        }
        g_olmecFastForwarding = false;

        // Tried adding exact tick-counted compensation to the HUD timer
        // fields (+0x44594C/+0x44595C) here on the falling edge.
        // Confirmed live it doesn't work - the field barely moved across
        // the transition, meaning it's recomputed fresh every frame from
        // an internal start timestamp rather than accumulated, so a
        // direct write gets overwritten almost immediately. Actually
        // fixing it would mean finding and shifting that timestamp
        // instead, a deeper change with its own risk - left alone per the
        // user's call to not pursue it further.
        wasInLock = inLock;

        // Request: "when i warp to olmec i have a bomb box (16 bombs
        // total) but when i quick restart i only have 4" - Quick
        // Restart is deliberately left as a pure vanilla path (see the
        // global_state+0x44734C comment above) so the game's own native
        // restart sequence runs completely untouched - which also means
        // it never sets g_equipPending, so GrantPracticeLoadout's one-
        // time bomb/HP grant never runs for it at all. Catching ANY
        // respawn here generically (entity going from gone to present
        // again, while in boss-practice mode) instead of only our own
        // forced-warp paths covers Quick Restart (and anything else
        // that might respawn the player without going through
        // ClickBossIcon) the same way.
        static bool wasPlayerAliveForEquip = true;
        bool isAliveNowForEquip = (playerEntityNow != 0);
        if (isAliveNowForEquip && !wasPlayerAliveForEquip) {
            g_equipPending = true;
        }
        wasPlayerAliveForEquip = isAliveNowForEquip;
    } else if (g_mode == MODE_PRACTICE) {
        // Plain 1-1 practice mode (boss icon not engaged) - same request
        // as g_olmecMode above, applied to a regular death instead of a
        // boss fight: skip the Game Over screen AND its fade-out, warp
        // straight back to 1-1, then skip 1-1's own loading/settle too.
        // No cutscene lock to wait for here (1-1 isn't a boss intro), so
        // RunLevelLoadBurst (just waits for the level to be playable and
        // stay that way) stands in for RunOlmecTransitionBurst.
        static bool wasDeathScreenPractice = false;
        static bool wasHpPositivePractice = true;
        static bool wasEntityAlivePractice = true;
        static int hpDeathDelayFramesPractice = 0;
        const int HP_DEATH_DELAY_FRAMES_PRACTICE = 14; // same tuning as the olmec-mode normal-death delay

        // NOT using (screenState==3 && entity==0) here, unlike g_olmecMode's
        // block - confirmed live (tools/door_exit_fade_probe.py) that
        // plain practice mode's ordinary, cross-level/world door exits
        // can leave screenState sitting at 3 for over a second (the
        // natural door-walk-in/world-transition window), and this
        // falsely matched that combo during one such transition, auto-
        // warping the player back to 1-1 mid-exit with no actual death.
        // Boss-practice never hits this because the player never leaves
        // a single arena there. screenState==0-gated entityDestroyedEdge
        // doesn't have this problem (screenState never reads 0 during an
        // ordinary exit's own walk-in/loading), so it's kept as the fast
        // path for a crush-style death; screenState==30 is kept as the
        // unambiguous fallback.
        uint32_t playerEntityNow = *reinterpret_cast<uint32_t*>(globalState + PLAYER1_ENTITY_PTR_OFFSET);
        bool entityDestroyedEdge = wasEntityAlivePractice && playerEntityNow == 0 && screenState == 0;
        wasEntityAlivePractice = (playerEntityNow != 0);
        bool isDeathScreen = (screenState == 30);
        bool hpDeathEdge = false;
        if (playerEntityNow != 0) {
            int32_t hpNow = *reinterpret_cast<int32_t*>(playerEntityNow + PLAYER_HP_OFFSET);
            hpDeathEdge = wasHpPositivePractice && hpNow <= 0;
            wasHpPositivePractice = hpNow > 0;
        }
        if (hpDeathEdge) {
            hpDeathDelayFramesPractice = HP_DEATH_DELAY_FRAMES_PRACTICE;
        }
        bool hpDeathDelayElapsed = false;
        if (hpDeathDelayFramesPractice > 0) {
            hpDeathDelayFramesPractice--;
            hpDeathDelayElapsed = (hpDeathDelayFramesPractice == 0);
        }
        if (!wasDeathScreenPractice && (isDeathScreen || hpDeathDelayElapsed || entityDestroyedEdge)) {
            WarpToLevel(moduleBase, globalState, true, 0);
            RunLevelLoadBurst(moduleBase, globalState, 0);
            screenState = *reinterpret_cast<int32_t*>(globalState + 0x58);
            isDeathScreen = (screenState == 30);
            wasHpPositivePractice = true;
            wasEntityAlivePractice = true;
            hpDeathDelayFramesPractice = 0;
        }
        wasDeathScreenPractice = isDeathScreen;
        g_olmecFastForwarding = false;
    } else {
        g_olmecFastForwarding = false;
    }

    // Request: also skip the walk-into-the-door window itself (screenState
    // ==3, observed live at ~1.3s of real time per door exit via
    // tools/door_exit_fade_probe.py), not just the loading/settle that
    // follows it - previously left alone on purpose, since screenState==3
    // ALONE also fires from merely standing near a door (the original
    // bug this session's death-detection code was built to avoid).
    // sub_state read nonzero in every real door exit captured so far
    // while screenState==3, used here (scoped to plain practice mode
    // only, matching the request's own scope) as the "actually committed
    // to the transition, not just standing nearby" signal. This hasn't
    // been live-verified against standing near a door WITHOUT exiting
    // (time constraints) - if it ever turns out sub_state can also go
    // nonzero there, this would show up as an unexpected fast-forward/
    // jump while just walking past a door, not actually going through
    // it; revisit if reported. Stops the instant screenState itself
    // leaves 3 (not trying to also handle the tally screen in here) so
    // control falls straight through to the existing, already-proven
    // screenState==11 interception just below, in this same tick.
    if (g_mode == MODE_PRACTICE && !g_olmecMode) {
        uint32_t doorWalkEntity = *reinterpret_cast<uint32_t*>(globalState + PLAYER1_ENTITY_PTR_OFFSET);
        int32_t doorWalkSubState = *reinterpret_cast<int32_t*>(globalState + 0x5C);
        static bool wasInDoorWalk = false;
        bool inDoorWalk = (screenState == 3 && doorWalkSubState != 0 && doorWalkEntity != 0);
        if (inDoorWalk && !wasInDoorWalk) {
            DWORD burstStart = GetTickCount();
            int ticksRun = 0;
            const int MAX_BURST_TICKS = 3000;
            while (ticksRun < MAX_BURST_TICKS) {
                if (*reinterpret_cast<int32_t*>(globalState + 0x58) != 3) break;
                CallMainTick(moduleBase);
                ticksRun++;
            }
            g_diagLastBurstMs = static_cast<int32_t>(GetTickCount() - burstStart);
            g_diagLastBurstTicks = ticksRun;
            screenState = *reinterpret_cast<int32_t*>(globalState + 0x58); // refresh for the rest of this tick
            doorWalkEntity = *reinterpret_cast<uint32_t*>(globalState + PLAYER1_ENTITY_PTR_OFFSET);
            doorWalkSubState = *reinterpret_cast<int32_t*>(globalState + 0x5C);
        }
        wasInDoorWalk = (screenState == 3 && doorWalkSubState != 0 && doorWalkEntity != 0);
    }

    // LevelCompleted - the tally/stats screen shown immediately on door
    // exit, BEFORE the engine's own Loading1/2/3 sequence begins.
    // Intercepting here (instead of at Loading1-3) is what actually skips
    // the tally screen - and avoids double-advancing: Loading1-3 also
    // happens naturally right after a normal, un-intercepted tally screen
    // finishes on its own, so triggering on it too caused this same door
    // exit to be caught a second time, advancing an extra level.
    bool exitedDoor = (screenState == 11);
    bool isDeath = (screenState == 30);

    // Edge-detect specifically on screenState TRANSITIONING to 11, not
    // merely reading 11 - must happen with zero latency (updated every
    // single call, independent of whether we act below) or a genuinely
    // new door exit gets missed while its own "has this lingered" status
    // is still settling. See the door-exit gate below for the full story.
    bool freshDoorExitEdge = exitedDoor && (g_lastDoorExitScreenState != 11);
    g_lastDoorExitScreenState = screenState;

    if (!exitedDoor && !isDeath) return;

    // Death gets its own, faster gate instead of sharing the 4-second
    // door-exit cooldown below - confirmed that was the real bottleneck
    // for "End Adventure": our first revive attempt doesn't always fully
    // take in one pass against its longer, messier cascade (still not
    // fully understood why), and sharing that 4-second cooldown meant we
    // couldn't even look at screenState again for 4 full seconds after
    // trying, no matter how quickly the game itself was ready to be
    // retried - that's what made the visible "stuck dead" flash so long.
    // Gated on stability instead (same as the click guards use) so it
    // still doesn't react to a mid-cascade blip, just doesn't ALSO wait
    // out an unrelated multi-second cooldown on top of that.
    if (isDeath) {
        // In boss-practice AND endless modes, skip our own auto-restart
        // entirely and let the vanilla death screen play out normally -
        // fighting the game's own death/restart sequence kept causing
        // edge cases (the "End Adventure" cascade specifically) that
        // proved hard to fully resolve. Quick Restart gets redirected to
        // the current boss/area instead (see ApplyLockedItems); Continue
        // Adventure keeps going to 1-1 like normal, untouched. Only
        // normal (non-boss, non-endless) 1-1 practice mode still
        // auto-restarts below.
        if (g_olmecMode || g_endlessMode) return;
        if (g_stableFrameCount < 6) return;
    } else if (!freshDoorExitEdge) {
        // Was a flat 4-second wall-clock cooldown (GetTickCount() -
        // g_lastWarpTick < 4000), which blocked every genuine door exit
        // that happened to follow the previous one by less than 4 seconds
        // (routine, not exceptional, for anyone reasonably fast) -
        // confirmed live: g_endlessLevelsCompleted (and the virtual HUD
        // digit built from it) got stuck at its very first increment
        // while the native banner, driven by the real level field
        // directly and untouched by any of this, kept looping normally.
        //
        // First replacement attempt used the SAME stability-frame gate
        // (g_stableFrameCount >= 6) the death path uses - also wrong, in
        // the opposite direction: that WAITS for several frames of an
        // unchanged state before acting, but this needs to act on the
        // very first frame screenState reads 11, with zero latency - any
        // delay lets the game's own native tally screen actually render,
        // and its own Loading1/2/3 sequence can auto-advance the level on
        // its own before we ever get to intercept it. Confirmed live:
        // this is exactly what caused the tally screen to start being
        // visible, and - far worse - endless Mines leaking straight into
        // Jungle, because the one door exit that most needed intercepting
        // (the area's own last level, which rewrites +0x4405D4 back to
        // AREA_START instead of letting it advance) was sometimes the
        // exact one that got missed.
        //
        // A true edge-trigger (act the instant screenState becomes 11,
        // skip only if it's still 11 on a later frame - see
        // freshDoorExitEdge above) gets both properties at once: zero
        // latency on a genuinely new occurrence, and still only once per
        // occurrence no matter how many frames it then lingers for.
        return;
    }

    if (isDeath) {
        // Reaching here means neither boss-practice nor endless mode is
        // on (both return above) - plain 1-1 practice mode, the original
        // auto-restart-on-death behavior.
        WarpToLevel(moduleBase, globalState, true, 0);
        g_lastWarpTarget = 0;
        g_equipPending = true;
    } else {
        // Door exit: WarpToLevel's outer call turned out to be a "reset
        // to a fresh run" function, not a generic transition helper - its
        // own per-player loop unconditionally resets bombs/ropes/held
        // items to their starting defaults for all 4 slots on every call
        // (confirmed from its own decompile), which is exactly right for
        // death/toggle (a real new run) but would silently reset the
        // player's inventory on every single door exit here. So this
        // skips the outer call entirely for a natural advance, but keeps
        // the reset-flags call and the sub_state/+0x54 writes from the
        // same real recipe - without outer there's nothing zeroing
        // +0x4405d4, so it's left untouched and the inner call's own
        // internal auto-advance (level+1) does the rest, same as specs'
        // "Next Level" button.
        int32_t exitingLevel = *reinterpret_cast<int32_t*>(globalState + 0x4405D4);
        g_diagDoorExitBranchRuns++;
        g_diagLastExitingLevel = exitingLevel;

        // Request: "olmec ends the game" - world-7 Random's depth-99
        // capstone (RANDOM_OLMEC_DEPTH). SUPERSEDED/removed the original
        // attempt here entirely (redirecting CallInnerWarpFunction via a
        // fake exitingLevel, then its clearedForcedOlmec replacement) -
        // yama_ending_probe.log proved neither was ever reachable: a real
        // boss win (Olmec's included) never goes through this door-exit/
        // screenState==11 path at all, it jumps straight 1 -> 18 on its
        // own. See the screenState==18 watch up in TickPracticeMode,
        // which now handles both capstones directly from that real
        // signal instead.
        CallResetFlagsFunction(moduleBase, globalState);
        *reinterpret_cast<int32_t*>(globalState + 0x58) = 1;
        *reinterpret_cast<int32_t*>(globalState + 0x5C) = 0;
        *reinterpret_cast<int32_t*>(globalState + 0x54) = 0x16;
        CallInnerWarpFunction(moduleBase, globalState);

        // Request: reaching Olmec/Yama's door through ordinary play (not
        // the boss icon) "was a little weird... should be fully vanilla
        // - unaffected by settle ticks and blank frames". exitingLevel
        // equals OLMEC_LEVEL/YAMA_LEVEL exactly when standing in the
        // last normal level right before that door (same live==target+1
        // convention AREA_END's own override above uses), so this
        // excludes just that one specific transition.
        bool enteringBossArena = (exitingLevel == OLMEC_LEVEL || exitingLevel == YAMA_LEVEL);
        if (g_mode == MODE_PRACTICE && !g_olmecMode && !enteringBossArena) {
            // Request: skip the loading/settle "fade" on ordinary level
            // advances too (plain practice mode only), not just boss
            // warps and deaths - see RunLevelLoadBurst's own comment.
            RunLevelLoadBurst(moduleBase, globalState);
        }

        if (g_endlessMode) {
            // This override only fires on a plain door exit
            // (screenState==11) - Temple/Hell's boss arena is never
            // supposed to be entered at all in endless mode (see
            // AREA_END's own comment), so there's no "clearing the boss"
            // case to worry about missing here; the wrap always happens
            // one level before the boss door would otherwise open.
            //
            // +1: AREA_END (like OLMEC_LEVEL/YAMA_LEVEL/g_bossTarget
            // elsewhere) is expressed as a WARP-TARGET value, but
            // exitingLevel is read LIVE while actually standing in the
            // level - those two conventions are a confirmed, established
            // off-by-one apart (see the fast-forward lock check just
            // above: `level == g_bossTarget + 1`). Comparing exitingLevel
            // straight against the raw target value fired this override
            // one level early every time - confirmed from live user
            // reports: areas were only playing their first 3 levels
            // before looping, never reaching the real 4th.
            // Request: "pbs start counting for jungle even though youre
            // not in jungle yet" - this whole block is about the area
            // actually being played right now, not whatever's merely
            // selected in the paused selector (see g_endlessActiveArea's
            // own comment) - g_endlessArea here would keep looping/
            // crediting progress against a different area entirely if
            // the selection changed mid-run before the deferred warp
            // landed.
            // Uses g_endlessActiveRealArea, not g_endlessActiveArea - the
            // latter can be AREA_RANDOM, which has no real AREA_END/
            // AREA_START entry (see g_endlessActiveRealArea's own comment).
            if (g_endlessActiveArea == AREA_RANDOM) {
                // Request: "i dont want x-1 to x-4 per area. i [want]
                // every level to be random. for example like this, 7-1
                // jungle, 7-2 hell 7-3 mines, 7-4 ice caves etc..." -
                // SUPERSEDES the "loop one rolled area for a 4-level
                // block" design entirely: every single level still
                // rerolls a brand new area (back to this mod's original
                // per-exit reroll cadence), but which SUB-LEVEL of that
                // area it lands on now cycles with depth (7-1=that
                // area's x-1, 7-2=a DIFFERENT area's x-2, 7-3=a third
                // area's x-3, 7-4=a fourth area's x-4, 7-5=x-1 again) -
                // instead of always landing on x-1 like the original
                // per-exit-reroll design did.
                //
                // nextDepth is the virtual level about to be entered (see
                // its own derivation below); slotInBlock is its position
                // in the fixed depth%4 cycle, 0-indexed (0=x-1, 3=x-4).
                int32_t nextDepth = g_endlessLevelsCompleted + 2;
                if (nextDepth == RANDOM_YAMA_DEPTH) {
                    *reinterpret_cast<int32_t*>(globalState + 0x4405D4) = YAMA_LEVEL;
                } else if (nextDepth == RANDOM_OLMEC_DEPTH) {
                    *reinterpret_cast<int32_t*>(globalState + 0x4405D4) = OLMEC_LEVEL;
                } else {
                    int32_t slotInBlock = (nextDepth - 1) % 4;
                    g_endlessActiveRealArea = PickWeightedRandomArea();
                    MaybeForceLevelVariant(g_endlessActiveRealArea, globalState);
                    if (slotInBlock == 3 &&
                        (g_endlessActiveRealArea == AREA_TEMPLE || g_endlessActiveRealArea == AREA_HELL)) {
                        // Request: "cant we just have it where temple and
                        // hell are on x-4s but they skip the boss?" then
                        // "change that to x-2 instead of x-1" - Temple/
                        // Hell have no real, non-boss x-4 (their own 4th
                        // level slot IS Olmec/Yama - see AREA_END's own
                        // comment), so this roll substitutes their own
                        // x-2 instead. Picked here rather than rerolling
                        // a DIFFERENT area, which would quietly suppress
                        // Temple/Hell's designed odds at this one slot -
                        // every slot's area weights stay exactly as
                        // designed; this roll just happens to land on
                        // x-2 of Temple/Hell rather than a real x-4.
                        *reinterpret_cast<int32_t*>(globalState + 0x4405D4) = AREA_START[g_endlessActiveRealArea] + 1;
                    } else {
                        // Direct warp-target arithmetic (not "leave it
                        // untouched, let the natural advance continue" -
                        // that only works for STAYING in the same area
                        // across consecutive exits, which this design no
                        // longer does) - AREA_START[area]+slotInBlock is
                        // exactly that area's own x-(slotInBlock+1),
                        // confirmed by the same convention AREA_START/
                        // AREA_END themselves already use.
                        *reinterpret_cast<int32_t*>(globalState + 0x4405D4) = AREA_START[g_endlessActiveRealArea] + slotInBlock;
                    }
                }
            } else if (exitingLevel == AREA_END[g_endlessActiveRealArea] + 1) {
                // Just cleared the area's own last level - the inner call
                // above already auto-advanced +0x4405D4 into the NEXT
                // area's first level same as a normal world transition;
                // override it back to this area's own start instead, so
                // it loops forever rather than ever actually progressing.
                *reinterpret_cast<int32_t*>(globalState + 0x4405D4) = AREA_START[g_endlessActiveRealArea];
            }
            // Counts every door exit since entering endless mode, whether
            // or not this one happened to loop - see g_endlessLevelsCompleted's
            // own comment for how it maps to the displayed virtual level.
            g_endlessLevelsCompleted++;
            if (g_endlessLevelsCompleted > g_endlessBestDepth[g_endlessActiveArea]) {
                g_endlessBestDepth[g_endlessActiveArea] = g_endlessLevelsCompleted;
                // Request: "will it save across closing and opening the
                // exe" - publish the new record out to the controller
                // right when it actually changes, so it can persist it
                // to disk. See overlay_state.h's own comment for the
                // full seed/publish scheme.
                if (g_state) {
                    g_state->endless_best_depth[g_endlessActiveArea] = g_endlessBestDepth[g_endlessActiveArea];
                }
            }
            SetEndlessBannerText(globalState);
        }
    }

    g_lastWarpTick = GetTickCount();
}

// ---------------------------------------------------------------------
// Panel rendering
// ---------------------------------------------------------------------

// assets/olmec.png - loaded the same lazy-once way LoadSprite loads the
// item icons (GDI+ decode -> straight, non-premultiplied alpha D3D
// texture). Same hover-outline call the item slots use (DrawTextureOutline,
// premultipliedAlpha=false to match).
static IDirect3DTexture9* g_olmecTex = nullptr;
static int g_olmecTexW = 0, g_olmecTexH = 0;
static bool g_olmecTexLoadAttempted = false;

static IDirect3DTexture9* g_yamaTex = nullptr;
static int g_yamaTexW = 0, g_yamaTexH = 0;
static bool g_yamaTexLoadAttempted = false;

// Bigger than a normal item icon (SPRITE_MAX=54) - this is the only
// thing shown in the panel in practice mode, so it can afford to be
// larger, and the user explicitly asked for it bigger.
static const int BOSS_ICON_MAX = 110;

static const int BOSS_ICON_Y_OFFSET = 18; // nudged down from the item-row position

static void DrawBossIcon(IDirect3DDevice9* device, RECT r, IDirect3DTexture9* tex, int texW, int texH, bool hovered) {
    if (!tex) return;
    int halfW = r.right - r.left;
    float scale = min(1.0f, (float)BOSS_ICON_MAX / max(texW, texH));
    int w = (int)(texW * scale), h = (int)(texH * scale);
    int x = r.left + (halfW - w) / 2;
    int y = r.top + (PANEL_H - h) / 2 + BOSS_ICON_Y_OFFSET;

    device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    // Always outlined - black at rest, switching to white on hover (same
    // thickness either way).
    DWORD outlineColor = hovered ? D3DCOLOR_ARGB(255, 255, 255, 255) : D3DCOLOR_ARGB(255, 0, 0, 0);
    DrawTextureOutline(device, tex, x, y, w, h, 4, outlineColor, false);
    DrawTexturedQuad(device, tex, x, y, w, h, false);
}

static void DrawBossIcons(IDirect3DDevice9* device) {
    if (!g_olmecTex && !g_olmecTexLoadAttempted) {
        g_olmecTex = LoadPngTexture(device, L"olmec", &g_olmecTexW, &g_olmecTexH);
        g_olmecTexLoadAttempted = true; // don't retry every frame if the file's missing
    }
    if (!g_yamaTex && !g_yamaTexLoadAttempted) {
        g_yamaTex = LoadPngTexture(device, L"yama", &g_yamaTexW, &g_yamaTexH);
        g_yamaTexLoadAttempted = true;
    }
    // Request: "when a boss is active leave the outline highlighted" -
    // the currently-engaged boss's icon shows the same highlighted
    // (white) outline hovering does, persistently, not just on hover.
    bool olmecActive = g_olmecMode && g_bossTarget == OLMEC_LEVEL;
    bool yamaActive = g_olmecMode && g_bossTarget == YAMA_LEVEL;
    DrawBossIcon(device, OlmecIconRect(), g_olmecTex, g_olmecTexW, g_olmecTexH, g_hoverOlmecIcon || olmecActive);
    DrawBossIcon(device, YamaIconRect(), g_yamaTex, g_yamaTexW, g_yamaTexH, g_hoverYamaIcon || yamaActive);
}

// Request: "when youre on a boss in practice mode add a return to 1-1
// button under the bosses face" - static text, cached once (unlike the
// watermark, its content never changes), hover-only white outline same
// as the loadout icons' own "no outline at rest" convention.
static void DrawReturnTo1x1Button(IDirect3DDevice9* device) {
    if (!g_returnTo1x1Tex) {
        const wchar_t* text = L"Return to 1-1";
        g_returnTo1x1Tex = CreateTextTexture(device, text, 32, FW_HEAVY, true, &g_returnTo1x1W, &g_returnTo1x1H);
    }
    if (!g_returnTo1x1Tex) return;
    RECT r = ReturnTo1x1ButtonRect();
    if (g_hoverReturnTo1x1) {
        DrawTextureOutline(device, g_returnTo1x1Tex, r.left, r.top, g_returnTo1x1W, g_returnTo1x1H, 2, D3DCOLOR_ARGB(255, 255, 255, 255), true);
    }
    DrawTexturedQuad(device, g_returnTo1x1Tex, r.left, r.top, g_returnTo1x1W, g_returnTo1x1H, true);
}

// Smaller than the boss icons (4 of these share the same row width 2 of
// those do) but otherwise the same hover-outline treatment.
static const int LOADOUT_ICON_MAX = 64;

static void DrawLoadoutIcon(IDirect3DDevice9* device, RECT r, int i) {
    if (!g_loadoutTexColor[i] && !g_loadoutTexLoadAttempted[i]) {
        wchar_t wname[64];
        MultiByteToWideChar(CP_ACP, 0, g_loadoutToggles[i].assetName, -1, wname, 64);
        g_loadoutTexColor[i] = LoadPngTexture(device, wname, &g_loadoutTexW[i], &g_loadoutTexH[i], false);
        int dummyW, dummyH;
        g_loadoutTexGray[i] = LoadPngTexture(device, wname, &dummyW, &dummyH, true);
        g_loadoutTexLoadAttempted[i] = true; // don't retry every frame if the file's missing
    }
    IDirect3DTexture9* tex = g_loadoutToggles[i].enabled ? g_loadoutTexColor[i] : g_loadoutTexGray[i];
    if (!tex) return;
    int slotW = r.right - r.left;
    float scale = min(1.0f, (float)LOADOUT_ICON_MAX / max(g_loadoutTexW[i], g_loadoutTexH[i]));
    int w = (int)(g_loadoutTexW[i] * scale), h = (int)(g_loadoutTexH[i] * scale);
    int x = r.left + (slotW - w) / 2;
    int y = r.top + (LOADOUT_H - h) / 2;

    device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    // Request: "you dont need the black outline on the practice mode
    // items" - no outline at rest, white only on hover (unlike the boss
    // icons, which keep the black-at-rest/white-on-hover treatment).
    if (g_hoverLoadout[i]) {
        DrawTextureOutline(device, tex, x, y, w, h, 4, D3DCOLOR_ARGB(255, 255, 255, 255), false);
    }
    DrawTexturedQuad(device, tex, x, y, w, h, false);
}

static void DrawLoadoutIcons(IDirect3DDevice9* device) {
    for (int i = 0; i < LOADOUT_COUNT; i++) {
        DrawLoadoutIcon(device, LoadoutIconRect(i), i);
    }
}

// Endless-area selector - one big name at a time (no artwork like the
// boss icons have), font size close to the watermark text's own (64) so
// it reads as a headline, not a label. Cached only for the current
// area - regenerated on the rare change (an arrow click) rather than
// pre-caching all 5, since there's no longer a simultaneous row to
// cache ahead of time for.
static IDirect3DTexture9* g_endlessNameTex = nullptr;
static int g_endlessNameW = 0, g_endlessNameH = 0;
static int32_t g_endlessNameTexArea = -1;

// Purely cosmetic - nudges this selector's own drawing a few pixels
// lower per user feedback, without moving the shared LeftArrowRect/
// RightArrowRect click/hover rects themselves (those stay exactly where
// the shop panel's own arrows use them, so clicking still works the
// same; a few px of visual offset against the hit-test rect isn't
// noticeable against arrows this size).
static const int ENDLESS_SELECTOR_Y_NUDGE = 10;

static void DrawEndlessAreaSelector(IDirect3DDevice9* device) {
    if (!g_endlessNameTex || g_endlessNameTexArea != g_endlessArea) {
        if (g_endlessNameTex) {
            g_endlessNameTex->Release();
            g_endlessNameTex = nullptr;
        }
        const char* name = AREA_NAMES[g_endlessArea];
        std::wstring wtext(name, name + strlen(name));
        g_endlessNameTex = CreateTextTexture(device, wtext.c_str(), 54, FW_HEAVY, true,
                                              &g_endlessNameW, &g_endlessNameH);
        g_endlessNameTexArea = g_endlessArea;
    }

    // Same arrow-triangle drawing as the shop panel's own variant
    // switcher (see DrawPanel's shop branch) - identical rects
    // (LeftArrowRect/RightArrowRect), identical hover-glow convention
    // (g_hoverArrow), just reused here since the two never show together.
    const float GLOW_SCALE = 1.3f;
    const DWORD ARROW_COLOR = D3DCOLOR_ARGB(255, 255, 255, 255);
    const DWORD ARROW_GLOW_TINT = D3DCOLOR_ARGB(160, 255, 200, 60);

    RECT leftArrow = LeftArrowRect();
    RECT rightArrow = RightArrowRect();
    {
        int ax = leftArrow.left + (ARROW_W - ARROW_TRI_W) / 2;
        int ay = leftArrow.top + (ICON_H - ARROW_TRI_H) / 2 + ENDLESS_SELECTOR_Y_NUDGE;
        if (g_hoverArrow == 0) {
            int gw = (int)(ARROW_TRI_W * GLOW_SCALE), gh = (int)(ARROW_TRI_H * GLOW_SCALE);
            DrawTriangleArrow(device, ax - (gw - ARROW_TRI_W) / 2, ay - (gh - ARROW_TRI_H) / 2,
                               gw, gh, true, ARROW_GLOW_TINT);
        }
        DrawTriangleArrow(device, ax, ay, ARROW_TRI_W, ARROW_TRI_H, true, ARROW_COLOR);
    }
    {
        int ax = rightArrow.left + (ARROW_W - ARROW_TRI_W) / 2;
        int ay = rightArrow.top + (ICON_H - ARROW_TRI_H) / 2 + ENDLESS_SELECTOR_Y_NUDGE;
        if (g_hoverArrow == 1) {
            int gw = (int)(ARROW_TRI_W * GLOW_SCALE), gh = (int)(ARROW_TRI_H * GLOW_SCALE);
            DrawTriangleArrow(device, ax - (gw - ARROW_TRI_W) / 2, ay - (gh - ARROW_TRI_H) / 2,
                               gw, gh, false, ARROW_GLOW_TINT);
        }
        DrawTriangleArrow(device, ax, ay, ARROW_TRI_W, ARROW_TRI_H, false, ARROW_COLOR);
    }

    // REMOVED: "use the png for the background of all of the levels, not
    // the menu scrolling" - this was drawing it as a small decoration
    // behind the selector's own name text, not what was actually wanted
    // (replacing the real in-game level background during gameplay) -
    // see the dedicated investigation this now needs instead.

    if (!g_endlessNameTex) return;
    RECT nameRect = EndlessNameRect();
    int x = nameRect.left + ((nameRect.right - nameRect.left) - g_endlessNameW) / 2;
    int y = nameRect.top + ((nameRect.bottom - nameRect.top) - g_endlessNameH) / 2 + ENDLESS_SELECTOR_Y_NUDGE;
    DrawTexturedQuad(device, g_endlessNameTex, x, y, g_endlessNameW, g_endlessNameH, true);
}

// Personal-best label, drawn just under the MODE selector text at the
// bottom of the screen (the watermark, which reads "Endless Mode" while
// this is active) - not under the area selector up in the panel, which
// is where this used to sit. Plain white text (CreateTextTexture's own
// output is already transparent-background; no DrawSolidRect bar behind
// it, unlike the HUD counter, which needs one to block the native money/
// timer readout it sits on top of - this one isn't overlapping anything,
// so no block needed). Includes the area name since, unlike the HUD
// counter, nothing else on screen with this one names which area the
// number belongs to.
static IDirect3DTexture9* g_endlessPbTex = nullptr;
static int g_endlessPbW = 0, g_endlessPbH = 0;
static int32_t g_endlessPbTexArea = -1;
static int32_t g_endlessPbTexBest = -1;
static int64_t g_endlessPbTexOlmecTimeMs = -1;

// Request: "add a final time pb if olmec is beating ... saving the
// final timer time to pb" - "i cant see the time saved" - the PB
// label (below) only ever showed the depth, never this. MM:SS.mmm,
// same breakdown the real clock fields themselves use (minutes/
// seconds/fractional-ms).
static void FormatClockTime(int64_t ms, char* buf, size_t bufSize) {
    int64_t minutes = ms / 60000;
    int64_t seconds = (ms / 1000) % 60;
    int64_t millis = ms % 1000;
    snprintf(buf, bufSize, "%lld:%02lld.%03lld", (long long)minutes, (long long)seconds, (long long)millis);
}

static void DrawEndlessPbLabel(IDirect3DDevice9* device, int32_t area, int32_t best, int64_t olmecTimeMs) {
    if (!g_endlessPbTex || g_endlessPbTexArea != area || g_endlessPbTexBest != best || g_endlessPbTexOlmecTimeMs != olmecTimeMs) {
        if (g_endlessPbTex) {
            g_endlessPbTex->Release();
            g_endlessPbTex = nullptr;
        }
        char buf[96];
        // Request: "saving the final timer time to pb" - only Random
        // (the only area that can ever reach this capstone) ever shows
        // a time, and only once one's actually been recorded.
        if (area == AREA_RANDOM && olmecTimeMs > 0) {
            char timeBuf[32];
            FormatClockTime(olmecTimeMs, timeBuf, sizeof(timeBuf));
            snprintf(buf, sizeof(buf), "%s PB %d-%d (%s)", AREA_NAMES[area], AREA_WORLD_NUM[area], best + 1, timeBuf);
        } else {
            snprintf(buf, sizeof(buf), "%s PB %d-%d", AREA_NAMES[area], AREA_WORLD_NUM[area], best + 1);
        }
        std::wstring wtext(buf, buf + strlen(buf));
        g_endlessPbTex = CreateTextTexture(device, wtext.c_str(), 38, FW_HEAVY, true, &g_endlessPbW, &g_endlessPbH);
        g_endlessPbTexArea = area;
        g_endlessPbTexBest = best;
        g_endlessPbTexOlmecTimeMs = olmecTimeMs;
    }
    if (!g_endlessPbTex) return;
    // g_watermarkX/Y/W/H are set every frame by DrawWatermark, called
    // just before this in HookedEndScene - always current by the time
    // this reads them.
    int x = g_watermarkX + (g_watermarkW - g_endlessPbW) / 2;
    int y = g_watermarkY + g_watermarkH + 4; // tight against the mode text above it
    DrawTexturedQuad(device, g_endlessPbTex, x, y, g_endlessPbW, g_endlessPbH, true);
}

static void DrawPanel(IDirect3DDevice9* device) {
    if (g_mode == MODE_PRACTICE) {
        DrawBossIcons(device); // occupies the same slot the item panel would
        if (g_olmecMode) {
            DrawReturnTo1x1Button(device);
        }
        if (LoadoutIconsActive()) {
            DrawLoadoutIcons(device);
        }
        return;
    }
    if (g_mode == MODE_ENDLESS) {
        DrawEndlessAreaSelector(device); // occupies the same slot the item panel would
        return;
    }
    ResolveRapidClickIfQuiet(); // polled every frame - see its own comment for why
    for (int i = 0; i < ITEMS_PER_VARIANT; i++) {
        int idx = ItemIndex(g_orders[g_variantIdx][i]);
        if (idx >= 0) {
            LoadSprite(device, idx);
        }
    }

    IDirect3DStateBlock9* stateBlock = nullptr;
    device->CreateStateBlock(D3DSBT_ALL, &stateBlock);

    // Hover glow for the arrows: a larger, tinted copy of the same
    // triangle drawn underneath the normal one.
    const float GLOW_SCALE = 1.3f;
    const DWORD ARROW_COLOR = D3DCOLOR_ARGB(255, 255, 255, 255);
    const DWORD ARROW_GLOW_TINT = D3DCOLOR_ARGB(160, 255, 200, 60);

    RECT leftArrow = LeftArrowRect();
    RECT rightArrow = RightArrowRect();
    {
        int ax = leftArrow.left + (ARROW_W - ARROW_TRI_W) / 2;
        int ay = leftArrow.top + (ICON_H - ARROW_TRI_H) / 2;
        if (g_hoverArrow == 0) {
            int gw = (int)(ARROW_TRI_W * GLOW_SCALE), gh = (int)(ARROW_TRI_H * GLOW_SCALE);
            DrawTriangleArrow(device, ax - (gw - ARROW_TRI_W) / 2, ay - (gh - ARROW_TRI_H) / 2,
                               gw, gh, true, ARROW_GLOW_TINT);
        }
        DrawTriangleArrow(device, ax, ay, ARROW_TRI_W, ARROW_TRI_H, true, ARROW_COLOR);
    }
    {
        int ax = rightArrow.left + (ARROW_W - ARROW_TRI_W) / 2;
        int ay = rightArrow.top + (ICON_H - ARROW_TRI_H) / 2;
        if (g_hoverArrow == 1) {
            int gw = (int)(ARROW_TRI_W * GLOW_SCALE), gh = (int)(ARROW_TRI_H * GLOW_SCALE);
            DrawTriangleArrow(device, ax - (gw - ARROW_TRI_W) / 2, ay - (gh - ARROW_TRI_H) / 2,
                               gw, gh, false, ARROW_GLOW_TINT);
        }
        DrawTriangleArrow(device, ax, ay, ARROW_TRI_W, ARROW_TRI_H, false, ARROW_COLOR);
    }

    for (int visual = 0; visual < ITEMS_PER_VARIANT; visual++) {
        if (g_drag.active && visual == g_drag.slot) continue; // drawn last, on top, following the mouse
        RECT r = SlotRect(visual);
        int idx = ItemIndex(g_orders[g_variantIdx][visual]);
        if (idx < 0) continue;
        bool hovered = (visual == g_hoverSlot) && !g_drag.active;
        Sprite& spr = g_sprites[idx];
        if (spr.tex) {
            float scale = min(1.0f, (float)SPRITE_MAX / max(spr.w, spr.h));
            int sw = (int)(spr.w * scale), sh = (int)(spr.h * scale);
            int sx = r.left + (ICON_W - sw) / 2;
            int sy = r.top + (ICON_H - sh) / 2;
            // sprites are straight (non-premultiplied) alpha from GDI+
            device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
            if (hovered) {
                DrawTextureOutline(device, spr.tex, sx, sy, sw, sh, 4, 0xFFFFFFFF, false);
            }
            DrawTexturedQuad(device, spr.tex, sx, sy, sw, sh, false);
        }
    }

    if (g_drag.active) {
        int visual = g_drag.slot;
        RECT r = SlotRect(visual);
        int idx = ItemIndex(g_orders[g_variantIdx][visual]);
        int dragLeft = g_mouse.x - g_drag.grabDX;
        if (idx >= 0) {
            Sprite& spr = g_sprites[idx];
            if (spr.tex) {
                float scale = min(1.0f, (float)SPRITE_MAX / max(spr.w, spr.h));
                int sw = (int)(spr.w * scale), sh = (int)(spr.h * scale);
                int sx = dragLeft + (ICON_W - sw) / 2;
                int sy = r.top + (ICON_H - sh) / 2;
                device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
                DrawTexturedQuad(device, spr.tex, sx, sy, sw, sh, false);
            }
        }
    }

    if (stateBlock) {
        stateBlock->Apply();
        stateBlock->Release();
    }

    // The game draws its own cursor earlier in the same frame (before
    // EndScene, where we hook), so our panel draws over it, and the OS
    // cursor doesn't render at all here (see note above) - draw a plain
    // arrow ourselves, as the very last thing, only while it's over the
    // panel so normal gameplay elsewhere is unaffected.
    RECT panelRect = {PANEL_X, PANEL_Y, PANEL_X + PANEL_W, PANEL_Y + PANEL_H};
    if (PtInRect(panelRect, g_mouse.x, g_mouse.y)) {
        DrawCursorArrow(device, g_mouse.x, g_mouse.y);
    }
}

// ---------------------------------------------------------------------
// D3D9 device hook
// ---------------------------------------------------------------------

// Confirmed via crash dump analysis (cdb on the resulting minidump):
// the game crashed trying to EXECUTE a non-executable (and once, flat
// null) address that was our own saved oEndScene pointer - i.e. we
// grabbed vtable[42] at a moment the device's vtable slot didn't hold a
// real function pointer yet (device creation/recreation is presumably
// multi-step - the global device pointer can go non-null before its
// vtable is fully populated), then later called through that garbage.
// This checks a candidate pointer actually lands on committed,
// executable memory before it's trusted, used in two places: before
// InstallHook() saves it as oEndScene (skips re-hooking this attempt
// if it fails, retried on the next WndProc message, which is always
// moments away), and again right before HookedEndScene calls through
// oEndScene (a last-resort guard - if oEndScene is somehow still bad
// despite that, skip the call for this one frame rather than crash).
static bool LooksLikeCode(void* addr) {
    MEMORY_BASIC_INFORMATION mbi;
    if (!addr || !VirtualQuery(addr, &mbi, sizeof(mbi))) {
        return false;
    }
    if (mbi.State != MEM_COMMIT) {
        return false;
    }
    const DWORD execMask = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    return (mbi.Protect & execMask) != 0;
}

static HRESULT STDMETHODCALLTYPE HookedEndScene(IDirect3DDevice9* device) {
    // Installed unconditionally, independent of practice mode - a pure
    // safety fix for a latent vanilla crash (see its own comment), not
    // something tied to any of our own features being active.
    InstallCameraNullEntityFix(reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr)));
    InstallEndlessHudDigitHooks(reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr)));
    InstallBannerSuppressHook(reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr)));
    InstallMoneyHudXHook(reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr)));
    TickPracticeMode(); // must run here, on the game's own thread - see its own comment
    TickUiHiddenHotkey(); // same reasoning - polls every frame, not event-driven
    if (g_olmecFastForwarding || g_settleBlanking) {
        // Cover up this frame's fast-motion blur/post-warp settle drift
        // instead of showing it - the player should see black, then the
        // resolved state, not a sped-up jumble or a dizzying drift.
        DrawFullScreenBlackout(device);
    } else {
        // Live screenshot comparison ("f3 does something weird to shadows")
        // showed a real difference in cast shadows near the ladder between
        // UI-hidden and UI-shown frames, present even before
        // InstallMoneyHudXHook existed - so it's g_uiHidden skipping these
        // draws entirely, not the money patch. Each Draw* below does its
        // own CreateStateBlock(D3DSBT_ALL)/Apply() around itself, which
        // ran EVERY frame unconditionally before g_uiHidden existed; fully
        // skipping the calls also skips that capture/restore cycle, which
        // the game's own shadow rendering may be incidentally depending on
        // running every frame. This outer state block keeps that cycle
        // running even while hidden, without actually drawing anything.
        IDirect3DStateBlock9* uiStateBlock = nullptr;
        device->CreateStateBlock(D3DSBT_ALL, &uiStateBlock);
        if (!g_uiHidden) {
            DrawWatermark(device);
            DrawWatermarkArrows(device);
            if (g_endlessMode) {
                // Under the watermark text (reads "Endless Mode" while this
                // is active), not under the area selector - shown whenever
                // endless is engaged, same as the HUD counter, not just
                // while the selector panel itself is on screen.
                DrawEndlessPbLabel(device, g_endlessArea, g_endlessBestDepth[g_endlessArea], g_endlessBestOlmecTimeMs);
            }
            DrawPanel(device);
        }
        if (uiStateBlock) {
            uiStateBlock->Apply();
            uiStateBlock->Release();
        }
        // The money HUD shift (InstallMoneyHudXHook, called above) is a
        // code patch, not a per-frame draw - nothing to call here.

        // screenState==3 (the tally screen) shows after EVERY level
        // completion, not just death - confirmed live this was making
        // the hint show up on normal level transitions too. A real death
        // also kills the player entity itself (confirmed earlier this
        // session), which a normal, alive door exit never does -
        // checking for that distinguishes an actual death tally from a
        // normal one. screenState==30 is unambiguously death on its own
        // either way.
        bool isDeathScreen = false;
        if (g_olmecMode || g_endlessMode) {
            uintptr_t moduleBase = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
            uint32_t globalState = *reinterpret_cast<uint32_t*>(moduleBase + GLOBAL_STATE_STATIC_OFFSET);
            if (globalState) {
                int32_t screenState = *reinterpret_cast<int32_t*>(globalState + 0x58);
                uint32_t playerEntity = *reinterpret_cast<uint32_t*>(globalState + 0x440684);
                isDeathScreen = (screenState == 3 && playerEntity == 0) || screenState == 30;
            }
        }
        if (g_olmecMode) {
            if (isDeathScreen && !g_uiHidden) {
                DrawDeathScreenHint(device, (g_bossTarget == YAMA_LEVEL) ? "Yama" : "Olmec");
            }
        } else if (g_endlessMode) {
            if (ENDLESS_HUD_VISIBLE && !g_uiHidden) DrawEndlessHud(device, g_endlessArea, g_endlessLevelsCompleted);
            // No death-screen hint here (unlike boss-practice mode) - per
            // explicit user request, endless mode's death screen should
            // show vanilla text only, not the Quick-Restart-target
            // explainer DrawDeathScreenHint was built for.
        }
    }
    if (!LooksLikeCode((void*)oEndScene)) {
        return D3D_OK; // shouldn't happen, but never call through a pointer we can't verify
    }
    return oEndScene(device);
}

static void InstallHook() {
    uintptr_t moduleBase = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    auto devicePtrAddr = reinterpret_cast<IDirect3DDevice9**>(moduleBase + DEVICE_PTR_OFFSET);

    IDirect3DDevice9* dev = *devicePtrAddr;
    if (!dev) {
        return; // no device yet
    }

    void** vtable = *reinterpret_cast<void***>(dev);
    if (vtable[42] == (void*)HookedEndScene) {
        return; // this exact vtable slot already points at us - nothing to do.
        // Checking the slot itself (not a cached device/vtable pointer)
        // matters because a destroyed device's memory can be reused by
        // a freshly-allocated new one at the SAME address, which would
        // fool an "already hooked" check based on a remembered pointer
        // value into skipping a device that's actually new/unhooked.
    }
    if (!LooksLikeCode(vtable[42])) {
        return; // vtable not fully populated yet - try again next message
    }

    oEndScene = (EndScene_t)vtable[42];
    DWORD oldProtect;
    VirtualProtect(&vtable[42], sizeof(void*), PAGE_READWRITE, &oldProtect);
    vtable[42] = (void*)HookedEndScene;
    VirtualProtect(&vtable[42], sizeof(void*), oldProtect, &oldProtect);

    // Textures belonged to the old device - drop them, don't Release()
    // (the device backing them may already be gone). They're recreated
    // lazily (sprites/labels cached per item, watermark/variant/arrows
    // on next draw).
    g_watermarkTex = nullptr;
    for (int i = 0; i < ITEM_COUNT; i++) {
        g_sprites[i].tex = nullptr;
    }
}

// Root cause of the real crashes found via crash-dump analysis (cdb):
// every time this DLL got FreeLibrary'd (overlay_inject.unload(), used
// both for the normal toggle-off and for swapping DLL builds during
// testing) without this, the game's vtable[42] slot was left pointing
// at HookedEndScene's address - which, the instant the DLL is actually
// unmapped, becomes unmapped memory too. The very next frame the game
// tried to render, it jumped straight into freed memory and crashed
// (confirmed: WER's own crash log named the faulting module
// "shopmod_overlay.dll_unloaded" the whole time - a label that was
// hiding the actual bug in plain sight for a dozen or so test cycles).
// Static helper, not exported directly - see RestoreHook() below
// (after the WndProc section) for the actual exported entry point,
// which also restores the WndProc subclass (a SECOND dangling-pointer
// crash this same unload bug produced, missed the first time around:
// confirmed via a second live crash, this time inside
// user32!_InternalCallWinProc calling through the still-subclassed,
// now-unloaded WndProc).
static void RestoreEndSceneHook() {
    uintptr_t moduleBase = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    auto devicePtrAddr = reinterpret_cast<IDirect3DDevice9**>(moduleBase + DEVICE_PTR_OFFSET);
    IDirect3DDevice9* dev = *devicePtrAddr;
    if (!dev || !oEndScene) {
        return;
    }
    void** vtable = *reinterpret_cast<void***>(dev);
    if (vtable[42] != (void*)HookedEndScene) {
        return; // not (or no longer) our hook - leave it alone
    }
    DWORD oldProtect;
    VirtualProtect(&vtable[42], sizeof(void*), PAGE_READWRITE, &oldProtect);
    vtable[42] = (void*)oEndScene;
    VirtualProtect(&vtable[42], sizeof(void*), oldProtect, &oldProtect);
}

// ---------------------------------------------------------------------
// WndProc subclass: safe re-hook trigger (see file header) + all panel
// mouse input.
// ---------------------------------------------------------------------

static WNDPROC oWndProc = nullptr;
static HWND g_subclassedHwnd = nullptr;  // remembered so RestoreHook() can re-find it on unload

static LRESULT CALLBACK HookedWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    InstallHook();
    // Keyboard-message swallow (input-lock during g_settleBlanking) was
    // tried here and removed per request - the user plays gamepad, which
    // is read via DirectInput polling, not Windows messages, so it did
    // nothing for them anyway; keyboard-only locking was deemed not
    // worth keeping half-solved.
    switch (msg) {
        case WM_LBUTTONDOWN:
            OnMouseDown(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            break;
        case WM_MOUSEMOVE:
            OnMouseMove(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            break;
        case WM_LBUTTONUP:
            OnMouseUp(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
            break;
    }
    return CallWindowProcA(oWndProc, hwnd, msg, wParam, lParam);
}

static BOOL CALLBACK FindMainWindowProc(HWND hwnd, LPARAM outHwnd) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == GetCurrentProcessId() && IsWindowVisible(hwnd) && GetWindow(hwnd, GW_OWNER) == nullptr) {
        *reinterpret_cast<HWND*>(outHwnd) = hwnd;
        return FALSE; // found it, stop enumerating
    }
    return TRUE;
}

static void InstallWndProcHook() {
    if (oWndProc) {
        return; // already subclassed
    }
    HWND hwnd = nullptr;
    EnumWindows(FindMainWindowProc, reinterpret_cast<LPARAM>(&hwnd));
    if (hwnd) {
        oWndProc = (WNDPROC)SetWindowLongPtrA(hwnd, GWLP_WNDPROC, (LONG_PTR)HookedWndProc);
        g_subclassedHwnd = hwnd;
    }
}

// Exported entry point actually called from overlay_inject.py's
// unload() via CreateRemoteThread, BEFORE FreeLibrary - see
// RestoreEndSceneHook() above for why this exists at all. Restores
// BOTH hooks this DLL ever installs: the D3D EndScene vtable patch and
// this WndProc subclass, so nothing is left pointing into this DLL's
// memory once it's unmapped.
extern "C" __declspec(dllexport) void __cdecl RestoreHook() {
    RestoreEndSceneHook();
    if (oWndProc && g_subclassedHwnd && IsWindow(g_subclassedHwnd)) {
        SetWindowLongPtrA(g_subclassedHwnd, GWLP_WNDPROC, (LONG_PTR)oWndProc);
    }
    RestoreEndlessHudDigitHooks(reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr)));
    RestoreBannerSuppressHook(reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr)));
    RestoreMoneyHudXHook(reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr)));
}

// Temporary debug hook for verifying the endless HUD digit patch without
// a live player - sets a fixed test scenario (Mines, 10 levels completed,
// endless mode on -> should display "1-11") so it can be checked with a
// screenshot via CreateRemoteThread from Python, independent of the
// mouse-driven watermark UI. Not part of the shipped feature - remove
// once the hook is confirmed working end to end.
extern "C" __declspec(dllexport) void __cdecl DebugEngageEndlessHudTest() {
    g_endlessArea = AREA_MINES;
    g_endlessLevelsCompleted = 10;
    g_endlessMode = true;
}

extern "C" __declspec(dllexport) void __cdecl DebugDisableEndlessHudTest() {
    g_endlessMode = false;
}

static DWORD WINAPI MainThread(LPVOID) {
    SeedRandom(GetTickCount()); // request: "random" endless area - see SeedRandom's own comment on why not the CRT's rand()/srand()
    InitSharedMemory();
    InitPanelDefaults();
    if (g_state && g_state->magic != PANEL_MAGIC) {
        g_state->magic = PANEL_MAGIC;
        g_state->generation = 0;
    }
    PublishPanelState();

    // Retry both for a while in case we're injected before the game's
    // device/window exist yet (e.g. right at process start). Once the
    // WndProc subclass is in, THAT becomes responsible for any further
    // re-hooking (see above) - this thread does no more vtable writes
    // of its own after this loop ends.
    for (int i = 0; i < 100 && (!oEndScene || !oWndProc); i++) {
        Sleep(200);
        InstallHook();
        InstallWndProcHook();
    }
    return 0;
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
        CreateThread(nullptr, 0, MainThread, nullptr, 0, nullptr);
    }
    return TRUE;
}
