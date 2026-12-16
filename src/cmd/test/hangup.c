/************************************************************\
 * Copyright 2026 Lawrence Livermore National Security, LLC
 * (c.f. AUTHORS, NOTICE.LLNS, COPYING)
 *
 * This file is part of the diod 9P server project.
 * For details, see https://github.com/chaos/diod.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
\************************************************************/

/* hangup.c - send requests and disconnect before reading the replies */

#if HAVE_CONFIG_H
#include "config.h"
#endif
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "src/libnpfs/npfs.h"
#include "src/libdiod/diod_log.h"
#include "src/libdiod/diod_sock.h"

/* Enough requests that some replies are written after the close.
 */
#define NREQUESTS 20

int main (int argc, char *argv[])
{
    char *server;
    int iterations, i, j, fd;
    Npfcall *tc;

    diod_log_init (argv[0]);

    if (argc != 3) {
        fprintf (stderr, "Usage: hangup SERVER ITERATIONS\n");
        exit (1);
    }
    server = argv[1];
    iterations = strtoul (argv[2], NULL, 10);

    if (!(tc = np_create_tversion (8192, "9P2000.L")))
        msg_exit ("out of memory");
    np_set_tag (tc, NOTAG);
    for (i = 0; i < iterations; i++) {
        if ((fd = diod_sock_connect (server, 0)) < 0)
            msg_exit ("connect failed on iteration %d", i);
        for (j = 0; j < NREQUESTS; j++) {
            if (write (fd, tc->pkt, tc->size) != tc->size)
                err_exit ("write");
        }
        close (fd);
    }
    free (tc);
    exit (0);
}

/*
 * vi:tabstop=4 shiftwidth=4 expandtab
 */
