/*
 * Adapted from mojoexec (https://github.com/MojoLauncher/mojoexec),
 * MIT License, Copyright (c) 2026 Maksim Belov.
 */
#ifndef MALIPANVK_NSBYPASS_H
#define MALIPANVK_NSBYPASS_H

struct android_namespace_t;

struct android_namespace_t *linker_ns_load(const char *lib_search_path,
                                          const char *name);
void *linker_ns_dlopen(struct android_namespace_t *ns, const char *name, int flag);
void *linker_ns_dlopen_unique(struct android_namespace_t *ns,
                              const char *tmpdir,
                              const char *name,
                              const char *patch_name,
                              int flags);

#endif /* MALIPANVK_NSBYPASS_H */
