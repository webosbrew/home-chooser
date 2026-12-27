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
    g_clear_pointer(&w->gate_full, g_free);
    char *id = watch_choice(w);
    if (!id || stock_id(id)) { g_free(id); return 0; }
    int window = window_type(w, id), result = 0;
    char *front = NULL;
    if (!window) result = 2;
    else if (window == 1) w->gate_full = g_strdup(id);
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
static void gate_close(HCWatch *w);

void gate_forget(HCWatch *w)
{
    if (w->gate_shown_source) { g_source_remove(w->gate_shown_source); w->gate_shown_source = 0; }
    g_clear_pointer(&w->gate_launched, g_free);
    g_clear_pointer(&w->gate_full, g_free);
}
static char *front_app(HCWatch *w)
{
    jvalue_ref r = watch_call(w, SAM "getForegroundAppInfo", "{}", 5);
    char *id = reply_ok(r) ? get_string(r, "appId") : NULL;
    j_release(&r); return id;
}
static gboolean no_splash(HCWatch *w, const char *id)
{
    jvalue_ref r = watch_id_call(w, SAM "getAppInfo", id, 5);
    bool on = false;
    if (reply_ok(r)) (void)jboolean_get(member(member(r, "appInfo"), "noSplash"), &on);
    j_release(&r); return on;
}
/* The noSplash wait is over (in front, or given up): try the close again. */
static void gate_shown(HCWatch *w)
{
    w->depth++;
    gate_close(w);
    w->depth--;
}
static gboolean gate_shown_late(gpointer context)
{
    HCWatch *w = context;
    w->gate_shown_source = 0;
    if (!w->gate_pending || !w->gate_active || w->status >= 0) return G_SOURCE_REMOVE;
    watch_log(w, "home gate: %s not reported in front after %u ms; closing stock Home anyway", w->gate_launched, w->c.gate_shown_ms);
    gate_shown(w);
    if (w->ops.wake) w->ops.wake(w->ops.context);
    return G_SOURCE_REMOVE;
}
/* A real stock Home is about to be closed (hc_gate_close_stock). With a full-screen launcher chosen and
 * stock Home or nothing in front, launch the launcher first, so it covers the screen while SAM takes Home
 * down. FALSE: a noSplash launcher has no splash to cover with, so the close waits for it to be in front.
 * Any other app in front, an overlay launcher, or no answer: close as it is. */
static gboolean gate_ready(void *context, GString *log)
{
    HCWatch *w = context;
    const char *id = w->gate_full;
    if (!id || eq(w->gate_launched, id)) return TRUE;
    char *front = front_app(w);
    if (!front || (*front && !stock_id(front))) { g_free(front); return TRUE; }
    g_free(front);
    jvalue_ref r = watch_id_call(w, SAM "launch", id, 5);
    bool value = true;
    gboolean refused = jboolean_get(member(r, "returnValue"), &value) == CONV_OK && !value;
    g_string_append_printf(log, "launched %s before closing stock Home: %s; ", id, r ? jvalue_stringify(r) : "no reply");
    j_release(&r);
    g_free(w->gate_launched); w->gate_launched = g_strdup(id);
    w->gate_accepted = !refused;
    if (w->status >= 0) return FALSE;
    if (refused || !no_splash(w, id)) return TRUE;
    front = front_app(w);
    gboolean shown = eq(front, id);
    g_free(front);
    if (shown || w->status >= 0) return shown;
    w->gate_shown_source = g_timeout_add(w->c.gate_shown_ms, gate_shown_late, w);
    g_string_append_printf(log, "noSplash: stock Home close waits until it is in front; ");
    return FALSE;
}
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
    /* Already under way (a launch call pumps the main context), or waiting for the launched launcher. */
    if (w->gate_closing || w->gate_shown_source) return;
    w->gate_closing = TRUE;
    /* An overlay launcher chosen: closing Home with only the overlay up empties the foreground, SAM's
     * relaunch runs the gate and the gate opens the last input, which closes the overlay. */
    int wait = gate_overlay_wait(w);
    w->gate_waiting = wait == 1;
    if (wait == 1) { w->gate_closing = FALSE; return; }
    if (wait == 2) {
        if (!w->gate_source && w->gate_attempts < w->c.preload_tries) w->gate_source = g_timeout_add(w->c.preload_retry_ms, gate_retry, w);
        w->gate_closing = FALSE;
        return;
    }
    HCGateOps ops = gate_ops(w);
    GString *log = g_string_new(NULL);
    gboolean closed = FALSE;
    ops.closed = &closed;
    ops.before_close = gate_ready; ops.before_context = w;
    if (hc_gate_close_stock(&ops, log)) w->gate_pending = FALSE;
    watch_log(w, "home gate: %s%s", log->str, !w->gate_pending ? "stock Home close confirmed" :
        w->gate_shown_source ? "close pending" : "close unconfirmed");
    g_string_free(log, TRUE);
    /* A Home that was really running and is now closed: SAM may have nothing to put in front (6.5.2
     * boot). Look once after SAM's idle relaunch had its chance. */
    if (closed && !w->gate_settle_source) {
        w->gate_closed_us = g_get_real_time();
        w->gate_settle_end = g_get_monotonic_time() + (gint64)w->c.gate_settle_ms * 1000;
        w->gate_exited = FALSE;
        g_free(w->gate_settle_launcher);
        w->gate_settle_launcher = w->gate_accepted ? g_strdup(w->gate_launched) : NULL;
        w->gate_settle_source = g_timeout_add(w->c.gate_settle_ms, gate_settled, w);
    }
    if (!w->gate_pending) gate_forget(w);
    else if (!w->gate_shown_source && !w->gate_source && w->gate_attempts < w->c.preload_tries)
        w->gate_source = g_timeout_add(w->c.preload_retry_ms, gate_retry, w);
    w->gate_closing = FALSE;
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

static gboolean launcher_running(HCWatch *w)
{
    if (!w->gate_settle_launcher) return FALSE;
    jvalue_ref r = watch_call(w, SAM "running", "{}", 5);
    jvalue_ref list = reply_ok(r) ? member(r, "running") : NULL;
    gboolean found = FALSE;
    for (ssize_t i = 0; list && jis_array(list) && i < jarray_size(list) && !found; i++) {
        char *id = get_string(jarray_get(list, i), "id"); found = eq(id, w->gate_settle_launcher); g_free(id);
    }
    j_release(&r); return found;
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
    else if (g_get_monotonic_time() < w->gate_settle_end && launcher_running(w)) {
        /* The launcher launched before the close is still on its way up (the foreground can stay empty
         * while it loads): look once more when the check was due anyway. */
        watch_log(w, "home gate: nothing in front yet, %s is running; checking again later", w->gate_settle_launcher);
        w->gate_settle_source = g_timeout_add((unsigned)((w->gate_settle_end - g_get_monotonic_time()) / 1000 + 1), gate_settled, w);
    }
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
    if (w->gate_shown_source && eq(front, w->gate_launched) && w->status < 0) {
        g_source_remove(w->gate_shown_source); w->gate_shown_source = 0;
        gate_shown(w);
        return;
    }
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
        gate_forget(w);
        if (w->gate_source) { g_source_remove(w->gate_source); w->gate_source = 0; }
        if (w->gate_settle_source) { g_source_remove(w->gate_settle_source); w->gate_settle_source = 0; }
    } else if (!was_active || result == HC_GATE_MOUNTED) { gate_forget(w); w->gate_pending = TRUE; w->gate_attempts = 0; }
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
