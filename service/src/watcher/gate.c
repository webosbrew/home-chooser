/* SPDX-License-Identifier: Apache-2.0 */
/* Home gate mount lifecycle on webOS 6-9 (docs/home-gate.md). */
#include "internal.h"
#include "gate-mount.h"
#include <sys/stat.h>

static HCGateOps gate_ops(HCWatch *w)
{
    HCGateOps ops = hc_gate_ops(w->ops.call, w->ops.context);
    ops.gate_binary = w->c.gate_binary; ops.dir = w->c.gate_dir; ops.proc = w->c.proc; ops.skip_close = TRUE;
    return ops;
}
static gboolean gate_retry(gpointer context);
/* 6-9 only. 0: close now (a full-screen launcher, or a full-screen app other than Home in front beneath
 * the overlay). 1: wait, no timer: an overlay launcher with nothing full-screen in front; gate_front tries
 * again on the next foreground. 2: getAppInfo or the foreground did not answer; the retry cadence. */
static int gate_overlay_wait(HCWatch *w)
{
    char *id = watch_choice(w);
    if (!id || stock_id(id)) { g_free(id); return 0; }
    int window = window_type(w, id), result = 0;
    char *front = NULL;
    if (!window) result = 2;
    else if (window == 2) {
        jvalue_ref r = watch_call(w, SAM "getForegroundAppInfo", "{}", 5);
        if (!reply_ok(r)) result = 2;
        else {
            front = get_string(r, "appId");
            result = card_beneath(front) && !eq(front, id) ? 0 : 1;
        }
        j_release(&r);
    }
    if (result == 1 && !eq(w->gate_wait_logged, id)) {
        watch_log(w, "home gate: stock Home close waits: overlay launcher %s in front (%s beneath)", id, front && *front ? front : "nothing");
        g_free(w->gate_wait_logged); w->gate_wait_logged = g_strdup(id);
    }
    g_free(front); g_free(id); return result;
}
static gboolean gate_settled(gpointer context);
/* One attempt to close a stock Home that is the real binary (docs/home-gate.md). Retried on the
 * preload cadence, bounded, and at each gate sync, until `running` or closeByAppId confirms. */
static void gate_close(HCWatch *w)
{
    /* Home was just changed in Home Chooser: closing a stock Home in front would empty the screen under
     * the panel. Kept pending; gate_resume tries once Home Chooser is off screen. */
    if (previous_holding(w)) {
        if (!w->gate_held_logged) watch_log(w, "home gate: stock Home close waits until Home Chooser is off screen");
        w->gate_held_logged = TRUE;
        return;
    }
    w->gate_held_logged = FALSE;
    /* An overlay launcher chosen: closing Home with only the overlay up empties the foreground, SAM's
     * relaunch runs the gate and the gate opens the last input, which closes the overlay. */
    int wait = gate_overlay_wait(w);
    w->gate_waiting = wait == 1;
    if (wait == 1) return;
    if (wait == 2) {
        if (!w->gate_source && w->gate_attempts < w->c.preload_tries) w->gate_source = g_timeout_add(w->c.preload_retry_ms, gate_retry, w);
        return;
    }
    HCGateOps ops = gate_ops(w);
    GString *log = g_string_new(NULL);
    gboolean closed = FALSE;
    ops.closed = &closed;
    if (hc_gate_close_stock(&ops, log)) w->gate_pending = FALSE;
    watch_log(w, "home gate: %s%s", log->str, w->gate_pending ? "close unconfirmed" : "stock Home close confirmed");
    g_string_free(log, TRUE);
    /* A Home that was really running and is now closed: SAM may have nothing to put in front (6.5.2
     * boot). Look once after SAM's idle relaunch had its chance. */
    if (closed && !w->gate_settle_source) {
        w->gate_closed_us = g_get_real_time();
        w->gate_settle_end = g_get_monotonic_time() + (gint64)w->c.gate_settle_ms * 1000;
        w->gate_exited = FALSE;
        w->gate_settle_source = g_timeout_add(w->c.gate_settle_ms, gate_settled, w);
    }
    if (w->gate_pending && !w->gate_source && w->gate_attempts < w->c.preload_tries)
        w->gate_source = g_timeout_add(w->c.preload_retry_ms, gate_retry, w);
}
static gboolean gate_retry(gpointer context)
{
    HCWatch *w = context;
    w->gate_source = 0; w->gate_attempts++;
    if (!w->gate_pending || !w->gate_active) return G_SOURCE_REMOVE;
    w->depth++;
    gate_close(w);
    w->depth--;
    if (w->ops.wake) w->ops.wake(w->ops.context);
    return G_SOURCE_REMOVE;
}

