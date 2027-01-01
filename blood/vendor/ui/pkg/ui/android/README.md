# ui.android

Pure-Blood Android surface driver (`namespace ui.android`; `caps: []`) pairing `ui.Scene<Msg>` and `ui.Window` with the C23 `AndroidApp.h` ABI contract for `ANativeActivity` hosts. Mirrors `pkg/ui/ios/surface.blood`. The app links its Blood code and the C23 host into one `NativeActivity` `cdylib`.

## Files

- `package.blood` - package manifest (no `ffi:` block; depends on `ui`, `ui.doc`, and `ui.tokens`)
- `android.blood` — `Surface<Msg>`, `Insets`, `route`, `cancel`, `visible`, `frame`, and `requests`
- `AndroidApp.h` — C23 ABI contract exported by a Blood app `cdylib` (opaque generational handles, wire event kinds, request bits, and trap helpers)
- `access.blood` - opt-in accessibility projection (`Surface.reader_enabled`, `Surface.project_reader`, `Surface.scroll_page`, `ReaderAction`) and `EV_ACCESS` / `EV_ACCESS_ACTION` constants
- `editor.blood` - native text editor overlay protocol (`Editor`, `ImeFollow`, `EV_EDIT`, `EV_SUBMIT`, `EV_EDITOR_HEIGHT`, `EV_EDITOR_READY`)
- `view.blood` - `BloodView` wire events, request bits (`REQ_BACK`, `REQ_BACK_PREVIEW`, `REQ_CAPTURE`, `REQ_STOP_FLING`), and `scroll_velocity`
- `android_tests.blood`, `access_tests.blood`, `editor_tests.blood`, `display_scale_tests.blood` - unit and regression tests
- `host/android_renderer.h` — pluggable C23 renderer vtable (`BloodAndroidRendererOps`) and `blood_android_set_renderer_ops` registration hook (defaults to an inert headless fallback when unset)
- `host/native_activity.c` — C23 `ANativeActivity` host shell (`ALooper`, `AInputQueue`, `AChoreographer`, soft keyboard toggles, Back, instance-state snapshot round-trip, and handle-keyed synchronous `WindowHost` ABI bridge)
- `host/bootstrap_android.c` — opt-in `__attribute__((constructor))` translation unit that auto-registers `blood_android_vulkan_renderer_ops()` during `dlopen` for zero-Java `android:hasCode="false"` `NativeActivity` APKs (list it in `c_sources` so `.init_array` is retained; omit for headless or custom registration)
- `host/vulkan_android.{h,c}`, `host/vulkan_text_android.{h,c}`, `host/shaders_spv.h`, `host/shaders_text_spv.h`, `host/shaders_card_spv.h`, and `host/shaders/{quad,text,card}.{vert,frag}` — C23 Vulkan 1.1 `VK_KHR_android_surface` renderer. It loads `libvulkan.so` dynamically and draws quads, triangles, images, strokes, icons, then text within each layer and draw band. Call `blood_android_vulkan_set_jvm(vm)` before renderer creation for text and icons. Icons use the Linux Unicode fallbacks in `ui_icons.h` and the density-scaled Android text atlas.
- `host/image_store.h` — the activity retains up to 1,024 straight-alpha RGBA8 uploads totaling 16 MiB. Upload and release through the active event handle. Each Vulkan frame slot copies the pixels after a change or surface replacement; release unused images to reclaim space.
- `host/text_android.{h,c}` — C23 JNI text measurement, font metrics, and ARGB rasterization backend for Android API 28+ (`android.graphics.{Paint,Typeface,Rect,Bitmap,Canvas}`); strictly decodes RFC 3629 UTF-8 to UTF-16 and requires no `-ljnigraphics` link dependency
- `host/text_atlas_android.{h,c}` — Shelf-packed R8 masks for ordinary text. The first line with intrinsic color creates a separate RGBA8 atlas. Android shapes whole lines so mixed text, flags and joined emoji retain their original placement. The color cache keys on foreground RGB; opacity, clipping and selection backgrounds remain independent. Both samplers share one draw in the original run order. At the default width the mask is 4096×4096 (16 MiB) and color is 4096×1024 (16 MiB), each with one CPU copy, one GPU image and up to two staging copies. The color atlas keeps full line width and evicts independently.

