/************************************************************\
 * Copyright 2026 Lawrence Livermore National Security, LLC
 * (c.f. AUTHORS, NOTICE.LLNS, COPYING)
 *
 * This file is part of the diod 9P server project.
 * For details, see https://github.com/chaos/diod.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
\************************************************************/

/* test request handling that the v9fs client does not exercise
 *
 * Send raw requests over a socketpair to an embedded server and check
 * the replies:  Tversion errors, Twalk edge cases, Tsetattr through an
 * open fid, and file system operations on a ctl fid.
 */

#if HAVE_CONFIG_H
#include "config.h"
#endif
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>

#include "src/libtest/server.h"
#include "src/libnpfs/npfs.h"
#include "src/libtap/tap.h"

#include "diod_conf.h"

#define TEST_MSIZE 8192

static int fd;
static char tmpdir[] = "/tmp/test-protocol.XXXXXX";
static u32 lerror;
static u16 nwqid;

static void send_fc (Npfcall *fc, u16 tag)
{
    if (!fc)
        BAIL_OUT ("out of memory");
    np_set_tag (fc, tag);
    if (write (fd, fc->pkt, fc->size) != fc->size)
        BAIL_OUT ("write: %s", strerror (errno));
    free (fc);
}

static int read_all (void *buf, size_t len)
{
    size_t n = 0;
    ssize_t rc;

    while (n < len) {
        if ((rc = read (fd, (char *)buf + n, len - n)) <= 0)
            return -1;
        n += rc;
    }
    return 0;
}

/* Send one request and return the type of its reply.
 * If the reply is Rlerror, set 'lerror' to its error code.
 * If the reply is Rwalk, set 'nwqid' to its number of qids.
 */
static int rpc (Npfcall *fc)
{
    u8 buf[TEST_MSIZE];
    u32 size;
    u16 tag;

    send_fc (fc, 1);
    if (read_all (buf, 4) < 0)
        BAIL_OUT ("server closed the connection");
    size = buf[0] | (buf[1] << 8) | (buf[2] << 16) | ((u32)buf[3] << 24);
    if (size < 7 || size > sizeof (buf) || read_all (buf + 4, size - 4) < 0)
        BAIL_OUT ("bad reply size %u", size);
    tag = buf[5] | (buf[6] << 8);
    if (tag != 1)
        BAIL_OUT ("reply tag %u, expected 1", tag);
    lerror = 0;
    if (buf[4] == Rlerror && size >= 11)
        lerror = buf[7] | (buf[8] << 8) | (buf[9] << 16) | ((u32)buf[10] << 24);
    nwqid = 0;
    if (buf[4] == Rwalk && size >= 9)
        nwqid = buf[7] | (buf[8] << 8);
    return buf[4];
}

static void make_path (char *buf, size_t len, const char *name)
{
    snprintf (buf, len, "%s/%s", tmpdir, name);
}

static void test_version (void)
{
    diag ("Tversion");
    ok (rpc (np_create_tversion (IOHDRSZ, "9P2000.L")) == Rlerror,
        "Tversion with msize too small fails");
    ok (rpc (np_create_tversion (TEST_MSIZE, "9P2000")) == Rlerror,
        "Tversion with version 9P2000 fails");
    ok (rpc (np_create_tversion (TEST_MSIZE, "9P2000.u")) == Rlerror,
        "Tversion with version 9P2000.u fails");
    ok (rpc (np_create_tversion (TEST_MSIZE, "9P2000.L")) == Rversion,
        "Tversion still works after failed ones");
}

