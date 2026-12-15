#!/bin/sh

test_description='Test that diod rejects bad listen and numeric options

Each case should make diod exit with an error at startup, before it
starts serving, rather than hang, wrap a value, or damage a file.
'

. `dirname $0`/sharness.sh

xdir=$SHARNESS_TRASH_DIRECTORY/x
sockdir=$(mktemp -d --tmpdir diodtest.XXXXXXXXXX) || exit 1

# Old versions of diod hang on some of these, so kill it if needed.
diod_fails() {
	test_expect_code 1 timeout -s KILL 10 $PATH_DIOD --config-file=/dev/null --no-auth \
	    --export=$xdir "$@" 2>err.out
}

test_expect_success 'create export directory' '
	mkdir -p $xdir
'

test_expect_success '--listen does not remove a regular file' '
	echo precious >$sockdir/file &&
	diod_fails --listen=$sockdir/file &&
	test_grep "not a socket" err.out &&
	test "$(cat $sockdir/file)" = precious
'

test_expect_success '--listen rejects a unix socket path that is too long' '
	diod_fails --listen=$sockdir/$(printf "x%.0s" $(seq 120)) &&
	test_grep "too long" err.out
'

test_expect_success '--listen rejects host without a port' '
	diod_fails --listen=[::1] &&
	diod_fails --listen=localhost: &&
	test_grep "invalid listen address" err.out
'

test_expect_success 'a listen address that fails stops diod' '
	diod_fails --listen=$sockdir/sock --listen=/nonexistent/dir/sock &&
	test_grep "failed to set up listener" err.out
'

test_expect_success '--nwthreads rejects zero and non-numbers' '
	diod_fails --listen=$sockdir/sock --nwthreads=0 &&
	diod_fails --listen=$sockdir/sock --nwthreads=foo &&
	diod_fails --listen=$sockdir/sock --nwthreads=4x &&
	test_grep "invalid number" err.out
'

test_expect_success '--runas-uid rejects values that would wrap' '
	diod_fails --listen=$sockdir/sock --runas-uid=4294967296 &&
	diod_fails --listen=$sockdir/sock --runas-uid=4294967295 &&
	diod_fails --listen=$sockdir/sock --runas-uid=-1 &&
	test_grep "invalid number" err.out
'

# Bracketed IPv6 addresses need their own parsing, so check that one
# actually works.  Skip if this host has no IPv6 loopback.
# diod exits at once if it cannot bind the address, so if it is still
# running after a short wait, the address is usable.
port=$((49152 + $$ % 16000))
mkdir -p $xdir
$PATH_DIOD --config-file=/dev/null --no-auth --export=$xdir \
    --listen=[::1]:$port 2>/dev/null &
probe=$!
sleep 1
if kill $probe 2>/dev/null; then
	test_set_prereq IPV6
fi
wait $probe 2>/dev/null

test_expect_success IPV6 '--listen accepts a bracketed IPv6 address' '
	diod_start --no-auth --runas-uid=$(id -u) --export=$xdir \
	    --listen=[::1]:$port &&
	test_grep "Listening on ::1:$port" diod.log &&
	$PATH_DIODCLI -s [::1]:$port -a $xdir ls &&
	diod_term $DIOD_SOCKET
'

test_expect_success 'clean up' '
	rm -rf $sockdir
'

test_done