/* Once per close. Still no foreground app: launch stock Home's id, so the gate runs and decides
 * (overlay: last input, full-screen: the launcher). Never when something is in front, or when the
 * gate is no longer mounted. */
static gboolean gate_settled(gpointer context)
{
    HCWatch *w = context;
    w->gate_settle_source = 0;
    if (w->status >= 0 || !w->gate_active || w->gate_released) return G_SOURCE_REMOVE;
    /* A deferred close (an overlay launcher alone in front) is not a close that left nothing to show. */
    if (w->gate_waiting) return G_SOURCE_REMOVE;
    /* The gate already ran since the close (SAM's idle relaunch): getForegroundAppInfo can stay empty
     * for 10+ s after a web launcher opens, so the empty answer is not evidence that nothing opened. */
    char *decided = hc_gate_decided(w->c.gate_dir);
    struct stat st;
    gboolean ran = !stat(decided, &st) && (gint64)st.st_mtim.tv_sec * G_USEC_PER_SEC + st.st_mtim.tv_nsec / 1000 >= w->gate_closed_us;
    g_free(decided);
    if (ran) { watch_log(w, "home gate: the gate already ran since the stock Home close; nothing launched"); return G_SOURCE_REMOVE; }
    w->depth++;
    jvalue_ref r = watch_call(w, SAM "getForegroundAppInfo", "{}", 5);
    char *front = reply_ok(r) ? get_string(r, "appId") : NULL;
    if (!r || !reply_ok(r)) watch_log(w, "home gate: foreground unknown after the stock Home close; nothing launched");
    else if (front && *front) watch_log(w, "home gate: %s in front after the stock Home close; nothing launched", front);
    else {
        jvalue_ref l = watch_id_call(w, SAM "launch", STOCK, 5);
        watch_log(w, "home gate: nothing in front after the stock Home close; launched %s so the gate runs: %s", STOCK, l ? jvalue_stringify(l) : "no reply");
        j_release(&l);
    }
    g_free(front); j_release(&r);
    w->depth--;
    if (w->ops.wake) w->ops.wake(w->ops.context);
    return G_SOURCE_REMOVE;
}

/* The closed stock Home has exited, so there is no reason to wait out gate_settle_ms. SAM's idle
 * relaunch through the gate, where it happens, follows within about a second: give it gate_stopped_ms,
 * never past the time the check was already due. Only the first report after a close counts. */
static void gate_exited(HCWatch *w)
{
    if (!w->gate_settle_source || w->gate_exited) return;
    w->gate_exited = TRUE;
    gint64 left = (w->gate_settle_end - g_get_monotonic_time()) / 1000;
    g_source_remove(w->gate_settle_source);
    w->gate_settle_source = g_timeout_add((unsigned)CLAMP(left, 0, (gint64)w->c.gate_stopped_ms), gate_settled, w);
}

void gate_life(HCWatch *w, jvalue_ref r)
{
    char *id = get_string(r, "appId"), *event = get_string(r, "event");
    if (eq(id, STOCK) && eq(event, "stop")) gate_exited(w);
    g_free(id); g_free(event);
}