static void test_walk (void)
{
    char *wnames[MAXWELEM];
    int i;

    diag ("Twalk");
    ok (rpc (np_create_twalk (99, 2, 0, NULL)) == Rlerror && lerror == EIO,
        "Twalk from an unknown fid fails with EIO");

    ok (rpc (np_create_twalk (1, 2, 0, NULL)) == Rwalk,
        "Twalk with no names clones the fid");
    ok (rpc (np_create_twalk (1, 2, 0, NULL)) == Rlerror && lerror == EIO,
        "Twalk to a newfid that is in use fails with EIO");
    ok (rpc (np_create_tclunk (2)) == Rclunk,
        "Tclunk of the clone works");

    for (i = 0; i < MAXWELEM; i++)
        wnames[i] = "d";
    ok (rpc (np_create_twalk (1, 2, MAXWELEM, wnames)) == Rwalk
        && nwqid == MAXWELEM,
        "Twalk of %d names returns %d qids", MAXWELEM, MAXWELEM);
    ok (rpc (np_create_tclunk (2)) == Rclunk,
        "Tclunk of the walked fid works");

    wnames[MAXWELEM - 1] = "nonexistent";
    ok (rpc (np_create_twalk (1, 2, MAXWELEM, wnames)) == Rwalk
        && nwqid == MAXWELEM - 1,
        "Twalk that fails on the last name returns %d qids", MAXWELEM - 1);
    /* 9P says a partial walk does not create newfid, but diod does.
     * Don't test either way; just clean up if it is there.
     */
    (void)rpc (np_create_tclunk (2));

    wnames[0] = "file";
    wnames[1] = "x";
    ok (rpc (np_create_twalk (1, 2, 2, wnames)) == Rwalk && nwqid == 1,
        "Twalk through a regular file stops after it");
    (void)rpc (np_create_tclunk (2));

    wnames[0] = "nonexistent";
    ok (rpc (np_create_twalk (1, 2, 1, wnames)) == Rlerror
        && lerror == ENOENT,
        "Twalk that fails on the first name fails with ENOENT");
}

/* Walk fid 1 to 'name' as fid 'newfid'.
 */
static void walk1 (u32 newfid, char *name)
{
    char *wnames[] = { name };

    if (rpc (np_create_twalk (1, newfid, 1, wnames)) != Rwalk)
        BAIL_OUT ("could not walk to %s", name);
}

static void test_setattr_open (void)
{
    char path[256];
    struct stat sb;

    diag ("Tsetattr through an open fid");
    make_path (path, sizeof (path), "file");
    walk1 (3, "file");
    if (rpc (np_create_tlopen (3, O_RDWR)) != Rlopen)
        BAIL_OUT ("could not open file");

    ok (rpc (np_create_tsetattr (3, Samode, 0600, 0, 0, 0, 0, 0, 0, 0))
        == Rsetattr && stat (path, &sb) == 0 && (sb.st_mode & 07777) == 0600,
        "Tsetattr mode works");
    ok (rpc (np_create_tsetattr (3, Sasize, 0, 0, 0, 1234, 0, 0, 0, 0))
        == Rsetattr && stat (path, &sb) == 0 && sb.st_size == 1234,
        "Tsetattr size works");
    ok (rpc (np_create_tsetattr (3, Saatime | Saatimeset
                                    | Samtime | Samtimeset,
                                 0, 0, 0, 0, 1000000000, 0,
                                 1000000001, 0))
        == Rsetattr && stat (path, &sb) == 0
        && sb.st_atime == 1000000000 && sb.st_mtime == 1000000001,
        "Tsetattr atime and mtime work");
    ok (rpc (np_create_tsetattr (3, Saatime | Samtime,
                                 0, 0, 0, 0, 0, 0, 0, 0))
        == Rsetattr && stat (path, &sb) == 0
        && sb.st_mtime > 1000000001,
        "Tsetattr atime and mtime without a time sets the current time");
    ok (rpc (np_create_tsetattr (3, Sauid | Sagid, 0, geteuid (), getegid (),
                                 0, 0, 0, 0, 0))
        == Rsetattr && stat (path, &sb) == 0
        && sb.st_uid == geteuid () && sb.st_gid == getegid (),
        "Tsetattr uid and gid to the current owner works");
    skip (geteuid () == 0, 1, "running as root");
    ok (rpc (np_create_tsetattr (3, Sauid, 0, 0, 0, 0, 0, 0, 0, 0))
        == Rlerror && lerror == EPERM,
        "Tsetattr uid to root as non-root fails with EPERM");
    end_skip;
    ok (rpc (np_create_tsetattr (3, Sactime, 0, 0, 0, 0, 0, 0, 0, 0))
        == Rsetattr,
        "Tsetattr ctime alone works");

    ok (rpc (np_create_tclunk (3)) == Rclunk, "Tclunk of the open file works");
}