## Embedding in an Activity

Compile `java/org/bloodlang/ui/*.java` with the app (compile SDK 34+,
minimum 28). With R8 use `-keep class org.bloodlang.ui.BloodView { native <methods>; }`.

Use the native host manifest below without `bootstrap_android.c`. Add
`-DBLOOD_ANDROID_VIEW` to `c_flags` and `JNI_OnLoad` to `symbols`. Register
the View when Android loads the app library:

```blood
extern service Bridge { fn register(vm: u64) -> i32 = "blood_android_register_view"; }

@export("JNI_OnLoad")
pub fn load(vm: u64, reserved: u64) -> i32 needs { Bridge } {
    let _ = reserved
    Bridge.register(vm)
}
```

In the Activity's `onCreate`:

```java
System.loadLibrary("app");
BloodView view = new BloodView(this);
view.setId(R.id.blood); // stable across recreation so Android restores the snapshot
view.setDarkStatusBarIcons(true);
setContentView(view);
```

Each View serializes `AndroidApp.h` callbacks on its own render thread. Keep
state there. Route inputs as usual, then call `surface.frame` only on `EV_TICK`.
Return `surface.view_requests(handle, ...)` (providing `ui.AndroidViewHost`)
so `BloodView` sleeps via `Handler.postAtTime` until the next `Cmds.after` /
`Scene.later` timer (`>= 1 ms`) instead of spinning `Choreographer`, or return
`surface.requests` to keep immediate frame polling. Use `blood_android_snapshot`
to save app state for activity recreation. Losing the Surface alone keeps the
same app and images.

BloodView asks Android for the highest seamless refresh rate during touch,
scroll, fling, keyboard animation and continuous animation. On API 33+ it
paces frames with `Choreographer.postVsyncCallback`, uses the preferred
`FrameTimeline` deadline to tighten the ADPF target, and keeps the next vsync
armed during active motion so a frame finishing near a vsync boundary does not
skip a refresh; idle views schedule no callbacks. On API 36+ it listens for
`EVENT_TYPE_DISPLAY_REFRESH_RATE`, and on adaptive refresh rate (ARR) displays
it steps down the vote as a post-lift fling decelerates (using
`Display.getFrameRateVelocityMapping()` on API 37+, or AOSP's 300/125 dp/s
thresholds otherwise). On API 37+ it disables `Surface` producer throttling on
each new surface so `Choreographer` and Vulkan fences pace presents without
extra queue stalls. It clears the request after 3 s without input (including a
stationary finger) or 750 ms after the last active animation or fling. Android
still applies battery saver and display preferences. Call
`scene.set_frame_rate(ui.FrameRate.*)` (forwarded by `surface.view_requests`) to
choose `.High` (peak, with the 750 ms hold), `.Normal`
(`Display.getSuggestedFrameRate(FRAME_RATE_CATEGORY_NORMAL)` on API 36+ ARR, or
`min(60, peak)` otherwise), `.Low` (`min(30, normal)`), or `.Fixed { hz }`
(`FRAME_RATE_COMPATIBILITY_FIXED_SOURCE`) while animating; `.Normal`, `.Low` and
`.Fixed` never arm the 750 ms peak hold and never lower active touch, scroll,
fling, keyboard animation or hold votes. `BloodView` also reports deduplicated
`EV_DISPLAY_RATE` (`272`) updates (`a` = current milli-Hz, `b` = peak milli-Hz)
without requesting a frame so `ui.android.route` / `route_with` keep
`scene.display_hz()` and `scene.peak_display_hz()` current. When the hint is
`.Auto` (the default), `view.setBoostAnimations(false)` (safe from any thread)
still disables high-refresh boosting for decorative animations.

