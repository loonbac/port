// App-agnostic C ABI and little-endian SeamFrame wire constants for pkg/ui/ios.
//
// Keep this header free of UIKit, Objective-C, and app-generated headers
// (such as BloodApp.h) so any C23 or Objective-C23 translation unit can include
// it directly. Every numeric constant is checked against pkg/ui/ios/seams.blood
// by pkg/ui/ios/seams_tests.blood.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// --- Blood -> Host request bits (Surface.requests low byte) ---
// Bits 8..31 carry editor_bytes << 8 (0..=0x00FFFFFF); do not place flags there.
// Bit 3 (8) is reserved for host key-handled replies.
// Bits 5 (32) and 7 (128) are reserved for Android REQ_BACK / REQ_BACK_PREVIEW.
// Seam and effect flags travel in the SeamFrame header, not in Surface.requests.
enum {
    BLOOD_IOS_REQ_WANTS_FRAME    = 1u,
    BLOOD_IOS_REQ_WANTS_KEYBOARD = 2u,
    BLOOD_IOS_REQ_SNAPSHOT       = 4u,
    BLOOD_IOS_REQ_DRAGGING       = 16u,
    BLOOD_IOS_REQ_CAPTURE        = 64u,
};

// --- Host -> Blood event kinds ---
// Range table (disjoint across core, iOS, and Android):
//   1..=21    core HostEvent kinds (alerts use core UI_EV_ALERT = 21)
//   22..=25   reserved for file-drop events
//   256..=272 existing iOS / Android mobile events (shared only on exact match)
//   273..=319 reserved for shared mobile events
//   320..=383 iOS-only events
//   384..=447 Android-only events
enum {
    // Shared with existing mobile wire (identical semantics and packing).
    BLOOD_IOS_EV_SELECT         = 256u, // a = start UTF-16, b = end UTF-16
    BLOOD_IOS_EV_EDITOR_READY   = 269u, // (a, b) = field id lo/hi u32 (0 = hidden/held/clipped)
    BLOOD_IOS_EV_EDITOR_DISMISS = 270u, // (a, b) = field id lo/hi u32

    // iOS-only events (320..=383).
    BLOOD_IOS_EV_EDITOR_CHANGE  = 320u, // payload: EditorEdit header (40 B) + UTF-8 text
    BLOOD_IOS_EV_EDITOR_SUBMIT  = 321u, // (a, b) = field id lo/hi u32, mods = ReturnKey
    BLOOD_IOS_EV_EDITOR_HEIGHT  = 322u, // (a, b) = field id lo/hi u32, mods = height * 16 (u32)
    BLOOD_IOS_EV_EDITOR_ACTION  = 323u, // (a, b) = field id lo/hi u32, mods = EditorAction
    BLOOD_IOS_EV_SCROLL_SYNC    = 324u, // payload: ScrollSync (20 B)
    BLOOD_IOS_EV_INSETS         = 325u, // payload: ViewportInsets (20 B)
    BLOOD_IOS_EV_NAV_BACK       = 326u, // mods = NavPhase, a = progress * 10000 (0..=10000)
    BLOOD_IOS_EV_SHEET_DISMISS  = 327u, // (a, b) = sheet id lo/hi u32
    BLOOD_IOS_EV_SHEET_DETENT   = 328u, // (a, b) = sheet id lo/hi u32, mods = selected detent (1..=3)
    BLOOD_IOS_EV_MENU_ACTION    = 329u, // payload: MenuAction (12 B)
    BLOOD_IOS_EV_ENV            = 330u, // mods = EnvFlag bits, a = text scale * 1000
    BLOOD_IOS_EV_WAKE           = 331u, // async background-to-main wake (no payload)
    BLOOD_IOS_EV_FOREGROUND     = 332u, // a = 1 entering foreground, 0 entering background
};

// --- SeamFrame little-endian wire format ---
// Layout:
//   SeamFrame header (24 B)
//   scroll_count * ScrollSlot (48 B each)
//   glass_count  * GlassSlot (56 B each)
//   menu_count   * (MenuAnchor header (56 B) + menu_wire_len bytes of ui.Menu v1 wire)
//   if HAS_EDITOR: EditorSync header (92 B) + text + placeholder + content_type + accessory_label
//   if HAS_SHEET:  SheetSpec (16 B)
//   if HAS_ALERT:  AlertSlot header (20 B) + title + message + confirm + cancel
// Records after variable-length payloads are byte-aligned (unaligned for wider
// integers/floats); C readers must decode with memcpy or byte loads, not casts.
enum {
    BLOOD_IOS_SEAM_MAGIC   = 0x4D534942u, // "BISM" in little-endian
    BLOOD_IOS_SEAM_VERSION = 1u,

