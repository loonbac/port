# `ui.android`

Pure-Blood Android surface driver (`namespace ui.android`; `caps: []`) pairing `ui.Scene<Msg>` and `ui.Window` with the C23 `AndroidApp.h` ABI contract for `ANativeActivity` hosts. Mirrors `pkg/ui/ios/surface.blood` without adding native sources to `package.blood` or touching `pkg/ui/`.

## Files

- `package.blood` — package manifest (no `ffi:` block; depends on `ui` and `ui.tokens`)
- `android.blood` — `Surface<Msg>`, `Insets`, `route`, `cancel`, `visible`, `frame`, and `requests`
- `AndroidApp.h` — C23 ABI contract exported by a Blood app `cdylib` (opaque generational handles, wire event kinds, request bits, and trap helpers)
- `android_tests.blood` — pure unit tests
- `host/android_renderer.h` — pluggable C23 renderer vtable (`BloodAndroidRendererOps`) and `blood_android_set_renderer_ops` registration hook (defaults to an inert headless fallback when unset)
- `host/native_activity.c` — C23 `ANativeActivity` host shell (`ALooper`, `AInputQueue`, `AChoreographer`, soft keyboard toggles, instance-state snapshot round-trip, and handle-keyed synchronous `WindowHost` ABI bridge)
- `host/bootstrap_android.c` — opt-in `__attribute__((constructor))` translation unit that auto-registers `blood_android_vulkan_renderer_ops()` during `dlopen` for zero-Java `android:hasCode="false"` `NativeActivity` APKs (link directly as an `.o` or under `-Wl,--whole-archive` so `.init_array` is retained; omit for headless or custom registration)
- `host/vulkan_android.{h,c}`, `host/vulkan_text_android.{h,c}`, `host/shaders_spv.h`, `host/shaders_text_spv.h`, and `host/shaders/{quad,text}.{vert,frag}` — C23 Vulkan 1.1 `VK_KHR_android_surface` quad and text renderer (`blood_android_vulkan_renderer_ops`, `blood_android_vulkan_set_jvm`); dynamically loads `libvulkan.so` on `create` (no `-lvulkan` link dependency), unpacks `QuadInst` with portable IEEE-754 binary16 decoding, uploads dirty rows of a `VK_FORMAT_R8_UNORM` text atlas before the render pass, and draws quads and text interleaved by `(layer, draw_band)`. Call `blood_android_vulkan_set_jvm(vm)` before renderer creation to enable JNI-backed text shaping and metrics (passing `NULL` keeps quad-only mode)
- `host/text_android.{h,c}` — C23 JNI text measurement, font metrics, and R8 alpha rasterization backend for Android API 28+ (`android.graphics.{Paint,Typeface,Rect,Bitmap,Canvas}`); strictly decodes RFC 3629 UTF-8 to UTF-16 and requires no `-ljnigraphics` link dependency
- `host/text_atlas_android.{h,c}` — C23 shelf-packed R8 text-run atlas, collision-free run cache, and single-line `TextRun` quad emitter with single mid-frame reset recovery

## Native host (C23)

Until `android` link entries land in `package.blood`, compile `host/native_activity.c`, `host/vulkan_android.c`, `host/vulkan_text_android.c`, `host/text_android.c`, `host/text_atlas_android.c`, and `host/bootstrap_android.c` directly with the Android NDK toolchain (linking against `-landroid -llog -lm -ldl` alongside your Blood app `cdylib`; `bootstrap_android.o` registers `blood_android_vulkan_renderer_ops()` during `dlopen` and `ANativeActivity_onCreate` forwards `activity->vm` automatically, or omit it and call `blood_android_vulkan_set_jvm(vm)` and `blood_android_set_renderer_ops(...)` manually):

```sh
CC="$ANDROID_NDK/toolchains/llvm/prebuilt/<host-tag>/bin/aarch64-linux-android28-clang"
for src in native_activity vulkan_android vulkan_text_android text_android text_atlas_android bootstrap_android; do
  "$CC" -std=c23 -Wall -Wextra -Werror -fPIC -fvisibility=hidden -c \
    -I pkg/ui -I pkg/ui/android \
    "pkg/ui/android/host/${src}.c" -o "${src}.o"
done
```

Replace `aarch64-linux-android28-clang` with `x86_64-linux-android28-clang` for 64-bit x86 emulators, and `<host-tag>` with your NDK prebuilt host directory (for example `linux-x86_64` or `darwin-x86_64`).

## Check & test

```sh
clang -std=c23 -Wall -Wextra -Werror -x c-header -fsyntax-only pkg/ui/android/AndroidApp.h
"$CC" -std=c23 -Wall -Wextra -Werror -x c-header -fsyntax-only -I pkg/ui pkg/ui/android/host/android_renderer.h
blood check pkg/ui/android/
blood test pkg/ui/android/
```