The View refreshes the `reduce_motion` argument at attachment and whenever
the window regains focus. When it is true, use instant transitions.

Pass `dirty = true` to `surface.requests` when restorable state changes.
The worker caches a snapshot on that request. During Activity save the View
allows the worker up to 16 ms for a newer snapshot, then uses the last
completed one. Close runs asynchronously on the worker after detach.

### Blend like Android Views

`new BloodView(context)` keeps linear-light blending. Choose
`new BloodView(context, BloodView.Blending.SRGB)` at startup for encoded sRGB
blending. Use the same colors and alpha as ordinary Android Views; remove any
manual alpha compensation. Blood still accepts linear premultiplied scene colors
and straight-alpha sRGB images.

Both modes default to an opaque surface in normal order with black uncovered pixels.
Use `new BloodView(context, blending, BloodView.SurfaceMode.TRANSLUCENT)` for a
media overlay that shows video through uncovered pixels. A native blendable UNORM swapchain
is required for encoded blending; otherwise the renderer uses its usual linear
target. Rebuild the Java and native parts together.

### Rotating a card

On Android, set `rotation` in clockwise degrees on the card container. The pivot uses the same fractions as `scale`: `(0, 0)` is the top left and `(0.5, 0.5)` is the center.

```blood
let style = v.style(ui.Style { rotation: 3.0, anchor_x: 0.5, anchor_y: 0.5 })
v.col("card", ui.Box { w: .Fixed(288.0), h: .Fixed(224.0), style }) { mut v =>
    v.text("title", "Catch Up", ui.StyleId.none())
}
```

For a moving card, use `cmds.animate(ui.key("card"), ui.Prop.Rotation, degrees, motion.SWIFT)` with the card's full key. This updates the angle on paint frames. Animate back to `0.0` to return to direct drawing and release the texture.
Add `Dep { name: "motion", source: .Blood }` to your `package.blood` to reference `motion.SWIFT`
directly.

The Android Vulkan host caches up to four disjoint offscreen card subtrees per frame (shared with
stretch, scroll-fade, and group-opacity cards; up to four disjoint nonzero rotations in declaration
order take priority; the four slots share a 2^24-pixel `VK_CARD_MAX_PIXELS` budget checked in
marker order against retained textures in other matched slots). Keep each card's contents in one
layer and place it outside scrolling or
clipping parents: inherited clips rotate with the card. The card, border, shadow and children rotate
together. Taps use the inverse transform. At zero the ordinary path draws directly. Other hosts
ignore rotation. If texture allocation fails Android draws the card unrotated.

### Callbacks from other threads

Call `view.postEvent(code, data)` from any thread while the View is attached.
For example, a permission callback can use `view.postEvent(MIC_PERMISSION,
new byte[] { (byte)(granted ? 1 : 0) })`. Use your own integer codes. Pass
`null` for no data. The View copies the bytes before returning.

Handle `kind == ui.android.EV_EXTERNAL` in `blood_android_event` before
routing ordinary input. `a` is your code and `text` contains the bytes.
The app thread processes these events in the same queue as input, including
while the screen is off or the Surface is gone. Process work there. Invalidate
the scene if its appearance changed and keep drawing only on `EV_TICK`.
`view.requestFrame()` is a main-thread request for a visible tick.

A false return means the event could not be queued. Keep work that must
survive Activity destruction in the app or service and reconnect it to the
new View. Posting an event does not keep the process alive or wake the device.

For edge-to-edge content, let the window draw behind the bars and pass insets
through to the View. On `ui.android.EV_EDGES`, decode the byte payload with
`ui.android.Edges.decode`, update the model and invalidate the scene. Layout
can use `edges.combined()` or handle each source separately. API 30+ reports
animated insets. Older releases provide stable bars and a bottom keyboard
estimate from window insets. `ui.android.EV_PINCH` carries the distance ratio
as float bits in `mods` and the center in `a,b` (1/16 dp). A new pair
starts with an empty payload and ratio 1. On movement, the payload holds the
signed center displacement since the preceding event as little-endian i32
x and y (1/16 dp). Apply this even when the ratio is 1. Lifting a finger
ends the pair; the remaining finger cannot tap. Handle these two events
before routing common window events.

