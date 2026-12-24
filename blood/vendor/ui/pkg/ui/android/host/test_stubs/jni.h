#pragma once
#ifdef __cplusplus
struct _JavaVM;
typedef _JavaVM JavaVM;
#else
typedef const struct JNIInvokeInterface_ *JavaVM;
#endif
