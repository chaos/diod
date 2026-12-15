/************************************************************\
 * Copyright 2010 Lawrence Livermore National Security, LLC
 * (c.f. AUTHORS, NOTICE.LLNS, COPYING)
 *
 * This file is part of the diod 9P server project.
 * For details, see https://github.com/chaos/diod.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
\************************************************************/

/* diod_conf.c - config registry for distributed I/O daemon */

/* Attributes are set with the following precedence:
 *
 *    command line, config file, compiled-in default
 *
 * Users should call:
 * 1) diod_conf_init () - sets initial defaults
 * 2) diod_config_init_config_file () - override defaults with config file
 * 3) diod_conf_set_* - override config file with command line
 *
 * Config file can be reloaded on SIGHUP - any command line settings
 * will be protected from update with readonly flag (see below)
 */

#if HAVE_CONFIG_H
#include "config.h"
#endif
#include <unistd.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <errno.h>
#include <limits.h>
#if HAVE_CONFIG_FILE
#include <lua.h>
#include <lauxlib.h>
#include <lualib.h>
#endif
#include <stdarg.h>
#include <ctype.h>
#include <signal.h>
#include <pthread.h>

#include "src/liblsd/list.h"

#include "src/libdiod/diod_conf.h"
#include "src/libdiod/diod_log.h"

#ifndef _PATH_PROC_MOUNTS
#define _PATH_PROC_MOUNTS "/proc/mounts"
#endif

/* ro_mask values to protect attribute from overwrite by config file */
#define RO_DEBUGLEVEL           0x00000001
#define RO_NWTHREADS            0x00000002
#define RO_AUTH_REQUIRED        0x00000008
#define RO_RUNASUID             0x00000010
#define RO_LISTEN               0x00000040
#define RO_MAXMMAP              0x00000080
#define RO_EXPORTS              0x00000100
#define RO_STATSLOG             0x00000200
#define RO_CONFIGPATH           0x00000400
#define RO_LOGDEST              0x00000800
#define RO_EXPORTALL            0x00001000
#define RO_EXPORTOPTS           0x00002000
#define RO_ALLSQUASH            0x00004000
#define RO_SQUASHUSER           0x00008000
#define RO_STATFS_PASSTHRU      0x00010000
#define RO_AUTH_REQUIRED_CTL    0x00020000
#define RO_HOSTNAME_LOOKUP      0x00040000

typedef struct {
    int          debuglevel;
    int          nwthreads;
    int          auth_required;
    int          hostname_lookup;
    int          statfs_passthru;
    int          allsquash;
    char        *squashuser;
    uid_t        runasuid;
    List         listen;
    int          exportall;
    char        *exportopts;
    List         exports;
    char        *configpath;
    char        *logdest;
    int          ro_mask;
} Conf;

static Conf config;

/* Reload replaces the exports list and frees strings such as squashuser
 * while worker threads may be using them, so readers of those hold
 * this lock for as long as they use what they read.  glibc favors
 * readers by default, which would let a steady stream of attaches
 * hold off a reload indefinitely, so ask it to favor the writer.
 * Other C libraries (musl, FreeBSD) have no portable way to ask, so
 * there a reload can wait until attaches pause.  Readers should not
 * hold the lock across anything slow, such as a user lookup.
 */
#ifdef PTHREAD_RWLOCK_WRITER_NONRECURSIVE_INITIALIZER_NP
static pthread_rwlock_t config_lock =
    PTHREAD_RWLOCK_WRITER_NONRECURSIVE_INITIALIZER_NP;
#else
static pthread_rwlock_t config_lock = PTHREAD_RWLOCK_INITIALIZER;
#endif

void
diod_conf_rdlock (void)
{
    int e = pthread_rwlock_rdlock (&config_lock);
    if (e != 0)
        msg_exit ("pthread_rwlock_rdlock: %s", strerror (e));
}

void
diod_conf_unlock (void)
{
    int e = pthread_rwlock_unlock (&config_lock);
    if (e != 0)
        msg_exit ("pthread_rwlock_unlock: %s", strerror (e));
}

/* Integer settings are read without the config lock, so reload stores
 * them atomically.  A worker may see some settings from before a reload
 * and some from after, but each one is either the old or the new value.
 */
static int
_getint (int *ip)
{
    return __atomic_load_n (ip, __ATOMIC_RELAXED);
}

static char *
_xstrdup (char *s)
{
    char *cpy = strdup (s);
    if (!cpy)
        msg_exit ("out of memory");
    return cpy;
}

static List
_xlist_create (ListDelF f)
{
    List new = list_create (f);
    if (!new)
        msg_exit ("out of memory");
    return new;
}

static void
_xlist_append (List l, void *item)
{
    if (!list_append (l, item))
        msg_exit ("out of memory");
}

