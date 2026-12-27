/* SPDX-License-Identifier: Apache-2.0 */
#ifndef HC_PROC_H
#define HC_PROC_H
#include <glib.h>

/* After fork: inherit the process group, reset signals, die with the parent. */
void child_setup(void *parent_pid);

/* Bounded argv execution; -1 spawn failure, -2 timeout. See proc.c for stream completion. */
int run_argv(const char *const *argv, int timeout_s, GString *out, GString *err, int (*done)(const char *));

/* Fire and forget: argv runs from a grandchild in its own session, reparented to init, stdio on /dev/null;
 * alarm() bounds its life. No reply, no exit status. FALSE: not spawned. */
gboolean run_detached(const char *const *argv, unsigned alarm_s);
#endif
