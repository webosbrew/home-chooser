/* SPDX-License-Identifier: Apache-2.0 */
/* Policy regression tests use real firmware pbnjson/GLib under qemu-arm.
 * W identifiers map every old shell scenario in docs/research/native-watcher-port.md
 * (removed from the tree; see git history). */
#include "watcher/internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/time.h>

static unsigned checks, failures;
#define CHECK(item, expr) do { checks++; if (!(expr)) { failures++; fprintf(stderr, "FAIL %s line %d: %s\n", item, __LINE__, #expr); } } while (0)
typedef struct {
    HCWatch *w;
    HCWatchConfig c;
    GPtrArray *paths, *calls;
    GHashTable *apps;
    jvalue_ref record;
    const char *profiles, *foreground, *window, *title;
    int major, key_calls, stock_calls, key_fail, access_fail, applies, removes;
    int sets, defaults, scans, alerts, toasts, closes, preload_on, preload_off;
    int set_fail, default_fail, alert_fail, toast_fail, preload_fail;
    int toast_timeout;
    int silent, flap, wait_action, wait_count, title_gets;
    int gate_on, gate_off, gate_fail, gate_last, gate_off_with_choice, gate_off_at_wait, stock_at_wait;
    int running_dead, close_dead, running_calls, launches; /* calls left unanswered; `running` calls seen */
    const char *home_pid; /* NULL: stock Home not running */
    const char *last_input; /* getLastInput: NULL no answer, "!refuse" returnValue false, "!none" no id */
    int launch_fail, last_input_calls; /* launch_fail 1: refused, 2: no reply */
    int launcher_launches; /* 6-9: launches of the chosen launcher, before the stock Home close */
    gboolean launcher_running, launch_fronts, no_splash; /* in `running`; a launch puts it in front; appinfo noSplash */
    GString *order; /* 6-9: "launch:<id> " and "close:<id> " as they happen */
    GString *launched; /* ids of every launch, each followed by a space */
    GString *closed; /* ids of every closeByAppId, each followed by a space */
    GHashTable *windows; /* id -> defaultWindowType, else `window` */
    gboolean any_close, hc_running; /* any_close: closes other than stock Home allowed; hc_running: in `running` */
    gboolean live, string_record, absent_record, ignore_write;
    gint64 clock;
    GArray *write_times, *waits;
    jvalue_ref keylist; /* the fake configd's keyFilters list (real key path only) */
    jvalue_ref memvol, memlayer; /* the fake configd's volatile and layer value of com.webos.memorymanager.KeepOnLaunchEx */
    int mem_sets, mem_gets, mem_get_fail, mem_fail_after_set, restarts, restart_fail, exec_fail;
    GString *execs; /* argv of every exec, joined by commas, each followed by a semicolon */
    gboolean mem_masked; /* a persistent value masks the volatile one: the write is accepted and has no effect */
    const char *mem_link; /* path of the fake /home/root/memorymanager-conf.json */
} Fixture;
static const char *base;
static unsigned serial;
static char *path(Fixture *f, const char *root, const char *name) {
    char *p = g_build_filename(root, name, NULL); g_ptr_array_add(f->paths, p); return p;
}
static void file(const char *p, const char *text) {
    char *dir = g_path_get_dirname(p); mkdir_p(dir); g_free(dir);
    CHECK("fixture file", g_file_set_contents(p, text, -1, NULL));
}
static void choice(Fixture *f, const char *id) { file(f->w->choice_file, id); }
static void record(Fixture *f, const char *json) {
    j_release(&f->record); f->record = parse_object(json);
}
static void installed(Fixture *f, const char *id, int state) {
    g_hash_table_replace(f->apps, g_strdup(id), GINT_TO_POINTER(state));
}
static jvalue_ref response(gboolean value) {
    jvalue_ref r = jobject_create(); put_bool(r, "returnValue", value); return r;
}
static char *fake_call(const char *uri, const char *payload, int timeout, void *context) {
    Fixture *f = context;
    CHECK("W06 bounded call", timeout > 0 && timeout <= 10);
    jvalue_ref p = parse_object(payload), r = NULL;
    CHECK("W06 valid JSON", jis_object(p));
    char *entry = g_strdup_printf("%s %s", uri, payload); g_ptr_array_add(f->calls, entry);
    const char *method = strrchr(uri, '/') + 1;
    if (eq(method, "getAppInfo")) {
        char *id = get_string(p, "id");
        int state = GPOINTER_TO_INT(g_hash_table_lookup(f->apps, id));
        if (eq(id, "my.home")) f->title_gets++;
        if (f->silent) state = 0;
        if (f->flap && eq(id, "my.home")) { f->flap--; state = -1; }
        if (state) {
            r = response(state == 1);
            if (state == 1) {
                jvalue_ref info = jobject_create(); put_str(info, "id", id);
                if (f->title) put_str(info, "title", f->title);
                const char *window = g_hash_table_lookup(f->windows, id);
                if (!window) window = f->window;
                if (window) put_str(info, "defaultWindowType", window);
                if (f->no_splash) put_bool(info, "noSplash", true);
                jobject_set(r, key_buf("appInfo"), info);
            }
        }
        g_free(id);
    } else if (eq(method, "getCurrentState")) r = parse_object("{\"returnValue\":true,\"currentState\":\"launcher\"}");
    else if ((eq(method, "getConfigs") || eq(method, "setConfigs")) && strstr(payload, "com.webos.memorymanager.KeepOnLaunchEx")) {
        const char *key = "com.webos.memorymanager.KeepOnLaunchEx";
        if (eq(method, "setConfigs")) {
            f->mem_sets++;
            if (f->mem_fail_after_set) f->mem_get_fail = f->mem_fail_after_set;
            bool vol = false; jboolean_get(member(p, "volatile"), &vol);
            CHECK("K never a persistent configd write", vol);
            jvalue_ref v = member(member(p, "configs"), key);
            if (!f->mem_masked) { if (f->memvol) j_release(&f->memvol); f->memvol = jis_array(v) ? jvalue_duplicate(v) : NULL; }
            r = response(TRUE);
        } else {
            f->mem_gets++;
            if (f->mem_get_fail) { r = response(FALSE); if (f->mem_get_fail < 100) f->mem_get_fail--; }
            else {
                r = response(TRUE); jvalue_ref configs = jobject_create();
                jobject_set(configs, key_buf(key), jvalue_duplicate(f->memvol ? f->memvol : f->memlayer)); jobject_set(r, key_buf("configs"), configs);
            }
        }
    }
    else if (eq(method, "getConfigs") || eq(method, "setConfigs")) {
        const char *key = "com.webos.surfacemanager.keyFilters";
        if (eq(method, "setConfigs")) { if (f->keylist) j_release(&f->keylist); f->keylist = jvalue_duplicate(member(member(p, "configs"), key)); }
        r = response(TRUE);
        if (eq(method, "getConfigs")) {
            jvalue_ref configs = jobject_create(); if (f->keylist) jobject_set(configs, key_buf(key), jvalue_duplicate(f->keylist)); jobject_set(r, key_buf("configs"), configs);
        }
    } else if (eq(method, "getSystemSettings")) {
        r = response(!f->absent_record);
        if (f->absent_record) put_str(r, "errorText", "There is no matched result from DB");
        else {
            jvalue_ref settings = jobject_create();
            jobject_set(settings, key_buf("defaultApps"), f->string_record ? jstring_create(jvalue_stringify(f->record)) : jvalue_duplicate(f->record));
            jobject_set(r, key_buf("settings"), settings);
        }
    } else if (eq(method, "setSystemSettings")) {
        f->sets++; g_array_append_val(f->write_times, f->clock);
        r = response(!f->set_fail);
        if (f->live && !f->set_fail && !f->ignore_write) {
            j_release(&f->record); f->record = jvalue_duplicate(member(member(p, "settings"), "defaultApps"));
            f->absent_record = FALSE;
        }
    } else if (eq(method, "setDefaultApp")) {
        f->defaults++; g_array_append_val(f->write_times, f->clock);
        r = response(!f->default_fail);
        if (f->default_fail == 1) put_str(r, "errorText", "Unknown METHOD setDefaultApp");
        else if (f->default_fail) put_str(r, "errorText", "Denied");
        if (f->live && !f->default_fail) {
            char *id = get_string(p, "appId"); put_str(f->record, "home", id); g_free(id);
        }
    } else if (eq(method, "getProfiles")) r = parse_object(f->profiles);
    else if (eq(method, "rescan")) { f->scans++; r = response(TRUE); }
    else if (eq(method, "createAlert")) {
        f->alerts++;
        CHECK("W18 alert identity", eq(HC_APP_ID, "org.webosbrew.homechooser"));
        char *title = get_string(p, "title"); CHECK("W18 alert title", eq(title, "Home Chooser")); g_free(title);
        CHECK("W18 alert button", jarray_size(member(p, "buttons")) == 1);
        r = f->alert_fail == -1 ? NULL : response(!f->alert_fail);
        if (f->alert_fail > 0) f->alert_fail--;
    } else if (eq(method, "createToast")) {
        f->toast_timeout = timeout;
        f->toasts++; r = f->toast_fail == -1 ? NULL : response(!f->toast_fail);
        if (f->toast_fail > 0) f->toast_fail--;
    } else if (eq(method, "setPreloadPolicy")) {
        bool on = false; jvalue_ref app = member(p, "application"); jboolean_get(member(app, "isEnabled"), &on);
        char *id = get_string(app, "id"); CHECK("W14 stock preload", eq(id, STOCK)); g_free(id);
        CHECK("W14 volatile preload", !jis_valid(member(p, "permanent")));
        if (on) f->preload_on++; else f->preload_off++;
        r = response(!f->preload_fail); if (f->preload_fail > 0) f->preload_fail--;
    } else if (eq(method, "getForegroundAppInfo")) {
        if (f->foreground) { r = response(TRUE); put_str(r, "appId", f->foreground); }
    } else if (eq(method, "running")) {
        f->running_calls++;
        if (f->running_dead) f->running_dead--;
        else {
            r = response(TRUE); jvalue_ref list = jarray_create(NULL);
            if (f->home_pid) { jvalue_ref e = jobject_create(); put_str(e, "id", STOCK); put_str(e, "processid", f->home_pid); jarray_append(list, e); }
            if (f->hc_running) { jvalue_ref e = jobject_create(); put_str(e, "id", HC_APP_ID); put_str(e, "processid", "300"); jarray_append(list, e); }
            if (f->launcher_running) { jvalue_ref e = jobject_create(); put_str(e, "id", "my.home"); put_str(e, "processid", "400"); jarray_append(list, e); }
            jobject_set(r, key_buf("running"), list);
        }
    } else if (eq(method, "launch")) {
        char *id = get_string(p, "id"), *chosen = watch_choice(f->w);
        CHECK("G20 launch only stock Home or the chosen launcher", f->major >= 10 || eq(id, STOCK) || eq(id, chosen));
        if (f->major < 10) g_string_append_printf(f->order, "launch:%s ", id);
        if (f->major < 10 && !eq(id, STOCK)) { f->launcher_launches++; if (f->launch_fronts) f->foreground = "my.home"; }
        else { g_string_append_printf(f->launched, "%s ", id); f->launches++; }
        g_free(id); g_free(chosen);
        r = f->launch_fail == 2 ? NULL : response(!f->launch_fail);
    } else if (eq(method, "getLastInput")) {
        f->last_input_calls++;
        if (eq(f->last_input, "!refuse")) r = response(FALSE);
        else if (f->last_input) { r = response(TRUE); if (!eq(f->last_input, "!none")) put_str(r, "lastSourceAppId", f->last_input); }
    } else if (eq(method, "closeByAppId")) {
        f->closes++; r = f->close_dead ? NULL : response(TRUE); if (f->close_dead) f->close_dead--;
        char *id = get_string(p, "id"); CHECK("W16 close only stock", f->any_close || eq(id, STOCK));
        char *chosen = watch_choice(f->w); CHECK("P never closes the stored choice", !eq(id, chosen)); g_free(chosen);
        CHECK("P never closes Home Chooser", !eq(id, HC_APP_ID));
        g_string_append_printf(f->closed, "%s ", id); g_string_append_printf(f->order, "close:%s ", id); g_free(id);
        bool force = false; jboolean_get(member(p, "forceMode"), &force); CHECK("W16 force close", force);
    } else CHECK("known Luna method", FALSE);
    char *out = r ? g_strdup(jvalue_stringify(r)) : NULL;
    j_release(&r); j_release(&p); return out;
}
static int fake_key(gboolean stock, void *context) {
    Fixture *f = context;
    if (stock) f->stock_calls++; else f->key_calls++;
    if (f->key_fail) { f->key_fail--; return 1; } return 0;
}
static int fake_access(const char *action, void *context) {
    Fixture *f = context;
    if (eq(action, "apply")) f->applies++; else f->removes++;
    return f->access_fail;
}
static int fake_gate(const char *choice, void *context) {
    Fixture *f = context;
    if (choice) { f->gate_on++; char *id = watch_choice(f->w); CHECK("G11 gate for the stored choice", eq(choice, id)); g_free(id); }
    else { f->gate_off++; if (g_file_test(f->w->choice_file, G_FILE_TEST_EXISTS)) f->gate_off_with_choice++; }
    f->gate_last = choice ? 1 : 0;
    return f->gate_fail;
}
static int fake_exec(const char *const *argv, void *context) {
    Fixture *f = context;
    for (int i = 0; argv[i]; i++) g_string_append_printf(f->execs, "%s%s", i ? "," : "", argv[i]);
    g_string_append(f->execs, ";");
    if (f->exec_fail) { f->exec_fail--; return 1; }
    return 0;
}
static int fake_restart(void *context) {
    Fixture *f = context; f->restarts++;
    if (f->restart_fail) { f->restart_fail--; return 1; }
    return 0;
}
static gint64 now(void *context) { return ((Fixture *)context)->clock; }
static void wait_ms(unsigned ms, void *context) {
    Fixture *f = context; f->wait_count++; f->clock += ms / 1000; g_array_append_val(f->waits, ms);
    f->gate_off_at_wait = f->gate_off; f->stock_at_wait = f->stock_calls;
    int action = f->wait_action; f->wait_action = 0;
    if (action == 1) { installed(f, HC_APP_ID, -1); watch_remove_tree(f->c.app_dir); }
    if (action == 2) { installed(f, "my.home", 1); }
    if (action == 3) { installed(f, HC_APP_ID, 1); mkdir_p(f->c.app_dir); }
    if (action == 4) choice(f, "other.home");
    if (action == 5) record(f, "{\"home\":\"other.home\"}");
    if (action == 6) hc_watch_stop(f->w, 0, "stopped by signal");
    if (action == 7) unlink(f->w->choice_file);
    if (action == 8) installed(f, "my.home", -1);
    if (action == 9) record(f, "{\"home\":\"my.home\"}");
    if (action == 10) { installed(f, HC_APP_ID, -1); watch_remove_tree(f->c.app_dir); f->wait_action = 3; }
}
static Fixture *setup(int major, const char *id) {
    Fixture *f = g_new0(Fixture, 1); f->paths = g_ptr_array_new_with_free_func(g_free);
    f->calls = g_ptr_array_new_with_free_func(g_free); f->apps = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    f->write_times = g_array_new(FALSE, FALSE, sizeof(gint64)); f->waits = g_array_new(FALSE, FALSE, sizeof(unsigned));
    f->major = major; f->clock = 1000; f->live = TRUE; f->launched = g_string_new(NULL); f->order = g_string_new(NULL); f->closed = g_string_new(NULL);
    f->windows = g_hash_table_new(g_str_hash, g_str_equal); f->execs = g_string_new(NULL);
    f->title = "Pretty Home";
    f->profiles = "{\"returnValue\":true,\"profiles\":{\"defaultApps\":{\"_source\":\"factory\",\"categories\":{\"home\":\"com.webos.app.home\",\"kids\":\"k.app\"},\"other\":{\"a\":[1,2]},\"_hidden\":true},"
        "\"idleApp\":{\"_configuration\":\"idleApp.json\",\"support\":true,\"appId\":\"com.webos.app.home\",\"keep\":\"me\"}}}";
    f->c = hc_watch_config();
    char *name = g_strdup_printf("case-%u", serial++), *root = path(f, base, name); g_free(name);
    f->c.state_dir = path(f, root, "state"); f->c.release_file = path(f, root, "starfish-release");
    f->c.app_dir = path(f, root, "hc"); f->c.override = path(f, root, "override/o.json");
    f->c.init_link = path(f, root, "init.d/homechooser"); f->c.log = path(f, root, "watch.log");
    f->c.runtime = path(f, root, "rt"); f->c.app_dirs = f->c.install_dirs = path(f, root, "apps");
    f->c.preload_retry_ms = f->c.preload_settle_ms = f->c.gate_settle_ms = 0; f->c.notify_retry_ms = 3000;
    f->c.gate_binary = path(f, root, "service/homechooser-home-gate"); f->c.gate_dir = path(f, root, "rt/home-gate");
    f->gate_last = -1; f->c.proc = path(f, root, "proc");
    f->c.keep_launcher = FALSE; /* off unless a case is about it */
    f->c.mem_link = f->mem_link = path(f, root, "home-root/memorymanager-conf.json");
    f->memlayer = jarray_create(NULL); jarray_append(f->memlayer, jstring_create("com.webos.app.home")); jarray_append(f->memlayer, jstring_create("com.webos.app.seniorhome"));
    mkdir_p(root); mkdir_p(f->c.state_dir); mkdir_p(f->c.app_dir);
    char *os = g_strdup_printf("Rockhopper release %d.0.0-1 (test)\n", major); file(f->c.release_file, os); g_free(os);
    char *init_dir = g_path_get_dirname(f->c.init_link); mkdir_p(init_dir); g_free(init_dir);
    CHECK("fixture init link", !symlink("/missing-package/homechooser", f->c.init_link));
    const char *names[] = {"homekey", "hook/generated", "hook-stale", "boot/homechooser", "keyfilters-stock.json", "keyfilter.lock", "override", NULL};
    for (int i = 0; names[i]; i++) file(path(f, f->c.state_dir, names[i]), "x");
    installed(f, HC_APP_ID, 1); installed(f, "my.home", 1); installed(f, "other.home", 1);
    installed(f, "gone.app", -1); installed(f, STOCK, 1); installed(f, FULLHOME, -1);
    record(f, "{\"home\":\"my.home\",\"kidsApp\":\"k.app\"}");
    HCWatchOps ops = {.call = fake_call, .key = fake_key, .access = fake_access, .gate = fake_gate, .restart = fake_restart, .now = now, .wait = wait_ms, .context = f};
    f->w = hc_watch_new(&f->c, &ops);
    if (id) choice(f, id);
    return f;
}
static void teardown(Fixture *f) {
    hc_watch_free(f->w); watch_remove_tree(g_ptr_array_index(f->paths, 0));
    g_ptr_array_free(f->paths, TRUE); g_ptr_array_free(f->calls, TRUE); g_hash_table_destroy(f->apps);
    j_release(&f->record); if (f->keylist) j_release(&f->keylist); if (f->memvol) j_release(&f->memvol); if (f->memlayer) j_release(&f->memlayer); g_array_free(f->write_times, TRUE); g_array_free(f->waits, TRUE);
    g_string_free(f->execs, TRUE); g_string_free(f->order, TRUE); g_string_free(f->launched, TRUE); g_string_free(f->closed, TRUE); g_hash_table_destroy(f->windows); g_free(f);
}
static void pump(void) {
    for (int i = 0; i < 50 && g_main_context_pending(NULL); i++) g_main_context_iteration(NULL, FALSE);
}
static void start(Fixture *f) { hc_watch_start(f->w); pump(); }
static void event(Fixture *f, char tag, const char *text) { hc_watch_event(f->w, tag, text); pump(); }
static void settings(Fixture *f, const char *json) {
    char *p = g_strdup_printf("{\"returnValue\":true,\"settings\":{\"defaultApps\":%s}}", json);
    event(f, 'S', p); g_free(p);
}
static gboolean home_is(Fixture *f, const char *expected) {
    char *s = get_string(f->record, "home"); gboolean same = eq(s, expected); g_free(s); return same;
}
static gboolean contains(Fixture *f, const char *text) {
    for (unsigned i = 0; i < f->calls->len; i++) if (strstr(g_ptr_array_index(f->calls, i), text)) return TRUE;
    return FALSE;
}
static void test_choices(void) {
    const char *good[] = {"my.home", "my.home\n", "my.home\r\n", "  my.home  \n", "\t my.home\r\n\n", "\n\nmy.home"};
    for (unsigned i = 0; i < G_N_ELEMENTS(good); i++) {
        Fixture *f = setup(8, good[i]); char *id = watch_choice(f->w);
        CHECK("W01 trim", eq(id, "my.home")); g_free(id); start(f);
        settings(f, "{\"home\":\"other\"}"); CHECK("W08 merged choice", home_is(f, "my.home")); teardown(f);
    }
    const char *bad[] = {NULL, "", "  \r\n", "a b", "x\"y", "x;y", "a/b", "a$b", "$(id)", "a\nb"};
    for (unsigned i = 0; i < G_N_ELEMENTS(bad); i++) {
        Fixture *f = setup(8, bad[i]); start(f);
        CHECK("W01 bad choice clean exit", hc_watch_status(f->w) == 0);
        CHECK("W01 bad choice no writes", f->sets + f->defaults == 0); teardown(f);
    }
    Fixture *f = setup(8, "my.home"); start(f); unlink(f->w->choice_file); settings(f, "{}");
    CHECK("W01 choice removed exit", hc_watch_status(f->w) == 0); CHECK("W01 no write after removal", !f->sets); teardown(f);
    const char *releases[] = {"Rockhopper release 9.1.0-5 (a)\n", "Rockhopper release 4.10.2-29 (goldilocks2-grampians)\n", "Rockhopper release 12.0.0-GoogleHomePlatform688001 (spacebuns-sable)\n", "broken\n"};
    int majors[] = {9, 4, 12, 0};
    for (unsigned i = 0; i < G_N_ELEMENTS(releases); i++) {
        f = setup(8, NULL); file(f->c.release_file, releases[i]); HCWatch *w = hc_watch_new(&f->c, &f->w->ops);
        CHECK("W01 release major", w->major == majors[i]); hc_watch_free(w); teardown(f);
    }
}
static void test_record(void) {
    for (int major = 5; major <= 12; major++) {
        Fixture *f = setup(major, "my.home"); start(f); settings(f, "{\"home\":\"my.home\"}");
        CHECK("W08 matching no write", f->sets + f->defaults == 0);
        settings(f, "{\"home\":\"other\"}");
        CHECK("W08 version method", major < 9 ? f->sets == 1 && !f->defaults : f->defaults == 1 && !f->sets);
        CHECK("W08 other members", contains(f, "setDefaultApp") || contains(f, "\"kidsApp\":\"k.app\""));
        CHECK("W12 refresh range", f->key_calls == (major >= 6 && major <= 9)); teardown(f);
    }
    const char *records[] = {"{\"kidsApp\":\"k.app\"}", "{\"home\":null,\"kidsApp\":\"k.app\"}", "{\"home\":\"\",\"kidsApp\":\"k.app\"}"};
    for (unsigned i = 0; i < G_N_ELEMENTS(records); i++) {
        Fixture *f = setup(8, "my.home"); record(f, records[i]); start(f); settings(f, records[i]);
        CHECK("W08 unset replaced", home_is(f, "my.home")); CHECK("W08 one home", f->sets == 1); teardown(f);
    }
    Fixture *f = setup(8, "my.home"); f->string_record = TRUE; record(f, "{\"home\":\"other\",\"kidsApp\":\"k.app\"}"); start(f);
    event(f, 'S', "{\n\"settings\":{\"defaultApps\":\"{\\\"home\\\":\\\"other\\\"}\"}}\n");
    CHECK("W08 string JSON", f->sets == 1 && home_is(f, "my.home")); teardown(f);
    f = setup(6, "my.home"); f->absent_record = TRUE; start(f); event(f, 'S', "{\"returnValue\":false,\"errorText\":\"There is no matched result from DB\"}");
    CHECK("W08 absent record", f->sets == 1 && home_is(f, "my.home")); teardown(f);
    f = setup(8, "my.home"); record(f, "{\"home\":\"other\",\"nested\":{\"a\":1}}"); start(f); settings(f, "{\"home\":\"other\"}");
    CHECK("W08 nonflat refused", !f->sets); event(f, 'S', "noise"); event(f, 'S', "{\"subscribed\":true}"); CHECK("W06 noise ignored", !f->sets); teardown(f);
    for (int mode = 1; mode <= 2; mode++) {
        f = setup(11, "my.home"); f->default_fail = mode; start(f); settings(f, "{\"home\":\"other\"}");
        CHECK("W08 fallback only unknown", f->defaults == 1 && f->sets == (mode == 1)); teardown(f);
    }
}
static void test_backoff(void) {
    Fixture *f = setup(8, "my.home"); record(f, "{\"home\":\"other\"}"); f->live = FALSE; start(f);
    const gint64 times[] = {1000, 1010, 1030, 1070, 1150, 1310, 1610, 1910, 2210, 2510};
    for (unsigned i = 0; i < G_N_ELEMENTS(times); i++) { settings(f, "{\"home\":\"other\"}"); CHECK("W09 doubling/cap", g_array_index(f->write_times, gint64, i) == times[i]); }
    CHECK("W09 storm attempts", f->sets == 10);
    f->clock += 1000; settings(f, "{}"); CHECK("W09 streak reset", f->w->streak == 0); teardown(f);
    f = setup(8, "my.home"); start(f); settings(f, "{}"); settings(f, "{}");
    CHECK("W09 stale no wait", f->sets == 1 && !f->wait_count); teardown(f);
    f = setup(8, "my.home"); f->live = FALSE; record(f, "{\"home\":\"other\"}"); start(f); settings(f, "{}"); f->wait_action = 5; settings(f, "{}");
    CHECK("W09 reread after wait", f->sets == 2); teardown(f);
    f = setup(8, "my.home"); f->live = FALSE; record(f, "{\"home\":\"other\"}"); start(f); settings(f, "{}"); f->wait_action = 9; settings(f, "{}");
    CHECK("W09 corrected during wait", f->sets == 1); teardown(f);
    for (int action = 4; action <= 7; action++) {
        f = setup(8, "my.home"); f->live = FALSE; record(f, "{\"home\":\"other\"}"); start(f); settings(f, "{}"); f->wait_action = action;
        settings(f, "{}");
        if (action == 4) CHECK("W09 changed choice used", contains(f, "\"home\":\"other.home\""));
        if (action == 6 || action == 7) CHECK("W09 no write after stop", f->sets == 1 && hc_watch_status(f->w) == 0);
        teardown(f);
    }
}
static void test_profiles(void) {
    for (int major = 5; major <= 12; major++) {
        Fixture *f = setup(major, "my.home"); start(f);
        CHECK("W10 version gate", g_file_test(f->c.override, G_FILE_TEST_EXISTS) == (major >= 10));
        if (major >= 10) {
            char *s = watch_read(f->c.override); jvalue_ref p = parse_object(s);
            CHECK("W10 metadata removed", !strstr(s, "_source") && !strstr(s, "_hidden"));
            CHECK("W10 categories/other preserved", strstr(s, "k.app") && jis_object(member(member(p, "defaultApps"), "other")));
            CHECK("W10 rescan once", f->scans == 1); check_override(f->w, "my.home"); CHECK("W10 good no rescan", f->scans == 1);
            file(f->c.override, "{\"defaultApps\":{\"categories\":{\"home\":\"stale.app\"}}}"); check_override(f->w, "my.home");
            CHECK("W10 wrong repaired", f->scans == 2); j_release(&p); g_free(s);
        }
        teardown(f);
    }
    Fixture *f = setup(10, "my.home"); f->profiles = "{\"defaultApps\":{\"x\":1}}"; start(f);
    CHECK("W10 missing categories refused", !g_file_test(f->c.override, G_FILE_TEST_EXISTS)); teardown(f);
}
/* The override's idleApp: "" when absent, else "<support>/<appId or ->/<keep or ->". */
static char *idle_text(Fixture *f) {
    char *home = NULL; jvalue_ref idle = NULL; override_read(f->w, &home, &idle); g_free(home);
    if (!idle) return g_strdup("");
    bool support = false; jboolean_get(member(idle, "support"), &support);
    char *app = get_string(idle, "appId"), *keep = get_string(idle, "keep");
    char *s = g_strdup_printf("%s/%s/%s%s", support ? "true" : "false", app ? app : "-", keep ? keep : "-",
        jis_valid(member(idle, "_configuration")) ? "/meta" : "");
    g_free(app); g_free(keep); j_release(&idle); return s;
}
#define IDLE_IS(item, f, expected) do { char *s_ = idle_text(f); CHECK(item, eq(s_, expected)); if (!eq(s_, expected)) fprintf(stderr, "  idleApp %s\n", s_); g_free(s_); } while (0)
/* I01-I08: webOS 10 and later, the override carries idleApp (docs/settings-app.md). */
static void test_idle_app(void) {
    for (int major = 10; major <= 12; major++) {
        Fixture *f = setup(major, "my.home"); start(f);
        IDLE_IS("I01 full-screen names the launcher, keeps other keys, drops metadata", f, "true/my.home/me");
        CHECK("I01 asked for idleApp", contains(f, "\"names\":[\"defaultApps\",\"idleApp\"]"));
        int scans = f->scans; check_override(f->w, "my.home"); CHECK("I02 good no rescan", f->scans == scans);
        file(f->c.override, "{\"defaultApps\":{\"categories\":{\"home\":\"my.home\"}},\"idleApp\":{\"support\":true,\"appId\":\"stale.app\"}}");
        check_override(f->w, "my.home"); CHECK("I02 wrong idleApp repaired", f->scans == scans + 1); IDLE_IS("I02 repaired value", f, "true/my.home/me");
        file(f->c.override, "{\"defaultApps\":{\"categories\":{\"home\":\"my.home\"}}}");
        check_override(f->w, "my.home"); CHECK("I02 missing idleApp repaired", f->scans == scans + 2); IDLE_IS("I02 added", f, "true/my.home/me");
        teardown(f);
        f = setup(major, "my.home"); f->window = "overlay"; start(f);
        IDLE_IS("I03 overlay: support false, no appId", f, "false/-/me");
        scans = f->scans; check_override(f->w, "my.home"); CHECK("I03 overlay ok", f->scans == scans);
        f->window = NULL; check_override(f->w, "my.home"); CHECK("I03 window change rewrites", f->scans == scans + 1);
        IDLE_IS("I03 now full-screen", f, "true/my.home/me"); teardown(f);
        /* I04: never an idleApp for an id getAppInfo does not know, or an empty one. */
        f = setup(major, "my.home"); start(f);
        check_override(f->w, "gone.app"); IDLE_IS("I04 unknown id: no idleApp", f, "");
        file(f->c.override, "{}"); check_override(f->w, ""); IDLE_IS("I04 empty id: no idleApp", f, "");
        f->silent = 1; file(f->c.override, "{}"); check_override(f->w, "my.home"); IDLE_IS("I04 no answer: no idleApp", f, "");
        teardown(f);
        /* I05: the launcher goes missing: the whole override goes; it comes back with the launcher. */
        f = setup(major, "my.home"); start(f); installed(f, "my.home", -1); event(f, 'A', "{}");
        CHECK("I05 missing launcher drops the override", !g_file_test(f->c.override, G_FILE_TEST_EXISTS));
        installed(f, "my.home", 1); event(f, 'A', "{}"); IDLE_IS("I05 back again", f, "true/my.home/me"); teardown(f);
        /* I06: uninstall drops it too. */
        f = setup(major, "my.home"); start(f); installed(f, HC_APP_ID, -1); watch_remove_tree(f->c.app_dir); event(f, 'A', "{}");
        CHECK("I06 uninstall drops the override", hc_watch_status(f->w) == 0 && !g_file_test(f->c.override, G_FILE_TEST_EXISTS)); teardown(f);
    }
    for (int mode = 0; mode < 4; mode++) {
        /* I07: leftover repair also reads idleApp. */
        Fixture *f = setup(10, NULL); record(f, "{\"home\":\"my.home\"}");
        const char *idle[] = {"{\"support\":true,\"appId\":\"gone.app\"}", "{\"support\":false,\"appId\":\"gone.app\"}",
            "{\"support\":true,\"appId\":\"my.home\"}", "{\"appId\":\"gone.app\"}"};
        char *text = g_strdup_printf("{\"defaultApps\":{\"categories\":{\"home\":\"my.home\"}},\"idleApp\":%s}", idle[mode]);
        file(f->c.override, text); g_free(text); start(f);
        gboolean gone = mode == 0 || mode == 3;
        CHECK("I07 idleApp leftover", g_file_test(f->c.override, G_FILE_TEST_EXISTS) == !gone);
        CHECK("I07 record untouched", !f->sets && !f->defaults && home_is(f, "my.home"));
        CHECK("I07 confirmed once", f->wait_count == (gone ? 1 : 0)); teardown(f);
    }
}
/* S: 5.x to 9.x put back the stock Home the owner last used (the `stock` file), only when installed; a record already naming
 * a stock Home stays; no file: fullhome when installed. */
