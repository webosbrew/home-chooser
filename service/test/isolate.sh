#!/bin/sh
# Runs a test command with no way to reach the host: usage isolate.sh WORKDIR COMMAND [ARGS...]
# The tests run ARM programs through qemu-user against a firmware root, which has its own systemctl and
# friends; a path left at its default can make one of them talk to this machine's D-Bus (polkit prompts).
# So the command runs in new namespaces: no network, no /run (no system bus), the file system read-only
# except WORKDIR and a private /tmp. bubblewrap is used when it works; else unshare with user, net and
# mount namespaces, which hides /run and the network but leaves files writable (HC_TEST_ISOLATION=weak).
# When neither works the test is skipped (exit 77), never run unisolated.
work=$1; shift
mkdir -p "$work" || exit 1
if command -v bwrap >/dev/null 2>&1 && bwrap --unshare-all --ro-bind / / true 2>/dev/null; then
	HC_TEST_ISOLATION=strong exec bwrap --die-with-parent --unshare-all --ro-bind / / --dev /dev --proc /proc \
		--tmpfs /run --tmpfs /tmp --bind "$work" "$work" --setenv HC_TEST_ISOLATION strong "$@"
fi
if command -v unshare >/dev/null 2>&1 && unshare --user --map-root-user --net --mount true 2>/dev/null; then
	HC_TEST_ISOLATION=weak exec unshare --user --map-root-user --net --mount --kill-child sh -c \
		'mount -t tmpfs tmpfs /run && exec "$@"' isolate "$@"
fi
echo "isolate.sh: neither bwrap nor unshare (user, net, mount namespaces) works here; test skipped, install bubblewrap" >&2
exit 77
