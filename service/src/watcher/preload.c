/* SPDX-License-Identifier: Apache-2.0 */
#include "internal.h"

static void log_stock(HCWatch *w)
{
    if (w->major >= 6 && w->major <= 9 && !w->gate_active)
        watch_log(w, "webOS %d: stock home left running until the next reboot (sam relaunches it as the last-input app)", w->major);
}
static gboolean preload_set(HCWatch *w, gboolean on)
{
    jvalue_ref p = jobject_create(), app = jobject_create();
    put_str(app, "id", STOCK); put_bool(app, "isEnabled", on);
    jobject_set(p, key_buf("application"), app);
    jvalue_ref r = watch_call(w, PRELOAD "setPreloadPolicy", jvalue_stringify(p), 5);
    gboolean ok = reply_ok(r);
    w->preload_off_sent = ok && !on; /* what the preload manager holds now, as far as we know */
    watch_log(w, "setPreloadPolicy %s isEnabled=%s: %s", STOCK, on ? "true" : "false", r ? jvalue_stringify(r) : "no reply");
    j_release(&r); j_release(&p); return ok;
}
static gboolean settled(gpointer context)
{
    HCWatch *w = context;
    w->preload_source = 0;
    if (w->preload_state == 2 && w->status < 0) {
        w->depth++;
        w->preload_ready = TRUE;
        log_stock(w); close_foreground(w);
        w->depth--;
    }
    if (w->ops.wake) w->ops.wake(w->ops.context);
    return G_SOURCE_REMOVE;
}
static gboolean boot_attempt(gpointer context)
{
    HCWatch *w = context;
    w->preload_source = 0;
    if (w->preload_state != 2 || w->status >= 0) return G_SOURCE_REMOVE;
    /* Inside another call's main-context pump this would hold that caller until the preload manager answers
     * (5 s unanswered at a 6.5.2 boot, ahead of the gate's launch and close): come back when it is done. */
    if (w->depth && w->gate_active) { w->preload_source = g_timeout_add(100, boot_attempt, w); return G_SOURCE_REMOVE; }
    w->depth++;
    unsigned generation = w->preload_generation;
    gboolean ok = preload_set(w, FALSE);
    if (generation == w->preload_generation && w->preload_state == 2 && w->status < 0) {
        if (ok) w->preload_source = g_timeout_add(w->c.preload_settle_ms, settled, w);
        else if (++w->preload_attempts < w->c.preload_tries)
            w->preload_source = g_timeout_add(w->c.preload_retry_ms, boot_attempt, w);
    }
    w->depth--;
    if (w->ops.wake) w->ops.wake(w->ops.context);
    return G_SOURCE_REMOVE;
}
void preload_sync(HCWatch *w, int state, char why)
{
    if (!w->c.preload || w->major < 6 || w->preload_state == state) return;
    if (!w->preload_state && state == 1 && !why) { w->preload_state = 1; return; }
    w->preload_state = state;
    w->preload_generation++;
    if (w->preload_source) { g_source_remove(w->preload_source); w->preload_source = 0; }
    if (state == 1) w->preload_ready = FALSE;
    if (state == 2 && why == 's') {
        w->preload_attempts = 0;
        w->preload_source = g_timeout_add(0, boot_attempt, w);
        return;
    }
    unsigned generation = w->preload_generation;
    gboolean ok = preload_set(w, state == 1);
    if (state != 2) return;
    if (ok) { log_stock(w); w->preload_ready = TRUE; return; }
    /* A slow preloadmanager: retry as the boot path does, or preload_ready would stay FALSE for good. */
    if (generation == w->preload_generation && w->preload_state == 2 && w->status < 0) {
        w->preload_attempts = 1;
        if (w->preload_attempts < w->c.preload_tries)
            w->preload_source = g_timeout_add(w->c.preload_retry_ms, boot_attempt, w);
    }
}
/* The preload manager forgets the policy when memchute restarts (measured on 10.3.1: isEnabled back to true within
 * seconds, and LG Home preloaded again), so a restart after the policy went out sends it again. */
void preload_reapply(HCWatch *w)
{
    if (!w->c.preload || w->major < 6 || w->preload_state != 2 || !w->preload_off_sent || w->status >= 0) return;
    char *choice = watch_choice(w); /* an undo's restart comes before the policy goes back on: nothing to send */
    gboolean stock = !choice || stock_id(choice);
    g_free(choice);
    if (stock) return;
    watch_log(w, "memchute restarted: the preload manager is told again that LG Home is not preloaded");
    preload_set(w, FALSE);
}
void preload_follow(HCWatch *w, const char *id, char why)
{
    if (w->missing || stock_id(id)) preload_sync(w, 1, why);
    else { remember_title(w, id); preload_sync(w, 2, why); }
}