static void test_stock_variant(void) {
    const char *saved[] = {"com.webos.app.home", "com.webos.app.fullhome", "bogus.id", NULL};
    for (int major = 5; major <= 9; major += 4) for (int full = 0; full <= 1; full++) for (int i = 0; i < 3; i++) {
        Fixture *f = setup(major, "my.home"); installed(f, FULLHOME, full ? 1 : -1);
        file(path(f, f->c.state_dir, "stock"), saved[i]); start(f);
        installed(f, "my.home", -1); event(f, 'A', "{\"apps\":[]}");
        const char *want = (i == 0 || (i == 1 && full)) ? saved[i] : (full ? FULLHOME : STOCK);
        CHECK("S01 remembered stock variant restored", home_is(f, want)); teardown(f);
    }
    for (int full = 0; full <= 1; full++) {
        Fixture *f = setup(5, "my.home"); installed(f, FULLHOME, full ? 1 : -1);
        file(path(f, f->c.state_dir, "stock"), FULLHOME); record(f, "{\"home\":\"com.webos.app.home\"}"); start(f);
        installed(f, "my.home", -1); event(f, 'A', "{\"apps\":[]}");
        CHECK("S02 record already stock stays", home_is(f, STOCK) && !f->sets); teardown(f);
    }
}
static void test_remove_return(void) {
    for (int major = 5; major <= 12; major++) for (int full = 0; full <= 1; full++) {
        Fixture *f = setup(major, "my.home"); installed(f, FULLHOME, full ? 1 : -1); start(f);
        installed(f, "my.home", -1); event(f, 'A', "{\"apps\":[]}");
        CHECK("W11 missing stored", eq(f->w->missing, "my.home"));
        CHECK("W11 stock by release", home_is(f, major < 10 ? (full ? FULLHOME : STOCK) : NULL));
        CHECK("W11 hook stock range", f->stock_calls == (major >= 6 && major <= 9));
        CHECK("W17 one removal alert", f->alerts == 1); CHECK("W11 choice kept", g_file_test(f->w->choice_file, G_FILE_TEST_EXISTS));
        int writes = f->sets + f->defaults; settings(f, "{}"); event(f, 'T', NULL);
        CHECK("W11 missing not reasserted", f->sets + f->defaults == writes && f->alerts == 1);
        installed(f, "my.home", 1); event(f, 'A', "{}");
        CHECK("W12 installed again", !f->w->missing && home_is(f, "my.home")); CHECK("W12 counters reset", !f->w->last_write && !f->w->streak);
        CHECK("W12 override return", major < 10 || g_file_test(f->c.override, G_FILE_TEST_EXISTS));
        installed(f, "my.home", -1); event(f, 'T', NULL); CHECK("W17 second removal", f->alerts == 2); teardown(f);
    }
    Fixture *f = setup(8, "my.home"); f->flap = 1; start(f); CHECK("W05 transient no revert", !f->sets && !f->alerts); teardown(f);
    f = setup(8, "my.home"); start(f); f->silent = 1; event(f, 'A', "{}"); CHECK("W05 silent no revert", !f->sets && !f->alerts); teardown(f);
    f = setup(8, "my.home"); installed(f, "my.home", -1); file(path(f, f->c.app_dirs, "my.home/appinfo.json"), "{\"id\":\"my.home\"}"); start(f);
    CHECK("W05 disk guards startup", !f->sets); event(f, 'T', NULL); CHECK("W05 disk not guard later", f->sets == 1); teardown(f);
    f = setup(10, "my.home"); installed(f, "my.home", -1); start(f); CHECK("W17 missing at start silent", f->sets == 1 && !f->alerts); teardown(f);
}
static void test_baked(void) {
    for (int major = 5; major <= 12; major++) {
        Fixture *f = setup(major, "my.home"); start(f); settings(f, "{\"home\":\"my.home\"}");
        CHECK("W12 unchanged choice", f->key_calls == (major >= 6 && major <= 9));
        choice(f, "other.home"); settings(f, "{\"home\":\"my.home\"}");
        CHECK("W12 changed choice", f->key_calls == 2 * (major >= 6 && major <= 9)); teardown(f);
    }
    Fixture *f = setup(8, "my.home"); f->key_fail = 1; start(f); CHECK("W12 failed not cached", !f->w->baked); event(f, 'A', "{}");
    CHECK("W12 failure retried", eq(f->w->baked, "my.home") && f->key_calls == 2);
    installed(f, "gone.app", -1); choice(f, "gone.app"); settings(f, "{}"); CHECK("W12 absent not baked", !eq(f->w->baked, "gone.app")); teardown(f);
    f = setup(8, "my.home"); start(f); installed(f, "my.home", -1); event(f, 'A', "{}"); choice(f, "other.home"); settings(f, "{}");
    CHECK("W12 changed missing choice", !f->w->missing && home_is(f, "other.home")); teardown(f);
}
/* G21: with the real key path, a stock systemUi.js whose launchHomeApp is unknown leaves the filter stock,
 * so nothing is baked and the 6-9 home gate stays unmounted (and is unmounted if it was mounted). */