During a keyboard animation on API 30+, `ui.android.EV_IME` reports each
Android sample. `a` is the current height, `b` the lower bound and the
payload a little-endian u32 upper bound, all above navigation in sixteenths
of a dp. `mods` is 1 during motion and 0 at the end. Follow the current
height directly, including reversals. Keep using `EV_EDGES` for initial
layout and changes outside animations.

## Touch gestures

On `EV_SCROLL`, read `let (vx, vy) = ui.android.scroll_velocity(text)` before
routing. Direct Ended and momentum Began/Changed carry two little-endian
f32 speeds in physical pixels per second. As with `ui.Input.Wheel`, positive
means viewport right/down. Other samples return zero. Use the display scale
to convert to dp. OR `ui.android.REQ_STOP_FLING` into the scroll reply to
prevent a fling on release or end active momentum after absorbing its speed.
You can still request frames for the spring. The bit means capture on DOWN or TICK, not SCROLL.

For a control such as a selection handle, return `ui.android.REQ_CAPTURE`
with the reply to `EV_DOWN` on the handle, or to `EV_TICK` while a touch is
held before scrolling begins (such as after a long press). Every move, including vertical
motion below touch slop, goes to Blood until release or cancellation. Leave
the bit clear elsewhere so the enclosing list can scroll.

`Surface.requests` reports an active `View.on_drag` gesture (such as `ui.kit.slider`) in `REQ_DRAGGING` (`BLOOD_ANDROID_REQ_DRAGGING`). When that bit is set on press, sideways movement past touch slop stays with the control as `EV_MOVE` / `EV_UP`, while vertical movement still scrolls the enclosing list. Touch-down on a plain text field defers focus until release so starting a scroll on a field never focuses it or opens the soft keyboard.

## Keys and Back

Arrow keys, Enter, Tab, Escape and Backspace reach the app from a keyboard, a TV remote or a gamepad. A remote's select button (`AKEYCODE_DPAD_CENTER`) and a gamepad's A button arrive as Enter, so they press whatever the arrows focused.

### BloodView

Keep Android's predictive Back handling enabled. In every event reply, OR
`ui.android.REQ_BACK` into `surface.requests(...)` while a sheet, menu or
page can close. Handle Escape by dismissing the topmost layer first.
The keyboard gets Back first. With the keyboard closed, the View queues
Escape down and up on the app thread. Android can decide where Back goes
even if that thread is busy. At the root, omit the bit so Android handles
leaving the Activity with its normal animation.

For interactive previews, return `ui.android.REQ_BACK_PREVIEW` instead of
`REQ_BACK` until the layer closes. Handle `ui.android.EV_BACK` on the app
thread. On Android 14+ a swipe sends `BACK_START`, then `BACK_PROGRESS`,
then `BACK_CANCEL` or `BACK_COMMIT` in `mods`. The progress is
`a.to_f32() / 10000.0` and `b` is the swipe edge (0 left, 1 right).
Restore the layer on cancel. Dismiss it only on commit, which can also
arrive alone with edge -1 for buttons and older Android versions. These
callbacks replace the Escape pair. Request a frame for each visual update.

### NativeActivity

Back arrives as Escape, so the `v.key(.Escape, ui.Mods {}, .CloseDialog)` that closes a dialog on desktop also closes it here. When no binding or `on_input` handler uses the press, Android gets it and leaves the activity. The answer travels in `REQ_HANDLED`, which `Surface.requests` sets for you; a `blood_android_event` that builds its reply by hand must set it too. A Back that ends in `cmds.quit()` also goes to Android, so the activity closes with the scene. While the soft keyboard is open, Back closes the keyboard first and the app doesn't see it.