static gboolean close_choice(HCWatch *w)
{
    if (w->major < 10 || !w->c.preload) return FALSE;
    char *id = watch_choice(w);
    if (!id) return FALSE;
    if (!eq(w->close_choice, id)) {
        g_free(w->close_choice); w->close_choice = g_strdup(id);
        w->close_done = w->close_launched = w->relaunch_logged = FALSE;
        w->window = 0;
    }
    g_free(id);
    return !w->missing && w->preload_ready && !w->close_done && !stock_id(w->close_choice);
}
static char *foreground_now(HCWatch *w)
{
    jvalue_ref r = watch_call(w, SAM "getForegroundAppInfo", "{}", 5);
    char *id = reply_ok(r) ? get_string(r, "appId") : NULL;
    j_release(&r); return id;
}
/* The rule both the 10+ LG Home close and the 6-9 gate's stock Home close apply for an overlay launcher:
 * the foreground names an app that is neither a stock home nor Home Chooser, so closing Home leaves a
 * full-screen card beneath the overlay and the foreground does not empty. */
gboolean card_beneath(const char *foreground)
{
    return foreground && *foreground && !stock_id(foreground) && !eq(foreground, HC_APP_ID);
}
static void maybe_close(HCWatch *w, const char *foreground, gboolean fresh)
{
    if (!close_choice(w) || previous_holding(w)) return;
    if (!w->window) {
        jvalue_ref r = watch_id_call(w, SAM "getAppInfo", w->close_choice, 5);
        if (!reply_ok(r)) { j_release(&r); return; }
        char *type = get_string(member(r, "appInfo"), "defaultWindowType");
        w->window = eq(type, "overlay") ? 2 : 1;
        g_free(type); j_release(&r);
    }
    if (w->window == 2) {
        if (!fresh) return;
        if (!card_beneath(foreground)) {
            watch_log(w, "overlay %s has no safe full-screen card beneath it; stock home left running", w->close_choice);
            return;
        }
    } else if (!eq(foreground, w->close_choice)) return;
    w->close_done = TRUE; w->close_launched = FALSE;
    jvalue_ref p = jobject_create(); put_str(p, "id", STOCK); put_bool(p, "forceMode", true);
    jvalue_ref r = watch_call(w, SAM "closeByAppId", jvalue_stringify(p), 5);
    watch_log(w, "closeByAppId %s after %s in front: %s", STOCK, w->close_choice, r ? jvalue_stringify(r) : "no reply");
    j_release(&r); j_release(&p);
}
void close_foreground(HCWatch *w)
{
    if (!close_choice(w)) return;
    char *id = foreground_now(w);
    if (id) maybe_close(w, id, w->close_launched);
    g_free(id);
}
void handle_foreground(HCWatch *w, jvalue_ref r)
{
    char *id = get_string(r, "appId");
    if (!id || !*id) { g_free(id); return; }
    input_seen(w, id);
    gate_front(w, id);
    maybe_close(w, id, w->close_launched);
    previous_check(w, id, 'F');
    if (w->close_done && eq(id, STOCK) && !w->relaunch_logged) {
        watch_log(w, "sam brought %s to the foreground after its close; not closing it again this boot", STOCK);
        w->relaunch_logged = TRUE;
    }
    g_free(id);
}
void handle_life(HCWatch *w, jvalue_ref r)
{
    char *id = get_string(r, "appId"), *event = get_string(r, "event");
    previous_life(w, id, event);
    if (w->status >= 0) goto done;
    close_choice(w);
    if (eq(id, w->close_choice) && (eq(event, "close") || eq(event, "background"))) {
        w->close_launched = FALSE; goto done;
    }
    if (!eq(event, "launch") && !eq(event, "relaunch") && !eq(event, "foreground")) goto done;
    if (eq(id, STOCK) && w->close_done && !w->relaunch_logged) {
        watch_log(w, "sam relaunched %s after its close; not closing it again this boot", STOCK);
        w->relaunch_logged = TRUE;
    }
    if (w->close_choice && eq(id, w->close_choice)) {
        w->close_launched = TRUE;
        char *fg = foreground_now(w);
        if (fg) maybe_close(w, fg, TRUE);
        g_free(fg);
    }
done:
    g_free(id); g_free(event);
}
