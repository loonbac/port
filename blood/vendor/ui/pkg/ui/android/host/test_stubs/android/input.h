#pragma once
#include <stddef.h>
#include <stdint.h>
#include <android/looper.h>
typedef struct AInputQueue AInputQueue;
typedef struct AInputEvent AInputEvent;
#define AINPUT_EVENT_TYPE_KEY 1
#define AINPUT_EVENT_TYPE_MOTION 2
#define AKEY_EVENT_ACTION_DOWN 0
#define AKEY_EVENT_ACTION_UP 1
#define AKEY_EVENT_FLAG_CANCELED 0x20
#define AMOTION_EVENT_FLAG_CANCELED 0x20
#define AMOTION_EVENT_ACTION_MASK 0xff
#define AMOTION_EVENT_ACTION_POINTER_INDEX_MASK 0xff00
#define AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT 8
#define AMOTION_EVENT_ACTION_DOWN 0
#define AMOTION_EVENT_ACTION_UP 1
#define AMOTION_EVENT_ACTION_MOVE 2
#define AMOTION_EVENT_ACTION_CANCEL 3
#define AMOTION_EVENT_ACTION_POINTER_DOWN 5
#define AMOTION_EVENT_ACTION_POINTER_UP 6
#define AMOTION_EVENT_ACTION_HOVER_MOVE 7
#define AMOTION_EVENT_ACTION_SCROLL 8
#define AMOTION_EVENT_ACTION_HOVER_EXIT 10
#define AMOTION_EVENT_AXIS_HSCROLL 10
#define AMOTION_EVENT_AXIS_VSCROLL 9
#define AMETA_SHIFT_ON 0x1
#define AMETA_CAPS_LOCK_ON 0x100000
#define AMETA_ALT_ON 0x2
#define AMETA_CTRL_ON 0x1000
#define AMETA_META_ON 0x10000
int32_t AInputEvent_getType(const AInputEvent *event);
int32_t AInputQueue_getEvent(AInputQueue *queue, AInputEvent **out_event);
int32_t AInputQueue_preDispatchEvent(AInputQueue *queue, AInputEvent *event);
void AInputQueue_finishEvent(AInputQueue *queue, AInputEvent *event, int handled);
void AInputQueue_attachLooper(
    AInputQueue *queue,
    ALooper *looper,
    int ident,
    ALooper_callbackFunc callback,
    void *data);
void AInputQueue_detachLooper(AInputQueue *queue);
int32_t AKeyEvent_getAction(const AInputEvent *key_event);
int32_t AKeyEvent_getFlags(const AInputEvent *key_event);
int32_t AKeyEvent_getKeyCode(const AInputEvent *key_event);
int32_t AKeyEvent_getMetaState(const AInputEvent *key_event);
int32_t AKeyEvent_getScanCode(const AInputEvent *key_event);
int32_t AKeyEvent_getRepeatCount(const AInputEvent *key_event);
int64_t AKeyEvent_getEventTime(const AInputEvent *key_event);
int32_t AMotionEvent_getAction(const AInputEvent *motion_event);
int32_t AMotionEvent_getFlags(const AInputEvent *motion_event);
size_t AMotionEvent_getPointerCount(const AInputEvent *motion_event);
int32_t AMotionEvent_getPointerId(const AInputEvent *motion_event, size_t pointer_index);
float AMotionEvent_getX(const AInputEvent *motion_event, size_t pointer_index);
float AMotionEvent_getY(const AInputEvent *motion_event, size_t pointer_index);
float AMotionEvent_getAxisValue(const AInputEvent *motion_event, int32_t axis, size_t pointer_index);
int64_t AMotionEvent_getEventTime(const AInputEvent *motion_event);
