/*
 * Adapted from mojoexec (https://github.com/MojoLauncher/mojoexec),
 * MIT License, Copyright (c) 2026 Maksim Belov.
 */

#ifndef POJAVLAUNCHER_FAKE_DLFCN_H
#define POJAVLAUNCHER_FAKE_DLFCN_H

int fake_dlclose(void *handle);
void *fake_dlopen(const char *libpath, int flags);
void *fake_dlsym(void *handle, const char *name);

#endif //POJAVLAUNCHER_FAKE_DLFCN_H
