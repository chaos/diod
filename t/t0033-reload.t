#!/bin/sh

test_description='Test reloading the config file on SIGHUP

Reload the config file over and over while clients attach and read
ctl:exports, which use the exports list that a reload replaces, and
check that a bad config file on reload leaves the server running.
'

. `dirname $0`/sharness.sh

if ! test_have_prereq CONFIG; then
	skip_all='diod was configured with --disable-config'
	test_done
fi

test_tattach=$SHARNESS_BUILD_DIRECTORY/src/cmd/test_tattach

# See t0007 for why config files are kept under /tmp.
confdir=$(mktemp -d /tmp/diod-t0033.XXXXXX) || exit 1
xdir=$SHARNESS_TRASH_DIRECTORY/x

# A long exports list keeps readers in it long enough to overlap reloads.
test_expect_success 'create config file with many exports' '
	mkdir -p $xdir &&
	{
		echo "auth_required = 0" &&
		echo "hostname_lookup = 0" &&
		echo "exports = { \"ctl\", \"$xdir\"," &&
		for i in $(seq 1 300); do
			echo "  { path=\"/nonexistent/x$i\", hosts=\"h$i\" },"
		done &&
		echo "}"
	} >$confdir/diod.conf
'

test_expect_success 'start diod' '
	diod_start --config-file=$confdir/diod.conf --runas-uid=$(id -u) \
	    --nwthreads=8 &&
	echo $(cat $(dirname $DIOD_SOCKET)/pid) >diod.pid
'

test_expect_success 'create stress script' '
	cat >stress.sh <<-EOT &&
	( for i in \$(seq 1 200); do
	    $PATH_DIODCLI -s $DIOD_SOCKET -a ctl read exports >/dev/null \\
	        || exit 1
	  done ) 2>ctl.err &
	ctl=\$!
	$test_tattach -s $DIOD_SOCKET -a $xdir 1 8 1 200 \\
	    >/dev/null 2>tattach.err &
	tattach=\$!
	while kill -0 \$ctl 2>/dev/null || kill -0 \$tattach 2>/dev/null; do
	    kill -HUP \$1 || exit 1
	    sleep 0.01
	done
	rc=0
	wait \$ctl || { echo diodcli failed; tail ctl.err; rc=1; }
	wait \$tattach || { echo test_tattach failed; tail tattach.err; rc=1; }
	exit \$rc
	EOT
	cat stress.sh
'

test_expect_success 'attach and read ctl:exports while reloading' '
	sh stress.sh $(cat diod.pid) </dev/null
'

test_expect_success 'diod survived and reloaded' '
	kill -0 $(cat diod.pid) &&
	test $(grep -c "reloading config" diod.log) -gt 10
'

test_expect_success 'stop diod' '
	diod_term $DIOD_SOCKET
'

# A mistake in the config file should not take down a running server.
test_expect_success 'start diod with a small config' '
	cat >$confdir/diod.conf <<-EOT &&
	auth_required = 0
	exports = { "ctl", "$xdir" }
	EOT
	diod_start --config-file=$confdir/diod.conf --runas-uid=$(id -u) &&
	echo $(cat $(dirname $DIOD_SOCKET)/pid) >diod.pid
'

# Usage: reload_and_wait N
# Send SIGHUP and wait for the Nth reload message in diod.log.
reload_and_wait() {
	kill -HUP $(cat diod.pid) &&
	for i in $(seq 1 50); do
		test $(grep -c "reloading config" diod.log) -ge $1 && return 0
		sleep 0.1
	done
	return 1
}

test_expect_success 'reload of a config file with a syntax error fails' '
	echo "exports = { \"$xdir\" } syntax error" >$confdir/diod.conf &&
	reload_and_wait 1 &&
	test_grep "keeping the current config" diod.log
'

test_expect_success 'reload of a config file with a bad export fails' '
	echo "exports = { \"relative\" }" >$confdir/diod.conf &&
	reload_and_wait 2 &&
	test $(grep -c "keeping the current config" diod.log) -eq 2 &&
	test_grep "should begin with" diod.log
'

test_expect_success 'diod is still running with the old config' '
	kill -0 $(cat diod.pid) &&
	$PATH_DIODCLI -s $DIOD_SOCKET -a ctl read exports >exports.out &&
	grep "^$xdir " exports.out
'

test_expect_success 'reload of a good config file works' '
	cat >$confdir/diod.conf <<-EOT &&
	auth_required = 0
	exports = { "ctl", "$xdir/sub" }
	EOT
	reload_and_wait 3 &&
	$PATH_DIODCLI -s $DIOD_SOCKET -a ctl read exports >exports2.out &&
	grep "^$xdir/sub " exports2.out &&
	test $(grep -c "keeping the current config" diod.log) -eq 2
'

test_expect_success 'stop diod' '
	diod_term $DIOD_SOCKET
'

test_expect_success 'remove config directory' '
	rm -rf $confdir
'

test_done
