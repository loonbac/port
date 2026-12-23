// Opt-in C23 bootstrap translation unit that auto-registers the Vulkan 1.1 renderer
// backend (`blood_android_vulkan_renderer_ops`) during `dlopen` for zero-Java
// `android:hasCode="false"` `NativeActivity` APKs (which do not call `JNI_OnLoad`).
//
// Link `bootstrap_android.o` directly as an object file (or via `-Wl,--whole-archive`
// when archived into a static library) so the linker retains its `.init_array` entry.
// Omit this translation unit to stay on the inert headless fallback or to register a
// custom renderer manually. Exports 0 symbols.

#include "android_renderer.h"
#include "vulkan_android.h"

#if defined(__GNUC__) || defined(__clang__)
__attribute__((constructor)) static void blood_android_bootstrap_vulkan(void) {
    blood_android_set_renderer_ops(blood_android_vulkan_renderer_ops());
}
#else
#error "bootstrap_android.c requires __attribute__((constructor)) support"
#endif