static const char *known_stock;
static void real_key(Fixture *f, const char *stock_js) {
    f->c.stock_js = stock_js; f->keylist = jdom_create(key_buf("[{\"file\":\"/usr/lib/qt5/qml/KeyFilters/systemUi.js\",\"handler\":\"handleKeyEvent\"}]"), jschema_all(), NULL);
    hc_watch_free(f->w);
    HCWatchOps ops = {.call = fake_call, .access = fake_access, .gate = fake_gate, .now = now, .wait = wait_ms, .context = f};
    f->w = hc_watch_new(&f->c, &ops);
}
static void test_unknown_shape(void) {
    if (!known_stock) { fprintf(stderr, "SKIP G21: no known stock systemUi.js given\n"); return; }
    for (int major = 6; major <= 9; major++) {
        Fixture *f = setup(major, "my.home"); char *stock = path(f, f->c.state_dir, "stock.js");
        file(stock, "function other() {}\n"); unlink(path(f, f->c.state_dir, "keyfilters-stock.json"));
        real_key(f, stock); start(f);
        CHECK("G21 unknown shape: nothing baked", !f->w->baked);
        CHECK("G21 unknown shape: gate not mounted", f->gate_on == 0 && f->gate_last <= 0);
        event(f, 'A', "{}"); CHECK("G21 unknown shape stays unmounted", f->gate_on == 0 && !f->w->baked);
        char *known = NULL; g_file_get_contents(known_stock, &known, NULL, NULL); file(stock, known); g_free(known);
        event(f, 'A', "{}");
        CHECK("G21 known again: baked", eq(f->w->baked, "my.home"));
        CHECK("G21 known again: gate mounted", f->gate_last == 1 && f->gate_on >= 1);
        /* A refresh that finds the same filter already loaded changes nothing and is still active
         * (6-8 release run 2026-11-02: the gate was unmounted after such a refresh). */
        g_clear_pointer(&f->w->baked, g_free); event(f, 'A', "{}");
        CHECK("G21 unchanged filter: still baked", eq(f->w->baked, "my.home"));
        CHECK("G21 unchanged filter: gate stays mounted", f->gate_last == 1);
        file(stock, "function other() {}\n"); settings(f, "{\"home\":\"my.home\"}"); choice(f, "other.home"); settings(f, "{\"home\":\"my.home\"}");
        CHECK("G21 stock turned unknown: baked dropped", !f->w->baked);
        CHECK("G21 stock turned unknown: gate unmounted", f->gate_last == 0);
        teardown(f);
    }
}
static void test_uninstall(void) {
    for (int major = 5; major <= 12; major++) for (int mode = 0; mode < 4; mode++) {
        Fixture *f = setup(major, mode & 1 ? NULL : "my.home");
        if (mode >= 2) { installed(f, HC_APP_ID, -1); watch_remove_tree(f->c.app_dir); }
        start(f);
        if (mode < 2) { installed(f, HC_APP_ID, -1); watch_remove_tree(f->c.app_dir); event(f, 'A', "{}"); }
        if ((mode & 1) && mode < 2) { /* exited without a choice; next boot runs restore */
            hc_watch_free(f->w); HCWatchOps ops = {.call=fake_call,.key=fake_key,.access=fake_access,.now=now,.wait=wait_ms,.context=f};
            f->w = hc_watch_new(&f->c, &ops); start(f);
        }
        CHECK("W13 clean exit", hc_watch_status(f->w) == 0);
        CHECK("W13 stock record", home_is(f, major < 10 ? STOCK : NULL));
        CHECK("W13 access removed", f->removes == 1);
        CHECK("W13 files removed", !g_file_test(f->w->choice_file, G_FILE_TEST_EXISTS) && !g_file_test(f->c.init_link, G_FILE_TEST_IS_SYMLINK));
        CHECK("W13 boot/cache/flag removed", !g_file_test(path(f, f->c.state_dir, "boot"), G_FILE_TEST_EXISTS) && !g_file_test(path(f, f->c.state_dir, "homekey"), G_FILE_TEST_EXISTS));
        CHECK("W13 override marker removed", !g_file_test(path(f, f->c.state_dir, "override"), G_FILE_TEST_EXISTS));
        CHECK("W13 key filter snapshot and lock removed", !g_file_test(path(f, f->c.state_dir, "keyfilters-stock.json"), G_FILE_TEST_EXISTS) && !g_file_test(path(f, f->c.state_dir, "keyfilter.lock"), G_FILE_TEST_EXISTS));
        CHECK("W18 one uninstall toast", f->toasts == 1 && !f->alerts);
        CHECK("W13 stock refresh", f->stock_calls == (major >= 6 && major <= 9));
        teardown(f);
    }
    for (int mode = 0; mode < 4; mode++) {
        Fixture *f = setup(10, "my.home"); start(f);
        if (mode == 0) f->access_fail = 1;
        if (mode == 1) f->set_fail = 1;
        if (mode == 2) f->ignore_write = TRUE;
        if (mode == 3) { hc_watch_free(f->w); f->major = 8; file(f->c.release_file, "Rockhopper release 8.0.0-1 (t)\n"); HCWatchOps ops={.call=fake_call,.key=fake_key,.access=fake_access,.wait=wait_ms,.now=now,.context=f}; f->w=hc_watch_new(&f->c,&ops); f->key_fail=1; }
        installed(f, HC_APP_ID, -1); watch_remove_tree(f->c.app_dir); event(f, 'T', NULL);
        CHECK("W13 failure restart", hc_watch_status(f->w) == 1);
        CHECK("W13 recovery retained", g_file_test(f->w->choice_file, G_FILE_TEST_EXISTS) && g_file_test(f->c.init_link, G_FILE_TEST_IS_SYMLINK));
        CHECK("W18 failure no toast", !f->toasts); teardown(f);
    }
    Fixture *f = setup(8, "my.home"); start(f); installed(f, "my.home", -1); f->wait_action=1; event(f,'A',"{}");
    CHECK("W03 simultaneous removal toast only", !f->alerts && f->toasts==1 && f->sets==1); teardown(f);
    f=setup(8,"my.home"); start(f); installed(f,HC_APP_ID,-1); watch_remove_tree(f->c.app_dir); f->wait_action=3; event(f,'A',"{}");
    CHECK("W03 temporary package update", hc_watch_status(f->w)==-1 && !f->sets && !f->removes); teardown(f);
    f=setup(8,NULL); watch_remove_tree(f->c.app_dir); f->wait_action=3; start(f);
    CHECK("W03 no-choice package update", !f->sets && !f->removes && hc_watch_status(f->w)==0); teardown(f);
    f=setup(8,"my.home"); record(f,"{\"home\":\"com.webos.app.home\"}"); unlink(f->c.init_link); file(f->c.init_link,"user file");
    installed(f,HC_APP_ID,-1); start(f); CHECK("W13 regular init file retained",g_file_test(f->c.init_link,G_FILE_TEST_IS_REGULAR)); teardown(f);
}
static void test_leftover(void) {
    for (int major=5;major<=12;major++) {
        Fixture *f=setup(major,NULL); record(f,"{\"home\":\"gone.app\",\"kidsApp\":\"k.app\"}");
        file(f->c.override,"{\"defaultApps\":{\"categories\":{\"home\":\"gone.app\"}}}"); start(f);
        CHECK("W04 leftover clean exit",hc_watch_status(f->w)==0);
        CHECK("W04 stock/null by version",home_is(f,major<10?STOCK:NULL));
        CHECK("W04 no notice",!f->alerts&&!f->toasts); CHECK("W04 two confirmations",f->wait_count==1);
        CHECK("W04 override version",g_file_test(f->c.override,G_FILE_TEST_EXISTS)==(major<10)); teardown(f);
    }
    const char *ids[]={STOCK,FULLHOME,"my.home"};
    for(unsigned i=0;i<G_N_ELEMENTS(ids);i++) {
        Fixture *f=setup(8,NULL); put_str(f->record,"home",ids[i]); start(f); CHECK("W04 installed/stock untouched",!f->sets); teardown(f);
    }
    for(int mode=0;mode<6;mode++) {
        Fixture *f=setup(11,NULL); record(f,"{\"home\":\"gone.app\"}");
        if(mode==0) f->silent=1;
        if(mode==1) file(path(f,f->c.app_dirs,"gone.app/appinfo.json"),"{}");
        if(mode==2) f->wait_action=4;
        if(mode==3) f->wait_action=5;
        if(mode==4) { record(f,"{\"home\":\"my.home\"}"); file(f->c.override,"{\"defaultApps\":{\"categories\":{\"home\":\"gone.app\"}}}"); }
        if(mode==5) file(f->c.override,"{\"defaultApps\":{\"categories\":{\"home\":\"my.home\"}}}");
        start(f);
        CHECK("W04 guard/independent repair",mode==5 ? f->sets==1 && g_file_test(f->c.override,G_FILE_TEST_EXISTS) : !f->sets);
        if(mode==2) CHECK("W04 choice appeared takes over",hc_watch_status(f->w)==-1);
        if(mode==4) CHECK("W04 override alone removed",!g_file_test(f->c.override,G_FILE_TEST_EXISTS));
        teardown(f);
    }
}
static void test_restore_races(void) {
    for (int major = 5; major <= 12; major++) {
        for (int order = 0; order < 4; order++) {
            Fixture *f = setup(major, "my.home"); start(f);
            if (order == 0) { installed(f,"my.home",-1); f->wait_action=1; event(f,'A',"{}"); }
            if (order == 1) { installed(f,HC_APP_ID,-1); f->wait_action=8; event(f,'A',"{}"); }
            if (order == 2) { installed(f,"my.home",-1); event(f,'A',"{}"); installed(f,HC_APP_ID,-1); event(f,'T',NULL); }
            if (order == 3) { installed(f,HC_APP_ID,-1); installed(f,"my.home",-1); event(f,'A',"{}"); }
            CHECK("W03 both removal orders clean",hc_watch_status(f->w)==0 && f->removes==1 && !g_file_test(f->w->choice_file,G_FILE_TEST_EXISTS));
            CHECK("W18 simultaneous toast only",f->alerts==(order==2) && f->toasts==1);
            CHECK("W13 stock write once",f->sets==1); teardown(f);
        }
        /* The launcher removed, Home Chooser removed seconds later (inside the launcher's confirmation):
         * the platform is stock once the launcher is confirmed gone, not one Home Chooser confirmation later. */
        Fixture *f = setup(major, "my.home"); start(f);
        gint64 t0 = f->clock; int scans0 = f->scans, waits0 = f->wait_count;
        installed(f, "my.home", -1); f->wait_action = 1; event(f, 'A', "{}");
        CHECK("W03 back-to-back removal: two confirmations", f->wait_count - waits0 == 2 && f->clock - t0 == 30);
        CHECK("W03 back-to-back removal: stock after the launcher's confirmation",
              f->write_times->len == 1 && g_array_index(f->write_times, gint64, 0) - t0 == 15);
        CHECK("W03 back-to-back removal: override dropped and rescanned then", major < 10 || f->scans == scans0 + 1);
        CHECK("W03 back-to-back removal: clean restore, toast only", hc_watch_status(f->w) == 0 && f->removes == 1
              && !f->alerts && f->toasts == 1 && home_is(f, major < 10 ? STOCK : NULL));
        CHECK("W03 back-to-back removal: stock keyFilters and no home gate before Home Chooser's wait",
              major < 6 || major > 9 || (f->stock_at_wait == 1 && f->gate_off_at_wait >= 1 && f->gate_last == 0));
        teardown(f);
        /* Home Chooser only looked gone (an update): the launcher's removal is reported after the wait. */
        f = setup(major, "my.home"); start(f);
        installed(f, "my.home", -1); f->wait_action = 10; event(f, 'A', "{}");
        CHECK("W03 Home Chooser back: watcher keeps running", hc_watch_status(f->w) == -1 && !f->removes);
        CHECK("W03 Home Chooser back: launcher missing, stock, one alert",
              eq(f->w->missing, "my.home") && f->alerts == 1 && !f->toasts && home_is(f, major < 10 ? STOCK : NULL));
        teardown(f);
        const char *records[] = {"{\"kidsApp\":\"k.app\"}","{\"home\":null,\"kidsApp\":\"k.app\"}","{\"home\":\"com.webos.app.home\",\"kidsApp\":\"k.app\"}"};
        for (unsigned i=0;i<G_N_ELEMENTS(records);i++) {
            Fixture *f=setup(major,"my.home"); record(f,records[i]); installed(f,HC_APP_ID,-1); start(f);
            CHECK("W13 idempotent restore",f->sets==(major<10 ? (i<2) : (i==2)));
            CHECK("W13 other entry retained",contains(f,"setSystemSettings")==FALSE || contains(f,"\"kidsApp\":\"k.app\"")); teardown(f);
        }
    }
}
static void test_notifications(void) {
    for(int mode=0;mode<7;mode++) {
        Fixture *f=setup(8,"my.home");
        if(mode==0) f->title=NULL;
        if(mode==1) { f->title=NULL; file(path(f,f->c.app_dirs,"my.home/appinfo.json"),"{\"title\":\"Disk Home\"}"); }
        if(mode==2) f->title="Bad \"one\"";
        if(mode==3) f->alert_fail=8;
        if(mode==4) f->alert_fail=-1;
        if(mode==5) { f->c.notify=FALSE; f->w->c.notify=FALSE; }
        if(mode==6) f->alert_fail=2;
        start(f); installed(f,"my.home",-1); event(f,'A',"{}");
        CHECK("W17 notice count",f->alerts==(mode==3?8:mode==6?3:mode==5?0:1));
        CHECK("W18 fallback only refusal",f->toasts==(mode==3));
        if(mode==0||mode==2) CHECK("W17 title fallback id",contains(f,"my.home was removed"));
        if(mode==1) CHECK("W17 title fallback disk",contains(f,"Disk Home was removed"));
        if(mode==6) CHECK("W18 retry spacing",g_array_index(f->waits,unsigned,f->waits->len-1)==3000);
        teardown(f);
    }
    Fixture *f=setup(8,"my.home"); start(f); installed(f,"my.home",-1); event(f,'A',"{}");
    choice(f,"other.home"); f->title="Other Home"; settings(f,"{}"); installed(f,"other.home",-1); event(f,'A',"{}");
    CHECK("W17 title cache follows new choice",f->alerts==2 && contains(f,"Other Home was removed")); teardown(f);
    f=setup(8,"my.home"); f->title=" \tPretty\nHome\r "; start(f);
    CHECK("W17 title controls trimmed",eq(f->w->title,"PrettyHome")); int n=f->title_gets;
    settings(f,"{\"home\":\"my.home\"}"); CHECK("W17 title cached",f->title_gets==n); teardown(f);
}
static void test_preload_close(void) {
    for(int major=5;major<=12;major++) {
        Fixture *f=setup(major,"my.home"); f->foreground="my.home"; start(f);
        CHECK("W14 preload version",f->preload_off==(major>=6));
        CHECK("W16 close version",f->closes==(major>=10));
        event(f,'F',"{\"appId\":\"my.home\"}"); event(f,'L',"{\"event\":\"launch\",\"appId\":\"my.home\"}");
        CHECK("W16 close once",f->closes==(major>=10));
        event(f,'F',"{\"appId\":\"com.webos.app.home\"}"); CHECK("W16 relaunch never closed",f->closes==(major>=10));
        hc_watch_stop(f->w,0,"stopped by signal"); hc_watch_free(f->w); f->w=NULL;
        CHECK("W19 clean exit preload",f->preload_on==(major>=6));
        /* teardown needs a watch, with no preload work remaining. */
        HCWatchOps ops={.call=fake_call,.context=f}; f->w=hc_watch_new(&f->c,&ops); teardown(f);
    }
    for(int major=10;major<=12;major++) {
        Fixture *f=setup(major,"my.home"); f->window="overlay"; f->foreground=STOCK; start(f);
        CHECK("W16 overlay no fresh launch",!f->closes);
        event(f,'L',"{\"event\":\"launch\",\"appId\":\"my.home\"}"); CHECK("W16 unsafe stock card",!f->closes);
        f->foreground=HC_APP_ID; event(f,'F',"{\"appId\":\"org.webosbrew.homechooser\"}"); CHECK("W16 unsafe HC card",!f->closes);
        event(f,'L',"{\"event\":\"background\",\"appId\":\"my.home\"}"); f->foreground="org.webosbrew.hbchannel";
        event(f,'F',"{\"appId\":\"org.webosbrew.hbchannel\"}"); CHECK("W16 background clears fresh",!f->closes);
        event(f,'L',"{\"event\":\"relaunch\",\"appId\":\"my.home\"}"); CHECK("W16 overlay safe card",f->closes==1);
        event(f,'L',"{\"event\":\"launch\",\"appId\":\"com.webos.app.home\"}"); CHECK("W16 relaunch logged",f->w->relaunch_logged); teardown(f);
    }
    Fixture *f=setup(11,"my.home"); f->preload_fail=2; f->foreground="my.home"; start(f);
    CHECK("W15 boot retries",f->preload_off==3 && f->closes==1); teardown(f);
    f=setup(11,"my.home"); f->preload_fail=20; start(f); CHECK("W15 retry cap",f->preload_off==12 && !f->w->preload_ready && !f->closes); teardown(f);
    f=setup(11,"my.home"); f->window="overlay"; f->foreground="other.home"; hc_watch_start(f->w);
    event(f,'L',"{\"event\":\"launch\",\"appId\":\"my.home\"}"); CHECK("W15 early launch remembered",f->closes==1); teardown(f);
    f=setup(11,"my.home"); hc_watch_start(f->w); preload_sync(f->w,1,'A'); pump();
    CHECK("W15 cancel off retry/settle",!f->preload_off && !f->w->preload_ready); teardown(f);
    f=setup(11,"my.home"); f->w->c.preload=FALSE; start(f); CHECK("W14 toggle",!f->preload_off && !f->closes); teardown(f);
    f=setup(11,STOCK); start(f); CHECK("W14 stock on",f->preload_on==1 && !f->preload_off); choice(f,"my.home"); event(f,'A',"{}");
    CHECK("W14 change off immediate ready",f->preload_off==1 && f->w->preload_ready); teardown(f);
    /* A non-boot move to a launcher whose first setPreloadPolicy fails retries and then closes LG Home. */
    f=setup(11,STOCK); start(f); f->preload_fail=1; f->foreground="my.home"; choice(f,"my.home"); event(f,'A',"{}");
    CHECK("W15 non-boot retry sets ready and closes",f->preload_off==2 && f->w->preload_ready && f->closes==1); teardown(f);
    /* I08: webOS 10 closes once per boot and once per choice change, never in a loop. */
    f=setup(10,"my.home"); f->foreground="my.home"; start(f); CHECK("I08 10 closes after the launcher is in front",f->closes==1);
    for(int i=0;i<3;i++) { event(f,'L',"{\"event\":\"launch\",\"appId\":\"com.webos.app.home\"}"); event(f,'F',"{\"appId\":\"my.home\"}"); event(f,'T',NULL); }
    CHECK("I08 no close loop",f->closes==1 && f->w->relaunch_logged);
    choice(f,"other.home"); f->foreground="other.home"; settings(f,"{\"home\":\"my.home\"}"); CHECK("I08 choice change closes once more",f->closes==2);
    event(f,'F',"{\"appId\":\"other.home\"}"); CHECK("I08 still once",f->closes==2); teardown(f);
    f=setup(10,"my.home"); f->foreground="org.webosbrew.hbchannel"; start(f); CHECK("I08 not before the launcher is in front",!f->closes);
    f->foreground="my.home"; event(f,'F',"{\"appId\":\"my.home\"}"); CHECK("I08 then once",f->closes==1); teardown(f);
}
/* G11-G15: the 6-9 home gate follows the baked Home key redirect (docs/home-gate.md). */
static void test_gate(void) {
    for (int major = 5; major <= 12; major++) {
        Fixture *f = setup(major, "my.home"); start(f);
        gboolean ranged = major >= 6 && major <= 9;
        CHECK("G11 mounted at start on 6-9 only", ranged ? f->gate_last == 1 && f->gate_on >= 1 : !f->gate_on && !f->gate_off);
        installed(f, "my.home", -1); event(f, 'A', "{}");
        CHECK("G12 missing launcher unmounts", ranged ? f->gate_last == 0 : !f->gate_on && !f->gate_off);
        installed(f, "my.home", 1); event(f, 'A', "{}");
        CHECK("G12 launcher back mounts", ranged ? f->gate_last == 1 : !f->gate_on);
        choice(f, "other.home"); settings(f, "{\"home\":\"my.home\"}");
        CHECK("G13 choice change keeps it mounted", ranged ? f->gate_last == 1 : !f->gate_on);
        choice(f, STOCK); settings(f, "{}");
        CHECK("G13 LG Home chosen unmounts", ranged ? f->gate_last == 0 : !f->gate_off);
        teardown(f);
    }
    Fixture *f = setup(8, STOCK); start(f); CHECK("G13 LG Home at start", !f->gate_on && f->gate_last == 0); teardown(f);
    f = setup(7, "my.home"); unlink(path(f, f->c.state_dir, "homekey")); start(f);
    CHECK("G13 redirect disabled", !f->gate_on && f->gate_last == 0); teardown(f);
    f = setup(7, "my.home"); f->key_fail = 1; start(f);
    CHECK("G13 no baked filter, no gate", !f->gate_on); event(f, 'A', "{}"); CHECK("G13 filter retried, gate follows", f->gate_last == 1); teardown(f);
    for (int failing = 0; failing <= 1; failing++) {
        f = setup(8, "my.home"); start(f); f->gate_fail = failing;
        installed(f, HC_APP_ID, -1); watch_remove_tree(f->c.app_dir); event(f, 'A', "{}");
        CHECK("G14 uninstall unmounts before the state is removed", f->gate_off_with_choice >= 1);
        CHECK("G14 unmount failure keeps the restore pending", failing ? hc_watch_status(f->w) == 1 && g_file_test(f->w->choice_file, G_FILE_TEST_EXISTS) : hc_watch_status(f->w) == 0);
        teardown(f);
    }
    f = setup(8, "my.home"); start(f); int off = f->gate_off; hc_watch_stop(f->w, 0, "stopped by signal"); hc_watch_free(f->w); f->w = NULL;
    CHECK("G15 clean stop unmounts", f->gate_off == off + 1 && f->gate_last == 0);
    HCWatchOps ops = {.call = fake_call, .context = f}; f->w = hc_watch_new(&f->c, &ops); teardown(f);
    f = setup(8, "my.home"); start(f); off = f->gate_off; event(f, 's', NULL);
    CHECK("G15 settings loss fails", hc_watch_status(f->w) == 1);
    hc_watch_free(f->w); f->w = NULL;
    CHECK("G15 failed watcher keeps the gate for its restart", f->gate_off == off);
    f->w = hc_watch_new(&f->c, &ops); teardown(f);
    f = setup(9, NULL); start(f); hc_watch_free(f->w); f->w = NULL;
    CHECK("G15 no choice at start clears leftovers", f->gate_last == 0 && !f->gate_on);
    f->w = hc_watch_new(&f->c, &ops); teardown(f);
}
/* Pid 100 is the real binary, 200 the gate (its exe is the staged copy). */
static void proc_setup(Fixture *f) {
    char *copy = g_build_filename(f->c.gate_dir, HC_GATE_NAME, NULL), *real = g_build_filename(f->c.proc, "100", "exe", NULL), *gate = g_build_filename(f->c.proc, "200", "exe", NULL);
    file(copy, "gate"); file(real, "stock"); file(gate, "x"); unlink(gate);
    char *abs = realpath(copy, NULL); CHECK("G16 gate exe link", !symlink(abs, gate)); free(abs); g_free(copy); g_free(real); g_free(gate);
}
/* G16-G19: a stock Home that SAM started before the mount, or while SAM could not answer, is closed. */
static void test_gate_close(void) {
    Fixture *f = setup(7, "my.home"); proc_setup(f); f->home_pid = "100"; f->running_dead = 1; start(f);
    CHECK("G16 no reply at mount, a retry closes it", f->running_calls == 2 && f->closes == 1 && !f->w->gate_pending && !f->w->gate_source);
    event(f, 'A', "{}"); event(f, 'A', "{}");
    CHECK("G17 confirmed close stops the retries and later syncs", f->running_calls == 2 && f->closes == 1);
    teardown(f);
    f = setup(7, "my.home"); proc_setup(f); f->home_pid = "100"; f->close_dead = 1; start(f);
    CHECK("G17 a close without reply is retried", f->closes == 2 && !f->w->gate_pending); teardown(f);
    f = setup(7, "my.home"); proc_setup(f); f->home_pid = "200"; start(f);
    CHECK("G18 the gate's own process is not closed", !f->closes && f->w->gate_pending);
    CHECK("G18 retries are bounded", f->running_calls == 1 + (int)f->c.preload_tries && !f->w->gate_source);
    f->home_pid = NULL; event(f, 'A', "{}");
    CHECK("G18 a later sync confirms once the gate is gone", !f->closes && !f->w->gate_pending && f->running_calls == 2 + (int)f->c.preload_tries);
    teardown(f);
    f = setup(7, "my.home"); proc_setup(f); f->home_pid = "200"; hc_watch_start(f->w);
    CHECK("G19 retry pending", f->w->gate_pending && f->w->gate_source); int calls = f->running_calls;
    installed(f, "my.home", -1); event(f, 'A', "{}");
    CHECK("G19 unmount cancels the retry", !f->w->gate_pending && !f->w->gate_source && f->running_calls == calls);
    installed(f, "my.home", 1); event(f, 'A', "{}"); CHECK("G19 re-mount starts it afresh", f->w->gate_pending || f->running_calls > calls);
    hc_watch_stop(f->w, 0, "stopped by signal"); hc_watch_free(f->w); f->w = NULL; calls = f->running_calls; pump();
    CHECK("G19 clean stop leaves no retry", f->running_calls == calls);
    HCWatchOps ops = {.call = fake_call, .context = f}; f->w = hc_watch_new(&f->c, &ops); teardown(f);
}
/* G20: a close that really closed a running stock Home, and an empty foreground afterwards (6.5.2 boot). */
static void test_gate_relaunch(void) {
    Fixture *f = setup(7, "my.home"); proc_setup(f); f->home_pid = "100"; f->foreground = ""; start(f);
    CHECK("G20 closed Home, empty foreground: stock Home launched once", f->closes == 1 && f->launches == 1 && !f->w->gate_settle_source);
    event(f, 'A', "{}"); event(f, 'A', "{}");
    CHECK("G20 no second launch for the same close", f->launches == 1); teardown(f);
    f = setup(7, "my.home"); proc_setup(f); f->home_pid = "100"; f->foreground = "my.home"; start(f);
    CHECK("G20 something in front: no launch", f->closes == 1 && !f->launches); teardown(f);
    f = setup(7, "my.home"); proc_setup(f); f->home_pid = "100"; start(f);
    CHECK("G20 foreground unknown: no launch", f->closes == 1 && !f->launches); teardown(f);
    f = setup(7, "my.home"); proc_setup(f); f->foreground = ""; start(f);
    CHECK("G20 Home was not running: no launch", !f->closes && !f->launches); teardown(f);
    f = setup(7, "my.home"); proc_setup(f); f->home_pid = "100"; f->foreground = ""; f->w->c.gate_settle_ms = 100000; hc_watch_start(f->w);
    CHECK("G20 settle pending", f->w->gate_settle_source != 0 && !f->launches);
    installed(f, "my.home", -1); event(f, 'A', "{}");
    CHECK("G20 unmount cancels the launch", !f->w->gate_settle_source && !f->launches);
    teardown(f);
    f = setup(7, "my.home"); proc_setup(f); f->home_pid = "100"; f->foreground = ""; f->w->c.gate_settle_ms = 100000; hc_watch_start(f->w);
    hc_watch_stop(f->w, 0, "stopped by signal"); hc_watch_free(f->w); f->w = NULL; pump();
    CHECK("G20 clean stop leaves no launch", !f->launches);
    HCWatchOps ops = {.call = fake_call, .context = f}; f->w = hc_watch_new(&f->c, &ops); teardown(f);
}
/* The gate's `decided` file, mtime `offset_s` from now: a gate run after (+) or before (-) the close. */
static void gate_ran(Fixture *f, int offset_s) {
    char *p = g_build_filename(f->c.gate_dir, "decided", NULL); file(p, "1");
    time_t t = time(NULL) + offset_s; struct timeval tv[2] = {{t, 0}, {t, 0}};
    CHECK("G21 set mtime", !utimes(p, tv)); g_free(p);
}
/* G21: SAM's idle relaunch already ran the gate after the close; an empty foreground then proves nothing. */
static void test_gate_ran(void) {
    Fixture *f = setup(7, "my.home"); proc_setup(f); f->home_pid = "100"; f->foreground = ""; gate_ran(f, 3600); start(f);
    CHECK("G21 gate ran after the close: no launch", f->closes == 1 && !f->launches && !f->w->gate_settle_source); teardown(f);
    f = setup(7, "my.home"); proc_setup(f); f->home_pid = "100"; f->foreground = ""; gate_ran(f, -3600); start(f);
    CHECK("G21 gate ran before the close only: launch", f->closes == 1 && f->launches == 1); teardown(f);
    f = setup(7, "my.home"); proc_setup(f); f->home_pid = "100"; f->foreground = ""; start(f);
    CHECK("G21 gate did not run: launch", f->closes == 1 && f->launches == 1); teardown(f);
}
static void spin(unsigned ms) {
    gint64 end = g_get_monotonic_time() + (gint64)ms * 1000;
    do { while (g_main_context_iteration(NULL, FALSE)) {} g_usleep(1000); } while (g_get_monotonic_time() < end);
}
/* A closed stock Home, empty foreground, settle check pending. */
static Fixture *settle_setup(unsigned settle_ms, unsigned stopped_ms) {
    Fixture *f = setup(6, "my.home"); proc_setup(f); f->home_pid = "100"; f->foreground = "";
    f->w->c.gate_settle_ms = settle_ms; f->w->c.gate_stopped_ms = stopped_ms; hc_watch_start(f->w); return f;
}
#define STOCK_EVENT(what) "{\"returnValue\":true,\"event\":\"" what "\",\"appId\":\"com.webos.app.home\"}"
/* G22: SAM reporting the stock Home stopped ends the settle wait early; without it the timeout still fires. */
static void test_gate_exit(void) {
    Fixture *f = settle_setup(100000, 0);
    event(f, 'L', STOCK_EVENT("close")); event(f, 'L', "{\"event\":\"stop\",\"appId\":\"other.home\"}");
    CHECK("G22 other events and apps do not end the wait", f->w->gate_settle_source && !f->w->gate_exited && !f->launches);
    event(f, 'L', STOCK_EVENT("stop"));
    CHECK("G22 stock Home stopped: launched without waiting out the settle", f->launches == 1 && eq(f->launched->str, STOCK " ") && !f->w->gate_settle_source);
    event(f, 'L', STOCK_EVENT("stop"));
    CHECK("G22 once per close", f->launches == 1); teardown(f);
    f = settle_setup(100000, 40); event(f, 'L', STOCK_EVENT("stop"));
    CHECK("G22 a short wait for SAM's own relaunch after the stop", f->w->gate_settle_source && !f->launches);
    gate_ran(f, 3600); spin(150);
    CHECK("G22 the gate ran after the stop: nothing launched", !f->w->gate_settle_source && !f->launches); teardown(f);
    f = settle_setup(100000, 40); event(f, 'L', STOCK_EVENT("stop")); f->foreground = "my.home"; spin(150);
    CHECK("G22 something came to the front: nothing launched", !f->w->gate_settle_source && !f->launches); teardown(f);
    f = settle_setup(80, 100000); event(f, 'L', STOCK_EVENT("stop")); spin(300);
    CHECK("G22 a stop never pushes the check past the settle deadline", f->launches == 1); teardown(f);
    f = settle_setup(80, 0); CHECK("G23 no exit event: still waiting", f->w->gate_settle_source && !f->launches);
    spin(300); CHECK("G23 no exit event: the timeout launches", f->launches == 1 && !f->w->gate_settle_source); teardown(f);
    f = settle_setup(100000, 0); event(f, 'l', NULL);
    CHECK("G23 life subscription lost: the timer stays", f->w->gate_settle_source && !f->launches); teardown(f);
    f = settle_setup(100000, 0); event(f, 'B', NULL);
    CHECK("G24 subscribed, Home still running: keeps waiting", f->w->gate_settle_source && !f->launches);
    f->running_dead = 1; event(f, 'B', NULL);
    CHECK("G24 running unanswered: keeps waiting", f->w->gate_settle_source && !f->launches);
    f->home_pid = NULL; event(f, 'B', NULL);
    CHECK("G24 Home exited before the subscription: launched", f->launches == 1); teardown(f);
    f = settle_setup(100000, 0); installed(f, "my.home", -1); event(f, 'A', "{}"); event(f, 'L', STOCK_EVENT("stop"));
    CHECK("G22 unmounted gate: a stop launches nothing", !f->launches && !f->w->gate_settle_source); teardown(f);
    CHECK("G23 the shipped safety net is unchanged", hc_watch_config().gate_settle_ms == 20000 && hc_watch_config().gate_stopped_ms < 20000);
}
static gboolean logged(Fixture *f, const char *text) {
    char *log = watch_read(f->c.log); gboolean found = log && strstr(log, text); g_free(log); return found;
}
static gboolean input_marked(Fixture *f) {
    char *p = g_build_filename(f->c.runtime, "last-input", NULL); gboolean m = g_file_test(p, G_FILE_TEST_EXISTS); g_free(p); return m;
}
/* A launcher of `window` chosen, `front` in front (NULL: no answer), last input HDMI 2, no settle. */
static Fixture *input_setup(int major, const char *id, const char *window, const char *front) {
    Fixture *f = setup(major, id); f->window = window; f->foreground = front; f->last_input = "com.webos.app.hdmi2";
    f->w->c.input_settle_ms = 0; return f;
}
/* A new watcher in the same boot (unit restart): same fixture, same runtime dir. */
static void input_restart(Fixture *f) {
    HCWatchOps ops = f->w->ops; hc_watch_free(f->w); f->w = hc_watch_new(&f->c, &ops); f->w->c.input_settle_ms = 0; start(f); pump();
}
/* L01-L07: webOS 10+, overlay launcher: the last input once per boot (docs/settings-app.md). */
static void test_last_input(void) {
    for (int major = 10; major <= 12; major++) for (int alone = 0; alone <= 1; alone++) {
        Fixture *f = input_setup(major, "my.home", "overlay", alone ? "my.home" : ""); start(f);
        CHECK("L01 overlay, nothing full-screen in front: the last input once", f->launches == 1 && eq(f->launched->str, "com.webos.app.hdmi2 "));
        CHECK("L01 logged", logged(f, alone ? "last input: launched com.webos.app.hdmi2 over the overlay launcher alone: {\"returnValue\":true}"
            : "last input: launched com.webos.app.hdmi2 over an empty foreground: {\"returnValue\":true}"));
        CHECK("L01 marker", input_marked(f) && !f->w->input_source);
        event(f, 'F', "{\"appId\":\"com.webos.app.hdmi2\"}"); event(f, 'T', NULL); event(f, 'A', "{}");
        choice(f, "other.home"); settings(f, "{\"home\":\"my.home\"}"); f->foreground = ""; event(f, 'A', "{}");
        CHECK("L05 no repeat in the watcher, choice change included", f->launches == 1);
        input_restart(f); CHECK("L05 no repeat after a restart in the same boot", f->launches == 1 && f->last_input_calls == 1);
        teardown(f);
    }
    for (int major = 5; major <= 12; major++) for (int mode = 0; mode < 3; mode++) {
        if (major >= 10 && !mode) continue;
        Fixture *f = input_setup(major, mode == 2 ? STOCK : "my.home", mode == 1 ? NULL : "overlay", ""); start(f); pump();
        CHECK("L02 full-screen, LG Home, before 10: nothing", !f->launches && !f->last_input_calls);
        CHECK("L02 10+ takes the decision once, before 10 nothing", input_marked(f) == (major >= 10));
        teardown(f);
    }
    const char *fronts[] = {"com.webos.app.hdmi1", HC_APP_ID, STOCK, "netflix"};
    for (unsigned i = 0; i < G_N_ELEMENTS(fronts); i++) {
        Fixture *f = input_setup(11, "my.home", "overlay", fronts[i]); start(f);
        char *line = g_strdup_printf("last input: %s in front; nothing launched this boot", fronts[i]);
        CHECK("L03 full-screen app in front: nothing", !f->launches && !f->last_input_calls && input_marked(f) && logged(f, line));
        g_free(line); teardown(f);
    }
    Fixture *f = input_setup(11, "my.home", "overlay", ""); f->w->c.input_settle_ms = 100000; start(f);
    event(f, 'F', "{\"appId\":\"my.home\"}"); CHECK("L03 the overlay itself in front: still pending", f->w->input_source && !input_marked(f));
    event(f, 'F', "{\"appId\":\"netflix\"}");
    CHECK("L03 an app came up during the settle: nothing", !f->w->input_source && input_marked(f) && !f->launches && logged(f, "last input: netflix came to the front; nothing launched this boot"));
    teardown(f);
    const char *inputs[] = {NULL, "!refuse", "!none", "", STOCK, FULLHOME, "bad id"};
    const char *whys[] = {"eim did not answer", "eim refused", "no lastSourceAppId", "no lastSourceAppId", "lastSourceAppId is stock Home", "lastSourceAppId is stock Home", "invalid lastSourceAppId"};
    for (unsigned i = 0; i < G_N_ELEMENTS(inputs); i++) {
        f = input_setup(10, "my.home", "overlay", ""); f->last_input = inputs[i]; start(f);
        char *line = g_strdup_printf("last input: %s, using com.webos.app.livetv", whys[i]);
        CHECK("L04 fallback to Live TV, logged", f->launches == 1 && eq(f->launched->str, "com.webos.app.livetv ") && logged(f, line));
        g_free(line); teardown(f);
    }
    f = input_setup(11, "my.home", "overlay", ""); file(path(f, f->c.runtime, "last-input"), "com.webos.app.livetv"); start(f); pump();
    CHECK("L05 marker from this boot: nothing", !f->launches && !f->last_input_calls && !f->w->input_source); teardown(f);
    for (int mode = 1; mode <= 2; mode++) {
        f = input_setup(11, "my.home", "overlay", ""); f->launch_fail = mode; start(f);
        CHECK("L06 failed launch logged", f->launches == 1 && input_marked(f) && logged(f, mode == 1 ?
            "last input: launch of com.webos.app.hdmi2 failed: {\"returnValue\":false}; not retried this boot" :
            "last input: launch of com.webos.app.hdmi2 failed: no reply; not retried this boot"));
        event(f, 'T', NULL); event(f, 'A', "{}"); pump(); input_restart(f);
        CHECK("L06 never retried", f->launches == 1 && hc_watch_status(f->w) == -1); teardown(f);
    }
    f = input_setup(11, "my.home", "overlay", NULL); start(f); for (int i = 0; i < 4; i++) pump();
    CHECK("L06 SAM silent: bounded, nothing launched", !f->launches && input_marked(f) && f->w->input_attempts == f->c.preload_tries &&
        logged(f, "last input: getForegroundAppInfo did not answer in 12 tries; nothing launched this boot"));
    teardown(f);
    f = input_setup(11, "my.home", "overlay", ""); f->w->c.input_settle_ms = 100000; hc_watch_start(f->w);
    CHECK("L07 pending", f->w->input_source != 0);
    hc_watch_stop(f->w, 0, "stopped by signal"); hc_watch_free(f->w); f->w = NULL; pump();
    CHECK("L07 clean stop leaves no launch", !f->launches && !input_marked(f));
    HCWatchOps ops = {.call = fake_call, .context = f}; f->w = hc_watch_new(&f->c, &ops); teardown(f);
}
/* P01-P14: the previous launcher is closed later, never while Home Chooser is on screen (docs/settings-app.md). */
#define LIVETV "com.webos.app.livetv"
static unsigned count_of(GString *s, const char *id) {
    unsigned n = 0; char *word = g_strdup_printf("%s ", id);
    for (const char *p = s->str; (p = strstr(p, word)); p += strlen(word)) if (p == s->str || p[-1] == ' ') n++;
    g_free(word); return n;
}
static char *previous_file(Fixture *f) { return path(f, f->c.state_dir, "previous"); }
/* /proc/stat's btime `offset_s` from now (the file written now is from this boot when negative). */
static void booted(Fixture *f, int offset_s) {
    char *text = g_strdup_printf("cpu  1 2 3\nbtime %lld\nprocesses 1\n", (long long)(time(NULL) + offset_s));
    file(path(f, f->c.proc, "stat"), text); g_free(text);
}
/* `previous` the app's file (NULL: none), `front` in front while the panel is up, every app known. */
static Fixture *switch_setup(int major, const char *choice_id, const char *previous, const char *front) {
    Fixture *f = setup(major, choice_id); f->any_close = TRUE; f->hc_running = TRUE; booted(f, -1000);
    installed(f, "old.home", 1); installed(f, "older.home", 1); installed(f, LIVETV, 1); installed(f, "netflix", 1);
    g_hash_table_insert(f->windows, HC_APP_ID, "overlay");
    if (previous) file(previous_file(f), previous);
    f->foreground = front; return f;
}
static void life(Fixture *f, const char *id, const char *what) {
    char *p = g_strdup_printf("{\"event\":\"%s\",\"appId\":\"%s\"}", what, id); event(f, 'L', p); g_free(p);
}
static void front(Fixture *f, const char *id) {
    f->foreground = id; char *p = g_strdup_printf("{\"appId\":\"%s\"}", id); event(f, 'F', p); g_free(p);
}
static gboolean pending_file(Fixture *f) { return g_file_test(previous_file(f), G_FILE_TEST_EXISTS); }
static void test_previous(void) {
    /* P01: every release, every kind of switch: nothing while the panel is up, the old launcher once, later. */
    for (int major = 5; major <= 12; major++) for (int kind = 0; kind < 4; kind++) {
        gboolean old_overlay = kind & 1, new_overlay = kind & 2;
        Fixture *f = switch_setup(major, "my.home", "old.home\n", old_overlay ? LIVETV : "old.home");
        g_hash_table_insert(f->windows, "old.home", old_overlay ? "overlay" : "fullscreen");
        g_hash_table_insert(f->windows, "my.home", new_overlay ? "overlay" : "fullscreen");
        start(f);
        CHECK("P01 armed: held while Home Chooser is up", f->w->prev_hold && !count_of(f->closed, "old.home"));
        const char *before = f->foreground; front(f, HC_APP_ID); f->foreground = before; settings(f, "{\"home\":\"my.home\"}"); event(f, 'A', "{}"); event(f, 'T', NULL);
        CHECK("P01 nothing closed while the panel is up", !count_of(f->closed, "old.home") && f->w->prev_hold);
        life(f, HC_APP_ID, "close");
        CHECK("P01 the panel closed: the hold ends", !f->w->prev_hold && logged(f, "previous launcher: Home Chooser is off screen (its close event)"));
        if (!old_overlay) {
            CHECK("P01 the old full-screen launcher in front is not closed", !count_of(f->closed, "old.home") && pending_file(f));
            if (new_overlay) {
                life(f, "my.home", "launch"); CHECK("P01 the new overlay over the old launcher: still not closed", !count_of(f->closed, "old.home"));
                front(f, LIVETV);
            } else { life(f, "my.home", "launch"); front(f, "my.home"); }
        }
        CHECK("P01 closed once a full-screen app other than it is in front", count_of(f->closed, "old.home") == 1);
        CHECK("P01 the file is gone", !pending_file(f));
        CHECK("P01 logged", logged(f, "previous launcher: closeByAppId old.home with "));
        front(f, "netflix"); life(f, HC_APP_ID, "close"); event(f, 'T', NULL); front(f, LIVETV);
        CHECK("P01 at most once", count_of(f->closed, "old.home") == 1);
        CHECK("P01 never the new launcher or a stock home", !count_of(f->closed, "my.home") && !count_of(f->closed, FULLHOME));
        CHECK("P01 watcher keeps running", hc_watch_status(f->w) == -1);
        teardown(f);
    }
    /* P02: a foreground change from the app in front when the hold began also ends it (no life event seen). */
    Fixture *f = switch_setup(8, "my.home", "old.home\n", LIVETV); g_hash_table_insert(f->windows, "old.home", "overlay"); start(f);
    front(f, LIVETV); CHECK("P02 the same app again: still held", f->w->prev_hold && !count_of(f->closed, "old.home"));
    front(f, "netflix"); CHECK("P02 another app came up: closed", !f->w->prev_hold && count_of(f->closed, "old.home") == 1); teardown(f);
    /* P03: the periodic check ends the hold when Home Chooser is no longer running. */
    f = switch_setup(9, "my.home", "old.home\n", LIVETV); start(f); event(f, 'T', NULL);
    CHECK("P03 Home Chooser still running: held", f->w->prev_hold);
    f->hc_running = FALSE; event(f, 'T', NULL);
    CHECK("P03 not running: released and closed", !f->w->prev_hold && count_of(f->closed, "old.home") == 1); teardown(f);
    /* P04: the new launcher, a stock home and an invalid line are never closed. */
    f = switch_setup(11, "my.home", "my.home\ncom.webos.app.home\ncom.webos.app.kidshome\nbad id\nold.home\n", LIVETV); start(f);
    life(f, HC_APP_ID, "close");
    CHECK("P04 only the previous launcher", eq(f->closed->str, "old.home ") || (count_of(f->closed, "old.home") == 1 && !count_of(f->closed, "my.home") && !count_of(f->closed, "com.webos.app.kidshome")));
    CHECK("P04 the chosen one dropped, logged", logged(f, "previous launcher: my.home is the launcher chosen now; not closed"));
    CHECK("P04 stock dropped, logged", logged(f, "previous launcher: com.webos.app.kidshome is a stock home; not closed")); teardown(f);
    /* P05: opened again by the owner, closed by itself, or uninstalled: dropped, never closed. */
    f = switch_setup(10, "my.home", "old.home\nolder.home\n", LIVETV); start(f);
    life(f, "old.home", "launch"); life(f, "older.home", "close"); life(f, HC_APP_ID, "close");
    CHECK("P05 opened again or closed by itself: dropped", !count_of(f->closed, "old.home") && !count_of(f->closed, "older.home") && !pending_file(f));
    CHECK("P05 logged", logged(f, "previous launcher: old.home was opened again; not closed") && logged(f, "previous launcher: older.home closed by itself; not closed"));
    teardown(f);
    f = switch_setup(7, "my.home", "old.home\n", LIVETV); installed(f, "old.home", -1); start(f); life(f, HC_APP_ID, "close");
    CHECK("P05 uninstalled: dropped", !count_of(f->closed, "old.home") && !pending_file(f) && logged(f, "previous launcher: old.home is not installed; not closed")); teardown(f);
    /* P06: a watcher restart reads the file again, holds again, and still closes once. */
    f = switch_setup(8, "my.home", "old.home\n", "old.home"); start(f); life(f, HC_APP_ID, "close");
    CHECK("P06 old launcher in front: pending", pending_file(f) && !count_of(f->closed, "old.home"));
    HCWatchOps ops = f->w->ops; hc_watch_free(f->w); f->w = hc_watch_new(&f->c, &ops); start(f);
    CHECK("P06 restart: held again from the file", f->w->prev_hold && f->w->prev_ids && f->w->prev_ids->len == 1);
    front(f, "my.home"); CHECK("P06 then closed once", count_of(f->closed, "old.home") == 1 && !pending_file(f));
    hc_watch_free(f->w); f->w = hc_watch_new(&f->c, &ops); start(f); front(f, LIVETV);
    CHECK("P06 after the close a restart closes nothing", count_of(f->closed, "old.home") == 1 && !f->w->prev_hold); teardown(f);
    /* P07: a file from before this boot is dropped: nothing held, nothing closed. */
    f = switch_setup(8, "my.home", "old.home\n", LIVETV); booted(f, 1000); start(f);
    CHECK("P07 stale file dropped", !f->w->prev_hold && !pending_file(f) && logged(f, "was written before this boot; dropped"));
    life(f, HC_APP_ID, "close"); front(f, "netflix"); CHECK("P07 nothing closed", !count_of(f->closed, "old.home")); teardown(f);
    /* P08: a second change before the first close: both closed, each once, the newest choice never. */
    f = switch_setup(9, "my.home", "old.home\n", "old.home"); start(f); life(f, HC_APP_ID, "close");
    file(previous_file(f), "older.home\n"); settings(f, "{\"home\":\"my.home\"}");
    CHECK("P08 merged and held again", f->w->prev_hold && f->w->prev_ids->len == 2);
    life(f, HC_APP_ID, "close"); CHECK("P08 old launcher in front: only the other closed", count_of(f->closed, "older.home") == 1 && !count_of(f->closed, "old.home"));
    front(f, "my.home"); CHECK("P08 both once", count_of(f->closed, "older.home") == 1 && count_of(f->closed, "old.home") == 1); teardown(f);
    /* P08b: a change with the very same mtime as our own last save (the kernel's clock is coarse) is still read. */
    f = switch_setup(9, "my.home", "old.home\n", "old.home"); start(f); life(f, HC_APP_ID, "close");
    {
        struct stat st; char *pf = previous_file(f);
        CHECK("P08b stat", !stat(pf, &st));
        struct timeval tv[2] = {{st.st_atime, 0}, {st.st_mtim.tv_sec, st.st_mtim.tv_nsec / 1000}};
        file(pf, "older.home\n");
        CHECK("P08b same mtime", !utimes(pf, tv));
        settings(f, "{\"home\":\"my.home\"}");
        CHECK("P08b read although mtime is unchanged", f->w->prev_hold && f->w->prev_ids->len == 2);
    }
    teardown(f);
    /* P09: LG Home chosen again (no choice): the watcher stays only to close, then exits. */
    for (int major = 5; major <= 12; major++) {
        f = switch_setup(major, NULL, "old.home\n", "old.home"); record(f, "{\"home\":\"com.webos.app.home\"}");
        unlink(path(f, f->c.state_dir, "homekey")); /* the fixture enables the Home key hook */
        start(f);
        CHECK("P09 no choice, a launcher to close: running", hc_watch_status(f->w) == -1 && f->w->only_close && f->w->prev_hold);
        life(f, HC_APP_ID, "close"); event(f, 'A', "{}"); event(f, 'T', NULL); settings(f, "{\"home\":\"com.webos.app.home\"}");
        CHECK("P09 old launcher still in front: running", hc_watch_status(f->w) == -1 && !count_of(f->closed, "old.home"));
        front(f, STOCK); /* the owner pressed Home: LG Home, full-screen, in front */
        CHECK("P09 closed once, then exit 0", count_of(f->closed, "old.home") == 1 && hc_watch_status(f->w) == 0 && !pending_file(f));
        CHECK("P09 boot entry removed with no choice and no hook", !g_file_test(f->c.init_link, G_FILE_TEST_IS_SYMLINK));
        CHECK("P09 boot copy removed too", !g_file_test(path(f, f->c.state_dir, "boot"), G_FILE_TEST_EXISTS));
        CHECK("P09 no write while only closing", !f->sets && !f->defaults && !f->gate_on && !f->preload_off);
        CHECK("P09 never a stock home", !count_of(f->closed, STOCK));
        teardown(f);
    }
    /* P09h: the Home key hook is enabled: the boot entry stays. */
    f = switch_setup(8, NULL, "old.home\n", "old.home"); file(path(f, f->c.state_dir, "homekey"), "");
    record(f, "{\"home\":\"com.webos.app.home\"}"); start(f); front(f, STOCK);
    CHECK("P09h closed, exit 0, entry kept for the hook", count_of(f->closed, "old.home") == 1 && hc_watch_status(f->w) == 0 && g_file_test(f->c.init_link, G_FILE_TEST_IS_SYMLINK));
    CHECK("P09h boot copy kept for the hook", g_file_test(path(f, f->c.state_dir, "boot/homechooser"), G_FILE_TEST_EXISTS)); teardown(f);
    f = switch_setup(8, NULL, "", LIVETV); start(f);
    CHECK("P09 no choice, nothing to close: exits as before", hc_watch_status(f->w) == 0 && !pending_file(f)); teardown(f);
    f = switch_setup(8, NULL, "old.home\n", "old.home"); start(f); installed(f, "old.home", -1); event(f, 'A', "{}");
    CHECK("P09 the old launcher uninstalled: dropped, exit", hc_watch_status(f->w) == 0 && !count_of(f->closed, "old.home")); teardown(f);
    /* P10: only closing, then a launcher chosen again: the whole watcher comes back. */
    f = switch_setup(8, NULL, "old.home\n", "old.home"); start(f); CHECK("P10 only closing", f->w->only_close);
    choice(f, "my.home"); settings(f, "{\"home\":\"my.home\"}");
    CHECK("P10 watching again", !f->w->only_close && hc_watch_status(f->w) == -1 && logged(f, "watching, home=my.home") && f->gate_last == 1);
    life(f, HC_APP_ID, "close"); front(f, "my.home"); CHECK("P10 the old one still closed once", count_of(f->closed, "old.home") == 1); teardown(f);
    /* P11: 6-9, LG Home -> launcher: the gate's stock Home close waits for the panel to leave. */
    for (int major = 6; major <= 9; major++) {
        f = switch_setup(major, "my.home", "", STOCK); proc_setup(f); f->home_pid = "100"; f->foreground = STOCK; start(f);
        CHECK("P11 gate mounted, stock Home not closed while the panel is up", f->gate_last == 1 && !f->closes && f->w->gate_pending);
        CHECK("P11 logged once", logged(f, "home gate: stock Home close waits until Home Chooser is off screen"));
        event(f, 'A', "{}"); CHECK("P11 still held", !f->closes);
        life(f, HC_APP_ID, "close");
        CHECK("P11 then closed", f->closes == 1 && count_of(f->closed, STOCK) == 1 && !f->w->gate_pending && !pending_file(f));
        teardown(f);
    }
    /* P12: 10+: the LG Home close also waits for the panel, even with the launcher in front. */
    f = switch_setup(11, "my.home", "", "my.home"); start(f);
    CHECK("P12 launcher in front, panel up: LG Home not closed", !f->closes);
    life(f, HC_APP_ID, "close"); CHECK("P12 then once", f->closes == 1 && count_of(f->closed, STOCK) == 1); teardown(f);
    /* P13: 10+, overlay launcher: a change made in Home Chooser launches no last input. */
    f = switch_setup(11, "my.home", "", ""); f->window = "overlay"; f->last_input = "com.webos.app.hdmi2"; f->w->c.input_settle_ms = 0; start(f); pump();
    CHECK("P13 no last-input launch under the panel", !f->launches && input_marked(f) && logged(f, "last input: Home was just changed in Home Chooser; nothing launched this boot"));
    teardown(f);
    /* P14: no file: nothing held, the earlier rules unchanged. */
    f = switch_setup(7, "my.home", NULL, ""); proc_setup(f); f->home_pid = "100"; start(f);
    CHECK("P14 no change in Home Chooser: stock Home closed at mount", f->closes == 1 && !f->w->prev_hold); teardown(f);
}
/* G22: 6-9, overlay launcher chosen: the stock Home close waits for a full-screen app beneath it, so the
 * foreground never empties (SAM's relaunch would run the gate, which opens the last input over the overlay). */
