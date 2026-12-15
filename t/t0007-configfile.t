#!/bin/sh

test_description='Test diod startup with a lua config file

The other tests all run diod with --config-file=/dev/null so that they
work when diod is built with --disable-config.  Exercise a populated
config file here instead, so that config file support has end to end
coverage in exactly one place.
'

. `dirname $0`/sharness.sh

if ! test_have_prereq CONFIG; then
	skip_all='diod was configured with --disable-config'
	test_done
fi

exportdir=$SHARNESS_TRASH_DIRECTORY/export
rodir=$SHARNESS_TRASH_DIRECTORY/ro

# diod refuses a config file if any directory above it could let someone
# else replace it.  The trash directory is under the build tree, whose
# parents may be owned by another user (e.g. in a CI container), so keep
# config files in a private directory under /tmp instead.
confdir=$(mktemp -d /tmp/diod-t0007.XXXXXX) || exit 1

test_expect_success 'create export directories' '
	mkdir -p $exportdir $rodir &&
	echo TESTING >$exportdir/file &&
	echo TESTING >$rodir/file
'

test_expect_success 'create config file' '
	cat >$confdir/diod.conf <<-EOT
	nwthreads = 4
	auth_required = 0
	exportopts = "noauth"
	exports = {
	    "ctl",
	    "$exportdir",
	    { path="$rodir", opts="ro" },
	}
	EOT
'

test_expect_success 'start diod with config file' '
	diod_start --config-file=$confdir/diod.conf \
	    --runas-uid=$(id -u)
'

test_expect_success 'auth_required from the config file took effect' '
	test_grep "No authentication is required" diod.log
'

test_expect_success 'ctl export from config file is accessible' '
	$PATH_DIODCLI --aname=ctl read exports >exports.out &&
	test_grep "$exportdir" exports.out &&
	test_grep "$rodir" exports.out
'

# exportopts establishes a default that a per-export opts attribute
# overrides, for both the string and table forms of an exports entry.
test_expect_success 'exportopts applies to a string form export' '
	test_grep "$exportdir noauth" exports.out
'

test_expect_success 'per-export opts overrides exportopts' '
	test_grep "$rodir ro" exports.out
'

test_expect_success 'export from config file can be read' '
	echo TESTING >cat.exp &&
	$PATH_DIODCLI --aname=$exportdir read /file >cat.out &&
	test_cmp cat.exp cat.out
'

test_expect_success 'export from config file can be written' '
	echo HELLO | $PATH_DIODCLI --aname=$exportdir write /file2 &&
	echo HELLO >write.exp &&
	test_cmp write.exp $exportdir/file2
'

test_expect_success 'read-only export can be read' '
	echo TESTING >rocat.exp &&
	$PATH_DIODCLI --aname=$rodir read /file >rocat.out &&
	test_cmp rocat.exp rocat.out
'

test_expect_success 'ro export option from config file is enforced' '
	echo HELLO >rowrite.in &&
	test_must_fail $PATH_DIODCLI --aname=$rodir write /file2 \
	    <rowrite.in 2>rowrite.err &&
	test_grep "Read-only file system" rowrite.err
'

test_expect_success 'a path not in the config file cannot be attached' '
	test_must_fail $PATH_DIODCLI --aname=/tmp read /file 2>noexp.err &&
	test_grep "Operation not permitted" noexp.err
'

test_expect_success 'stop diod' '
	diod_term $DIOD_SOCKET
'

# A listener that cannot be set up makes diod exit right after it has
# opened the log, so the error message shows where logging went.
test_expect_success 'logdest from the config file is used' '
	cat >$confdir/logdest.conf <<-EOT &&
	logdest = "$SHARNESS_TRASH_DIRECTORY/conf.log"
	auth_required = 0
	listen = { "/nonexistent/dir/sock" }
	exports = { "$exportdir" }
	EOT
	test_must_fail $PATH_DIOD --config-file=$confdir/logdest.conf \
	    2>logdest.err &&
	test_grep "failed to set up listener" conf.log &&
	test_must_fail test_grep "failed to set up listener" logdest.err
'

test_expect_success 'diod fails on a config file with nwthreads = 0' '
	cat >$confdir/nwthreads.conf <<-EOT &&
	nwthreads = 0
	exports = { "$exportdir" }
	EOT
	test_must_fail $PATH_DIOD --config-file=$confdir/nwthreads.conf \
	    --listen=$SHARNESS_TRASH_DIRECTORY/nosuchsock 2>nwthreads.err &&
	test_grep "nwthreads must be at least 1" nwthreads.err
'

