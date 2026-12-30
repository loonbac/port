#pragma once
#define ANDROID_LOG_WARN 5
#define ANDROID_LOG_ERROR 6
int __android_log_print(int prio, const char *tag, const char *fmt, ...);
void __android_log_assert(const char *cond, const char *tag, const char *fmt, ...);