static void test_gate_overlay(void) {
    for (int major = 6; major <= 9; major++) {
        Fixture *f = setup(major, "my.home"); proc_setup(f); f->home_pid = "100"; f->foreground = "";
        g_hash_table_insert(f->windows, "my.home", "overlay"); f->w->c.gate_settle_ms = 0; start(f);
        CHECK("G22 overlay alone in front: Home not closed", !f->closes && f->w->gate_pending && f->w->gate_waiting);
        CHECK("G22 no timer, no launch of the home id", !f->w->gate_source && !f->w->gate_settle_source && !f->launches);
        CHECK("G22 logged", logged(f, "home gate: stock Home close waits: overlay launcher my.home in front"));
        event(f, 'A', "{}"); event(f, 'T', NULL); front(f, STOCK); front(f, HC_APP_ID);
        CHECK("G22 stock Home or Home Chooser in front: still waiting", !f->closes && f->w->gate_pending && !f->launches);
        front(f, LIVETV);
        CHECK("G22 a full-screen app in front: Home closed once", f->closes == 1 && count_of(f->closed, STOCK) == 1 && !f->w->gate_pending && !f->w->gate_waiting);
        front(f, "netflix"); event(f, 'T', NULL);
        CHECK("G22 not again", f->closes == 1);
        f->foreground = ""; pump();
        CHECK("G22 no launch of the home id on the way", !f->launches || f->w->gate_settle_source == 0);
        char *log = watch_read(f->c.log); const char *a = strstr(log, "stock Home close waits: overlay"); CHECK("G22 logged once", a && !strstr(a + 1, "stock Home close waits: overlay")); g_free(log);
        teardown(f);
    }
    /* The periodic check finds the full-screen app when the foreground event was lost. */
    Fixture *f = setup(7, "my.home"); proc_setup(f); f->home_pid = "100"; f->foreground = "";
    g_hash_table_insert(f->windows, "my.home", "overlay"); start(f);
    f->foreground = LIVETV; event(f, 'T', NULL);
    CHECK("G22 periodic check closes it", f->closes == 1 && !f->w->gate_pending); teardown(f);
    /* A full-screen launcher closes as before, with nothing in front. */
    f = setup(7, "my.home"); proc_setup(f); f->home_pid = "100"; f->foreground = "";
    g_hash_table_insert(f->windows, "my.home", "fullscreen"); start(f);
    CHECK("G22 full-screen launcher: closed at once", f->closes == 1 && !f->w->gate_pending && !f->w->gate_waiting && !logged(f, "close waits: overlay")); teardown(f);
    /* The foreground does not answer: not a close, retried on the cadence, bounded. */
    f = setup(7, "my.home"); proc_setup(f); f->home_pid = "100"; f->foreground = NULL;
    g_hash_table_insert(f->windows, "my.home", "overlay"); start(f);
    CHECK("G22 foreground unknown: nothing closed", !f->closes && f->w->gate_pending); teardown(f);
    /* Changing to a full-screen launcher while waiting closes it. */
    f = setup(7, "my.home"); proc_setup(f); f->home_pid = "100"; f->foreground = "";
    g_hash_table_insert(f->windows, "my.home", "overlay"); start(f);
    g_hash_table_insert(f->windows, "my.home", "fullscreen"); event(f, 'A', "{}");
    CHECK("G22 launcher no longer an overlay: closed", f->closes == 1 && !f->w->gate_pending); teardown(f);
}
/* K: configd re-inserts the stock keyFilters after Home Chooser baked its filter (first boot after a firmware
 * change, 8.3.0 VM run): the filter is applied again, once per change, bounded, and never "fixed" when stock on purpose. */