static void test_ctl (void)
{
    char *wnames[] = { "version" };

    diag ("file system operations on a ctl fid");
    ok (rpc (np_create_tattach (10, NOFID, NULL, "ctl", geteuid ()))
        == Rattach,
        "Tattach to ctl works");
    ok (rpc (np_create_tmkdir (10, "x", 0755, getegid ())) == Rlerror
        && lerror == EPERM,
        "Tmkdir on a ctl fid fails with EPERM");
    ok (rpc (np_create_tsymlink (10, "x", "y", getegid ())) == Rlerror
        && lerror == EPERM,
        "Tsymlink on a ctl fid fails with EPERM");
    ok (rpc (np_create_tmknod (10, "x", S_IFIFO | 0644, 0, 0, getegid ()))
        == Rlerror && lerror == EPERM,
        "Tmknod on a ctl fid fails with EPERM");
    ok (rpc (np_create_tunlinkat (10, "version", 0)) == Rlerror
        && lerror == EPERM,
        "Tunlinkat on a ctl fid fails with EPERM");
    ok (rpc (np_create_tlcreate (10, "x", O_RDWR, 0644, getegid ()))
        == Rlerror && lerror == EPERM,
        "Tlcreate on a ctl fid fails with EPERM");
    ok (rpc (np_create_tfsync (10, 0)) == Rlerror && lerror == EPERM,
        "Tfsync on a ctl fid fails with EPERM");
    ok (rpc (np_create_txattrwalk (10, 11, "user.x")) == Rlerror
        && lerror == EPERM,
        "Txattrwalk on a ctl fid fails with EPERM");

    ok (rpc (np_create_twalk (10, 11, 1, wnames)) == Rwalk,
        "Twalk to ctl:version works");
    ok (rpc (np_create_tlopen (11, O_RDONLY)) == Rlopen,
        "Tlopen of ctl:version works");
    ok (rpc (np_create_tread (11, 0, 64)) == Rread,
        "Tread of ctl:version works");
    ok (rpc (np_create_tclunk (11)) == Rclunk, "Tclunk of ctl:version works");
    ok (rpc (np_create_tclunk (10)) == Rclunk, "Tclunk of ctl root works");
}

int main (int argc, char *argv[])
{
    Npsrv *srv;
    char path[256];
    int i, fdf;

    plan (NO_PLAN);

    if (!mkdtemp (tmpdir))
        BAIL_OUT ("mkdtemp: %s", strerror (errno));
    make_path (path, sizeof (path), "file");
    if ((fdf = open (path, O_CREAT | O_WRONLY, 0644)) < 0)
        BAIL_OUT ("create %s: %s", path, strerror (errno));
    close (fdf);
    snprintf (path, sizeof (path), "%s", tmpdir);
    for (i = 0; i < MAXWELEM; i++) {
        strncat (path, "/d", sizeof (path) - strlen (path) - 1);
        if (mkdir (path, 0755) < 0)
            BAIL_OUT ("mkdir %s: %s", path, strerror (errno));
    }

    srv = test_server_create (tmpdir, 0, &fd);
    /* test_server_create() initializes the config, so add ctl after it.
     * Nothing attaches to ctl until test_ctl().
     */
    diod_conf_add_exports ("ctl");

    ok (rpc (np_create_tversion (TEST_MSIZE, "9P2000.L")) == Rversion,
        "Tversion works");
    test_version ();
    ok (rpc (np_create_tattach (1, NOFID, NULL, tmpdir, geteuid ()))
        == Rattach,
        "Tattach of the export works");
    test_walk ();
    test_setattr_open ();
    test_ctl ();

    (void)rpc (np_create_tclunk (1));
    close (fd);
    test_server_destroy (srv);

    make_path (path, sizeof (path), "file");
    (void)unlink (path);
    for (i = MAXWELEM; i > 0; i--) {
        int j;
        snprintf (path, sizeof (path), "%s", tmpdir);
        for (j = 0; j < i; j++)
            strncat (path, "/d", sizeof (path) - strlen (path) - 1);
        (void)rmdir (path);
    }
    if (rmdir (tmpdir) < 0)
        diag ("rmdir %s: %s", tmpdir, strerror (errno));

    done_testing ();
    exit (0);
}

/*
 * vi:tabstop=4 shiftwidth=4 expandtab
 */
