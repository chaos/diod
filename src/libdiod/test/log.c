/************************************************************\
 * Copyright 2026 Lawrence Livermore National Security, LLC
 * (c.f. AUTHORS, NOTICE.LLNS, COPYING)
 *
 * This file is part of the diod 9P server project.
 * For details, see https://github.com/chaos/diod.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
\************************************************************/

/* test log message escaping and that each message is one line */

#if HAVE_CONFIG_H
#include "config.h"
#endif
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "src/libtap/tap.h"
#include "src/libdiod/diod_log.h"

static char logpath[] = "/tmp/test_log.XXXXXX";

/* Log 'in' with msg() and return the line that was written,
 * without the "test: " prefix and the trailing newline.
 */
static char *log_one (const char *in)
{
    static char line[8192];
    FILE *f;
    size_t len;

    if (truncate (logpath, 0) < 0)
        BAIL_OUT ("truncate %s: %s", logpath, strerror (errno));
    msg ("%s", in);
    if (!(f = fopen (logpath, "r")))
        BAIL_OUT ("open %s: %s", logpath, strerror (errno));
    if (!fgets (line, sizeof (line), f))
        line[0] = '\0';
    if (fgetc (f) != EOF)
        diag ("log has more than one line");
    fclose (f);
    len = strlen (line);
    if (len > 0 && line[len - 1] == '\n')
        line[len - 1] = '\0';
    if (strncmp (line, "test: ", 6) == 0)
        return line + 6;
    return line;
}

static void test_escape (void)
{
    struct {
        const char *in;
        const char *out;
        const char *desc;
    } t[] = {
        { "plain text", "plain text", "printable ASCII is unchanged" },
        { "a\nb", "a\\x0ab", "newline is escaped" },
        { "a\rb\tc\x1b[2J", "a\\x0db\\x09c\\x1b[2J",
          "other ASCII controls are escaped" },
        { "a\x7f" "b", "a\\x7fb", "DEL is escaped" },
        { "a\\x0ab", "a\\\\x0ab", "backslash is escaped" },
        { "caf\xc3\xa9 \xe6\x97\xa5", "caf\xc3\xa9 \xe6\x97\xa5",
          "valid UTF-8 is unchanged" },
        { "a\xc2\x85" "b", "a\\xc2\\x85b",
          "C1 control U+0085 (NEL) is escaped" },
        { "a\xc2\x9b" "b", "a\\xc2\\x9bb", "C1 control U+009B is escaped" },
        { "a\xe2\x80\xa8" "b", "a\\xe2\\x80\\xa8b",
          "line separator U+2028 is escaped" },
        { "a\xe2\x80\xae" "b", "a\\xe2\\x80\\xaeb",
          "bidi override U+202E is escaped" },
        { "a\xe2\x81\xa6" "b", "a\\xe2\\x81\\xa6b",
          "bidi isolate U+2066 is escaped" },
        { "a\xd8\x9c" "b", "a\\xd8\\x9cb",
          "Arabic letter mark U+061C is escaped" },
        { "a\xe2\x80\x8b" "b", "a\\xe2\\x80\\x8bb",
          "zero width space U+200B is escaped" },
        { "a\xe2\x81\xa0" "b", "a\\xe2\\x81\\xa0b",
          "word joiner U+2060 is escaped" },
        { "a\xef\xbb\xbf" "b", "a\\xef\\xbb\\xbfb",
          "zero width no-break space U+FEFF is escaped" },
        { "a\xf3\xa0\x81\x81" "b", "a\\xf3\\xa0\\x81\\x81b",
          "tag character U+E0041 is escaped" },
        { "a\x9b" "b", "a\\x9bb", "lone C1 byte is escaped" },
        { "a\xc3" "b", "a\\xc3b", "truncated sequence is escaped" },
        { "a\xc0\xaf" "b", "a\\xc0\\xafb", "overlong sequence is escaped" },
        { "a\xed\xa0\x80" "b", "a\\xed\\xa0\\x80b",
          "surrogate is escaped" },
        { "a\xf4\x90\x80\x80" "b", "a\\xf4\\x90\\x80\\x80b",
          "code point above U+10FFFF is escaped" },
        { "a\xf0\x9f\x98\x80" "b", "a\xf0\x9f\x98\x80" "b",
          "4-byte sequence is unchanged" },
    };
    int i;

    for (i = 0; i < sizeof (t) / sizeof (t[0]); i++)
        is (log_one (t[i].in), t[i].out, "%s", t[i].desc);
}

static void test_long (void)
{
    char in[2000];
    char *out;

    memset (in, '\n', sizeof (in) - 1);
    in[sizeof (in) - 1] = '\0';
    out = log_one (in);
    ok (strchr (out, '\n') == NULL && strlen (out) > 0,
        "a message that grows past the line buffer is still one line");
}

#define NTHREADS    8
#define NMSGS       2000

static void *logger (void *arg)
{
    int id = *(int *)arg;
    int i;

    for (i = 0; i < NMSGS; i++)
        msg ("thread %d message %d FORGED: shutting down", id, i);
    return NULL;
}

/* Log from several threads at once and check that no message is split
 * by another, since stdio locks the stream per call, not per line.
 */
static void test_threads (void)
{
    pthread_t t[NTHREADS];
    int id[NTHREADS];
    char line[256];
    FILE *f;
    int i, lines = 0, bad = 0;

    if (truncate (logpath, 0) < 0)
        BAIL_OUT ("truncate %s: %s", logpath, strerror (errno));
    for (i = 0; i < NTHREADS; i++) {
        id[i] = i;
        if (pthread_create (&t[i], NULL, logger, &id[i]) != 0)
            BAIL_OUT ("pthread_create failed");
    }
    for (i = 0; i < NTHREADS; i++)
        pthread_join (t[i], NULL);
    if (!(f = fopen (logpath, "r")))
        BAIL_OUT ("open %s: %s", logpath, strerror (errno));
    while (fgets (line, sizeof (line), f)) {
        int a, b;
        char tail[64];

        lines++;
        if (sscanf (line, "test: thread %d message %d %63[^\n]",
                    &a, &b, tail) != 3
            || strcmp (tail, "FORGED: shutting down") != 0)
            bad++;
    }
    fclose (f);
    ok (lines == NTHREADS * NMSGS,
        "%d threads logged %d lines", NTHREADS, lines);
    ok (bad == 0, "no line was split by another thread (%d bad)", bad);
}

int main (int argc, char *argv[])
{
    int fd;

    plan (NO_PLAN);

    if ((fd = mkstemp (logpath)) < 0)
        BAIL_OUT ("mkstemp: %s", strerror (errno));
    close (fd);
    diod_log_init ("test");
    diod_log_set_dest (logpath);

    test_escape ();
    test_long ();
    test_threads ();

    diod_log_fini ();
    unlink (logpath);

    done_testing ();
}

/*
 * vi:tabstop=4 shiftwidth=4 expandtab
 */
