/************************************************************\
 * Copyright 2010 Lawrence Livermore National Security, LLC
 * (c.f. AUTHORS, NOTICE.LLNS, COPYING)
 *
 * This file is part of the diod 9P server project.
 * For details, see https://github.com/chaos/diod.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
\************************************************************/

/* diod_log.c - distributed I/O daemon logging code */

#if HAVE_CONFIG_H
#include "config.h"
#endif

#include <limits.h>
#include <ctype.h>
#include <libgen.h>
#include <errno.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <signal.h>

#include "diod_log.h"

static char log_prefix[32] = { 0 };
static char *filename = NULL;
static FILE *logf = NULL;

/* If 'path' is a program path, prefix is "name: ", where name is basename (path).
 * If 'path' ends in a space, omit the ": ", e.g. path of "# " is used verbatim.
 * If 'path' is NULL, there is no log prefix.
 */
void
diod_log_init (char *path)
{
    if (path) {
        char *cp = strrchr (path, '/');
        snprintf (log_prefix,
                  sizeof (log_prefix),
                  "%s%s",
                  cp ? cp + 1 : path,
                  isspace (path[strlen (path) - 1]) ? "" : ": ");
    }
    else
        log_prefix[0] = '\0';
    logf = stderr;
}

void
diod_log_fini (void)
{
    if (logf != NULL)
        fflush (logf);
    if (logf != stdout && logf != stderr && logf != NULL)
        fclose (logf);
    free (filename);
    filename = NULL;
}

void
diod_log_set_dest (char *s)
{
    FILE *f;

    if (strcmp (s, "stderr") == 0)
        logf = stderr;
    else if (strcmp (s, "stdout") == 0)
        logf = stdout;
    else if ((f = fopen (s, "a"))) {
        char *cpy = strdup (s);
        if (!cpy)
            msg_exit ("out of memory");
        if (logf != stdout && logf != stderr && logf != NULL)
            fclose (logf);
        logf = f;
        free (filename);
        filename = cpy;
    } else
        err_exit ("could not open %s for writing", s);
}

char *
diod_log_get_dest (void)
{
    int len = PATH_MAX + 1;
    char *res = malloc (len);

    if (!res)
        return NULL;
    snprintf (res, len, "%s", logf == stdout ? "stdout" :
                              logf == stderr ? "stderr" :
                              logf == NULL   ? "unknown" : filename);
    return res;
}

/* Return the length of the valid UTF-8 sequence at 'p' that is safe to
 * log as is, or 0 if it must be escaped.  Escape invalid or overlong
 * sequences, surrogates, C1 controls (some viewers treat U+0085 as a line
 * break), the line and paragraph separators, bidirectional controls, and
 * invisible characters, which can make a log line display differently
 * than it reads.
 */
static int
_utf8_safe_len (const unsigned char *p)
{
    unsigned int c;
    int n, i;

    if (p[0] < 0xc2)                /* continuation byte or overlong */
        return 0;
    else if (p[0] < 0xe0) {
        n = 2;
        c = p[0] & 0x1f;
    }
    else if (p[0] < 0xf0) {
        n = 3;
        c = p[0] & 0x0f;
    }
    else if (p[0] < 0xf5) {
        n = 4;
        c = p[0] & 0x07;
    }
    else
        return 0;
    for (i = 1; i < n; i++) {
        if ((p[i] & 0xc0) != 0x80)  /* also stops at the terminating NUL */
            return 0;
        c = (c << 6) | (p[i] & 0x3f);
    }
    if ((n == 3 && c < 0x800)
        || (n == 4 && (c < 0x10000 || c > 0x10ffff))
        || (c >= 0xd800 && c <= 0xdfff)
        || (c >= 0x80 && c <= 0x9f)
        || c == 0x061c                      /* Arabic letter mark */
        || (c >= 0x200b && c <= 0x200f)     /* zero width, LRM/RLM */
        || (c >= 0x2028 && c <= 0x202e)     /* separators, bidi */
        || (c >= 0x2060 && c <= 0x2069)     /* invisible, bidi isolates */
        || c == 0xfeff                      /* zero width no-break */
        || (c >= 0xe0000 && c <= 0xe007f))  /* tag characters */
        return 0;
    return n;
}

