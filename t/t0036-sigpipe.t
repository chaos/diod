#!/bin/sh

test_description='Test that a client hanging up early does not kill diod

A client that disconnects before its replies are written must not
take the server down with SIGPIPE.
'

. `dirname $0`/sharness.sh

test_hangup=$SHARNESS_BUILD_DIRECTORY/src/cmd/test_hangup
xdir=$SHARNESS_TRASH_DIRECTORY/x

test_expect_success 'start diod' '
	mkdir -p $xdir &&
	diod_start --no-auth --runas-uid=$(id -u) --export=$xdir
'

test_expect_success 'clients send Tversion and hang up' '
	$test_hangup $DIOD_SOCKET 200
'

test_expect_success 'diod is still running' '
	kill -0 $(cat $(dirname $DIOD_SOCKET)/pid)
'

test_expect_success 'diod still answers a client' '
	$PATH_DIODCLI -s $DIOD_SOCKET -a $xdir ls >/dev/null
'

test_expect_success 'stop diod' '
	diod_term $DIOD_SOCKET
'

test_done

# vi: set ft=sh