static Export *
_create_export (char *path)
{
    Export *x = malloc (sizeof (*x));
    if (!x)
        return NULL;
    if (!(x->path = strdup (path))) {
        free (x);
        return NULL;
    }
    x->opts = NULL;
    x->hosts = NULL;
    x->users = NULL;
    x->oflags = 0;
    return x;
}

static Export *
_xcreate_export (char *path)
{
    Export *x = _create_export (path);
    if (!x)
        msg_exit ("out of memory");
    return x;
}

static void
_destroy_export (Export *x)
{
    free (x->path);
    if (x->opts)
        free (x->opts);
    if (x->hosts)
        free (x->hosts);
    if (x->users)
        free (x->users);
    free (x);
}

/* Set *errp to a newly allocated message and return -1.
 */
static int __attribute__ ((format (printf, 2, 3)))
_seterr (char **errp, const char *fmt, ...)
{
    va_list ap;
    int n;

    va_start (ap, fmt);
    n = vasprintf (errp, fmt, ap);
    va_end (ap);
    if (n < 0)
        msg_exit ("out of memory");
    return -1;
}

void
diod_conf_init (void)
{
    config.debuglevel = DFLT_DEBUGLEVEL;
    config.nwthreads = DFLT_NWTHREADS;
    config.auth_required = DFLT_AUTH_REQUIRED;
    config.hostname_lookup = DFLT_HOSTNAME_LOOKUP;
    config.statfs_passthru = DFLT_STATFS_PASSTHRU;
    config.allsquash = DFLT_ALLSQUASH;
    config.squashuser = _xstrdup (DFLT_SQUASHUSER);
    config.runasuid = DFLT_RUNASUID;
    config.listen = _xlist_create ((ListDelF)free);
    _xlist_append (config.listen, _xstrdup (DFLT_LISTEN));
    config.exports = _xlist_create ((ListDelF)_destroy_export);
    config.exportall = DFLT_EXPORTALL;
    config.exportopts = NULL;
#if defined(DFLT_CONFIGPATH)
    config.configpath = _xstrdup (DFLT_CONFIGPATH);
#else
    config.configpath = NULL;
#endif
    config.logdest = _xstrdup (DFLT_LOGDEST);
    config.ro_mask = 0;
}

void
diod_conf_fini (void)
{
    if (config.listen)
        list_destroy (config.listen);
    if (config.exports)
        list_destroy (config.exports);
    if (config.configpath)
        free (config.configpath);
    if (config.logdest)
        free (config.logdest);
    if (config.squashuser)
        free (config.squashuser);
    if (config.exportopts)
        free (config.exportopts);
}

/* logdest - logging destination
 */
char *diod_conf_get_logdest (void) { return config.logdest; }
int diod_conf_opt_logdest (void) { return config.ro_mask & RO_LOGDEST; }
void diod_conf_set_logdest (char *s)
{
    if (config.logdest)
        free (config.logdest);
    config.logdest = _xstrdup (s);
    config.ro_mask |= RO_LOGDEST;
}

/* configpath - config file path
 *    (set in diod_conf_init_config_file)
 */
char *diod_conf_get_configpath (void) { return config.configpath; }
int diod_conf_opt_configpath (void) { return config.ro_mask & RO_CONFIGPATH; }

/* debuglevel - turn debug channels on/off
 */
int diod_conf_get_debuglevel (void) { return config.debuglevel; }
int diod_conf_opt_debuglevel (void) { return config.ro_mask & RO_DEBUGLEVEL; }
void diod_conf_set_debuglevel (int i)
{
    config.debuglevel = i & 0xffff;
    config.ro_mask |= RO_DEBUGLEVEL;
}

/* nwthreads - number of worker threads to spawn in libnpfs
 */
int diod_conf_get_nwthreads (void) { return _getint (&config.nwthreads); }
int diod_conf_opt_nwthreads (void) { return config.ro_mask & RO_NWTHREADS; }
int diod_conf_valid_nwthreads (long n)
{
    return n >= 1 && n <= MAX_NWTHREADS;
}
void diod_conf_set_nwthreads (int i)
{
    config.nwthreads = i;
    config.ro_mask |= RO_NWTHREADS;
}

/* auth_required - whether to accept unauthenticated attaches
 */
int diod_conf_get_auth_required (void) { return _getint (&config.auth_required); }
int diod_conf_opt_auth_required (void) { return config.ro_mask & RO_AUTH_REQUIRED; }
void diod_conf_set_auth_required (int i)
{
    config.auth_required = i;
    config.ro_mask |= RO_AUTH_REQUIRED;
}

/* hostname_lookup - whether hostnames should be looked up
 */