test_expect_success 'diod fails on a config file with a syntax error' '
	cat >$confdir/bad.conf <<-EOT &&
	exports = { "$exportdir" }
	this is not lua
	EOT
	test_must_fail $PATH_DIOD --foreground \
	    --config-file=$confdir/bad.conf \
	    --listen=$SHARNESS_TRASH_DIRECTORY/nosuchsock 2>bad.err &&
	test_grep "bad.conf" bad.err
'

test_expect_success 'diod fails on a config file with an unknown export option' '
	cat >$confdir/badopt.conf <<-EOT &&
	exports = { { path="$exportdir", opts="xxx" } }
	EOT
	test_must_fail $PATH_DIOD --foreground \
	    --config-file=$confdir/badopt.conf \
	    --listen=$SHARNESS_TRASH_DIRECTORY/nosuchsock 2>badopt.err &&
	test_grep "unknown export option" badopt.err
'

test_expect_success 'diod fails on a group writable config file' '
	cp $confdir/diod.conf $confdir/gwrite.conf &&
	chmod g+w $confdir/gwrite.conf &&
	test_must_fail $PATH_DIOD --foreground \
	    --config-file=$confdir/gwrite.conf \
	    --listen=$SHARNESS_TRASH_DIRECTORY/nosuchsock 2>gwrite.err &&
	test_grep "must not be writable" gwrite.err
'

test_expect_success 'diod fails on a world writable config file' '
	cp $confdir/diod.conf $confdir/owrite.conf &&
	chmod o+w $confdir/owrite.conf &&
	test_must_fail $PATH_DIOD --foreground \
	    --config-file=$confdir/owrite.conf \
	    --listen=$SHARNESS_TRASH_DIRECTORY/nosuchsock 2>owrite.err &&
	test_grep "must not be writable" owrite.err
'

test_expect_success 'diod fails on a missing config file' '
	test_must_fail $PATH_DIOD --foreground \
	    --config-file=$confdir/nosuch.conf \
	    --listen=$SHARNESS_TRASH_DIRECTORY/nosuchsock 2>nosuch.err &&
	test_grep "nosuch.conf" nosuch.err
'

test_expect_success 'diod fails on a config file in a group writable directory' '
	mkdir $confdir/gwdir &&
	cp $confdir/diod.conf $confdir/gwdir/diod.conf &&
	chmod g+w $confdir/gwdir &&
	test_must_fail $PATH_DIOD --foreground \
	    --config-file=$confdir/gwdir/diod.conf \
	    --listen=$SHARNESS_TRASH_DIRECTORY/nosuchsock 2>gwdir.err &&
	test_grep "directory .*gwdir must not be writable" gwdir.err
'

test_expect_success 'diod fails on a symlink to a config file in an unsafe directory' '
	ln -s gwdir/diod.conf $confdir/link.conf &&
	test_must_fail $PATH_DIOD --foreground \
	    --config-file=$confdir/link.conf \
	    --listen=$SHARNESS_TRASH_DIRECTORY/nosuchsock 2>link.err &&
	test_grep "directory .*gwdir must not be writable" link.err
'

test_expect_success 'a config file in a root-owned sticky directory is accepted' '
	test "$(stat -c %u /tmp)" = 0 && test -k /tmp &&
	tmpconf=$(mktemp /tmp/diod-t0007.XXXXXX) &&
	cp $confdir/diod.conf $tmpconf &&
	diod_start --config-file=$tmpconf --runas-uid=$(id -u) &&
	diod_term $DIOD_SOCKET &&
	rm -f $tmpconf
'

test_expect_success 'diod fails on a directory as config file' '
	test_must_fail $PATH_DIOD --foreground \
	    --config-file=$confdir \
	    --listen=$SHARNESS_TRASH_DIRECTORY/nosuchsock 2>dir.err &&
	test_grep "not a regular file" dir.err
'

test_expect_success 'diod fails on a FIFO as config file' '
	mkfifo $confdir/fifo.conf &&
	test_must_fail $PATH_DIOD --foreground \
	    --config-file=$confdir/fifo.conf \
	    --listen=$SHARNESS_TRASH_DIRECTORY/nosuchsock 2>fifo.err &&
	test_grep "not a regular file" fifo.err
'

test_expect_success 'diod fails on a character device other than /dev/null' '
	test_must_fail $PATH_DIOD --foreground \
	    --config-file=/dev/zero \
	    --listen=$SHARNESS_TRASH_DIRECTORY/nosuchsock 2>zero.err &&
	test_grep "not a regular file" zero.err
'

test_expect_success 'syntax errors are still reported as path:line' '
	test_grep "bad.conf:2:" bad.err
'

test_expect_success 'restart diod with a command line export' '
	diod_start --config-file=$confdir/diod.conf \
	    --no-auth \
	    --export=ctl --export=$exportdir \
	    --runas-uid=$(id -u)
'

