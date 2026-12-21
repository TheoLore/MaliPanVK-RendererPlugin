/*
 * Adapted from mojoexec (https://github.com/MojoLauncher/mojoexec),
 * MIT License, Copyright (c) 2026 Maksim Belov.
 */

#ifndef POJAVLAUNCHER_LOG_H
#define POJAVLAUNCHER_LOG_H

#include <android/log.h>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, TAG, __VA_ARGS__)

#endif //POJAVLAUNCHER_LOG_H