/* The life events are subscribed after the start-up close: a Home that exited in between reported to
 * nobody. Ask `running` once; no answer leaves the timer as it is. */
void gate_subscribed(HCWatch *w)
{
    if (!w->gate_settle_source || w->gate_exited) return;
    jvalue_ref r = watch_call(w, SAM "running", "{}", 5);
    jvalue_ref list = reply_ok(r) ? member(r, "running") : NULL;
    if (list && jis_array(list)) {
        gboolean found = FALSE;
        for (ssize_t i = 0; i < jarray_size(list) && !found; i++) {
            char *id = get_string(jarray_get(list, i), "id"); found = eq(id, STOCK); g_free(id);
        }
        if (!found) gate_exited(w);
    }
    j_release(&r);
}

void gate_resume(HCWatch *w)
{
    if (w->major < 6 || w->major > 9 || !w->gate_active || !w->gate_pending || w->gate_source) return;
    w->gate_attempts = 0;
    gate_close(w);
}

void gate_front(HCWatch *w, const char *front)
{
    if (!w->gate_waiting || !w->gate_pending || !w->gate_active || w->status >= 0) return;
    if (front && !card_beneath(front)) return;
    w->depth++;
    w->gate_attempts = 0;
    gate_close(w);
    w->depth--;
}

/* choice NULL unmounts. 0 ok or nothing to do, 1 failed. */
int gate_apply(HCWatch *w, const char *choice)
{
    if (w->major < 6 || w->major > 9) return 0;
    gboolean was_active = w->gate_active;
    int failed;
    HCGateResult result = HC_GATE_UNCHANGED;
    if (w->ops.gate) {
        failed = w->ops.gate(choice, w->ops.context);
        w->gate_active = choice && !failed;
    } else {
        HCGateOps ops = gate_ops(w);
        GString *log = g_string_new(NULL);
        result = hc_gate_sync(&ops, choice, log);
        /* A release is logged once, not on every later check. */
        if (result != HC_GATE_UNCHANGED && (result != HC_GATE_RELEASED || !w->gate_released))
            watch_log(w, "home gate: %s", result == HC_GATE_RELEASED && !log->len ?
                "the gate restored stock Home itself; not mounted again until the choice changes or a reboot" : log->str);
        w->gate_released = result == HC_GATE_RELEASED;
        w->gate_active = result == HC_GATE_MOUNTED ||
            (result == HC_GATE_UNCHANGED && choice && g_file_test(ops.gate_binary, G_FILE_TEST_IS_REGULAR));
        g_string_free(log, TRUE);
        failed = result == HC_GATE_FAILED;
    }
    if (!w->gate_active || result == HC_GATE_RELEASED) {
        /* Unmounted or released: nothing left to close, and a pending retry must not fire. */
        w->gate_pending = w->gate_waiting = FALSE;
        if (w->gate_source) { g_source_remove(w->gate_source); w->gate_source = 0; }
        if (w->gate_settle_source) { g_source_remove(w->gate_settle_source); w->gate_settle_source = 0; }
    } else if (!was_active || result == HC_GATE_MOUNTED) { w->gate_pending = TRUE; w->gate_attempts = 0; }
    if (w->gate_pending) gate_close(w);
    return failed;
}

/* Mounted only while the redirect is live for an installed, non-stock choice: the Home key
 * filter is baked for it, the flag is set and the watcher is running. */
void gate_sync(HCWatch *w)
{
    if (w->major < 6 || w->major > 9) return;
    char *id = w->status < 0 ? watch_choice(w) : NULL;
    char *flag = g_build_filename(w->c.state_dir, "homekey", NULL);
    gboolean want = id && !stock_id(id) && !w->missing && eq(w->baked, id) && g_file_test(flag, G_FILE_TEST_EXISTS);
    gate_apply(w, want ? id : NULL);
    g_free(id); g_free(flag);
}