static char *key_text(Fixture *f, gboolean ours) {
    char *file = ours ? g_strdup_printf("%s/systemUi-abc123.js", f->c.state_dir) : g_strdup("/usr/lib/qt5/qml/KeyFilters/systemUi.js");
    char *text = g_strdup_printf("{\"returnValue\":true,\"subscribed\":true,\"configs\":{\"com.webos.surfacemanager.keyFilters\":["
        "{\"file\":\"%s\",\"handler\":\"handleKeyEvent\"},{\"file\":\"/usr/lib/qt5/qml/KeyFilters/other.js\",\"handler\":\"x\"}]}}", file);
    g_free(file); return text;
}
static void test_key_follow(void) {
    for (int major = 5; major <= 12; major++) {
        Fixture *f = setup(major, "my.home"); start(f);
        char *stock = key_text(f, FALSE), *mine = key_text(f, TRUE);
        int base_calls = f->key_calls, want = major >= 6 && major <= 9;
        event(f, 'K', mine); CHECK("K01 our own list: nothing", f->key_calls == base_calls);
        event(f, 'K', stock);
        CHECK("K02 stock re-inserted: applied again (6-9 only)", f->key_calls == base_calls + want);
        /* repeated re-inserts: the gap, then the cap, never a loop */
        event(f, 'K', stock); event(f, 'K', stock);
        CHECK("K03 re-inserts inside the gap: not again", f->key_calls == base_calls + want);
        for (int i = 0; i < 12; i++) { f->clock += 30; event(f, 'K', stock); }
        CHECK("K04 capped", f->key_calls == base_calls + (want ? 5 : 0));
        f->clock += 1000; event(f, 'K', stock);
        CHECK("K05 quiet for long: allowed again", f->key_calls == base_calls + (want ? 6 : 0));
        g_free(stock); g_free(mine); teardown(f);
    }
    /* stock on purpose: nothing baked (refresh refused, disabled, unknown shape), no choice, another choice, bad replies */
    Fixture *f = setup(8, "my.home"); f->key_fail = 1; start(f); CHECK("K10 not baked", !f->w->baked);
    char *stock = key_text(f, FALSE); int calls = f->key_calls;
    event(f, 'K', stock); CHECK("K11 not baked: left stock", f->key_calls == calls); teardown(f);
    f = setup(8, "my.home"); start(f); calls = f->key_calls;
    choice(f, "other.home"); event(f, 'K', stock); CHECK("K12 choice changed: not this path", f->key_calls == calls);
    unlink(f->w->choice_file); event(f, 'K', stock); CHECK("K13 no choice: left stock", f->key_calls == calls);
    choice(f, "my.home");
    event(f, 'K', "{\"returnValue\":false,\"errorText\":\"x\"}"); event(f, 'K', "{}"); event(f, 'K', "garbage");
    event(f, 'K', "{\"returnValue\":true,\"configs\":{\"com.webos.surfacemanager.keyFilters\":[]}}");
    event(f, 'K', "{\"returnValue\":true,\"configs\":{\"com.webos.surfacemanager.keyFilters\":[{\"file\":\"/x/y.js\",\"handler\":\"h\"}]}}");
    CHECK("K14 unreadable or foreign lists: left alone", f->key_calls == calls);
    event(f, 'k', NULL); CHECK("K15 subscription end degrades", hc_watch_status(f->w) == -1 && f->key_calls == calls);
    /* the periodic check polls configd: stock found -> applied again, once */
    f->keylist = jdom_create(key_buf("[{\"file\":\"/usr/lib/qt5/qml/KeyFilters/systemUi.js\",\"handler\":\"h\"}]"), jschema_all(), NULL);
    event(f, 'T', NULL); CHECK("K16 poll finds stock: applied again", f->key_calls == calls + 1);
    event(f, 'T', NULL); CHECK("K17 poll again inside the gap: not again", f->key_calls == calls + 1);
    g_free(stock); teardown(f);
    /* a failing re-apply keeps baked (retried within the cap); an inactive result is the refresh's own business */
    f = setup(8, "my.home"); start(f); stock = key_text(f, FALSE); calls = f->key_calls; f->key_fail = 1;
    event(f, 'K', stock); CHECK("K18 failed re-apply tried once", f->key_calls == calls + 1 && eq(f->w->baked, "my.home"));
    g_free(stock); teardown(f);
    /* another app took the list (none of ours, no stock entry): one toast for the takeover, no re-apply, no clearing;
     * the toast is due again only after our own list was back in between */
    f = setup(8, "my.home"); start(f); calls = f->key_calls; int t0 = f->toasts;
    const char *foreign = "{\"returnValue\":true,\"configs\":{\"com.webos.surfacemanager.keyFilters\":[{\"file\":\"/x/y.js\",\"handler\":\"h\"}]}}";
    char *override_file = g_build_filename(f->c.state_dir, "override", NULL), *own = key_text(f, TRUE);
    event(f, 'K', foreign); CHECK("K20 list taken by another app: one toast, no re-apply", f->toasts == t0 + 1 && f->key_calls == calls && g_file_test(override_file, G_FILE_TEST_EXISTS));
    event(f, 'K', foreign); CHECK("K21 not again", f->toasts == t0 + 1);
    event(f, 'K', own); CHECK("K22 ours back: marker gone", !g_file_test(override_file, G_FILE_TEST_EXISTS) && f->toasts == t0 + 1);
    event(f, 'K', foreign); CHECK("K23 taken again: toast again", f->toasts == t0 + 2);
    /* the notice is only counted once delivered: the notification service may not be up yet; a boot that told the owner
     * (marker "toasted") is not repeated */
    f->toast_fail = -1; unlink(override_file); f->w->override_toasted = FALSE; t0 = f->toasts;
    event(f, 'K', foreign); CHECK("K24 not delivered: tried, not counted", f->toasts == t0 + 1 && !f->w->override_toasted);
    f->toast_fail = 0; event(f, 'K', foreign); CHECK("K25 tried again at the next change, delivered", f->toasts == t0 + 2 && f->w->override_toasted && hc_key_override_state(f->c.state_dir) == 2);
    event(f, 'K', foreign); CHECK("K26 once delivered, not again", f->toasts == t0 + 2);
    event(f, 'K', own); f->w->override_toasted = FALSE; hc_key_mark_override(f->c.state_dir, 2); t0 = f->toasts;
    event(f, 'K', foreign); CHECK("K27 the boot already told the owner", f->toasts == t0 && f->w->override_toasted);
    /* the notification service stays silent for a while: the notice is retried on the 'N' timer, soon, not at the long tick */
    f->toast_fail = -1; unlink(override_file); f->w->override_toasted = FALSE; f->w->override_pending = FALSE; t0 = f->toasts;
    event(f, 'K', foreign); CHECK("K28 not delivered: pending", f->w->override_pending && !f->w->override_toasted);
    event(f, 'N', NULL); event(f, 'N', NULL); CHECK("K29 retried on each N tick", f->toasts == t0 + 3 && f->w->override_pending);
    f->toast_fail = 0; event(f, 'N', NULL); CHECK("K30 delivered on a later try", f->toasts == t0 + 4 && f->w->override_toasted && !f->w->override_pending);
    event(f, 'N', NULL); CHECK("K31 not again", f->toasts == t0 + 4);
    f->toast_fail = -1; unlink(override_file); f->w->override_toasted = FALSE; f->w->override_pending = FALSE;
    event(f, 'K', foreign); unlink(override_file); event(f, 'N', NULL); CHECK("K32 takeover over (marker gone): the retries stop", !f->w->override_pending);
    g_free(override_file); g_free(own); teardown(f);
    /* the filter was applied by the app (daemon command), not baked by this watcher: our list seen in a reply is what
     * makes a later foreign write a takeover; without ever seeing ours, a foreign list is not */
    f = setup(8, "my.home"); f->key_fail = 1; start(f); CHECK("K33 not baked", !f->w->baked);
    own = key_text(f, TRUE); t0 = f->toasts;
    event(f, 'K', foreign); CHECK("K34 never saw ours: no notice", f->toasts == t0);
    event(f, 'K', own); event(f, 'K', foreign); CHECK("K35 ours seen, then foreign: notice at once", f->toasts == t0 + 1 && f->w->override_toasted);
    g_free(own); teardown(f);
    /* the owner went back to LG Home or cleared the choice: a later foreign list is not a takeover of anything of ours */
    for (int mode = 0; mode < 2; mode++) {
        f = setup(8, "my.home"); f->key_fail = 1; start(f); own = key_text(f, TRUE); t0 = f->toasts;
        event(f, 'K', own); CHECK("K40 ours seen", f->w->saw_mine);
        if (mode == 0) choice(f, STOCK); else unlink(f->w->choice_file);
        event(f, 'K', foreign); CHECK("K41 stock wanted or no choice: no notice, forgotten", f->toasts == t0 && !f->w->saw_mine);
        choice(f, "my.home"); event(f, 'K', foreign); CHECK("K42 a later choice without our list seen: still none", f->toasts == t0);
        g_free(own); teardown(f);
    }
    /* the timer-driven notice is one short try, the watcher does not stall on it */
    f = setup(8, "my.home"); start(f); f->toast_fail = -1; hc_key_mark_override(f->c.state_dir, 3); t0 = f->toasts;
    event(f, 'N', NULL); CHECK("K43 retry: one short try", f->toasts == t0 + 1 && f->toast_timeout <= 2);
    teardown(f);
    /* a restart with an undelivered notice (marker 3) keeps the retry: the first event seen does not lower it */
    f = setup(8, "my.home"); start(f); f->toast_fail = -1; hc_key_mark_override(f->c.state_dir, 3);
    event(f, 'K', foreign); CHECK("K44 marker 3 kept", hc_key_override_state(f->c.state_dir) == 3);
    teardown(f);
    /* the boot apply could not tell the owner (marker "notify"): the watcher's N timer delivers it, once */
    f = setup(8, "my.home"); start(f); override_file = g_build_filename(f->c.state_dir, "override", NULL); t0 = f->toasts;
    hc_key_mark_override(f->c.state_dir, 3); f->toast_fail = -1;
    event(f, 'N', NULL); CHECK("K36 boot notice handed over: tried", f->toasts == t0 + 1 && f->w->override_pending);
    f->toast_fail = 0; event(f, 'N', NULL); CHECK("K37 delivered, marked", f->toasts == t0 + 2 && hc_key_override_state(f->c.state_dir) == 2);
    event(f, 'N', NULL); CHECK("K38 once", f->toasts == t0 + 2);
    g_free(override_file); teardown(f);
}
/* webOS 4.0: the Home key filter is the whole redirect (an entry of ours, homekey40-*.js): the watcher applies it, applies it
 * again when configd puts the stock list back, never touches the settings record or the profile, and restores the stock keyFilters
 * when Home Chooser goes. 4.5 (launchHomeApp in the stock file) takes none of these paths. */