int diod_conf_get_hostname_lookup (void) { return _getint (&config.hostname_lookup); }
int diod_conf_opt_hostname_lookup (void) { return config.ro_mask & RO_HOSTNAME_LOOKUP; }
void diod_conf_set_hostname_lookup (int i)
{
    config.hostname_lookup = i;
    config.ro_mask |= RO_HOSTNAME_LOOKUP;
}

/* statfs_passthru - whether statfs should return host f_type or V9FS_MAGIC
 */
int diod_conf_get_statfs_passthru (void) { return _getint (&config.statfs_passthru); }
int diod_conf_opt_statfs_passthru (void) { return config.ro_mask & RO_STATFS_PASSTHRU; }
void diod_conf_set_statfs_passthru (int i)
{
    config.statfs_passthru = i;
    config.ro_mask |= RO_STATFS_PASSTHRU;
}


/* allsquash - run server as squash suer and remap all attaches
 */
int diod_conf_get_allsquash (void) { return _getint (&config.allsquash); }
int diod_conf_opt_allsquash (void) { return config.ro_mask & RO_ALLSQUASH; }
void diod_conf_set_allsquash (int i)
{
    config.allsquash = i;
    config.ro_mask |= RO_ALLSQUASH;
}

/* squashuser - override 'nobody' as the squash user
 */
char *diod_conf_get_squashuser(void) { return config.squashuser; }
int diod_conf_opt_squashuser(void) { return config.ro_mask & RO_SQUASHUSER; }
void diod_conf_set_squashuser(char *user)
{
    if (config.squashuser)
        free (config.squashuser);
    config.squashuser = _xstrdup (user);
    config.ro_mask |= RO_SQUASHUSER;
}

/* runasuid - set to run server as one user (mount -o access=uid)
 */
uid_t diod_conf_get_runasuid (void) { return config.runasuid; }
int diod_conf_opt_runasuid (void) { return config.ro_mask & RO_RUNASUID; }
void diod_conf_set_runasuid (uid_t uid)
{
    config.runasuid = uid;
    config.ro_mask |= RO_RUNASUID;
}

/* listen - list of host:port strings for diod to listen on.
 */
List diod_conf_get_listen (void) { return config.listen; }
int diod_conf_opt_listen (void) { return config.ro_mask & RO_LISTEN; }
void diod_conf_clr_listen (void)
{
    list_destroy (config.listen);
    config.listen = _xlist_create ((ListDelF)free);
    config.ro_mask |= RO_LISTEN;
}
void diod_conf_add_listen (char *s)
{
    _xlist_append (config.listen, _xstrdup (s));
    config.ro_mask |= RO_LISTEN;
}

/* exports - list of paths of exported file systems
 */
List diod_conf_get_exports (void) { return config.exports; }
int diod_conf_opt_exports (void) { return config.ro_mask & RO_EXPORTS; }
void diod_conf_clr_exports (void)
{
    list_destroy (config.exports);
    config.exports = _xlist_create ((ListDelF)_destroy_export);
    config.ro_mask |= RO_EXPORTS;
}
static int
_parse_expopt (const char *s, int *fp, char **errp)
{
    int flags = 0;
    char *cpy, *item;
    char *saveptr = NULL;
    int rc = 0;

    cpy = _xstrdup ((char *)s);
    item = strtok_r (cpy, ",", &saveptr);
    while (item) {
        if (!strcmp (item, "ro"))
            flags |= XFLAGS_RO;
        else if (!strcmp (item, "suppress"))
            flags |= XFLAGS_SUPPRESS;
        else if (!strcmp (item, "privport"))
            flags |= XFLAGS_PRIVPORT;
        else if (!strcmp (item, "noauth"))
            flags |= XFLAGS_NOAUTH;
        else {
            rc = _seterr (errp, "unknown export option: %s", item);
            break;
        }
        item = strtok_r (NULL, ",", &saveptr);
    }
    free (cpy);
    if (rc == 0)
        *fp = flags;
    return rc;
}
/* Apply the global export options 'gopts' to an export that has no opts
 * of its own, then parse whichever opts the export ended up with into
 * x->oflags.
 */
static int
_apply_expopt (Export *x, const char *gopts, char **errp)
{
    if (!x->opts && gopts)
        x->opts = _xstrdup ((char *)gopts);
    if (x->opts)
        return _parse_expopt (x->opts, &x->oflags, errp);
    return 0;
}
void diod_conf_add_exports (char *path)
{
    Export *x = _xcreate_export (path);
    char *err;

    if (_apply_expopt (x, config.exportopts, &err) < 0)
        msg_exit ("%s", err);
    _xlist_append (config.exports, x);
    config.ro_mask |= RO_EXPORTS;

}
static int
_check_exports (List exports, int exportall, char **errp)
{
    ListIterator itr;
    Export *x;
    int rc = 0;

    if (exportall == 0 && list_count (exports) == 0)
        return _seterr (errp, "no exports defined");
    if ((itr = list_iterator_create (exports)) == NULL)
        msg_exit ("out of memory");
    while (rc == 0 && (x = list_next (itr))) {
        if (*x->path != '/' && strcmp (x->path, "ctl") != 0)
            rc = _seterr (errp, "exports should begin with '/'");
        else if (strstr (x->path, "/..") != 0)
            rc = _seterr (errp, "exports should not contain '/..'"); /* FIXME */
    }
    list_iterator_destroy (itr);
    return rc;
}
void diod_conf_validate_exports (void)
{
    char *err;

    if (_check_exports (config.exports, config.exportall, &err) < 0)
        msg_exit ("%s", err);
}

