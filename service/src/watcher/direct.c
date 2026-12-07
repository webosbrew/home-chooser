/* SPDX-License-Identifier: Apache-2.0 */
/* Direct Home launch interceptor lifecycle on webOS 11+ (issue #1). */
#include "internal.h"
#include "proc.h"
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>

#define SAM_UNIT_FILE "/etc/systemd/system/sam.service"
#define SAM_DROPIN_DIR "/run/systemd/system/sam.service.d"
#define SAM_DROPIN_FILE SAM_DROPIN_DIR "/homechooser.conf"
#define SYSTRIM_LIB "/usr/lib/libsystrim.so.3"
#define SAM_HOOK_NAME "libhomechooser-sam-hook.so"

static char *find_systemctl(const char *paths)
{
    char **list = g_strsplit(paths ? paths : "", " ", -1);
    char *found = NULL;
    for (int i = 0; list[i] && !found; i++)
        if (*list[i] && g_file_test(list[i], G_FILE_TEST_IS_EXECUTABLE)) found = g_strdup(list[i]);
    g_strfreev(list);
    return found;
}

static gboolean sam_has_hook(const char *proc, const char *hook_path)
{
    GDir *dir = g_dir_open(proc ? proc : "/proc", 0, NULL);
    if (!dir) return FALSE;
    const char *name;
    gboolean mapped = FALSE;
    while ((name = g_dir_read_name(dir)) != NULL && !mapped) {
        if (name[0] < '0' || name[0] > '9') continue;
        char *comm_path = g_build_filename(proc ? proc : "/proc", name, "comm", NULL);
        char *comm = NULL;
        if (!g_file_get_contents(comm_path, &comm, NULL, NULL) || !comm) {
            g_free(comm_path);
            continue;
        }
        g_free(comm_path);
        g_strstrip(comm);
        gboolean is_sam = eq(comm, "sam");
        g_free(comm);
        if (!is_sam) continue;
        char *maps_path = g_build_filename(proc ? proc : "/proc", name, "maps", NULL);
        char *maps = NULL;
        if (g_file_get_contents(maps_path, &maps, NULL, NULL) && maps)
            mapped = strstr(maps, hook_path) != NULL;
        g_free(maps);
        g_free(maps_path);
    }
    g_dir_close(dir);
    return mapped;
}

static void run_systemctl(HCWatch *w, const char *action, const char *unit)
{
    char *systemctl = find_systemctl(w->c.systemctl);
    if (!systemctl) return;
    GString *out = g_string_new(NULL), *err = g_string_new(NULL);
    const char *const argv[] = {systemctl, action, unit, NULL};
    int rc = run_argv(argv, 15, out, err, NULL);
    if (rc) watch_log(w, "sam hook: %s %s failed (%d): %s%s", action, unit ? unit : "", rc, out->str, err->str);
    g_string_free(out, TRUE);
    g_string_free(err, TRUE);
    g_free(systemctl);
}

void direct_apply(HCWatch *w, const char *choice)
{
    if (w->major < 11) return;
    char *direct_file = g_build_filename(w->c.runtime, "direct-launch", NULL);
    if (!choice) {
        unlink(direct_file);
        g_free(direct_file);
        if (g_file_test(SAM_DROPIN_FILE, G_FILE_TEST_EXISTS)) {
            unlink(SAM_DROPIN_FILE);
            rmdir(SAM_DROPIN_DIR);
            run_systemctl(w, "daemon-reload", NULL);
            watch_log(w, "sam hook: disabled direct Home redirect");
        }
        return;
    }
    if (!mkdir_p(w->c.runtime)) {
        watch_log(w, "sam hook: cannot create runtime dir %s", w->c.runtime);
        g_free(direct_file);
        return;
    }
    char *line = g_strdup_printf("%s\n", choice);
    gboolean wrote = write_atomic(direct_file, line, strlen(line)) && chmod(direct_file, 0644) == 0;
    g_free(line);
    g_free(direct_file);
    if (!wrote) {
        watch_log(w, "sam hook: cannot write direct-launch choice");
        return;
    }
    char *hook_path = g_build_filename(w->c.runtime, SAM_HOOK_NAME, NULL);
    if (!g_file_test(hook_path, G_FILE_TEST_IS_REGULAR) || !g_file_test(SAM_UNIT_FILE, G_FILE_TEST_IS_REGULAR)) {
        g_free(hook_path);
        return;
    }
    if (sam_has_hook(w->c.proc, SAM_HOOK_NAME)) {
        g_free(hook_path);
        return;
    }
    if (!mkdir_p(SAM_DROPIN_DIR)) {
        watch_log(w, "sam hook: cannot create %s", SAM_DROPIN_DIR);
        g_free(hook_path);
        return;
    }
    char *conf = g_file_test(SYSTRIM_LIB, G_FILE_TEST_EXISTS)
        ? g_strdup_printf("[Service]\nEnvironment=LD_PRELOAD=%s:%s\n", hook_path, SYSTRIM_LIB)
        : g_strdup_printf("[Service]\nEnvironment=LD_PRELOAD=%s\n", hook_path);
    gboolean dropin_ok = write_atomic(SAM_DROPIN_FILE, conf, strlen(conf)) && chmod(SAM_DROPIN_FILE, 0644) == 0;
    g_free(conf);
    g_free(hook_path);
    if (!dropin_ok) {
        watch_log(w, "sam hook: cannot write %s", SAM_DROPIN_FILE);
        return;
    }
    run_systemctl(w, "daemon-reload", NULL);
    run_systemctl(w, "restart", "sam");
    watch_log(w, "sam hook: activated direct Home redirect for %s", choice);
}

void direct_sync(HCWatch *w)
{
    if (w->major < 11) return;
    char *id = w->status < 0 ? watch_choice(w) : NULL;
    gboolean want = id && !stock_id(id) && !w->missing;
    direct_apply(w, want ? id : NULL);
    g_free(id);
}
