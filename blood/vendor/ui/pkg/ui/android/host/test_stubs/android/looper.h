#pragma once
typedef struct ALooper ALooper;
typedef int (*ALooper_callbackFunc)(int fd, int events, void *data);
#define ALOOPER_POLL_CALLBACK (-2)
ALooper *ALooper_forThread(void);
