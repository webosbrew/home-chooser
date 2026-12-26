/* SPDX-License-Identifier: Apache-2.0 */
/* Interpose on the SAM service registration in webOS 11.0.0-6604. SAM's root
 * launch callback parses LSMessageGetPayload synchronously before handing off
 * its launch task. The callback still receives the hub's original LSMessage. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <syslog.h>
#include <unistd.h>
#include <glib.h>
#include <luna-service2/lunaservice.h>
#include "json.h"
#include "policy.h"

#ifndef HC_SAM_RUNTIME_DIR
#define HC_SAM_RUNTIME_DIR "/tmp/homechooser-runtime"
#endif
#ifndef HC_SAM_STATE_DIR
#define HC_SAM_STATE_DIR HC_STATE_DIR
#endif
#ifndef HC_SAM_APP_ROOTS
/* ApplicationPaths in the device firmware's /etc/palm/sam-conf.json. */
#define HC_SAM_APP_ROOTS "/media/developer/apps/usr/palm/applications", \
	"/media/cryptofs/apps/usr/palm/applications", "/media/system/apps/usr/palm/applications", \
	"/usr/palm/applications", "/mnt/otycabi/usr/palm/applications", "/mnt/otncabi/usr/palm/applications", \
	"/media/asl/cryptofs/apps/usr/palm/applications", "/media/asl/nocryptofs/apps/usr/palm/applications", \
	"/media/commerDeveloper/apps/usr/palm/applications", "/media/alias/apps/usr/palm/applications", \
	"/tmp/alias/apps/usr/palm/applications"
#endif
#ifdef HC_SAM_TEST_OWNER
#define STATE_OWNER (geteuid())
#else
#define STATE_OWNER 0
#endif

#define EXPORTED __attribute__((visibility("default")))
enum { MAX_METHODS = 256, CHOICE_SIZE = 132, MAX_JSON_SIZE = 65536 };

static bool (*register_category)(LSHandle *, const char *, LSMethod *, LSSignal *, LSProperty *, LSError *);
static const char *(*get_payload)(LSMessage *);
static _Atomic(LSMethodFunction) launch_method;
static _Atomic(LSHandle *) launch_handle;

typedef struct {
	LSMessage *message;
	const char *payload;
} PayloadScope;

static _Thread_local PayloadScope scope;

__attribute__((constructor)) static void resolve_ls2(void)
{
	register_category = dlsym(RTLD_NEXT, "LSRegisterCategory");
	get_payload = dlsym(RTLD_NEXT, "LSMessageGetPayload");
}

static bool equal(const char *a, const char *b) { return a && strcmp(a, b) == 0; }

static bool member_eq(jvalue_ref obj, const char *key, const char *expected)
{
	jvalue_ref value = jobject_get(obj, key_buf(key));
	if (!jis_string(value)) return false;
	raw_buffer raw = jstring_get_fast(value);
	return raw.m_len == strlen(expected) && memcmp(raw.m_str, expected, raw.m_len) == 0;
}

static bool safe_state(const struct stat *st)
{
	return st->st_uid == STATE_OWNER && !(st->st_mode & 022);
}

static bool read_regular(int dir, const char *name, char *buf, size_t size, bool trusted)
{
	int fd = openat(dir, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	if (fd < 0) return false;
	struct stat st;
	bool valid = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 &&
		(uintmax_t)st.st_size < size && (!trusted || safe_state(&st));
	size_t len = 0;
	while (valid && len < size) {
		ssize_t got = read(fd, buf + len, size - len);
		if (!got) break;
		if (got > 0) len += (size_t)got;
		else if (errno != EINTR) valid = false;
	}
	close(fd);
	if (!valid || !len || len == size || memchr(buf, '\0', len)) return false;
	buf[len] = '\0';
	return true;
}

static bool read_choice(const char *dir, const char *name, char choice[CHOICE_SIZE])
{
	int fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0) return false;
	struct stat st;
	bool read = fstat(fd, &st) == 0 && safe_state(&st) && read_regular(fd, name, choice, CHOICE_SIZE, true);
	close(fd);
	if (!read) return false;
	g_strstrip(choice);
	return hc_app_id_ok(choice) && !equal(choice, ".") && !equal(choice, "..");
}

static bool installed(const char *id)
{
	static const char *const roots[] = {HC_SAM_APP_ROOTS};
	for (size_t i = 0; i < G_N_ELEMENTS(roots); ++i) {
		g_autofree char *path = g_build_filename(roots[i], id, NULL);
		int dir = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
		if (dir < 0) continue;
		g_autofree char *info = g_malloc(MAX_JSON_SIZE);
		bool read = read_regular(dir, "appinfo.json", info, MAX_JSON_SIZE, false);
		close(dir);
		if (!read) continue;
		jvalue_ref app = parse_object(info);
		bool match = app && member_eq(app, "id", id);
		j_release(&app);
		if (match) return true;
	}
	return false;
}

