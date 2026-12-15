/************************************************************\
 * Copyright 2026 Lawrence Livermore National Security, LLC
 * (c.f. AUTHORS, NOTICE.LLNS, COPYING)
 *
 * This file is part of the diod 9P server project.
 * For details, see https://github.com/chaos/diod.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
\************************************************************/

/* badserver.c - check that libnpclient survives malformed server replies
 *
 * A thread plays the server end of a socketpair, answering each request
 * from a script, so a test can send replies that a real server would not.
 */

#if HAVE_CONFIG_H
#include "config.h"
#endif
#include <stdint.h>
#include <unistd.h>
#include <stdlib.h>
#include <stdio.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <string.h>
#include <errno.h>
#include <pthread.h>
#include <dirent.h>

#include "src/libnpfs/npfs.h"
#include "src/libnpclient/npclient.h"
#include "src/libtap/tap.h"

#define TEST_MSIZE 8192

/* Return the reply to tc, or NULL to hang up.
 */
typedef Npfcall *(*reply_f)(Npfcall *tc);

struct server {
    int fd;
    reply_f reply;
    pthread_t t;
};

static Npqid dirqid = { .type = Qtdir, .version = 0, .path = 1 };

static void *server_thread (void *arg)
{
    struct server *srv = arg;
    Nptrans *trans = np_fdtrans_create (srv->fd, srv->fd);
    Npfcall *tc, *rc;

    if (!trans)
        BAIL_OUT ("np_fdtrans_create failed");
    for (;;) {
        if (np_trans_recv (trans, &tc, TEST_MSIZE) < 0 || !tc)
            break;
        rc = srv->reply (tc);
        if (!rc) {
            free (tc);
            break;
        }
        np_set_tag (rc, tc->tag);
        free (tc);
        if (np_trans_send (trans, rc) < 0) {
            free (rc);
            break;
        }
        free (rc);
    }
    np_trans_destroy (trans); /* closes fd */
    return NULL;
}

static Npcfsys *server_start (struct server *srv, reply_f reply)
{
    int s[2];
    Npcfsys *fs;

    if (socketpair (AF_LOCAL, SOCK_STREAM, 0, s) < 0)
        BAIL_OUT ("socketpair: %s", strerror (errno));
    srv->fd = s[1];
    srv->reply = reply;
    if (pthread_create (&srv->t, NULL, server_thread, srv) != 0)
        BAIL_OUT ("pthread_create failed");
    fs = npc_start (s[0], s[0], TEST_MSIZE, 0);
    return fs;
}

static void server_finish (struct server *srv, Npcfsys *fs)
{
    if (fs)
        npc_finish (fs); /* closes client end, so server sees EOF */
    pthread_join (srv->t, NULL);
}

/* Replies that a well-behaved server would send.
 */
static Npfcall *good_reply (Npfcall *tc)
{
    switch (tc->type) {
        case Tversion:
            return np_create_rversion (tc->u.tversion.msize, "9P2000.L");
        case Tauth:
            return np_create_rlerror (ENOENT);
        case Tattach:
            return np_create_rattach (&dirqid);
        case Twalk:
            return np_create_rwalk (0, NULL);
        case Tgetattr:
            return np_create_rgetattr (0, &dirqid, S_IFDIR | 0755, 0, 0, 1, 0,
                                       0, 4096, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                       0, 0);
        case Tlopen:
            return np_create_rlopen (&dirqid, 0);
        case Tclunk:
            return np_create_rclunk ();
        default:
            return np_create_rlerror (ENOSYS);
    }
}

/* A readdir reply holding one entry whose name is longer than d_name.
 */
static Npfcall *longname_reply (Npfcall *tc)
{
    if (tc->type == Treaddir) {
        char name[1024];
        Npfcall *rc;
        int n;

        if (tc->u.treaddir.offset > 0)
            return np_create_rreaddir (0);
        memset (name, 'x', sizeof (name) - 1);
        name[sizeof (name) - 1] = '\0';
        if (!(rc = np_create_rreaddir (tc->u.treaddir.count)))
            return NULL;
        n = np_serialize_p9dirent (&dirqid, 1, DT_REG, name,
                                   rc->u.rreaddir.data,
                                   tc->u.treaddir.count);
        np_finalize_rreaddir (rc, n);
        return rc;
    }
    return good_reply (tc);
}

static void test_readdir_longname (void)
{
    struct server srv;
    Npcfsys *fs;
    Npcfid *root, *dir;
    struct dirent d, *dp = NULL;

    fs = server_start (&srv, longname_reply);
    ok (fs != NULL, "npc_start works");
    root = fs ? npc_attach (fs, NULL, "/", 0) : NULL;
    ok (root != NULL, "npc_attach works");
    dir = root ? npc_opendir (root, "/") : NULL;
    ok (dir != NULL, "npc_opendir works");
    ok (dir && npc_readdir_r (dir, &d, &dp) == EIO,
        "npc_readdir_r fails on a name longer than d_name");
    if (dir)
        (void)npc_clunk (dir);
    if (root)
        (void)npc_clunk (root);
    server_finish (&srv, fs);
}

/* Answer Tattach with a reply of a different type.
 */
static Npfcall *wrongtype_reply (Npfcall *tc)
{
    if (tc->type == Tattach)
        return np_create_rclunk ();
    return good_reply (tc);
}

static void test_wrong_reply_type (void)
{
    struct server srv;
    Npcfsys *fs;
    Npcfid *root;

    fs = server_start (&srv, wrongtype_reply);
    ok (fs != NULL, "npc_start works");
    np_uerror (0);
    root = fs ? npc_attach (fs, NULL, "/", 0) : NULL;
    ok (root == NULL && np_rerror () == EPROTO,
        "npc_attach fails with EPROTO on a reply of the wrong type");
    server_finish (&srv, fs);
}

/* Answer Tversion with a bad msize.
 */
static u32 version_msize;

static Npfcall *msize_reply (Npfcall *tc)
{
    if (tc->type == Tversion)
        return np_create_rversion (version_msize, "9P2000.L");
    return good_reply (tc);
}

static void test_msize (u32 msize, const char *what)
{
    struct server srv;
    Npcfsys *fs;

    version_msize = msize;
    np_uerror (0);
    fs = server_start (&srv, msize_reply);
    ok (fs == NULL && np_rerror () == EPROTO,
        "npc_start fails with EPROTO when server msize is %s", what);
    server_finish (&srv, fs);
}

int main (int argc, char *argv[])
{
    plan (NO_PLAN);

    test_readdir_longname ();
    test_wrong_reply_type ();
    test_msize (0, "zero");
    test_msize (IOHDRSZ, "too small for an I/O header");
    test_msize (TEST_MSIZE + 1, "larger than requested");

    done_testing ();
    return 0;
}

/*
 * vi:tabstop=4 shiftwidth=4 expandtab
 */