Android stops sending Back as a key when predictive back is on, which is the default for apps that target API 36. Set `android:enableOnBackInvokedCallback="false"` in the manifest to keep receiving it.

## App fonts

Package fonts as uncompressed APK assets (for example, `aapt2 link -0 ttf`).
In the first event for each host, before measuring or drawing, call
`ui.android.font(handle, ui.FACE_REGULAR, "fonts/body.ttf", 440, false)`
with `ui.WindowHost`. Use 0 for a static font or 1–1000 for a variable
font's weight. Pass true for an italic variant. Bind a different slot for
each style; additional slots start at `ui.FACE_USER`.

A successful call reserves the slot for this host's lifetime. The first use
opens the asset through Android's Typeface.Builder. Android supplies missing
glyphs and the original system face stays in use if loading fails. A native
field on the UI thread can call `blood_android_typeface(env, &host->fonts, face)`
from `text_android.h` and pass the borrowed reference to setTypeface. Use its
normal system style for NULL. The host owns the reference across surface changes.

## Native host (C23)

An Android `NativeActivity` APK loads one shared library. Compile the C host into the same `cdylib` as the Blood app. `ui.android` calls the `ui.WindowHost` functions implemented by `native_activity.c`, so linking the host separately fails with undefined `blood_ui_*` symbols.

Manifest native paths cannot leave the app package. Copy `pkg/ui/android/AndroidApp.h` and `pkg/ui/android/host/` into an `android/` directory, copy `pkg/ui/ui_host_abi.h`, `pkg/ui/ui_host_abi_gen.h`, `pkg/ui/ui_clips.h`, `pkg/ui/ui_icons.h`, and `pkg/ui/ui_ime.h` into the package root, and copy `pkg/ui/mac/ui_types.h` into `mac/`:

```text
myapp/
├── package.blood
├── main.blood
├── ui_host_abi.h
├── ui_host_abi_gen.h
├── ui_clips.h
├── ui_icons.h
├── ui_ime.h
├── mac/
│   └── ui_types.h
└── android/
    ├── AndroidApp.h
    └── host/
```

Embedders copying `host/` for `BloodView` must include `ui_ime.h` and update
`BloodView.java` and `BloodAccessibility.java` together with `host/view_jni.inc`.

The app's `package.blood` lists all six host sources and grants the `ui` callback used for live relayout. `include_dirs` lets additional C or JNI sources include `AndroidApp.h` directly:

```blood
Package {
    name: "myapp"
    entry: "myapp.main"
    deps: [
        Dep {
            name: "ui"
            source: .Blood
            allow_ffi: true
            allow_callbacks: ["blood_ui_live_relayout_cb"]
        },
        Dep { name: "ui.android", source: .Blood, allow_ffi: true },
    ]
    ffi: Ffi {
        symbols: [
            "blood_android_open",
            "blood_android_close",
            "blood_android_event",
            "blood_android_snapshot",
        ]
        common: Link {
            c_sources: [
                "android/host/native_activity.c",
                "android/host/vulkan_android.c",
                "android/host/vulkan_text_android.c",
                "android/host/text_android.c",
                "android/host/text_atlas_android.c",
                "android/host/bootstrap_android.c",
            ]
            include_dirs: ["android"]
            c_flags: ["-std=c23"]
            libs: ["android", "log", "m", "dl"]
        }
    }
}
```

`main.blood` defines the four `AndroidApp.h` functions with `@export`: `blood_android_open`, `blood_android_close`, `blood_android_event`, and `blood_android_snapshot`. The `ffi.symbols` list declares those exports.

Build the complete library with the Android NDK configured (`ANDROID_NDK_HOME`, `ANDROID_NDK_ROOT`, or `NDK_HOME`):

```sh
blood build myapp.main --emit cdylib --target android-arm64 -o libapp.so
llvm-nm -D --defined-only libapp.so
```

