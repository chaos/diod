#!/bin/sh

test_description='Test that client strings cannot forge diod log lines

A client can put any byte in names it sends, such as the aname of an
attach.  Check that control characters in those names are escaped in
the log, so they cannot start a line that looks like a diod message.
'

. `dirname $0`/sharness.sh

xdir=$SHARNESS_TRASH_DIRECTORY/x

test_expect_success 'start diod' '
	mkdir -p $xdir &&
	diod_start --no-auth --runas-uid=$(id -u) --export=$xdir
'

test_expect_success 'attach with a newline in the aname fails' '
	test_must_fail $PATH_DIODCLI -s $DIOD_SOCKET \
	    -a "$(printf "/nope\nFORGED: shutting down")" ls
'

test_expect_success 'attach with a backslash in the aname fails' '
	test_must_fail $PATH_DIODCLI -s $DIOD_SOCKET \
	    -a "/nope\\x0aFORGED" ls
'

test_expect_success 'stop diod' '
	diod_term $DIOD_SOCKET
'

test_expect_success 'the newline was escaped in the log' '
	test_must_fail grep "^FORGED" diod.log &&
	grep -F "/nope\\x0aFORGED: shutting down" diod.log
'

test_expect_success 'a backslash was escaped so it reads differently' '
	grep -F "/nope\\\\x0aFORGED)" diod.log
'

test_done
