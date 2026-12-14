#!/bin/sh

test_description='Test reloading the config file on SIGHUP

Reload the config file over and over while clients attach and read
ctl:exports, which use the exports list that a reload replaces.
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

test_expect_success 'remove config directory' '
	rm -rf $confdir
'

test_done