Before installing, run `adb shell getprop ro.product.cpu.abilist`. The `android-arm64` build needs `arm64-v8a` in that list, either native or translated. For example, the Android 9 Google APIs x86_64 emulator image (revision 11) lists only x86_64 and x86. Meeting the minimum SDK alone does not guarantee that the emulator can load the library.

The dynamic symbol table contains `ANativeActivity_onCreate`. Android `cdylib`s also export `JNI_OnLoad` or `JNI_OnUnload` when your C code defines it. The NDK provides `llvm-nm` under `toolchains/llvm/prebuilt/<host-tag>/bin/`.

`bootstrap_android.c` registers `blood_android_vulkan_renderer_ops()` during `dlopen`, and `ANativeActivity_onCreate` forwards `activity->vm` automatically. For custom registration, omit that source and call `blood_android_vulkan_set_jvm(vm)` and `blood_android_set_renderer_ops(...)`. Without `bootstrap_android.c` or a manual call, the host uses the inert headless fallback.

## Check & test

```sh
clang -std=c23 -Wall -Wextra -Werror -x c-header -fsyntax-only pkg/ui/android/AndroidApp.h
CC="/path/to/ndk/toolchains/llvm/prebuilt/<host-tag>/bin/aarch64-linux-android28-clang"
"$CC" -std=c23 -Wall -Wextra -Werror -x c-header -fsyntax-only -I pkg/ui pkg/ui/android/host/android_renderer.h
blood check pkg/ui/android/
blood test pkg/ui/android/
```

## Native text fields

Before handling a shortcut in the Activity, check `view.isComposingText()`
on the UI thread. If true, let the keyboard finish the current word first.
This reads the live Android editor without waiting for Blood.

Keep a `ui.android.Editor` per editable value in the model. Set its `ui.Keyboard`
(Text, Message, Password, Link, Email, Search, Number, Decimal, Phone or Plain),
`ui.ReturnKey` action (Done, Next, Send, Newline, Search or Go)
and style. On `ui.android.EV_TEXT_SCALE`, convert each base size and
line height from sp to dp using `ui.android.scaled_size(data, base_sp)`.
Use the result for both painted text and the editor. The View sends this
curve on attachment and when text scale changes. On Android 14 and newer,
larger text can scale less than smaller text. For a
Message, set `max_height`; the editor scrolls past that height. Use
`Editor.declare` to keep line breaks when the native editor loses focus.
`View.field` converts them to spaces.

```blood
s.entry.declare(mut v, "entry", "Message", ui.Style {})
```

Pass the field name to `declare`. For a different empty-field example, set
`Editor.placeholder` (for example, `"At least 12 characters"`) and keep
`"Password"` as the label. Android exposes the name even when the example
is visible. An empty placeholder uses the label as before.

Before normal routing, call `model.entry.receive_checked(id, ev, text)`.
Invalidate the scene on `.Applied`. A `.Conflict { revision, value, selection }`
is a whole keyboard snapshot based on an older app revision of this field.
The app's current value stays intact. Compare with the saved base revision
before deciding what to keep. Use `entry.set` for a resolved value and
invalidate the scene. Android restarts composition on the new revision.
Selection changes can repeat the same text, so never append the snapshot
blindly. The boolean `receive` helper returns true only for `.Applied`
and discards conflicts.

On `EV_SUBMIT`, check the id and revision in the first two
little-endian u64s of the payload, then use the model's current value.
`ev.a` is 0 for Done, 1 for Next, 2 for Send or 3 for Ctrl+Enter on a
newline field. Next also sends Tab. Call `entry.set(move value, anchor, caret)`
for app changes, including clears. Positions are UTF-8 byte offsets. Replacing
the model directly can let late composing updates overwrite an app change.