static Fixture *setup40(const char *id, gboolean really40) {
    Fixture *f = setup(4, NULL);
    f->c.stock_js = path(f, f->c.runtime, "stock-systemUi.js");
    file(f->c.stock_js, really40 ? "function handleSystemKeys(key, pressed, autoRepeat) {\n global.prepareToGoHome(); global.gotoRecents;\n}\n"
        : "function launchHomeApp(key) {}\nfunction handleSystemKeys(k) { global.prepareToGoHome(); global.gotoRecents; launchHomeApp(k); }\n");
    file(f->c.release_file, really40 ? "Rockhopper release 4.4.3-22 (goldilocks-gorongosa)\n" : "Rockhopper release 4.10.2-29 (goldilocks2-grampians)\n");
    HCWatchOps ops = {.call = fake_call, .key = fake_key, .access = fake_access, .gate = fake_gate, .now = now, .wait = wait_ms, .context = f};
    hc_watch_free(f->w); f->w = hc_watch_new(&f->c, &ops);
    if (id) choice(f, id);
    return f;
}
static void test_webos40(void) {
    Fixture *f = setup40("my.home", TRUE);
    CHECK("F01 4.0 watches the keyFilters", hc_watch_keys(f->w) && f->w->key_mode == HC_KEY_INSERT);
    record(f, "{\"home\":\"other.home\"}");
    start(f);
    CHECK("F02 4.0 applies the filter and is baked", f->key_calls >= 1 && eq(f->w->baked, "my.home"));
    event(f, 'S', "{\"settings\":{\"defaultApps\":{\"home\":\"other.home\"}}}");
    event(f, 'A', "{}");
    CHECK("F03 4.0 writes no record and no profile", f->sets == 0 && f->defaults == 0 && f->scans == 0);
    char *own = g_strdup_printf("{\"returnValue\":true,\"subscribed\":true,\"configs\":{\"com.webos.surfacemanager.keyFilters\":["
        "{\"file\":\"%s/homekey40-abc123.js\",\"handler\":\"handleHomeChooserKeys\"},{\"file\":\"/usr/lib/qt5/qml/KeyFilters/systemUi.js\",\"handler\":\"handleSystemKeys\"}]}}", f->c.state_dir);
    char *stock = key_text(f, FALSE);
    int calls = f->key_calls;
    event(f, 'K', own); CHECK("F04 our own entry present: nothing", f->key_calls == calls);
    event(f, 'K', stock); CHECK("F05 configd put the stock list back: applied again", f->key_calls == calls + 1);
    event(f, 'K', stock); CHECK("F06 inside the gap: not again", f->key_calls == calls + 1);
    installed(f, HC_APP_ID, -1); watch_remove_tree(f->c.app_dir); event(f, 'A', "{}");
    CHECK("F07 uninstall: clean exit, stock keyFilters restored, record never written", hc_watch_status(f->w) == 0 && f->stock_calls >= 1 && f->sets == 0 && f->defaults == 0);
    CHECK("F08 uninstall: choice, state and boot entry gone", !g_file_test(f->w->choice_file, G_FILE_TEST_EXISTS) && !g_file_test(f->c.init_link, G_FILE_TEST_IS_SYMLINK));
    g_free(own); g_free(stock); teardown(f);
    /* a missing launcher: stock list back, no record */
    f = setup40("gone.app", TRUE); start(f);
    CHECK("F10 missing launcher: filter restored to stock, nothing baked", f->stock_calls >= 1 && !f->w->baked && f->sets == 0 && f->defaults == 0);
    teardown(f);
    /* 4.5: the stock file has launchHomeApp, so none of this */
    f = setup40("my.home", FALSE);
    CHECK("F20 4.5 is not 4.0", f->w->key_mode == HC_KEY_NONE && !hc_watch_keys(f->w));
    start(f); stock = key_text(f, FALSE); calls = f->key_calls;
    event(f, 'K', stock); CHECK("F21 4.5: no filter calls", f->key_calls == calls);
    g_free(stock); teardown(f);
    /* 4.5 restores the stock Home exactly as 5.x does (the record would read null otherwise and Home would do nothing) */
    for (int full = 0; full <= 1; full++) {
        f = setup40("my.home", FALSE); installed(f, FULLHOME, full ? 1 : -1); start(f);
        installed(f, "my.home", -1); event(f, 'A', "{\"apps\":[]}");
        CHECK("F22 4.5 missing launcher: stock id in the record, not null", home_is(f, full ? FULLHOME : STOCK) && f->sets >= 1 && f->defaults == 0);
        teardown(f);
        f = setup40("my.home", FALSE); installed(f, FULLHOME, full ? 1 : -1); start(f);
        installed(f, HC_APP_ID, -1); watch_remove_tree(f->c.app_dir); event(f, 'A', "{}");
        CHECK("F23 4.5 uninstall: stock id in the record, clean exit", hc_watch_status(f->w) == 0 && home_is(f, full ? FULLHOME : STOCK));
        teardown(f);
    }
    f = setup40("my.home", FALSE); file(path(f, f->c.state_dir, "stock"), STOCK); installed(f, FULLHOME, 1); start(f);
    installed(f, HC_APP_ID, -1); watch_remove_tree(f->c.app_dir); event(f, 'A', "{}");
    CHECK("F24 4.5 uninstall: the remembered stock Home", home_is(f, STOCK)); teardown(f);
    /* no choice and a leftover record naming a removed app (repair_leftover) */
    f = setup40(NULL, FALSE); record(f, "{\"home\":\"gone.app\"}"); start(f);
    CHECK("F25 4.5 leftover: stock id, not null", home_is(f, FULLHOME) || home_is(f, STOCK)); teardown(f);
    /* 4.0: the record is never touched on any restore path */
    f = setup40(NULL, TRUE); record(f, "{\"home\":\"gone.app\"}"); start(f);
    CHECK("F26 4.0 leftover: record untouched", home_is(f, "gone.app") && f->sets == 0 && f->defaults == 0); teardown(f);
}