/* exportall - export everything in /proc/mounts
 */
int diod_conf_get_exportall (void) { return _getint (&config.exportall); }
int diod_conf_opt_exportall (void) { return config.ro_mask & RO_EXPORTALL; }
void diod_conf_set_exportall (int i)
{
    config.exportall = i;
    config.ro_mask |= RO_EXPORTALL;
}
List diod_conf_get_mounts (void)
{
    List l = NULL;
    FILE *f = NULL;
    Export *x;
    char *p, *path, buf[1024];
    char *err;

    if (!diod_conf_get_exportall ())
        goto error;
    if (!(l = list_create ((ListDelF)_destroy_export)))
        goto error;
    if (!(f = fopen (_PATH_PROC_MOUNTS, "r")))
        goto error;
    while (fgets (buf, sizeof(buf), f) != NULL) {
        if (buf[strlen(buf) - 1] == '\n')
            buf[strlen(buf) - 1] = '\0';
        if (!(p = strchr (buf, ' ')))
            continue;
        path = p + 1;
        if (!(p = strchr (path, ' ')))
            continue;
        *p = '\0';
        if (!(x = _create_export (path)))
            goto error;
        /* exportopts was checked when it was set */
        if (_apply_expopt (x, config.exportopts, &err) < 0) {
            free (err);
            _destroy_export (x);
            goto error;
        }
        if (!list_append (l, x)) {
            _destroy_export (x);
            goto error;
        }
    }
    fclose (f);
    return l;
error:
    if (f)
        fclose (f);
    if (l)
        list_destroy (l);
    return NULL;
}

/* exportopts - set global export options
 */
char *diod_conf_get_exportopts (void) { return config.exportopts; }
int diod_conf_opt_exportopts (void) { return config.ro_mask & RO_EXPORTOPTS; }
void diod_conf_set_exportopts(char *opts)
{
    char *err;
    int flags;

    if (_parse_expopt (opts, &flags, &err) < 0)
        msg_exit ("%s", err);
    if (config.exportopts)
        free (config.exportopts);
    config.exportopts = _xstrdup (opts);
    config.ro_mask |= RO_EXPORTOPTS;
}

#if HAVE_CONFIG_FILE
static void
_setint (int *ip, int i)
{
    __atomic_store_n (ip, i, __ATOMIC_RELAXED);
}

static void
_wrlock (void)
{
    int e = pthread_rwlock_wrlock (&config_lock);
    if (e != 0)
        msg_exit ("pthread_rwlock_wrlock: %s", strerror (e));
}

/* Return true if 'sb' is owned by root or the user running diod.
 */
static int
_trusted_owner (struct stat *sb)
{
    return (sb->st_uid == 0 || sb->st_uid == geteuid ());
}

/* The config file controls exports and authentication, so refuse one
 * that someone other than root or the diod user could modify or replace.
 * Like sshd StrictModes, check the file and each directory above it:
 * each must have a trusted owner and must not be writable by group or
 * other, except that a root-owned sticky directory such as /tmp is
 * allowed, since others cannot rename or remove a file they do not own
 * in it.  'sb' is from fstat() on the open file, so the file checked is
 * the one that is read.
 */
static int
_check_config_perms (const char *path, struct stat *sb, char **errp)
{
    char *rpath, *p;
    struct stat dsb;
    int rc = 0;

    if (!_trusted_owner (sb))
        return _seterr (errp, "%s: must be owned by root or uid %d",
                        path, (int)geteuid ());
    if ((sb->st_mode & (S_IWGRP | S_IWOTH)))
        return _seterr (errp, "%s: must not be writable by group or other",
                        path);

    if (!(rpath = realpath (path, NULL)))
        return _seterr (errp, "%s: %s", path, strerror (errno));
    while ((p = strrchr (rpath, '/'))) {
        if (p == rpath)
            p[1] = '\0';           /* keep "/" */
        else
            *p = '\0';
        if (stat (rpath, &dsb) < 0) {
            rc = _seterr (errp, "%s: %s", rpath, strerror (errno));
            break;
        }
        if (!_trusted_owner (&dsb)) {
            rc = _seterr (errp,
                          "%s: directory %s must be owned by root or uid %d",
                          path, rpath, (int)geteuid ());
            break;
        }
        if ((dsb.st_mode & (S_IWGRP | S_IWOTH))
            && !((dsb.st_mode & S_ISVTX) && dsb.st_uid == 0)) {
            rc = _seterr (errp, "%s: directory %s must not be writable by"
                          " group or other", path, rpath);
            break;
        }
        if (p == rpath)
            break;
    }
    free (rpath);
    return rc;
}