    BLOOD_IOS_SEAM_HEADER_BYTES        = 24u,
    BLOOD_IOS_SCROLL_SLOT_BYTES        = 48u,
    BLOOD_IOS_GLASS_SLOT_BYTES         = 56u,
    BLOOD_IOS_MENU_ANCHOR_HEADER_BYTES = 56u,
    BLOOD_IOS_EDITOR_SYNC_HEADER_BYTES = 92u,
    BLOOD_IOS_SHEET_SPEC_BYTES         = 16u,
    BLOOD_IOS_ALERT_SLOT_HEADER_BYTES  = 20u,
    BLOOD_IOS_MAX_MENU_WIRE_BYTES      = 1u + 512u * (14u + 256u),

    // Inbound event payload sizes.
    BLOOD_IOS_EDITOR_EDIT_HEADER_BYTES = 40u,
    BLOOD_IOS_SCROLL_SYNC_BYTES        = 20u,
    BLOOD_IOS_VIEWPORT_INSETS_BYTES    = 20u,
    BLOOD_IOS_MENU_ACTION_BYTES        = 12u,
};

// SeamFrame header flags (u16 at offset 6).
// Bits 0..4 match ui.ios.SeamFrame.Flag; bits 8..10 are wire-only presence bits.
enum {
    BLOOD_IOS_SEAM_FLAG_SYNC_TRANSACTION = 1u << 0,
    BLOOD_IOS_SEAM_FLAG_WAKE_PARENT      = 1u << 1,
    BLOOD_IOS_SEAM_FLAG_WAKE_SHEET       = 1u << 2,
    BLOOD_IOS_SEAM_FLAG_IS_SHEET         = 1u << 3,
    BLOOD_IOS_SEAM_FLAG_HAS_EFFECTS      = 1u << 4,
    BLOOD_IOS_SEAM_FLAG_HAS_EDITOR       = 1u << 8,
    BLOOD_IOS_SEAM_FLAG_HAS_SHEET        = 1u << 9,
    BLOOD_IOS_SEAM_FLAG_HAS_ALERT        = 1u << 10,
};

// ScrollSlot flags (u8 at offset 44) and keyboard_dismiss (u8 at offset 45).
enum {
    BLOOD_IOS_SCROLL_FLAG_ALWAYS_BOUNCE_VERTICAL = 1u << 0,
    BLOOD_IOS_SCROLL_FLAG_SCROLLS_TO_TOP         = 1u << 1,
    BLOOD_IOS_SCROLL_FLAG_SHOW_INDICATOR         = 1u << 2,
    BLOOD_IOS_SCROLL_FLAG_OVERLAY                = 1u << 3,
};

enum {
    BLOOD_IOS_KB_DISMISS_KEEP        = 0u,
    BLOOD_IOS_KB_DISMISS_ON_DRAG     = 1u,
    BLOOD_IOS_KB_DISMISS_INTERACTIVE = 2u,
};

// GlassSlot style (u8 at offset 52, matches ui.GlassStyle),
// appearance (u8 at offset 53, matches ui.GlassAppearance),
// and flags (u8 at offset 54; bits 5..7 are wire-only presence bits).
enum {
    BLOOD_IOS_GLASS_STYLE_REGULAR = 0u,
    BLOOD_IOS_GLASS_STYLE_CLEAR   = 1u,
};

enum {
    BLOOD_IOS_GLASS_APPEARANCE_DARK  = 0u,
    BLOOD_IOS_GLASS_APPEARANCE_LIGHT = 1u,
};

enum {
    BLOOD_IOS_GLASS_FLAG_INTERACTIVE   = 1u << 0,
    BLOOD_IOS_GLASS_FLAG_CAPSULE       = 1u << 1,
    BLOOD_IOS_GLASS_FLAG_BLOCKS_SCROLL = 1u << 2,
    BLOOD_IOS_GLASS_FLAG_PROMINENT     = 1u << 3,
    BLOOD_IOS_GLASS_FLAG_HAS_GROUP     = 1u << 5,
    BLOOD_IOS_GLASS_FLAG_HAS_CLIP      = 1u << 6,
    BLOOD_IOS_GLASS_FLAG_HAS_TINT      = 1u << 7,
};