/* The launcher keep list (memory.c): 10+ a volatile configd value; 4.0 to 9.x none, and what 0.3.0 left there is removed. */
static Fixture *mem_setup(int major, const char *id) {
    Fixture *f = setup(major, id);
    f->w->c.keep_launcher = TRUE; f->w->c.mem_retry_ms = 0;
    char *dir = g_path_get_dirname(f->mem_link); mkdir_p(dir); g_free(dir);
    return f;
}
static gboolean arr_has(jvalue_ref list, const char *id) {
    for (ssize_t i = 0; jis_array(list) && i < jarray_size(list); i++) {
        raw_buffer b = jstring_get_fast(jarray_get(list, i));
        if (strlen(id) == b.m_len && !strncmp(b.m_str, id, b.m_len)) return TRUE;
    }
    return FALSE;
}
static char *ours_file(Fixture *f) { return path(f, f->c.state_dir, "memorymanager-conf.json"); }
static char *mark_file(Fixture *f) { return path(f, f->c.state_dir, "keep-launcher"); }
static gboolean no_keep(Fixture *f) {
    return !g_file_test(f->mem_link, G_FILE_TEST_IS_SYMLINK) && !g_file_test(f->mem_link, G_FILE_TEST_EXISTS) && !g_file_test(ours_file(f), G_FILE_TEST_EXISTS);
}
static void new_watch(Fixture *f, gboolean full) {
    HCWatchOps ops = {.call = fake_call, .key = fake_key, .access = fake_access, .gate = fake_gate, .restart = fake_restart, .now = now, .wait = wait_ms, .context = f};
    f->w = hc_watch_new(&f->c, &ops); f->w->c.keep_launcher = full;
}
static void reboot(Fixture *f) { /* a new watcher on the same files */
    hc_watch_free(f->w); new_watch(f, TRUE); start(f);
}
/* End the watcher as a clean exit would, then give teardown a watcher with nothing to do. */
static void end_watch(Fixture *f) {
    hc_watch_free(f->w); new_watch(f, FALSE);
}
static unsigned log_count(Fixture *f, const char *text) {
    char *log = watch_read(f->c.log); unsigned n = 0;
    for (const char *p = log; p && (p = strstr(p, text)); p += strlen(text)) n++;
    g_free(log); return n;
}
static void lg_home(Fixture *f) { /* LG Home chosen again: the choice is gone, the watcher ends clean */
    unlink(f->w->choice_file); event(f, 'S', "{\"returnValue\":true,\"settings\":{}}");
}
/* What 0.3.0 leaves on 4.0 to 9.x: our copy in the state directory and the link to it. */
static void leftover(Fixture *f) {
    file(ours_file(f), "{}"); CHECK("fixture link", !symlink(ours_file(f), f->mem_link));
}
static char *owed_file(Fixture *f) { return path(f, f->c.state_dir, "keep-restart"); }
/* Start, ticker, app events, another choice and a reboot. */
static void live_on(Fixture *f) {
    event(f, 'T', NULL); event(f, 'A', "{}");
    reboot(f);
    file(f->w->choice_file, "other.home"); settings(f, "{\"home\":\"other.home\"}");
    event(f, 'T', NULL);
}
/* memchute's restart makes the preload manager forget the policy (measured on 10.3.1 and 6.x): sent again.
 * On 6 to 9 the only restart left is the cleanup of 0.3.0's link; on 10+ the configd keep list restarts it. */