On a tick call `surface.step(model, handle)`, then `surface.overlay(id)` for
the focused editor, then `surface.show(handle)`. Pass a non-zero editor budget
(for example `1`) to `surface.requests` when `overlay` returns `true`, or while
`Editor.hold_ime` is set (even if `overlay` returns `false`), so
`REQ_WANTS_KEYBOARD` stays set. Skip `surface.overlay` while `hold_ime` is set
if a focused field's painted text should remain visible (skipping it also
leaves `QUAD_FIELD_MARK` caret and selection quads on single-line fields; call
`surface.inner.window.invalidate()` if `hold_ime` is toggled outside `on`). Export
`blood_android_editor(handle: u64, mut out: [u8]) -> u64` like the snapshot
callback, returning `model.entry.write(surface, id, mut out)`. The host
queries the size first. Return zero if there is no active field.

Save draft text, selection and focus in the app snapshot. Restore focus with
`scene.input(mut model, .Focus { id })` once the field is laid out. Avoid
saving passwords. Android handles composition, selection handles and clipboard
shortcuts in the focused field. The Activity keeps its own Back callbacks.

### Screen readers

Call `v.describe_heading()` immediately after `v.text(...)` or `v.text_box(...)`
to make that text a TalkBack heading. It keeps the same key, style and
named actions. It has no default click action.

`BloodView` listens for Android accessibility services. `EV_ACCESS` sets
`ev.a` to 1 when a service requests the tree and 0 when the last one disconnects.
On this event store the flag returned by `surface.reader_enabled(ev)`.
This skips the default WindowHost projection and invalidates on enable.
While enabled (`ev.a != 0`), `ev.b != 0` defers per-frame `Access.sync`
without disabling the reader; `ev.b == 0` resumes and immediately rebuilds
the tree when it was deferred and the live frame is complete. `ev.mods != 0`
marks an internal toggle (including entering deferral before a tick, or
resuming before sampling or an action) so resuming skips an extra redraw unless
the immediate sync had to be skipped. Discard the previous projection and leave
the tree empty when disabled. Because `BloodView` calls `blood_android_reader`
immediately after an internal resume (`ev.a != 0`, `ev.b == 0`, `ev.mods != 0`)
without running `step`, skip `project_reader` while deferred and refresh the
cached projection after resuming (or lazily on the `blood_android_reader` size
query, keeping it for the copy call).

After `step`, while enabled and not deferred, keep the result of
`surface.project_reader(actions.view_of())` in the app state. Export
`blood_android_reader(handle: u64, mut out: [u8]) -> u64` like the editor:
return the byte count and copy the projection when the buffer fits. An empty
`Vec<ui.android.ReaderAction>` is fine. Add an entry for each extra named
action on a node, setting `kind` to `.LongClick` for its hold action (or
`.Expand`, `.Collapse`, or `.Dismiss`; defaults to `.Custom`).

Route `EV_A11Y_ACTION` normally for press and focus. For `EV_ACCESS_ACTION`,
`ui.engine.a11y_event_id(ev)` identifies the target and `ev.mods` the action:

- `SCROLL_FORWARD` and `SCROLL_BACKWARD`: call `surface.scroll_page(ev)` for
  scrollable viewports. Enabled adjustable range and slider nodes also advertise
  these actions while their value can move toward max or min; `scroll_page`
  returns `false` for non-scroll nodes, so step the range value in the app when
  the target is one.
- `SET_TEXT`: apply the UTF-8 payload to the matching editable model with
  `Editor.set`, then invalidate the scene.
- `LONG_CLICK`, `CUSTOM`, `EXPAND`, `COLLAPSE`, and `DISMISS`: dispatch the
  UTF-8 action label for that id.
- `SET_PROGRESS`: parse the UTF-8 float string payload (from `Float.toString`)
  for an adjustable range or slider node; the host forwards the raw float, so
  reject non-finite values and clamp to the node's range.

Check that the action is still allowed in the current screen before applying
it. Use a blocking overlay container for a modal sheet so only its contents
are reachable while it is open.

Announcements (`blood_ui_a11y_announce`) are accepted only during an active
event with a configured surface and accessibility enabled (`ANativeActivity`
returns 0); returning 1 means queued on the render thread, not yet posted on
the UI thread.
