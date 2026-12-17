#!/bin/sh
# Run inside isolate.sh: what the qemu tests must not be able to reach.
work=$1; rc=0
fail() { echo "isolation check failed: $*" >&2; rc=1; }
[ ! -e /run/dbus/system_bus_socket ] || fail "the system bus socket is visible"
[ ! -e /var/run/dbus/system_bus_socket ] || [ -L /var/run ] || fail "the system bus socket is visible via /var/run"
[ "$(awk 'NR>2 {sub(":","",$1); print $1}' /proc/net/dev | tr -d ' \n')" = lo ] || fail "a network interface other than lo"
touch "$work/.isolation-probe" 2>/dev/null && rm -f "$work/.isolation-probe" || fail "the work directory is not writable"
if [ "$HC_TEST_ISOLATION" = strong ]; then
	probe="$HOME/.hc-isolation-probe-$$"
	if touch "$probe" 2>/dev/null; then rm -f "$probe"; fail "a file under \$HOME could be written"; fi
	if touch /etc/hc-isolation-probe-$$ 2>/dev/null; then rm -f /etc/hc-isolation-probe-$$; fail "/etc is writable"; fi
else
	echo "weak isolation (no bubblewrap): files are not write-protected" >&2
fi
exit $rc