static void test_preload_after_restart(void) {
    for (int major = 6; major <= 9; major += 3) {
        Fixture *f = mem_setup(major, "my.home"); leftover(f); start(f);
        CHECK("M40 the cleanup restart came first, then the policy went out once", f->restarts == 1 && f->preload_off == 1);
        teardown(f);
    }
    Fixture *f = mem_setup(12, "my.home"); start(f);
    CHECK("M40 the policy went out once (the boot restart came first)", f->restarts == 1 && f->preload_off == 1);
    choice(f, "other.home"); event(f, 'A', "{}");
    CHECK("M40 a later restart (a new launcher): the policy is sent again", f->restarts == 2 && f->preload_off == 2);
    choice(f, STOCK); event(f, 'A', "{}");
    CHECK("M40 an undo restart with the policy back on sends nothing more", f->preload_off == 2 && f->preload_on == 1);
    teardown(f);
}
static void test_keep_file(void) {
    for (int major = 4; major <= 9; major++) {
        /* an upgrade from 0.3.0: link and copy go, one restart */
        Fixture *f = mem_setup(major, "my.home"); leftover(f); start(f);
        CHECK("M01 link and copy removed", no_keep(f));
        CHECK("M01 one restart", f->restarts == 1 && !g_file_test(owed_file(f), G_FILE_TEST_EXISTS));
        CHECK("M01 logged", logged(f, "left by 0.3.0 are removed"));
        live_on(f);
        CHECK("M02 nothing created, no further restart", no_keep(f) && f->restarts == 1);
        CHECK("M02 no configd call on 4-9", !f->mem_gets && !f->mem_sets);
        teardown(f);
        /* a set with nothing left: nothing is created */
        f = mem_setup(major, "my.home"); start(f); live_on(f);
        CHECK("M03 nothing created, nothing restarted", no_keep(f) && !f->restarts && !f->mem_gets && !f->mem_sets && !g_file_test(owed_file(f), G_FILE_TEST_EXISTS));
        lg_home(f); end_watch(f);
        CHECK("M03 LG Home: still nothing", no_keep(f) && !f->restarts);
        teardown(f);
    }
}
static void test_keep_file_edges(void) {
    /* half a leftover: the copy without its link, a link whose copy is gone */
    Fixture *f = mem_setup(6, "my.home"); file(ours_file(f), "{}"); start(f);
    CHECK("M04 copy alone removed", no_keep(f) && f->restarts == 1); teardown(f);
    f = mem_setup(6, "my.home"); CHECK("M04 link", !symlink(ours_file(f), f->mem_link)); start(f);
    CHECK("M04 dangling link removed", no_keep(f) && f->restarts == 1); teardown(f);
    /* whatever is chosen: a stock home, no choice at all, an unknown app, a silent SAM, a removed launcher */
    const char *choices[] = {STOCK, NULL, "unknown.app"};
    for (int i = 0; i < 3; i++) {
        f = mem_setup(6, choices[i]); leftover(f); start(f);
        CHECK("M05 leftover removed", no_keep(f) && f->restarts == 1); teardown(f);
    }
    f = mem_setup(6, "my.home"); leftover(f); f->silent = 1; start(f);
    CHECK("M05 no answer from SAM: removed all the same", no_keep(f) && f->restarts == 1); teardown(f);
    f = mem_setup(7, "my.home"); leftover(f); installed(f, "my.home", -1); start(f);
    CHECK("M05 launcher removed", no_keep(f) && f->restarts == 1); teardown(f);
    /* someone else's override is left alone */
    f = mem_setup(6, "my.home"); file(f->mem_link, "{\"mine\":true}"); start(f);
    char *t = watch_read(f->mem_link);
    CHECK("M08 foreign regular file untouched", eq(t, "{\"mine\":true}") && !g_file_test(ours_file(f), G_FILE_TEST_EXISTS) && !f->restarts);
    g_free(t); lg_home(f); end_watch(f);
    t = watch_read(f->mem_link); CHECK("M08 undo leaves it too", eq(t, "{\"mine\":true}") && !f->restarts); g_free(t);
    teardown(f);
    f = mem_setup(6, "my.home"); file(f->mem_link, "{\"mine\":true}"); file(ours_file(f), "{}"); start(f);
    t = watch_read(f->mem_link);
    CHECK("M08 foreign file stays, our copy goes", eq(t, "{\"mine\":true}") && !g_file_test(ours_file(f), G_FILE_TEST_EXISTS) && f->restarts == 1);
    g_free(t); teardown(f);
    f = mem_setup(6, "my.home"); CHECK("M08 foreign link", !symlink("/elsewhere/conf.json", f->mem_link)); start(f);
    t = g_file_read_link(f->mem_link, NULL); CHECK("M08 foreign link untouched", eq(t, "/elsewhere/conf.json") && !f->restarts); g_free(t); teardown(f);
    /* a failed restart is owed and retried, once */
    f = mem_setup(7, "my.home"); leftover(f); f->restart_fail = 1; start(f);
    CHECK("M09 first restart failed", f->restarts == 1 && no_keep(f) && g_file_test(owed_file(f), G_FILE_TEST_EXISTS));
    f->clock += 61; event(f, 'T', NULL); CHECK("M09 retried", f->restarts == 2);
    event(f, 'T', NULL); CHECK("M09 not again", f->restarts == 2); teardown(f);
    /* a restart 0.3.0 still owed, with nothing left on disk but the note */
    f = mem_setup(7, "my.home"); file(owed_file(f), "1\n"); start(f);
    CHECK("M10 the owed restart is done", f->restarts == 1 && !g_file_test(owed_file(f), G_FILE_TEST_EXISTS)); teardown(f);
    /* uninstall of Home Chooser */
    for (int major = 4; major <= 12; major++) {
        f = mem_setup(major, "my.home"); if (major <= 9) leftover(f); start(f);
        installed(f, HC_APP_ID, -1); watch_remove_tree(f->c.app_dir); event(f, 'A', "{}");
        CHECK("M12 uninstall ends clean", hc_watch_status(f->w) == 0);
        CHECK("M12 uninstall removes the keep list", no_keep(f) && !g_file_test(mark_file(f), G_FILE_TEST_EXISTS));
        CHECK("M12 uninstall: configd value cleared", !f->memvol && f->restarts == (major <= 9 ? 1 : 2));
        teardown(f);
    }
    /* unsupported or disabled */
    f = mem_setup(3, "my.home"); leftover(f); start(f); CHECK("M13 webOS 3: nothing", !f->restarts && !f->mem_gets && g_file_test(ours_file(f), G_FILE_TEST_EXISTS)); teardown(f);
    f = mem_setup(6, "my.home"); f->w->c.keep_launcher = FALSE; start(f); CHECK("M13 disabled: nothing", no_keep(f) && !f->restarts); teardown(f);
}
static void test_keep_configd(void) {
    for (int major = 10; major <= 12; major += 2) {
        Fixture *f = mem_setup(major, "my.home");
        start(f);
        CHECK("M20 volatile value is layer plus launcher", f->memvol && jarray_size(f->memvol) == 3 && arr_has(f->memvol, "com.webos.app.home") && arr_has(f->memvol, "com.webos.app.seniorhome") && arr_has(f->memvol, "my.home"));
        CHECK("M20 one write, one restart", f->mem_sets == 1 && f->restarts == 1);
        CHECK("M20 no file route", no_keep(f));
        char *mark = watch_read(mark_file(f)); CHECK("M20 marker names the launcher", eq(mark, "my.home\n")); g_free(mark);
        int sets = f->mem_sets;
        event(f, 'T', NULL); event(f, 'A', "{}");
        CHECK("M21 unchanged: no write, no restart", f->mem_sets == sets && f->restarts == 1);
        reboot(f);
        CHECK("M21 watcher restart with the value in place: nothing", f->mem_sets == sets && f->restarts == 1);
        /* configd selects its layers again */
        j_release(&f->memvol); f->memvol = NULL; event(f, 'T', NULL);
        CHECK("M22 dropped value written again", f->memvol && jarray_size(f->memvol) == 3 && f->restarts == 2 && f->mem_sets == sets + 1);
        /* the owner picks another launcher: the previous one leaves the list */
        file(f->w->choice_file, "other.home"); settings(f, "{\"home\":\"other.home\"}");
        CHECK("M23 changed choice replaces the id", f->memvol && jarray_size(f->memvol) == 3 && arr_has(f->memvol, "other.home") && !arr_has(f->memvol, "my.home") && f->restarts == 3);
        /* LG Home again */
        unlink(f->w->choice_file); event(f, 'S', "{\"returnValue\":true,\"settings\":{}}"); end_watch(f);
        CHECK("M24 volatile cleared (null), layer value is back", !f->memvol && f->restarts == 4);
        CHECK("M24 marker removed", !g_file_test(mark_file(f), G_FILE_TEST_EXISTS));
        teardown(f);
    }
    /* a persistent value masks the volatile one: no fight, no restart, no marker */
    char *t; Fixture *f = mem_setup(12, "my.home"); f->mem_masked = TRUE; start(f); event(f, 'T', NULL);
    CHECK("M25 masked: nothing restarts", f->restarts == 0 && !f->memvol);
    CHECK("M25 masked: the marker still names it", g_file_test(mark_file(f), G_FILE_TEST_EXISTS));
    CHECK("M25 masked: logged", logged(f, "masked")); teardown(f);
    /* the layer already lists it: nothing of ours to write or undo */
    f = mem_setup(12, "my.home"); jarray_append(f->memlayer, jstring_create("my.home")); start(f);
    CHECK("M26 already listed", f->mem_sets == 0 && f->restarts == 0);
    unlink(f->w->choice_file); event(f, 'S', "{\"returnValue\":true,\"settings\":{}}"); end_watch(f); CHECK("M26 undo does not touch it", f->mem_sets == 0 && f->restarts == 0);
    teardown(f);
    /* configd does not answer: never write blind */
    f = mem_setup(12, "my.home"); f->mem_get_fail = 1000; start(f);
    CHECK("M27 no read, no write", f->mem_sets == 0 && f->restarts == 0);
    f->mem_get_fail = 0; event(f, 'T', NULL); CHECK("M27 the ticker tries again", f->mem_sets == 1 && f->restarts == 1); teardown(f);
    /* configd that keeps dropping the value is not chased for ever */
    f = mem_setup(12, "my.home"); start(f);
    for (int i = 0; i < 10; i++) { j_release(&f->memvol); f->memvol = NULL; event(f, 'T', NULL); }
    CHECK("M28 bounded re-applies", f->mem_sets == 1 + 5 && f->restarts == 1 + 5); teardown(f);
    /* configd not ready at boot: retried soon, bounded */
    f = mem_setup(12, "my.home"); f->mem_get_fail = 2; start(f); pump();
    CHECK("M30 retried until configd answers", f->memvol && f->restarts == 1 && f->mem_sets == 1 && f->mem_gets >= 3);
    teardown(f);
    f = mem_setup(12, "my.home"); f->mem_get_fail = 1000; start(f); pump(); pump();
    CHECK("M30 retries are bounded", f->mem_gets == 1 + 5 && f->mem_sets == 0 && f->restarts == 0); teardown(f);
    /* a set upgraded from 9.x: our link and copy are removed once, nothing else */
    f = mem_setup(12, "my.home"); file(ours_file(f), "{}"); CHECK("M31 link", !symlink(ours_file(f), f->mem_link));
    start(f);
    CHECK("M31 old link and copy removed", no_keep(f)); CHECK("M31 only the configd restart", f->restarts == 1 && f->memvol); teardown(f);
    f = mem_setup(12, "my.home"); file(f->mem_link, "{\"mine\":true}"); file(ours_file(f), "{}"); start(f);
    t = watch_read(f->mem_link); CHECK("M31 a foreign file stays", eq(t, "{\"mine\":true}") && !g_file_test(ours_file(f), G_FILE_TEST_EXISTS)); g_free(t); teardown(f);
    f = mem_setup(12, NULL); file(ours_file(f), "{}"); CHECK("M31 link", !symlink(ours_file(f), f->mem_link));
    start(f); CHECK("M31 no choice: old link removed, no restart", no_keep(f) && f->restarts == 0); teardown(f);
    /* a stock home chosen on 10+ */
    f = mem_setup(12, STOCK); start(f); CHECK("M29 stock home: no write", f->mem_sets == 0 && f->restarts == 0); teardown(f);
}
static gboolean effective_has(Fixture *f, const char *id) { return arr_has(f->memvol ? f->memvol : f->memlayer, id); }
static void test_keep_review(void) {
    char *t;
    /* 1: written, but never read back: the marker names it, so the undo takes it away */
    Fixture *f = mem_setup(12, "my.home"); f->mem_fail_after_set = 1000; start(f); pump();
    t = watch_read(mark_file(f)); CHECK("R01 marker written before the write", t && strstr(t, "my.home")); g_free(t);
    CHECK("R01 value is in configd, no restart yet", f->memvol && f->restarts == 0);
    f->mem_get_fail = 0; f->mem_fail_after_set = 0; lg_home(f); end_watch(f);
    CHECK("R01 undo clears what was written", !f->memvol && f->restarts == 1 && !g_file_test(mark_file(f), G_FILE_TEST_EXISTS)); teardown(f);
    /* 1: the read-back shows it later: confirmed, one restart */
    f = mem_setup(12, "my.home"); f->mem_fail_after_set = 2; start(f); pump();
    CHECK("R01 confirmed by a later read: one restart", f->memvol && f->restarts == 1 && eq(f->w->mem_id, "my.home")); teardown(f);
    /* 1: masked: the marker still names it */
    f = mem_setup(12, "my.home"); f->mem_masked = TRUE; start(f);
    t = watch_read(mark_file(f)); CHECK("R01 masked: marker kept", t && strstr(t, "my.home")); g_free(t);
    CHECK("R01 masked: no restart", f->restarts == 0); lg_home(f); end_watch(f);
    CHECK("R01 masked: undo drops the marker, no restart", !g_file_test(mark_file(f), G_FILE_TEST_EXISTS) && f->restarts == 0); teardown(f);
    /* 2: A to B where B is already listed: A leaves */
    f = mem_setup(12, "my.home"); jarray_append(f->memlayer, jstring_create("other.home")); start(f);
    CHECK("R02 A listed", effective_has(f, "my.home") && f->restarts == 1);
    file(f->w->choice_file, "other.home"); settings(f, "{\"home\":\"other.home\"}");
    CHECK("R02 A is off the list", !effective_has(f, "my.home") && effective_has(f, "other.home") && f->restarts == 2);
    CHECK("R02 marker gone", !g_file_test(mark_file(f), G_FILE_TEST_EXISTS)); teardown(f);
    /* 3: a restart that always fails is bounded, with backoff */
    f = mem_setup(6, "my.home"); leftover(f); f->restart_fail = 1000; start(f);
    CHECK("R03 first attempt", f->restarts == 1);
    for (int i = 0; i < 5; i++) event(f, 'A', "{}");
    CHECK("R03 backoff: nothing at once", f->restarts == 1);
    for (int i = 0; i < 20; i++) { f->clock += 1000; event(f, 'T', NULL); event(f, 'A', "{}"); }
    CHECK("R03 at most 5 attempts", f->restarts == 5);
    CHECK("R03 given up once in the log", log_count(f, "not trying again") == 1);
    CHECK("R03 still owed on disk", g_file_test(path(f, f->c.state_dir, "keep-restart"), G_FILE_TEST_EXISTS)); teardown(f);
    /* 3: the backoff drives its own timer, not the 300 s check or an app event */
    f = mem_setup(6, "my.home"); leftover(f); f->restart_fail = 1000; f->w->c.mem_backoff_s = 0; start(f); pump(); pump(); pump(); pump(); pump(); pump();
    CHECK("R03 timer retries on its own, within the cap", f->restarts == 5); teardown(f);
    f = mem_setup(6, "my.home"); leftover(f); f->restart_fail = 1000; start(f);
    CHECK("R03 a timer is armed for 60 s", f->restarts == 1 && f->w->mem_restart_source && f->w->mem_restart_delay_ms == 60000);
    f->clock += 61; event(f, 'T', NULL);
    CHECK("R03 then 120 s", f->restarts == 2 && f->w->mem_restart_delay_ms == 120000);
    f->restart_fail = 0; f->clock += 130; event(f, 'T', NULL);
    CHECK("R03 success cancels the timer", f->restarts == 3 && !f->w->mem_restart_source); teardown(f);
    /* 3: an undo whose restart fails is owed to the next watcher, which does it once */
    for (int major = 6; major <= 12; major += 6) {
        f = mem_setup(major, "my.home"); start(f); CHECK("R04 set up", f->restarts == (major <= 9 ? 0 : 1));
        if (major <= 9) { leftover(f); f->restarts = 1; } /* the same count on both: one restart behind them */
        f->restart_fail = 1000; lg_home(f); end_watch(f);
        CHECK("R04 undo restart failed", f->restarts == 2 && no_keep(f) && g_file_test(path(f, f->c.state_dir, "keep-restart"), G_FILE_TEST_EXISTS));
        f->restart_fail = 0; hc_watch_free(f->w); new_watch(f, TRUE); start(f);
        CHECK("R04 the next watcher restarts once", f->restarts == 3 && !g_file_test(path(f, f->c.state_dir, "keep-restart"), G_FILE_TEST_EXISTS));
        hc_watch_free(f->w); new_watch(f, TRUE); start(f);
        CHECK("R04 and not again", f->restarts == 3); teardown(f);
    }
    /* 4: a boot on 10+ finds no volatile value: not a drop, no reapply used */
    f = mem_setup(12, "my.home"); start(f);
    j_release(&f->memvol); f->memvol = NULL; reboot(f);
    CHECK("R05 written again", f->memvol && f->restarts == 2);
    CHECK("R05 no reapply used", f->w->mem_reapplies == 0 && !log_count(f, "dropped our")); teardown(f);
    /* 5: only an app SAM confirms as installed is added */
    for (int major = 6; major <= 12; major += 6) {
        f = mem_setup(major, "unknown.app"); start(f);
        CHECK("R06 unknown app: nothing added", no_keep(f) && f->restarts == 0 && f->mem_sets == 0);
        settings(f, "{\"home\":\"unknown.app\"}"); event(f, 'T', NULL);
        CHECK("R06 still nothing on settings and ticker", no_keep(f) && f->restarts == 0 && f->mem_sets == 0); teardown(f);
        f = mem_setup(major, "my.home"); f->silent = 1; start(f);
        CHECK("R06 no answer from SAM: nothing added", no_keep(f) && f->restarts == 0 && f->mem_sets == 0); teardown(f);
    }
    /* 9: another component's volatile value survives the undo */
    f = mem_setup(12, "my.home"); start(f);
    jarray_append(f->memvol, jstring_create("other.vol")); lg_home(f); end_watch(f);
    CHECK("R08 ours is off, the other value stays", f->memvol && effective_has(f, "other.vol") && !effective_has(f, "my.home") && effective_has(f, "com.webos.app.home")); teardown(f);
    /* 10: how memchute is restarted: systemctl, else initctl restart then start, else nothing to run */
    for (int variant = 0; variant < 4; variant++) {
        f = mem_setup(6, "my.home"); leftover(f);
        char *dir = g_path_get_dirname(f->mem_link), *sc = g_build_filename(dir, "systemctl", NULL), *ic = g_build_filename(dir, "initctl", NULL);
        char *scs = g_strdup_printf("%s/none %s", dir, sc);
        if (variant == 0) { file(sc, "#!/bin/sh\n"); chmod(sc, 0755); }
        if (variant == 1 || variant == 2) { file(ic, "#!/bin/sh\n"); chmod(ic, 0755); }
        f->w->ops.restart = NULL; f->w->ops.exec = fake_exec; f->w->c.systemctl = scs; f->w->c.initctl = ic;
        if (variant == 2) f->exec_fail = 1;
        start(f);
        char *want = variant == 0 ? g_strdup_printf("%s,restart,memchute;", sc) : variant == 1 ? g_strdup_printf("%s,restart,memchute;", ic)
            : variant == 2 ? g_strdup_printf("%s,restart,memchute;%s,start,memchute;", ic, ic) : g_strdup("");
        CHECK("R09 command selection", eq(f->execs->str, want));
        gboolean owed = g_file_test(path(f, f->c.state_dir, "keep-restart"), G_FILE_TEST_EXISTS);
        CHECK("R09 owed only when no command exists", owed == (variant == 3));
        if (variant == 3) CHECK("R09 says why", logged(f, "neither systemctl nor initctl"));
        g_free(want); g_free(dir); g_free(sc); g_free(ic); g_free(scs); teardown(f);
    }
}
static void test_end_log(void) {
    Fixture *f=setup(8,"my.home"); start(f); event(f,'a',NULL); event(f,'f',NULL); event(f,'l',NULL);
    CHECK("W07 auxiliary streams degrade",hc_watch_status(f->w)==-1); event(f,'s',NULL); CHECK("W07 settings loss restart",hc_watch_status(f->w)==1);
    int before=f->preload_on; hc_watch_free(f->w); CHECK("W19 failure no preload undo",f->preload_on==before);
    HCWatchOps ops={.call=fake_call,.context=f}; f->w=hc_watch_new(&f->c,&ops); teardown(f);
    f=setup(8,"my.home"); GString *s=g_string_new(NULL); for(int i=0;i<400;i++)g_string_append_printf(s,"old line %d padding padding padding\n",i);
    file(f->c.log,s->str); g_string_free(s,TRUE); f->w->c.log_max=2000; watch_log(f->w,"trim now");
    char *log=watch_read(f->c.log); CHECK("W20 last 200 lines",strstr(log,"old line 399") && !strstr(log,"old line 0 ")); g_free(log); teardown(f);
}
/* G30-G34: 6-9, full-screen launcher: launched before the stock Home close. */
#define LAUNCHED_CLOSED "launch:my.home close:com.webos.app.home "
static Fixture *first_setup(int major, const char *front) {
    Fixture *f = setup(major, "my.home"); proc_setup(f); f->home_pid = "100"; f->foreground = front;
    f->w->c.gate_settle_ms = 100000; return f;
}
static void test_gate_first(void) {
    Fixture *f;
    for (int major = 6; major <= 9; major++) for (int home = 0; home <= 1; home++) {
        f = first_setup(major, home ? STOCK : ""); start(f);
        CHECK("G30 launcher launched, then stock Home closed", eq(f->order->str, LAUNCHED_CLOSED) && !f->w->gate_pending && !f->w->gate_shown_source);
        CHECK("G30 nothing kept once closed", !f->w->gate_launched && eq(f->w->gate_settle_launcher, "my.home"));
        event(f, 'A', "{}"); CHECK("G30 once", f->launcher_launches == 1 && f->closes == 1); teardown(f);
    }
    f = first_setup(7, LIVETV); start(f);
    CHECK("G30 another app in front: closed, nothing launched", eq(f->order->str, "close:com.webos.app.home ")); teardown(f);
    f = first_setup(7, NULL); start(f);
    CHECK("G30 foreground unknown: closed, nothing launched", eq(f->order->str, "close:com.webos.app.home ")); teardown(f);
    f = first_setup(7, ""); f->home_pid = NULL; start(f);
    CHECK("G30 Home not running: nothing launched", !f->order->len); teardown(f);
    f = first_setup(7, ""); f->home_pid = "200"; start(f);
    CHECK("G30 the gate's own process: nothing launched or closed", !f->order->len); teardown(f);
    f = first_setup(7, ""); f->close_dead = 1; start(f);
    CHECK("G30 a retried close does not launch again", f->launcher_launches == 1 && f->closes == 2 && !f->w->gate_pending); teardown(f);
    /* G31: noSplash waits for the launcher to be in front. */
    f = first_setup(7, ""); f->no_splash = TRUE; f->w->c.gate_shown_ms = 100000; start(f);
    CHECK("G31 noSplash: launched, not closed yet", eq(f->order->str, "launch:my.home ") && f->w->gate_pending && f->w->gate_shown_source && !f->w->gate_source);
    front(f, STOCK); front(f, "netflix"); event(f, 'A', "{}");
    CHECK("G31 other apps and syncs do not end the wait", !f->closes && f->w->gate_shown_source && f->launcher_launches == 1);
    f->foreground = "my.home"; front(f, "my.home");
    CHECK("G31 in front: closed", eq(f->order->str, LAUNCHED_CLOSED) && !f->w->gate_pending && !f->w->gate_shown_source); teardown(f);
    f = first_setup(7, ""); f->no_splash = TRUE; f->launch_fronts = TRUE; start(f);
    CHECK("G31 in front at once: no wait", eq(f->order->str, LAUNCHED_CLOSED) && !f->w->gate_shown_source); teardown(f);
    f = first_setup(7, ""); f->no_splash = TRUE; f->w->c.gate_shown_ms = 60; start(f);
    CHECK("G32 waiting", !f->closes && f->w->gate_shown_source);
    spin(200);
    CHECK("G32 never in front: closed after the timeout", eq(f->order->str, LAUNCHED_CLOSED) && !f->w->gate_shown_source && logged(f, "not reported in front after 60 ms")); teardown(f);
    f = first_setup(7, ""); f->no_splash = TRUE; f->w->c.gate_shown_ms = 60; start(f);
    installed(f, "my.home", -1); event(f, 'A', "{}"); spin(200);
    CHECK("G32 unmount cancels the wait", !f->closes && !f->w->gate_shown_source && !f->w->gate_launched); teardown(f);
    f = first_setup(7, ""); f->no_splash = TRUE; f->launch_fail = 2; f->w->c.gate_shown_ms = 100000; start(f);
    CHECK("G32 noSplash, no launch reply: still waits", !f->closes && f->w->gate_shown_source); teardown(f);
    /* G33: a refused launch keeps the earlier path. */
    for (int splash = 0; splash <= 1; splash++) {
        f = first_setup(7, ""); f->launch_fail = 1; f->no_splash = splash; f->w->c.gate_settle_ms = 0; start(f);
        CHECK("G33 refused: closed at once, then the settle check launches the home id",
            eq(f->order->str, LAUNCHED_CLOSED "launch:com.webos.app.home ") && !f->w->gate_shown_source);
        teardown(f);
    }
    /* G34: the settle check while the launched launcher is still loading. */
    f = first_setup(7, ""); f->launcher_running = TRUE; f->w->c.gate_settle_ms = 150; f->w->c.gate_stopped_ms = 0; hc_watch_start(f->w);
    event(f, 'L', STOCK_EVENT("stop"));
    CHECK("G34 launcher running, nothing in front: not yet", !f->launches && f->w->gate_settle_source);
    spin(350); CHECK("G34 still nothing at the deadline: launched", f->launches == 1 && !f->w->gate_settle_source); teardown(f);
    f = first_setup(7, ""); f->launcher_running = TRUE; f->w->c.gate_settle_ms = 150; f->w->c.gate_stopped_ms = 0; hc_watch_start(f->w);
    event(f, 'L', STOCK_EVENT("stop")); f->foreground = "my.home"; spin(350);
    CHECK("G34 it came to the front: nothing more", !f->launches && !f->w->gate_settle_source); teardown(f);
    /* Overlay launcher: as before. */
    f = first_setup(7, LIVETV); g_hash_table_insert(f->windows, "my.home", "overlay"); f->no_splash = TRUE; start(f);
    CHECK("G30 overlay: closed with no launch, no wait", eq(f->order->str, "close:com.webos.app.home ") && !f->w->gate_shown_source); teardown(f);
    CHECK("G32 the shipped wait is bounded", hc_watch_config().gate_shown_ms > 0 && hc_watch_config().gate_shown_ms <= 10000);
}
int main(int argc,char **argv) {
    if(argc!=2 && argc!=3)return 2;
    base=argv[1]; known_stock=argc>2?argv[2]:NULL; setbuf(stdout,NULL);
    test_choices(); test_record(); test_backoff(); test_profiles(); test_idle_app();test_remove_return(); test_stock_variant(); test_baked(); test_unknown_shape(); test_uninstall(); test_leftover(); test_restore_races(); test_notifications(); test_preload_close(); test_gate(); test_gate_close(); test_gate_relaunch(); test_gate_ran(); test_gate_exit(); test_last_input(); test_previous(); test_gate_overlay(); test_gate_first(); test_key_follow(); test_webos40(); test_keep_file(); test_preload_after_restart(); test_keep_file_edges(); test_keep_configd(); test_keep_review(); test_end_log();
    printf("%u passed, %u failed (native watcher)\n",checks-failures,failures); return failures?1:0;
}