test_expect_success 'command line export overrides config file exports' '
	test_must_fail $PATH_DIODCLI --aname=$rodir read /file 2>override.err &&
	test_grep "Operation not permitted" override.err
'

test_expect_success 'stop diod again' '
	diod_term $DIOD_SOCKET
'

# Client identity for the hosts attribute: with hostname_lookup = 0, a
# client on a UNIX domain socket is "localhost".  The users attribute is
# not implemented and must deny every attach rather than allow it.
# Only the first exports entry whose path matches is considered.
test_expect_success 'create export directories for access restrictions' '
	mkdir -p restrict/hostsok restrict/hostsno restrict/users \
	    restrict/firstmatch/sub restrict/rangeok &&
	for dir in hostsok hostsno users firstmatch firstmatch/sub \
	    rangeok; do \
	    echo TESTING >restrict/$dir/file || return 1; \
	done &&
	rdir=$SHARNESS_TRASH_DIRECTORY/restrict
'

test_expect_success 'create config file with access restrictions' '
	cat >$confdir/restrict.conf <<-EOT
	auth_required = 0
	hostname_lookup = 0
	exports = {
	    "ctl",
	    { path="$rdir/hostsok", hosts="nosuchhost,localhost" },
	    { path="$rdir/hostsno", hosts="nosuchhost[1-4]" },
	    { path="$rdir/users", users="$(id -un)" },
	    { path="$rdir/firstmatch/sub", hosts="nosuchhost" },
	    "$rdir/firstmatch",
	    { path="$rdir/rangeok", hosts="nosuchhost[1-4,7],localhost" },
	}
	EOT
'

test_expect_success 'start diod with access restrictions' '
	diod_start --config-file=$confdir/restrict.conf \
	    --runas-uid=$(id -u)
'

test_expect_success 'export with matching hosts can be attached' '
	echo TESTING >hostsok.exp &&
	$PATH_DIODCLI --aname=$rdir/hostsok read /file >hostsok.out &&
	test_cmp hostsok.exp hostsok.out
'

test_expect_success 'export with matching hosts after a range can be attached' '
	echo TESTING >rangeok.exp &&
	$PATH_DIODCLI --aname=$rdir/rangeok read /file >rangeok.out &&
	test_cmp rangeok.exp rangeok.out
'

test_expect_success 'export without matching hosts cannot be attached' '
	test_must_fail $PATH_DIODCLI --aname=$rdir/hostsno read /file \
	    2>hostsno.err &&
	test_grep "Operation not permitted" hostsno.err
'

test_expect_success 'export with users cannot be attached' '
	test_must_fail $PATH_DIODCLI --aname=$rdir/users read /file \
	    2>users.err &&
	test_grep "Operation not permitted" users.err
'

test_expect_success 'first matching export denies even if a later one allows' '
	test_must_fail $PATH_DIODCLI --aname=$rdir/firstmatch/sub read /file \
	    2>first.err &&
	test_grep "Operation not permitted" first.err
'

test_expect_success 'parent of a denied export can be attached' '
	echo TESTING >parent.exp &&
	$PATH_DIODCLI --aname=$rdir/firstmatch read /file >parent.out &&
	test_cmp parent.exp parent.out
'

test_expect_success 'ctl:exports lists only exports the reader may attach' '
	$PATH_DIODCLI --aname=ctl read exports >restrict.exports &&
	cat restrict.exports &&
	cat >restrict.exports.exp <<-EOT &&
	ctl - - -
	$rdir/hostsok - - nosuchhost,localhost
	$rdir/firstmatch - - -
	$rdir/rangeok - - nosuchhost[1-4,7],localhost
	EOT
	test_cmp restrict.exports.exp restrict.exports
'

test_expect_success 'stop diod with access restrictions' '
	diod_term $DIOD_SOCKET
'

# With exportall, ctl:exports also lists each file system in the mount
# table, checking each one the same way as a configured export.
test_expect_success 'create config file with exportall' '
	cat >$confdir/exportall.conf <<-EOT
	auth_required = 0
	exportall = 1
	exports = { "ctl" }
	EOT
'

test_expect_success 'start diod with exportall' '
	diod_start --config-file=$confdir/exportall.conf \
	    --runas-uid=$(id -u)
'

test_expect_success 'ctl:exports lists mounted file systems with exportall' '
	$PATH_DIODCLI --aname=ctl read exports >exportall.exports &&
	cat exportall.exports &&
	test_grep "^ctl - - -\$" exportall.exports &&
	test_grep "^/ " exportall.exports
'

test_expect_success 'stop diod with exportall' '
	diod_term $DIOD_SOCKET
'

test_expect_success 'remove config directory' '
	rm -rf $confdir
'

test_done

# vi: set ft=sh
