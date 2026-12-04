#!/bin/sh

test_description='Test the auto.diod autofs program map

Run auto.diod against a diod server on a UNIX domain socket and check
the autofs map entry it prints from the server ctl:exports file.
'

. `dirname $0`/sharness.sh

AUTO_DIOD=$SHARNESS_BUILD_DIRECTORY/etc/auto.diod
export DIODCLI=$PATH_DIODCLI

if ! test_have_prereq CONFIG; then
	skip_all='diod was configured with --disable-config'
	test_done
fi

# See t0007 for why config files are kept under /tmp.
confdir=$(mktemp -d /tmp/diod-t0031.XXXXXX) || exit 1
xdir=$SHARNESS_TRASH_DIRECTORY/x

test_expect_success 'auto.diod requires a server argument' '
	test_must_fail sh $AUTO_DIOD 2>usage.err &&
	test_grep "Usage" usage.err
'

test_expect_success 'create export directories and config file' '
	mkdir -p $xdir/home $xdir/scratch $xdir/denied &&
	cat >$confdir/diod.conf <<-EOT
	auth_required = 0
	hostname_lookup = 0
	exports = {
	    "ctl",
	    "$xdir/home",
	    { path="$xdir/scratch", opts="ro" },
	    { path="$xdir/denied", hosts="nosuchhost" },
	}
	EOT
'

test_expect_success 'start diod' '
	diod_start --config-file=$confdir/diod.conf --runas-uid=$(id -u)
'

test_expect_success 'auto.diod prints a multi-mount entry' '
	sh $AUTO_DIOD $DIOD_SOCKET >map.out &&
	cat map.out &&
	printf "%s \\\\\n\t%s %s \\\\\n\t%s %s\n" \
	    -fstype=diod \
	    $xdir/home $DIOD_SOCKET:$xdir/home \
	    $xdir/scratch $DIOD_SOCKET:$xdir/scratch >map.exp &&
	test_cmp map.exp map.out
'

test_expect_success 'auto.diod omits ctl and exports the client cannot attach' '
	test_must_fail grep -w ctl map.out &&
	test_must_fail grep denied map.out
'

test_expect_success 'auto.diod fails if the server cannot be reached' '
	test_must_fail sh $AUTO_DIOD $SHARNESS_TRASH_DIRECTORY/nosock \
	    >nosock.out 2>nosock.err &&
	test_must_be_empty nosock.out
'

test_expect_success 'stop diod' '
	diod_term $DIOD_SOCKET
'

test_expect_success 'start diod with no mountable exports' '
	cat >$confdir/ctlonly.conf <<-EOT &&
	auth_required = 0
	exports = { "ctl" }
	EOT
	diod_start --config-file=$confdir/ctlonly.conf --runas-uid=$(id -u)
'

test_expect_success 'auto.diod prints nothing for a server with no exports' '
	sh $AUTO_DIOD $DIOD_SOCKET >empty.out &&
	test_must_be_empty empty.out
'

test_expect_success 'stop diod' '
	diod_term $DIOD_SOCKET
'

test_expect_success 'remove config directory' '
	rm -rf $confdir
'

test_done
