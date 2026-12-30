#pragma once
#include <stdint.h>
typedef struct AChoreographer AChoreographer;
typedef void (*AChoreographer_frameCallback)(long frameTimeNanos, void *data);
AChoreographer *AChoreographer_getInstance(void);
void AChoreographer_postFrameCallback(
    AChoreographer *choreographer,
    AChoreographer_frameCallback callback,
    void *data);