/* Open the config file once, check it, and read it into memory, so the
 * file that is checked is the file that is loaded.  Only a regular file
 * or /dev/null is accepted.  Set *bufp to NULL with *lenp = 0 for
 * /dev/null, which is read as an empty config.
 */
static int
_read_config_file (const char *path, char **bufp, size_t *lenp, char **errp)
{
    struct stat sb;
    char *buf = NULL;
    size_t len = 0;
    ssize_t n;
    int fd;
    int rc = -1;

    if ((fd = open (path, O_RDONLY | O_CLOEXEC | O_NONBLOCK)) < 0)
        return _seterr (errp, "%s: %s", path, strerror (errno));
    if (fstat (fd, &sb) < 0) {
        _seterr (errp, "%s: %s", path, strerror (errno));
        goto done;
    }
    if (S_ISCHR (sb.st_mode)) {
        struct stat nsb;

        if (stat ("/dev/null", &nsb) < 0
            || !S_ISCHR (nsb.st_mode) || sb.st_rdev != nsb.st_rdev) {
            _seterr (errp, "%s: not a regular file or /dev/null", path);
            goto done;
        }
    }
    else if (S_ISREG (sb.st_mode)) {
        if (_check_config_perms (path, &sb, errp) < 0)
            goto done;
        if (!(buf = malloc (sb.st_size + 1)))
            msg_exit ("out of memory");
        while (len < sb.st_size) {
            n = read (fd, buf + len, sb.st_size - len);
            if (n < 0) {
                if (errno == EINTR)
                    continue;
                _seterr (errp, "%s: %s", path, strerror (errno));
                free (buf);
                goto done;
            }
            if (n == 0)
                break;
            len += n;
        }
    }
    else {
        _seterr (errp, "%s: not a regular file or /dev/null", path);
        goto done;
    }
    *bufp = buf;
    *lenp = len;
    rc = 0;
done:
    close (fd);
    return rc;
}

/* The _lua_get* functions leave the result alone if 'key' is not set,
 * return 1 if it is set, and return -1 with *errp set if it is set to
 * a value of the wrong type.
 */
static int
_lua_getglobal_int (char *path, lua_State *L, char *key, int *ip,
                    char **errp)
{
    int res = 0;

    lua_getglobal (L, key);
    if (!lua_isnil (L, -1)) {
        lua_Number n = lua_tonumber (L, -1);

        if (!lua_isnumber (L, -1))
            res = _seterr (errp, "%s: `%s' should be number", path, key);
        /* Written so that NaN fails the range test before the cast. */
        else if (!(n >= INT_MIN && n <= INT_MAX) || n != (lua_Number)(int)n)
            res = _seterr (errp, "%s: `%s' should be an integer", path, key);
        else {
            if (ip)
                *ip = (int)n;
            res = 1;
        }
    }
    lua_pop (L, 1);

    return res;
}

static int
_lua_getglobal_string (char *path, lua_State *L, char *key, char **sp,
                       char **errp)
{
    int res = 0;
    char *cpy;

    lua_getglobal (L, key);
    if (!lua_isnil (L, -1)) {
        if (!lua_isstring (L, -1))
            res = _seterr (errp, "%s: `%s' should be string", path, key);
        else {
            cpy = _xstrdup ((char *)lua_tostring (L, -1));
            free (*sp);
            *sp = cpy;
            res = 1;
        }
    }
    lua_pop (L, 1);

    return res;
}

static int
_lua_getglobal_list_of_strings (char *path, lua_State *L, char *key, List *lp,
                                char **errp)
{
    int res = 0;
    int i;
    List l;

    lua_getglobal (L, key);
    if (!lua_isnil (L, -1)) {
        if (!lua_istable(L, -1)) {
            res = _seterr (errp, "%s: `%s' should be table", path, key);
            goto done;
        }
        l = _xlist_create ((ListDelF)free);
        for (i = 1; ;i++) {
            lua_pushinteger(L, (lua_Integer)i);
            lua_gettable (L, -2);
            if (lua_isnil (L, -1))
                break;
            if (!lua_isstring (L, -1)) {
                res = _seterr (errp, "%s: `%s[%d]' should be string",
                               path, key, i);
                lua_pop (L, 1);
                list_destroy (l);
                goto done;
            }
            _xlist_append (l, _xstrdup ((char *)lua_tostring (L, -1)));
            lua_pop (L, 1);
        }
        lua_pop (L, 1);
        list_destroy (*lp);
        *lp = l;
        res = 1;
    }
done:
    lua_pop (L, 1);

    return res;
}