/* Copy 's' to 'buf' with backslash and unsafe characters escaped, so a
 * client-supplied string such as a file name cannot start a line that
 * looks like a separate log message, or disguise one.  Truncate to fit.
 */
static void
_escape (char *buf, size_t size, const char *s)
{
    const unsigned char *p = (const unsigned char *)s;
    size_t len = 0;
    int n;

    while (*p != '\0') {
        if (*p == '\\') {
            if (len + 2 >= size)
                break;
            buf[len++] = '\\';
            buf[len++] = '\\';
            p++;
        }
        else if (*p >= 0x20 && *p < 0x7f) {
            if (len + 1 >= size)
                break;
            buf[len++] = *p++;
        }
        else if (*p >= 0x80 && (n = _utf8_safe_len (p)) > 0) {
            if (len + n >= size)
                break;
            memcpy (buf + len, p, n);
            len += n;
            p += n;
        }
        else {
            if (len + 4 >= size)
                break;
            snprintf (buf + len, size - len, "\\x%02x", *p++);
            len += 4;
        }
    }
    buf[len] = '\0';
}

/* Write one log line.  Build it in a buffer and write it with a single
 * call, since stdio locks the stream per call, and a line written in
 * pieces could be split by another thread's message.
 */
static void
_log_line (const char *prefix, const char *s, const char *suffix)
{
    char line[4096];
    size_t len;

    snprintf (line, sizeof (line), "%s", prefix);
    len = strlen (line);
    _escape (line + len, sizeof (line) - len - 1, s);
    len += strlen (line + len);
    snprintf (line + len, sizeof (line) - len, "%s\n", suffix);
    len = strlen (line);
    if (line[len - 1] != '\n')     /* suffix was truncated */
        line[len - 1] = '\n';
    fputs (line, logf);
    fflush (logf);
}

static void
_verr (int errnum, const char *fmt, va_list ap)
{
    char buf[128];
    char errbuf[64];

    if (logf) {
#ifndef STRERROR_R_CHAR_P
        strerror_r (errnum, errbuf, sizeof (errbuf)); /* XSI version */
        char *s = errbuf;
#else
        char *s = strerror_r (errnum, errbuf, sizeof (errbuf)); /* GNU version */
#endif
        char suffix[sizeof (errbuf) + 2];

        vsnprintf (buf, sizeof (buf), fmt, ap);  /* ignore overflow */
        snprintf (suffix, sizeof (suffix), ": %s", s);
        _log_line (log_prefix, buf, suffix);
    }
}

void
diod_log_buf (const char *buf)
{
    if (logf && buf)
        _log_line ("", buf, "");
}

static void
diod_log_msg (const char *fmt, va_list ap)
{
    char buf[1024];

    if (logf) {
        vsnprintf (buf, sizeof (buf), fmt, ap);  /* ignore overflow */
        _log_line (log_prefix, buf, "");
    }
}

/* Log message and errno string, then exit.
 */
void
err_exit (const char *fmt, ...)
{
    va_list ap;

    va_start (ap, fmt);
    _verr (errno, fmt, ap);
    va_end (ap);
    exit (1);
}

/* Log message and errno string.
 */
void
err (const char *fmt, ...)
{
    va_list ap;

    va_start (ap, fmt);
    _verr (errno, fmt, ap);
    va_end (ap);
}

/* Log message and errnum string, then exit.
 */
void
errn_exit (int errnum, const char *fmt, ...)
{
    va_list ap;

    va_start (ap, fmt);
    _verr (errnum, fmt, ap);
    va_end (ap);
    exit (1);
}

/* Log message and errnum string.
 */
void
errn (int errnum, const char *fmt, ...)
{
    va_list ap;

    va_start (ap, fmt);
    _verr (errnum, fmt, ap);
    va_end (ap);
}


/* Log message, then exit.
 */
void
msg_exit (const char *fmt, ...)
{
    va_list ap;

    va_start (ap, fmt);
    diod_log_msg (fmt, ap);
    va_end (ap);
    exit (1);
}

/* Log message.
 */
void
msg (const char *fmt, ...)
{
    va_list ap;

    va_start (ap, fmt);
    diod_log_msg (fmt, ap);
    va_end (ap);
}

/*
 * vi:tabstop=4 shiftwidth=4 expandtab
 */
