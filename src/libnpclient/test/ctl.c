/************************************************************\
 * Copyright 2026 Lawrence Livermore National Security, LLC
 * (c.f. AUTHORS, NOTICE.LLNS, COPYING)
 *
 * This file is part of the diod 9P server project.
 * For details, see https://github.com/chaos/diod.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
\************************************************************/

/* test open modes and contents of the ctl synthetic files
 */

#if HAVE_CONFIG_H
#include "config.h"
#endif
#include <sys/types.h>
#include <sys/socket.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>

#include "src/libnpfs/npfs.h"
#include "src/libnpclient/npclient.h"
#include "src/libtap/tap.h"

#define TEST_MSIZE 8192

static void diag_logger (const char *buf)
{
    diag ("%s", buf);
}

/* Open 'name' under 'root' with 'flags', and return 0 on success or
 * the error number on failure.
 */
static int try_open (Npcfid *root, char *name, int flags)
{
    Npcfid *f;

    if (!(f = npc_open_bypath (root, name, flags)))
        return np_rerror ();
    npc_clunk (f);
    return 0;
}

int main (int argc, char *argv[])
{
    Npsrv *srv;
    int s[2];
    Nptrans *trans;
    Npconn *conn;
    Npcfsys *fs;
    Npcfid *root, *f;
    char buf[64];
    char *str;

    plan (NO_PLAN);

    if (socketpair (AF_LOCAL, SOCK_STREAM, 0, s) < 0)
        BAIL_OUT ("socketpair: %s", strerror (errno));
    if (!(srv = np_srv_create (16, 0)))
        BAIL_OUT ("np_srv_create failed");
    srv->logmsg = diag_logger;
    if (!(trans = np_fdtrans_create (s[1], s[1])))
        BAIL_OUT ("np_fdtrans_create failed");
    if (!(conn = np_conn_create (srv, trans, "ctl-test-client", 0)))
        BAIL_OUT ("np_conn_create: %s", strerror (np_rerror ()));
    if (!(fs = npc_start (s[0], s[0], TEST_MSIZE, 0)))
        BAIL_OUT ("npc_start: %s", strerror (np_rerror ()));

    root = npc_attach (fs, NULL, "ctl", 1);
    ok (root != NULL, "npc_attach aname=ctl works");
    if (!root)
        BAIL_OUT ("npc_attach: %s", strerror (np_rerror ()));

    /* Read-only files.
     */
    ok (try_open (root, "version", O_RDONLY) == 0,
        "version can be opened O_RDONLY");
    ok (try_open (root, "version", O_WRONLY) == EACCES,
        "version cannot be opened O_WRONLY");
    ok (try_open (root, "version", O_RDWR) == EACCES,
        "version cannot be opened O_RDWR");

    /* zero is a read-only source of zeroes.
     */
    ok (try_open (root, "zero", O_WRONLY) == EACCES,
        "zero cannot be opened O_WRONLY");
    f = npc_open_bypath (root, "zero", O_RDONLY);
    ok (f != NULL, "zero can be opened O_RDONLY");
    if (f) {
        memset (buf, 0xff, sizeof (buf));
        ok (npc_read (f, buf, sizeof (buf)) == sizeof (buf)
            && buf[0] == 0 && buf[sizeof (buf) - 1] == 0,
            "reading zero returns zeroes");
        npc_clunk (f);
    }

    /* null discards writes and reads as empty, like /dev/null.
     */
    f = npc_open_bypath (root, "null", O_WRONLY);
    ok (f != NULL, "null can be opened O_WRONLY");
    if (f) {
        ok (npc_write (f, "hello", 5) == 5, "writing null works");
        npc_clunk (f);
    }
    f = npc_open_bypath (root, "null", O_RDONLY);
    ok (f != NULL, "null can be opened O_RDONLY");
    if (f) {
        ok (npc_read (f, buf, sizeof (buf)) == 0, "reading null is empty");
        npc_clunk (f);
    }
    ok (try_open (root, "null", O_RDWR) == 0,
        "null can be opened O_RDWR");

    /* The root directory is read-only.  An empty path walks no
     * elements, so it names the root.
     */
    ok (try_open (root, "", O_WRONLY) == EACCES,
        "the ctl root cannot be opened O_WRONLY");
    ok (try_open (root, "", O_RDONLY) == 0,
        "the ctl root can be opened O_RDONLY");

    /* A read past the end of a file returns no data.
     */
    f = npc_open_bypath (root, "version", O_RDONLY);
    ok (f != NULL, "version can be opened O_RDONLY");
    if (f) {
        ok (npc_pread (f, buf, sizeof (buf), 1ULL << 40) == 0,
            "a read far past the end of version is empty");
        npc_clunk (f);
    }
    str = npc_aget (root, "version");
    ok (str != NULL && strstr (str, PACKAGE_VERSION) != NULL,
        "version contains the package version");
    free (str);

    ok (npc_clunk (root) == 0, "npc_clunk root works");

    npc_finish (fs);
    np_srv_wait_conncount (srv, 0);
    np_srv_destroy (srv);

    done_testing ();
    return 0;
}

/*
 * vi:tabstop=4 shiftwidth=4 expandtab
 */