static int
_lua_get_expattr (char *path, int i, lua_State *L, char *key, char **sp,
                  char **errp)
{
    int res = 0;

    lua_getfield (L, -1, key);
    if (!lua_isnil (L, -1)) {
         if (!lua_isstring (L, -1))
            res = _seterr (errp, "%s: `exports[%d].%s' requires string value",
                           path, i, key);
         else
            *sp = _xstrdup ((char *)lua_tostring (L, -1));
    }
    lua_pop (L, 1);
    return res;
}

/* Parse exports entry 'i', which is on top of the stack.
 */
static Export *
_lua_get_export (char *path, int i, lua_State *L, const char *gopts,
                 char **errp)
{
    Export *x;
    char *p = NULL;

    if (lua_isstring (L, -1))
        x = _xcreate_export ((char *)lua_tostring (L, -1));
    else if (lua_istable(L, -1)) {
        if (_lua_get_expattr (path, i, L, "path", &p, errp) < 0)
            return NULL;
        if (!p) {
            _seterr (errp, "%s: `exports[%d]' path is a required attribute",
                     path, i);
            return NULL;
        }
        x = _xcreate_export (p);
        free (p);
        if (_lua_get_expattr (path, i, L, "opts", &x->opts, errp) < 0
            || _lua_get_expattr (path, i, L, "users", &x->users, errp) < 0
            || _lua_get_expattr (path, i, L, "hosts", &x->hosts, errp) < 0)
            goto error;
        /* FIXME: check for illegal export attributes */
    } else {
        _seterr (errp, "%s: `exports[%d]' should be string/table", path, i);
        return NULL;
    }
    if (_apply_expopt (x, gopts, errp) < 0)
        goto error;
    return x;
error:
    _destroy_export (x);
    return NULL;
}

static int
_lua_getglobal_exports (char *path, lua_State *L, List *lp, const char *gopts,
                        char **errp)
{
    Export *x;
    int res = 0;
    int i;
    List l;

    lua_getglobal (L, "exports");
    if (!lua_isnil (L, -1)) {
        if (!lua_istable(L, -1)) {
            res = _seterr (errp, "%s: `exports' should be table", path);
            goto done;
        }
        l = _xlist_create ((ListDelF)_destroy_export);
        for (i = 1; ;i++) {
            lua_pushinteger(L, (lua_Integer)i);
            lua_gettable (L, -2);
            if (lua_isnil (L, -1))
                break;
            if (!(x = _lua_get_export (path, i, L, gopts, errp))) {
                lua_pop (L, 1);
                list_destroy (l);
                res = -1;
                goto done;
            }
            _xlist_append (l, x);
            lua_pop (L, 1);
        }
        lua_pop (L, 1);
        list_destroy (*lp);
        *lp = l;
        res = 1;
    }
done:
    lua_pop (L, 1);

    return res;
}

/* Copy the settings that can come from the config file, leaving out any
 * set on the command line, which a reload must not change.
 */
static void
_conf_copy (Conf *dst, Conf *src)
{
    memset (dst, 0, sizeof (*dst));
    dst->nwthreads = src->nwthreads;
    dst->auth_required = src->auth_required;
    dst->hostname_lookup = src->hostname_lookup;
    dst->statfs_passthru = src->statfs_passthru;
    dst->allsquash = src->allsquash;
    dst->exportall = src->exportall;
    dst->ro_mask = src->ro_mask;
}

static void
_conf_free (Conf *c)
{
    free (c->squashuser);
    free (c->logdest);
    free (c->exportopts);
    if (c->listen)
        list_destroy (c->listen);
    if (c->exports)
        list_destroy (c->exports);
}

/* Parse the config file at 'path' into 'c', which holds the current
 * settings.  Settings set on the command line (in ro_mask) are left
 * alone.  On error, return -1 with *errp set and 'c' partly updated.
 */