// MenuAnchor flags (u8 at offset 52; bit 7 is wire-only presence bit).
enum {
    BLOOD_IOS_MENU_FLAG_PRIMARY_TAP        = 1u << 0,
    BLOOD_IOS_MENU_FLAG_CONTEXT_LONG_PRESS = 1u << 1,
    BLOOD_IOS_MENU_FLAG_OVERLAY            = 1u << 2,
    BLOOD_IOS_MENU_FLAG_HAS_CLIP           = 1u << 7,
};

// ui.Menu v1 wire constants (pkg/ui/menu.blood), pinned in seams_tests.blood.
enum {
    BLOOD_IOS_MENU_WIRE_VERSION      = 1u,
    BLOOD_IOS_MENU_TAG_ITEM          = 1u,
    BLOOD_IOS_MENU_TAG_LINE          = 2u,
    BLOOD_IOS_MENU_TAG_SUBMENU_START = 3u,
    BLOOD_IOS_MENU_TAG_SUBMENU_END   = 4u,
    BLOOD_IOS_MENU_ITEM_ENABLED      = 1u,
    BLOOD_IOS_MENU_ITEM_CHECKED      = 2u,
    BLOOD_IOS_MENU_ITEM_HAS_KEY      = 4u,
    BLOOD_IOS_MAX_MENU_DEPTH         = 8u,
    BLOOD_IOS_MAX_MENU_NODES         = 512u,
    BLOOD_IOS_MAX_MENU_LABEL_BYTES   = 256u,
};

// EditorSync flags (u16 at offset 72; bits 14..15 are wire-only presence bits).
enum {
    BLOOD_IOS_EDITOR_FLAG_SECRET             = 1u << 0,
    BLOOD_IOS_EDITOR_FLAG_MULTILINE          = 1u << 1,
    BLOOD_IOS_EDITOR_FLAG_AUTOCORRECT        = 1u << 2,
    BLOOD_IOS_EDITOR_FLAG_DARK               = 1u << 3,
    BLOOD_IOS_EDITOR_FLAG_OVERLAY            = 1u << 4,
    BLOOD_IOS_EDITOR_FLAG_SELECT_ALL         = 1u << 5,
    BLOOD_IOS_EDITOR_FLAG_ACCESSORY_BAR      = 1u << 6,
    BLOOD_IOS_EDITOR_FLAG_ACCESSORY_STEP     = 1u << 7,
    BLOOD_IOS_EDITOR_FLAG_ACCESSORY_SIGN     = 1u << 8,
    BLOOD_IOS_EDITOR_FLAG_ACCESSORY_NEGATIVE = 1u << 9,
    BLOOD_IOS_EDITOR_FLAG_CLEAR_BUTTON       = 1u << 10,
    BLOOD_IOS_EDITOR_FLAG_HAS_CONTENT_TYPE   = 1u << 14,
    BLOOD_IOS_EDITOR_FLAG_HAS_CLIP           = 1u << 15,
};

// EditorSync keyboard (u8 at offset 74) and return_key (u8 at offset 75).
enum {
    BLOOD_IOS_KEYBOARD_TEXT     = 0u,
    BLOOD_IOS_KEYBOARD_MESSAGE  = 1u,
    BLOOD_IOS_KEYBOARD_PASSWORD = 2u,
    BLOOD_IOS_KEYBOARD_LINK     = 3u,
    BLOOD_IOS_KEYBOARD_EMAIL    = 4u,
    BLOOD_IOS_KEYBOARD_SEARCH   = 5u,
    BLOOD_IOS_KEYBOARD_NUMBER   = 6u,
    BLOOD_IOS_KEYBOARD_DECIMAL  = 7u,
    BLOOD_IOS_KEYBOARD_PHONE    = 8u,
    BLOOD_IOS_KEYBOARD_PLAIN    = 9u,
};

enum {
    BLOOD_IOS_RETURN_KEY_DONE    = 0u,
    BLOOD_IOS_RETURN_KEY_NEXT    = 1u,
    BLOOD_IOS_RETURN_KEY_SEND    = 2u,
    BLOOD_IOS_RETURN_KEY_NEWLINE = 3u,
    BLOOD_IOS_RETURN_KEY_SEARCH  = 4u,
    BLOOD_IOS_RETURN_KEY_GO      = 5u,
};