static bool system_launch(LSMessage *message, jvalue_ref payload)
{
	const char *sender = LSMessageGetSenderServiceName(message);
	jvalue_ref only = jobject_get(payload, key_buf("preloadOnly"));
	bool preload_only = false;
	/* Preload modes are from the firmware's applicationManager.launch.schema.
	 * SAM's LS2 role includes the aliases below. Launches within SAM bypass this callback. */
	return (jis_boolean(only) && jboolean_get(only, &preload_only) == CONV_OK && preload_only) ||
		member_eq(payload, "preload", "full") || member_eq(payload, "preload", "semi-full") ||
		member_eq(payload, "preload", "partial") || member_eq(payload, "preload", "minimal") ||
		member_eq(payload, "preload", "criu") ||
		equal(sender, "com.webos.service.preloadmanager") || equal(sender, HC_LUNA_IDENTITY) ||
		equal(sender, "com.webos.service.applicationmanager") || equal(sender, "com.webos.service.applicationManager") ||
		equal(sender, "com.webos.service.systemmanager");
}

static void log_route(const char *reason, const char *id)
{
	syslog(LOG_INFO, "HomeChooser DIRECT_HOME_LAUNCH %s %s", reason, id);
}

static const char *redirect(LSMessage *message, jvalue_ref payload)
{
	char active[CHOICE_SIZE], choice[CHOICE_SIZE];
	const char *reason = "disabled";
	if (system_launch(message, payload)) return NULL;
	if (read_choice(HC_SAM_RUNTIME_DIR, "direct-launch", active)) {
		reason = "choice unavailable";
		if (read_choice(HC_SAM_STATE_DIR, "home", choice) && equal(choice, active) &&
		    !equal(choice, HC_STOCK_HOME_ID) && !equal(choice, "com.webos.app.fullhome") && !equal(choice, HC_APP_ID)) {
			reason = "launcher unavailable";
			if (installed(choice)) {
				reason = "encoding failed";
				if (jobject_set(payload, key_buf("id"), jstring_create(choice))) {
					const char *replacement = jvalue_stringify(payload);
					if (replacement) {
						log_route("redirect", choice);
						return replacement;
					}
				}
			}
		}
	}
	log_route(reason, HC_STOCK_HOME_ID);
	return NULL;
}

static bool launch(LSHandle *handle, LSMessage *message, void *context)
{
	LSMethodFunction original = atomic_load(&launch_method);
	if (atomic_load(&launch_handle) != handle) return original(handle, message, context);
	const char *raw = get_payload(message);
	jvalue_ref payload = raw && strnlen(raw, MAX_JSON_SIZE) < MAX_JSON_SIZE ? parse_object(raw) : NULL;
	const char *replacement = payload && member_eq(payload, "id", HC_STOCK_HOME_ID) ? redirect(message, payload) : NULL;
	PayloadScope previous = scope;
	scope = (PayloadScope){ message, replacement };
	bool result = original(handle, message, context);
	scope = previous;
	j_release(&payload);
	return result;
}

EXPORTED const char *LSMessageGetPayload(LSMessage *message)
{
	if (scope.payload && scope.message == message) return scope.payload;
	return get_payload ? get_payload(message) : NULL;
}

EXPORTED bool LSRegisterCategory(LSHandle *handle, const char *category, LSMethod *methods,
	LSSignal *signals, LSProperty *properties, LSError *error)
{
	if (!register_category) return false;
	if (get_payload && handle && methods && (!category || equal(category, "/")) &&
	    equal(LSHandleGetName(handle), HC_LUNA_IDENTITY)) {
		size_t count = 0;
		int index = -1;
		for (; count < MAX_METHODS && methods[count].name; ++count)
			if (equal(methods[count].name, "launch")) index = (int)count;
		if (index >= 0 && count < MAX_METHODS && methods[index].function) {
			LSMethodFunction expected = NULL;
			if (atomic_compare_exchange_strong(&launch_method, &expected, methods[index].function) ||
			    expected == methods[index].function) {
				LSMethod copy[MAX_METHODS];
				memcpy(copy, methods, (count + 1) * sizeof(*copy));
				copy[index].function = launch;
				bool registered = register_category(handle, category, copy, signals, properties, error);
				/* LS2 can retain the local method after a hub publish failure.
				 * Keep its original callback and redirect only after a successful registration. */
				if (registered) atomic_store(&launch_handle, handle);
				return registered;
			}
		}
	}
	return register_category(handle, category, methods, signals, properties, error);
}