static int
_parse_config_file (char *path, Conf *c, char **errp)
{
    lua_State *L;
    char *buf = NULL;
    char *chunkname;
    size_t len = 0;
    int rc = -1;

    if (_read_config_file (path, &buf, &len, errp) < 0)
        return -1;
    if (!(L = luaL_newstate ()))
        msg_exit ("out of memory");

    /* Only base, table, string, and math are made available to the
     * config file.  io and os are deliberately left out.
     * N.B. in lua 5.1, luaopen_*() set the library globals as a side
     * effect.  In 5.2 and later they only leave the library table on
     * the stack and luaL_requiref() is needed to make it global.
     */
#if LUA_VERSION_NUM >= 502
    luaL_requiref (L, "_G", luaopen_base, 1);
    luaL_requiref (L, LUA_TABLIBNAME, luaopen_table, 1);
    luaL_requiref (L, LUA_STRLIBNAME, luaopen_string, 1);
    luaL_requiref (L, LUA_MATHLIBNAME, luaopen_math, 1);
    lua_pop (L, 4);
#else
    luaopen_base (L);
    luaopen_table (L);
    luaopen_string (L);
    luaopen_math (L);
#endif

    /* "@" makes Lua report errors as path:line, like luaL_loadfile.
     */
    if (asprintf (&chunkname, "@%s", path) < 0)
        msg_exit ("out of memory");
    if (luaL_loadbuffer (L, buf ? buf : "", len, chunkname)
        || lua_pcall (L, 0, 0, 0)) {
        _seterr (errp, "%s", lua_tostring (L, -1));
        free (chunkname);
        goto done;
    }
    free (chunkname);

    /* Don't override cmdline options when rereading config file.
     */
    if (!(c->ro_mask & RO_NWTHREADS)) {
        c->nwthreads = DFLT_NWTHREADS;
        if (_lua_getglobal_int (path, L, "nwthreads", &c->nwthreads,
                                errp) < 0)
            goto done;
        if (!diod_conf_valid_nwthreads (c->nwthreads)) {
            _seterr (errp, "%s: nwthreads must be from 1 to %d", path,
                     MAX_NWTHREADS);
            goto done;
        }
    }
    if (!(c->ro_mask & RO_AUTH_REQUIRED)) {
        c->auth_required = DFLT_AUTH_REQUIRED;
        if (_lua_getglobal_int (path, L, "auth_required", &c->auth_required,
                                errp) < 0)
            goto done;
    }
    if (!(c->ro_mask & RO_HOSTNAME_LOOKUP)) {
        c->hostname_lookup = DFLT_HOSTNAME_LOOKUP;
        if (_lua_getglobal_int (path, L, "hostname_lookup",
                                &c->hostname_lookup, errp) < 0)
            goto done;
    }
    if (!(c->ro_mask & RO_STATFS_PASSTHRU)) {
        c->statfs_passthru = DFLT_STATFS_PASSTHRU;
        if (_lua_getglobal_int (path, L, "statfs_passthru",
                                &c->statfs_passthru, errp) < 0)
            goto done;
    }
    /* userdb was removed.  Refuse it rather than ignore it, so a
     * config that relied on it fails at startup instead of later
     * rejecting attaches from users the server cannot look up.
     */
    switch (_lua_getglobal_int (path, L, "userdb", NULL, errp)) {
        case -1:
            goto done;
        case 1:
            _seterr (errp, "%s: `userdb' is no longer supported", path);
            goto done;
    }
    if (!(c->ro_mask & RO_ALLSQUASH)) {
        c->allsquash = DFLT_ALLSQUASH;
        if (_lua_getglobal_int (path, L, "allsquash", &c->allsquash,
                                errp) < 0)
            goto done;
    }
    if (!(c->ro_mask & RO_SQUASHUSER)) {
        c->squashuser = _xstrdup (DFLT_SQUASHUSER);
        if (_lua_getglobal_string (path, L, "squashuser", &c->squashuser,
                                   errp) < 0)
            goto done;
    }
    if (!(c->ro_mask & RO_LISTEN)) {
        c->listen = _xlist_create ((ListDelF)free);
        _xlist_append (c->listen, _xstrdup (DFLT_LISTEN));
        if (_lua_getglobal_list_of_strings (path, L, "listen", &c->listen,
                                            errp) < 0)
            goto done;
    }
    if (!(c->ro_mask & RO_LOGDEST)) {
        c->logdest = _xstrdup (DFLT_LOGDEST);
        if (_lua_getglobal_string (path, L, "logdest", &c->logdest,
                                   errp) < 0)
            goto done;
    }
    if (!(c->ro_mask & RO_EXPORTALL)) {
        c->exportall = DFLT_EXPORTALL;
        if (_lua_getglobal_int (path, L, "exportall", &c->exportall,
                                errp) < 0)
            goto done;
    }
    if (!(c->ro_mask & RO_EXPORTOPTS)) {
        int flags;

        if (_lua_getglobal_string (path, L, "exportopts", &c->exportopts,
                                   errp) < 0)
            goto done;
        if (c->exportopts
            && _parse_expopt (c->exportopts, &flags, errp) < 0)
            goto done;
    }
    if (!(c->ro_mask & RO_EXPORTS)) {
        c->exports = _xlist_create ((ListDelF)_destroy_export);
        if (_lua_getglobal_exports (path, L, &c->exports,
                                    (c->ro_mask & RO_EXPORTOPTS)
                                        ? config.exportopts : c->exportopts,
                                    errp) < 0)
            goto done;
    }
    rc = 0;
done:
    lua_close (L);
    free (buf);
    return rc;
}

