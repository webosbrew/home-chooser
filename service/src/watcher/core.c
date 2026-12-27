/* SPDX-License-Identifier: Apache-2.0 */
#include "internal.h"
#include "proc.h"
#include "policy.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>

HCWatchConfig hc_watch_config(void)
{
    HCWatchConfig c = {
        .luna_send = "/usr/bin/luna-send", .state_dir = HC_STATE_DIR, .release_file = HC_STARFISH_RELEASE, .app_dir = HC_APP_DIR,
        .override = HC_OVERRIDE_FILE, .init_link = HC_INIT_LINK,
        .runtime = "/tmp/homechooser-runtime", .access_script = "/tmp/homechooser-runtime/homechooser-access",
        .scripts_dir = HC_SERVICE_DIR "/scripts",
        .gate_binary = HC_GATE_BINARY, .gate_dir = HC_GATE_DIR, .proc = "/proc",
        .log = HC_WATCH_LOG, .stock_js = "/usr/lib/qt5/qml/KeyFilters/systemUi.js",
        .systemctl = "/bin/systemctl /usr/bin/systemctl", .initctl = "/sbin/initctl",
        .mem_link = "/home/root/memorymanager-conf.json",
        .app_dirs = "/media/developer/apps/usr/palm/applications /usr/palm/applications",
        .install_dirs = "/media/developer/apps/usr/palm/applications /usr/palm/applications /media/cryptofs/apps/usr/palm/applications",
        .confirm_ms = 15000, .interval_s = 10, .backoff_s = 300, .recheck_s = 300,
        .preload_retry_ms = 10000, .preload_settle_ms = 45000, .preload_tries = 12, .gate_settle_ms = 20000,
        .gate_stopped_ms = 3000, .gate_shown_ms = 8000,
        .input_settle_ms = 20000,
        .notify_retry_ms = 3000, .notify_tries = 8, .mem_backoff_s = 60, .mem_retry_ms = 10000, .mem_tries = 5, .log_max = 65536,
        .preload = TRUE, .notify = TRUE, .keep_launcher = TRUE
    };
    return c;
}

char *watch_read(const char *path)
{
    char *text = NULL;
    slurp(path, 256 * 1024, &text, NULL);
    return text;
}

static void rotate_log(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) return;
    GQueue lines = G_QUEUE_INIT;
    char *line = NULL;
    size_t capacity = 0;
    ssize_t size;
    while ((size = getline(&line, &capacity, f)) >= 0) {
        g_queue_push_tail(&lines, g_strndup(line, size));
        if (g_queue_get_length(&lines) > 200) g_free(g_queue_pop_head(&lines));
    }
    free(line); fclose(f);
    GString *tail = g_string_new(NULL);
    while ((line = g_queue_pop_head(&lines))) { g_string_append(tail, line); g_free(line); }
    write_atomic(path, tail->str, tail->len);
    g_string_free(tail, TRUE);
}

void watch_log(HCWatch *w, const char *format, ...)
{
    va_list ap; va_start(ap, format);
    char *message = g_strdup_vprintf(format, ap); va_end(ap);
    GDateTime *now = g_date_time_new_now_local();
    char *stamp = g_date_time_format(now, "%Y-%m-%d %H:%M:%S");
    FILE *f = fopen(w->c.log, "a");
    long size = 0;
    if (f) { fprintf(f, "%s %s\n", stamp, message); size = ftell(f); fclose(f); }
    if (size > (long)w->c.log_max) rotate_log(w->c.log);
    g_free(stamp); g_date_time_unref(now); g_free(message);
}

static int major_version(const char *file)
{
    char *text = NULL;
    g_file_get_contents(file, &text, NULL, NULL);
    int major = hc_release_major(text);
    g_free(text); return major;
}

HCWatch *hc_watch_new(const HCWatchConfig *c, const HCWatchOps *ops)
{
    HCWatch *w = g_new0(HCWatch, 1);
    w->c = *c; w->ops = *ops; w->status = -1;
    w->major = major_version(c->release_file);
    {
        char *release = NULL, *stock = NULL;
        g_file_get_contents(c->release_file, &release, NULL, NULL);
        if (c->stock_js) g_file_get_contents(c->stock_js, &stock, NULL, NULL);
        w->key_mode = hc_key_mode(release, stock);
        g_free(release); g_free(stock);
    }
    w->choice_file = g_build_filename(c->state_dir, "home", NULL);
    w->prev_mtime = G_MININT64; /* nothing read yet */
    return w;
}

