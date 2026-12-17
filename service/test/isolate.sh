#!/bin/sh
# Runs a test command with no way to reach the host: usage isolate.sh WORKDIR COMMAND [ARGS...]
# The tests run ARM programs through qemu-user against a firmware root, which has its own systemctl and
# friends; a path left at its default can make one of them talk to this machine's D-Bus (polkit prompts).
# So the command runs under bubblewrap, required: new namespaces (no network), no /run (no system bus),
# the file system read-only except WORKDIR and a private /tmp. When bubblewrap is missing or does not
# work the test fails, it is never run unisolated.
work=$1; shift
mkdir -p "$work" || exit 1
if ! command -v bwrap >/dev/null 2>&1 || ! bwrap --unshare-all --ro-bind / / true 2>/dev/null; then
	echo "isolate.sh: bubblewrap (bwrap) is missing or cannot create namespaces here; the service tests need it: install bubblewrap (apt install bubblewrap)" >&2
	exit 1
fi
exec bwrap --die-with-parent --unshare-all --ro-bind / / --dev /dev --proc /proc \
	--tmpfs /run --tmpfs /tmp --bind "$work" "$work" "$@"
