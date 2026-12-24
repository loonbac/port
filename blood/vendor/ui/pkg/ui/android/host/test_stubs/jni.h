#pragma once
#include <stdint.h>

#if defined(TEST_ANDROID_TEXT)
struct JNIInvokeInterface_;
typedef const struct JNIInvokeInterface_ *JavaVM;
#else
typedef int32_t jint;
typedef uint8_t jboolean;
typedef void *jobject;
typedef jobject jclass;
typedef jobject jstring;
typedef struct _jmethodID *jmethodID;

#define JNI_FALSE 0
#define JNI_TRUE 1
#define JNI_OK 0
#define JNI_EDETACHED (-2)
#define JNI_VERSION_1_6 0x00010006

struct JNINativeInterface_;
struct JNIInvokeInterface_;

#ifdef __cplusplus
struct _JavaVM;
struct _JNIEnv;
typedef _JavaVM JavaVM;
typedef _JNIEnv JNIEnv;
#else
struct _JavaVM;
struct _JNIEnv;
typedef const struct JNIInvokeInterface_ *JavaVM;
typedef const struct JNINativeInterface_ *JNIEnv;

struct JNINativeInterface_ {
    jclass (*GetObjectClass)(JNIEnv *env, jobject object);
    jmethodID (*GetMethodID)(
        JNIEnv *env, jclass clazz, const char *name, const char *signature);
    jstring (*NewStringUTF)(JNIEnv *env, const char *bytes);
    jobject (*CallObjectMethod)(JNIEnv *env, jobject object, jmethodID method, ...);
    jboolean (*CallBooleanMethod)(JNIEnv *env, jobject object, jmethodID method, ...);
    jboolean (*ExceptionCheck)(JNIEnv *env);
    void (*ExceptionClear)(JNIEnv *env);
    void (*DeleteGlobalRef)(JNIEnv *env, jobject object);
    void (*DeleteLocalRef)(JNIEnv *env, jobject object);
};

struct JNIInvokeInterface_ {
    jint (*GetEnv)(JavaVM *vm, void **out_env, jint version);
    jint (*AttachCurrentThread)(JavaVM *vm, JNIEnv **out_env, void *args);
    jint (*DetachCurrentThread)(JavaVM *vm);
};

struct _JNIEnv {
    const struct JNINativeInterface_ *functions;
};

struct _JavaVM {
    const struct JNIInvokeInterface_ *functions;
};
#endif
#endif