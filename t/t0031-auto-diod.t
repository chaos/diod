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

# diod refuses to export most paths that are unsafe to put in an autofs
# map, so feed auto.diod an exports list from a fake diodcli.
test_expect_success 'create fake diodcli' '
	cat >fake-diodcli <<-EOT &&
	#!/bin/sh
	cat $SHARNESS_TRASH_DIRECTORY/fake-exports
	EOT
	chmod +x fake-diodcli
'

test_expect_success 'auto.diod skips unsafe export paths' '
	printf "%s - - -\n" ctl /ok /a/.. "/a/../../etc" /. /a/./b \
	    "/p,opt=1" "/x&y" "/x\$y" /s:t "/cr$(printf "\r")" \
	    >fake-exports &&
	printf "/evil\\\\\n" >>fake-exports &&
	DIODCLI=./fake-diodcli sh $AUTO_DIOD srv >unsafe.out 2>unsafe.err &&
	cat unsafe.out unsafe.err &&
	printf "%s \\\\\n\t%s %s\n" -fstype=diod /ok srv:/ok >unsafe.exp &&
	test_cmp unsafe.exp unsafe.out &&
	test $(grep -c "skipping unsafe export path" unsafe.err) -eq 10
'

test_expect_success 'auto.diod rejects a server name with map syntax' '
	for s in "srv,ro" "srv ro" "srv\\" "srv&" "srv\$x" "-srv" \
	    "srv$(printf "\t")"; do
		test_must_fail env DIODCLI=./fake-diodcli \
		    sh $AUTO_DIOD "$s" >badsrv.out 2>badsrv.err &&
		test_must_be_empty badsrv.out &&
		test_grep "invalid server name" badsrv.err || return 1
	done
'

test_expect_success 'auto.diod accepts host, IPv6, and vsock server names' '
	printf "%s - - -\n" /ok >fake-exports &&
	for s in host.example.com host:564 "[::1]:564" vsock:2:564 \
	    /run/diod.sock; do
		DIODCLI=./fake-diodcli sh $AUTO_DIOD "$s" >goodsrv.out &&
		grep -F "$s:/ok" goodsrv.out || return 1
	done
'

test_expect_success 'auto.diod accepts ordinary file name characters' '
	printf "%s - - -\n" / /.hidden /x..y "/a/b_c-d.e+f@g=h/" \
	    >fake-exports &&
	DIODCLI=./fake-diodcli sh $AUTO_DIOD srv >safe.out 2>safe.err &&
	cat safe.out &&
	test_must_be_empty safe.err &&
	test $(grep -c "srv:/" safe.out) -eq 4
'

test_expect_success 'remove config directory' '
	rm -rf $confdir
'

test_done