// EditorEdit inbound payload flags (u32 at offset 32).
enum {
    BLOOD_IOS_EDITOR_EDIT_HAS_MARKED = 1u << 0,
};

// SheetSpec detents bitmask (u8 at offset 12), selected detent (u8 at offset 13),
// and flags (u8 at offset 14; bit 7 is wire-only presence bit).
enum {
    BLOOD_IOS_DETENT_FLAG_MEDIUM = 1u << 0,
    BLOOD_IOS_DETENT_FLAG_LARGE  = 1u << 1,
    BLOOD_IOS_DETENT_FLAG_CUSTOM = 1u << 2,
};

enum {
    BLOOD_IOS_DETENT_AUTO   = 0u,
    BLOOD_IOS_DETENT_MEDIUM = 1u,
    BLOOD_IOS_DETENT_LARGE  = 2u,
    BLOOD_IOS_DETENT_CUSTOM = 3u,
};

enum {
    BLOOD_IOS_SHEET_FLAG_GRABBER           = 1u << 0,
    BLOOD_IOS_SHEET_FLAG_UNDIMMED_MEDIUM   = 1u << 1,
    BLOOD_IOS_SHEET_FLAG_SCROLL_EXPANDS    = 1u << 2,
    BLOOD_IOS_SHEET_FLAG_GLASS_BACKGROUND  = 1u << 3,
    BLOOD_IOS_SHEET_FLAG_HAS_CUSTOM_HEIGHT = 1u << 7,
};

// Inbound event enums.
enum {
    BLOOD_IOS_SCROLL_PHASE_IDLE         = 0u,
    BLOOD_IOS_SCROLL_PHASE_DRAGGING     = 1u,
    BLOOD_IOS_SCROLL_PHASE_DECELERATING = 2u,
    BLOOD_IOS_SCROLL_PHASE_PROGRAMMATIC = 3u,
};

enum {
    BLOOD_IOS_NAV_PHASE_BEGAN     = 0u,
    BLOOD_IOS_NAV_PHASE_CHANGED   = 1u,
    BLOOD_IOS_NAV_PHASE_COMMITTED = 2u,
    BLOOD_IOS_NAV_PHASE_CANCELLED = 3u,
};

enum {
    BLOOD_IOS_EDITOR_ACTION_DONE        = 0u,
    BLOOD_IOS_EDITOR_ACTION_CANCEL      = 1u,
    BLOOD_IOS_EDITOR_ACTION_STEP_MINUS  = 2u,
    BLOOD_IOS_EDITOR_ACTION_STEP_PLUS   = 3u,
    BLOOD_IOS_EDITOR_ACTION_TOGGLE_SIGN = 4u,
};

enum {
    BLOOD_IOS_ENV_FLAG_REDUCE_MOTION       = 1u << 0,
    BLOOD_IOS_ENV_FLAG_REDUCE_TRANSPARENCY = 1u << 1,
    BLOOD_IOS_ENV_FLAG_INCREASE_CONTRAST   = 1u << 2,
    BLOOD_IOS_ENV_FLAG_DARK                = 1u << 3,
};

// --- Decoupled callback table (avoids importing BloodApp.h in the host) ---
// Parameter and return types match `blood build --staticlib --emit-header`.
typedef struct BloodIosCallbacks {
    uint64_t (*open)(const uint8_t *snap, size_t snap_len);
    bool     (*close)(uint64_t handle);
    uint32_t (*event)(uint64_t handle, uint32_t kind, uint32_t mods, int32_t a, int32_t b,
                      uint64_t now_ns, bool reduce_motion,
                      const uint8_t *payload, size_t payload_len);
    uint64_t (*snapshot)(uint64_t handle, uint8_t *out, size_t cap);
    // Optional: two-call grow-buffer read of the latest encoded SeamFrame.
    // Writes nothing and returns the required byte length when cap is smaller.
    uint64_t (*seams)(uint64_t handle, uint8_t *out, size_t cap);
    // Optional: two-call grow-buffer drain of app-owned effects when
    // BLOOD_IOS_SEAM_FLAG_HAS_EFFECTS is set in the SeamFrame header.
    uint64_t (*drain_effects)(uint64_t handle, uint8_t *out, size_t cap);
    // Optional: opens a child surface handle for a presented native sheet.
    uint64_t (*sheet_open)(uint64_t parent_handle);
    int32_t  (*last_trap_code)(void);
    const char *(*last_trap_msg)(void);
} BloodIosCallbacks;

#ifdef __cplusplus
}
#endif