/* Replace the settings in 'config' that 'c' parsed from the config
 * file, and free the old ones.  Caller holds the config write lock.
 */
static void
_conf_install (Conf *c)
{
    Conf old;

    memset (&old, 0, sizeof (old));
    if (!(c->ro_mask & RO_NWTHREADS))
        _setint (&config.nwthreads, c->nwthreads);
    if (!(c->ro_mask & RO_AUTH_REQUIRED))
        _setint (&config.auth_required, c->auth_required);
    if (!(c->ro_mask & RO_HOSTNAME_LOOKUP))
        _setint (&config.hostname_lookup, c->hostname_lookup);
    if (!(c->ro_mask & RO_STATFS_PASSTHRU))
        _setint (&config.statfs_passthru, c->statfs_passthru);
    if (!(c->ro_mask & RO_ALLSQUASH))
        _setint (&config.allsquash, c->allsquash);
    if (!(c->ro_mask & RO_EXPORTALL))
        _setint (&config.exportall, c->exportall);
    if (!(c->ro_mask & RO_SQUASHUSER)) {
        old.squashuser = config.squashuser;
        config.squashuser = c->squashuser;
        c->squashuser = NULL;
    }
    if (!(c->ro_mask & RO_LISTEN)) {
        old.listen = config.listen;
        config.listen = c->listen;
        c->listen = NULL;
    }
    if (!(c->ro_mask & RO_LOGDEST)) {
        old.logdest = config.logdest;
        config.logdest = c->logdest;
        c->logdest = NULL;
    }
    if (!(c->ro_mask & RO_EXPORTOPTS)) {
        old.exportopts = config.exportopts;
        config.exportopts = c->exportopts;
        c->exportopts = NULL;
    }
    if (!(c->ro_mask & RO_EXPORTS)) {
        old.exports = config.exports;
        config.exports = c->exports;
        c->exports = NULL;
    }
    _conf_free (&old);
}

/* Parse the config file into a new set of settings and install them
 * only if the whole file is valid, so a mistake in the file leaves
 * the current settings in place.  On reload ('path' is NULL), the
 * exports must still pass the checks applied at startup.
 */
static int
_load_config_file (char *path, int reload, char **errp)
{
    Conf c;
    int rc = -1;

    _conf_copy (&c, &config);
    if (_parse_config_file (path, &c, errp) < 0)
        goto done;
    if (reload && !(c.ro_mask & RO_EXPORTS)
        && _check_exports (c.exports, c.exportall, errp) < 0)
        goto done;
    _wrlock ();
    _conf_install (&c);
    diod_conf_unlock ();
    rc = 0;
done:
    _conf_free (&c);
    return rc;
}

void
diod_conf_init_config_file (char *path) /* FIXME: ENOMEM is fatal */
{
    char *err;

    if (path) {
        if (config.configpath)
            free (config.configpath);
        config.configpath = _xstrdup (path);
        config.ro_mask |= RO_CONFIGPATH;
    } else {
        if (config.configpath && access (config.configpath, R_OK) == 0)
            path = config.configpath;  /* missing default file is not fatal */
    }
    if (path && _load_config_file (path, 0, &err) < 0)
        msg_exit ("%s", err);
}

int
diod_conf_reload_config_file (void)
{
    char *err;

    if (!config.configpath)
        return 0;
    /* A missing file is not an error, as at startup, but say so, since
     * the operator who sent SIGHUP expects the file to be read.
     */
    if (access (config.configpath, R_OK) < 0) {
        msg ("%s: %s, keeping the current config", config.configpath,
             strerror (errno));
        return 0;
    }
    if (_load_config_file (config.configpath, 1, &err) < 0) {
        msg ("%s", err);
        free (err);
        return -1;
    }
    return 0;
}
#else
/* Allow no lua config + empty config file.
 * This is to allow regression tests to specify -c /dev/null and work
 * even if config support is disabled.
 */
void
diod_conf_init_config_file (char *path)
{
    struct stat sb;

    if (path) {
        if (config.configpath)
            free (config.configpath);
        config.configpath = _xstrdup (path);
        config.ro_mask |= RO_CONFIGPATH;
    } else {
        if (config.configpath && access (config.configpath, R_OK) == 0)
            path = config.configpath;  /* missing default file is not fatal */
    }
    if (path) {
        if (stat (path, &sb) < 0)
            err_exit ("%s", path);
        if (sb.st_size > 0)
            msg_exit ("no config suport - cannot parse contents of %s", path);
    }
}

int
diod_conf_reload_config_file (void)
{
    return 0;
}
#endif /* HAVE_CONFIG_FILE */

/*
 * vi:tabstop=4 shiftwidth=4 expandtab
 */