char *watch_choice(HCWatch *w)
{
    char *text = watch_read(w->choice_file);
    if (!text) return NULL;
    char *p = text, *out = text;
    for (; *p; p++) {
        if (*p == '\r') continue;
        *out++ = (*p == '\n' || *p == '\t') ? ' ' : *p;
    }
    *out = 0;
    /* Only spaces are trimmed by the original choice reader. */
    while (out > text && out[-1] == ' ') *--out = 0;
    p = text; while (*p == ' ') p++;
    if (!*p || strspn(p, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") != strlen(p)) {
        if (*p) watch_log(w, "ignoring invalid app id in %s", w->choice_file);
        g_free(text); return NULL;
    }
    memmove(text, p, strlen(p) + 1); return text;
}

static gboolean wait_done(gpointer context)
{
    g_main_loop_quit(context); return G_SOURCE_REMOVE;
}
void watch_wait(HCWatch *w, unsigned ms)
{
    if (w->status >= 0) return;
    if (w->ops.wait) { w->ops.wait(ms, w->ops.context); return; }
    GMainLoop *loop = g_main_loop_new(NULL, FALSE);
    GSource *timer = g_timeout_source_new(ms);
    g_source_set_callback(timer, wait_done, loop, NULL); g_source_attach(timer, NULL);
    w->waiting = loop;
    g_main_loop_run(loop);
    w->waiting = NULL;
    g_source_destroy(timer); g_source_unref(timer); g_main_loop_unref(loop);
}
gint64 watch_now(HCWatch *w)
{
    return w->ops.now ? w->ops.now(w->ops.context) : g_get_real_time() / G_USEC_PER_SEC;
}
jvalue_ref watch_call(HCWatch *w, const char *uri, const char *payload, int timeout)
{
    char *text = w->ops.call(uri, payload, timeout, w->ops.context);
    jvalue_ref r = parse_object(text);
    g_free(text); return r;
}
jvalue_ref watch_id_call(HCWatch *w, const char *method, const char *id, int timeout)
{
    jvalue_ref p = jobject_create(); put_str(p, "id", id);
    jvalue_ref r = watch_call(w, method, jvalue_stringify(p), timeout);
    j_release(&p); return r;
}
int watch_access(HCWatch *w, const char *action)
{
    if (w->ops.access) return w->ops.access(action, w->ops.context);
    const char *const argv[] = {"/bin/sh", w->c.access_script, action, NULL};
    GString *out = g_string_new(NULL), *err = g_string_new(NULL);
    int rc = run_argv(argv, 30, out, err, NULL);
    if (out->len || err->len) watch_log(w, "launcher access %s: %s%s", action, out->str, err->str);
    g_string_free(out, TRUE); g_string_free(err, TRUE); return rc;
}
void watch_remove_tree(const char *path)
{
    struct stat st;
    if (lstat(path, &st)) return;
    if (S_ISDIR(st.st_mode)) {
        GDir *d = g_dir_open(path, 0, NULL);
        const char *name;
        while (d && (name = g_dir_read_name(d))) {
            char *child = g_build_filename(path, name, NULL);
            watch_remove_tree(child); g_free(child);
        }
        if (d) g_dir_close(d);
        rmdir(path);
    } else unlink(path);
}

void hc_watch_stop(HCWatch *w, int status, const char *reason)
{
    if (w->status >= 0) return;
    watch_log(w, "%s", reason);
    w->status = status;
    if (w->waiting) g_main_loop_quit(w->waiting);
}
int hc_watch_status(HCWatch *w) { return w->status; }
gboolean hc_watch_idle(HCWatch *w) { return w->depth == 0; }
gboolean hc_watch_keys(HCWatch *w) { return w->key_mode != HC_KEY_NONE; }

void hc_watch_start(HCWatch *w)
{
    w->depth++;
    if (watch_access(w, "apply")) watch_log(w, "could not apply launcher access");
    if (!g_file_test(w->c.app_dir, G_FILE_TEST_IS_DIR)) check_hc(w);
    if (w->status >= 0) goto done;
    char *id = watch_choice(w);
    if (!id) memory_undo(w);
    if (!id) { repair_leftover(w); id = watch_choice(w); }
    if (w->status >= 0) { g_free(id); goto done; }
    if (!id && previous_pending(w)) {
        /* LG Home was chosen again: stay only to close the launcher it replaced (previous.c). */
        w->only_close = w->early_exit = TRUE;
        watch_log(w, "previous launcher: no launcher chosen; watching only to close the previous one, webOS %d", w->major);
        goto done;
    }
    if (!id) { w->early_exit = TRUE; hc_watch_stop(w, 0, "no usable choice file, nothing to watch"); goto done; }
    w->only_close = w->early_exit = FALSE;
    watch_log(w, "watching, home=%s, webOS %d", id, w->major);
    g_free(id);
    previous_load(w);
    check_apps(w, 's');
    if (w->status >= 0) goto done;
    id = watch_choice(w);
    if (!id) hc_watch_stop(w, 0, "choice file is gone, exiting");
    else if (!w->missing) check_override(w, id);
    g_free(id);
    if (w->status < 0) input_arm(w);
done:
    w->depth--;
}

void hc_watch_event(HCWatch *w, char tag, const char *text)
{
    if (w->status >= 0) return;
    w->depth++;
    if (tag == 's') hc_watch_stop(w, 1, "subscription ended");
    else if (tag == 'a') watch_log(w, "apps subscription ended, relying on the periodic check");
    else if (tag == 'k') watch_log(w, "keyFilters subscription ended, relying on the periodic check");
    else if (tag == 'K') key_follow(w, text);
    else if (tag == 'N') key_notice_retry(w);
    else if (tag == 'f' || tag == 'l') watch_log(w, "foreground subscription ended; the stock-home and previous-launcher closes rely on the periodic check");
    else if (w->only_close && (tag == 'S' || tag == 'A' || tag == 'T')) {
        /* Only closing the previous launcher: a stored choice brings the whole watcher back. */
        char *id = watch_choice(w);
        if (tag != 'S') check_hc(w);
        if (w->status >= 0) {}
        else if (id) { watch_log(w, "previous launcher: %s was chosen meanwhile", id); hc_watch_start(w); }
        else previous_check(w, NULL, tag);
        g_free(id);
    }
    else if (tag == 'A' || tag == 'T') {
        check_apps(w, tag);
        if (w->status < 0 && tag == 'T') key_follow(w, NULL);
        if (w->status < 0) previous_check(w, NULL, tag);
        if (w->status < 0 && tag == 'T') gate_front(w, NULL);
    }
    else if (tag == 'B') { close_foreground(w); previous_check(w, NULL, tag); gate_subscribed(w); }
    else {
        jvalue_ref r = parse_object(text);
        if (tag == 'F') handle_foreground(w, r);
        else if (tag == 'L') { gate_life(w, r); handle_life(w, r); }
        else if (tag == 'S' && (jis_object(member(r, "settings")) || (text && strstr(text, "no matched result")))) {
            char *id = watch_choice(w);
            previous_load(w);
            if (!id) hc_watch_stop(w, 0, "choice file is gone, exiting");
            else if (!eq(w->missing, id)) {
                if (w->missing) {
                    g_clear_pointer(&w->missing, g_free);
                    if (!key_refresh(w, FALSE)) { g_free(w->baked); w->baked = g_strdup(id); }
                }
                preload_follow(w, id, 0); close_foreground(w); sync_baked(w, id); gate_sync(w);
                memory_follow(w, id, TRUE);
                char *found = record_home(r);
                if (!eq(found, id)) reconcile(w, id);
                g_free(found);
            }
            g_free(id);
        }
        j_release(&r);
    }
    w->depth--;
}

void hc_watch_free(HCWatch *w)
{
    /* Match clean finish: a failed watcher leaves preload state for its restart. */
    if (w->status == 0 && !w->early_exit) preload_sync(w, 1, 'e');
    /* Any clean end leaves stock Home in place; a failed watcher keeps it for its restart. */
    if (w->status == 0) gate_apply(w, NULL);
    /* A clean end with no launcher chosen any more (LG Home again, nothing to watch) takes the keep list away; one with a choice
     * left (a signal, a shutdown) keeps it, the next boot compares and restarts nothing. */
    if (w->status == 0) {
        char *left = watch_choice(w);
        if (!left || stock_id(left)) memory_undo(w);
        g_free(left);
    }
    if (w->preload_source) g_source_remove(w->preload_source);
    if (w->gate_source) g_source_remove(w->gate_source);
    if (w->gate_settle_source) g_source_remove(w->gate_settle_source);
    gate_forget(w);
    g_free(w->gate_settle_launcher);
    if (w->input_source) g_source_remove(w->input_source);
    g_free(w->choice_file); g_free(w->missing); g_free(w->baked);
    previous_free(w); memory_free(w);
    g_free(w->gate_wait_logged);
    g_free(w->title_id); g_free(w->title); g_free(w->close_choice); g_free(w);
}
