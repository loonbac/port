# ui.android

Pure-Blood Android surface driver (`namespace ui.android`; `caps: []`) pairing `ui.Scene<Msg>` and `ui.Window` with the C23 `AndroidApp.h` ABI contract for `ANativeActivity` hosts. Mirrors `pkg/ui/ios/surface.blood`. The app links its Blood code and the C23 host into one `NativeActivity` `cdylib`.

## Files

- `package.blood` — package manifest (no `ffi:` block; depends on `ui` and `ui.tokens`)
- `android.blood` — `Surface<Msg>`, `Insets`, `route`, `cancel`, `visible`, `frame`, and `requests`
- `AndroidApp.h` — C23 ABI contract exported by a Blood app `cdylib` (opaque generational handles, wire event kinds, request bits, and trap helpers)
- `android_tests.blood` — pure unit tests
- `host/android_renderer.h` — pluggable C23 renderer vtable (`BloodAndroidRendererOps`) and `blood_android_set_renderer_ops` registration hook (defaults to an inert headless fallback when unset)
- `host/native_activity.c` — C23 `ANativeActivity` host shell (`ALooper`, `AInputQueue`, `AChoreographer`, soft keyboard toggles, Back, instance-state snapshot round-trip, and handle-keyed synchronous `WindowHost` ABI bridge)
- `host/bootstrap_android.c` — opt-in `__attribute__((constructor))` translation unit that auto-registers `blood_android_vulkan_renderer_ops()` during `dlopen` for zero-Java `android:hasCode="false"` `NativeActivity` APKs (list it in `c_sources` so `.init_array` is retained; omit for headless or custom registration)
- `host/vulkan_android.{h,c}`, `host/vulkan_text_android.{h,c}`, `host/shaders_spv.h`, `host/shaders_text_spv.h`, and `host/shaders/{quad,text}.{vert,frag}` — C23 Vulkan 1.1 `VK_KHR_android_surface` renderer. It loads `libvulkan.so` dynamically and draws quads, triangles, images, strokes, icons, then text within each layer and draw band. Call `blood_android_vulkan_set_jvm(vm)` before renderer creation for text and icons. Icons use the Linux Unicode fallbacks in `ui_icons.h` and the density-scaled Android text atlas.
- `host/image_store.h` — the activity retains up to 1,024 straight-alpha RGBA8 uploads totaling 16 MiB. Upload and release through the active event handle. Each Vulkan frame slot copies the pixels after a change or surface replacement; release unused images to reclaim space.
- `host/text_android.{h,c}` — C23 JNI text measurement, font metrics, and ARGB rasterization backend for Android API 28+ (`android.graphics.{Paint,Typeface,Rect,Bitmap,Canvas}`); strictly decodes RFC 3629 UTF-8 to UTF-16 and requires no `-ljnigraphics` link dependency
- `host/text_atlas_android.{h,c}` — Shelf-packed R8 masks for ordinary text. The first line with intrinsic color creates a separate RGBA8 atlas. Android shapes whole lines so mixed text, flags and joined emoji retain their original placement. The color cache keys on foreground RGB; opacity, clipping and selection backgrounds remain independent. Both samplers share one draw in the original run order. At the default width the mask is 2048×2048 (4 MiB) and color is 2048×1024 (8 MiB), each with one CPU copy, one GPU image and up to two staging copies. The color atlas keeps full line width and evicts independently.

## Embedding in an Activity

Compile `java/org/bloodlang/ui/*.java` with the app (compile SDK 30+,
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
Return `surface.requests` after every event. Use `blood_android_snapshot` to
save app state for activity recreation. Losing the Surface alone keeps the
same app and images.

The View refreshes the `reduce_motion` argument at attachment and whenever
the window regains focus. When it is true, use instant transitions.

Pass `dirty = true` to `surface.requests` when restorable state changes.
The worker caches a snapshot on that request. During Activity save the View
allows the worker up to 16 ms for a newer snapshot, then uses the last
completed one. Close runs asynchronously on the worker after detach.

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

## Touch gestures

For a control such as a selection handle, return `ui.android.REQ_CAPTURE`
with the reply to `EV_DOWN` on the handle. Every move, including vertical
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

Manifest native paths cannot leave the app package. Copy `pkg/ui/android/AndroidApp.h` and `pkg/ui/android/host/` into an `android/` directory, copy `pkg/ui/ui_host_abi.h`, `pkg/ui/ui_host_abi_gen.h`, `pkg/ui/ui_clips.h`, and `pkg/ui/ui_icons.h` into the package root, and copy `pkg/ui/mac/ui_types.h` into `mac/`:

```text
myapp/
├── package.blood
├── main.blood
├── ui_host_abi.h
├── ui_host_abi_gen.h
├── ui_clips.h
├── ui_icons.h
├── mac/
│   └── ui_types.h
└── android/
    ├── AndroidApp.h
    └── host/
```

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

Keep a `ui.android.Editor` per editable value in the model. Set its keyboard
(Text, Message, Password, Link or Number), action (Done, Send, Next or Newline)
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

In the event callback, pass the field id, event and payload to
`model.entry.receive(id, ev, text)` before normal routing. Invalidate the
scene on true. On `EV_SUBMIT`, check the id and revision in the first two
little-endian u64s of the payload, then use the model's current value.
`ev.a` is 0 for Done, 1 for Next, 2 for Send or 3 for Ctrl+Enter on a
newline field. Next also sends Tab. Call `entry.set(move value, anchor, caret)`
for app changes, including clears. Positions are UTF-8 byte offsets. Replacing
the model directly can let late composing updates overwrite an app change.

On a tick call `surface.step(model, handle)`, then `surface.overlay(id)` for
the focused editor, then `surface.show(handle)`. Pass 1 as the editor budget
to `surface.requests` when overlay returns true. Export
`blood_android_editor(handle: u64, mut out: [u8]) -> u64` like the snapshot
callback, returning `model.entry.write(surface, id, mut out)`. The host
queries the size first. Return zero if there is no active field.

Save draft text, selection and focus in the app snapshot. Restore focus with
`scene.input(mut model, .Focus { id })` once the field is laid out. Avoid
saving passwords. Android handles composition, selection handles and clipboard
shortcuts in the focused field. The Activity keeps its own Back callbacks.

### Screen readers

`BloodView` listens for Android accessibility services. `EV_ACCESS` sets
`ev.a` to 1 when a service requests the tree and 0 when the last one disconnects.
On this event store the flag returned by `surface.reader_enabled(ev)`.
This skips the default WindowHost projection and invalidates on enable.
Discard the previous projection. Leave the tree empty when disabled.

After `step`, while enabled, keep the result of
`surface.project_reader(actions.view_of())` in the app state. Export
`blood_android_reader(handle: u64, mut out: [u8]) -> u64` like the editor:
return the byte count and copy the projection when the buffer fits. An empty
`Vec<ui.android.ReaderAction>` is fine. Add an entry for each extra named
action on a node, setting `long_click` for its hold action.

Route `EV_A11Y_ACTION` normally for press and focus. For `EV_ACCESS_ACTION`,
`ui.engine.a11y_event_id(ev)` identifies the target and `ev.mods` the action:

- `SCROLL_FORWARD` and `SCROLL_BACKWARD`: call `surface.scroll_page(ev)`.
- `SET_TEXT`: apply the UTF-8 payload to the matching editable model with
  `Editor.set`, then invalidate the scene.
- `LONG_CLICK` and `CUSTOM`: dispatch the UTF-8 action name for that id.

Check that the action is still allowed in the current screen before applying
it. Use a blocking overlay container for a modal sheet so only its contents
are reachable while it is open.
