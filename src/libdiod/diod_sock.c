/************************************************************\
 * Copyright 2010 Lawrence Livermore National Security, LLC
 * (c.f. AUTHORS, NOTICE.LLNS, COPYING)
 *
 * This file is part of the diod 9P server project.
 * For details, see https://github.com/chaos/diod.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
\************************************************************/

/* diod_sock.c - distributed I/O daemon socket operations */

#if HAVE_CONFIG_H
#include "config.h"
#endif
#include <stdlib.h>
#include <unistd.h>
#include <stdio.h>
#include <stdarg.h>
#include <errno.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <netdb.h>
#ifdef HAVE_LINUX_VM_SOCKETS_H
#include <linux/vm_sockets.h>
#endif
#include <signal.h>
#include <sys/param.h>
#include <sys/stat.h>
#include <string.h>
#include <stdint.h>
#include <sys/time.h>
#include <poll.h>
#include <pthread.h>

#include "src/libnpfs/npfs.h"
#include "src/liblsd/list.h"

#include "src/libdiod/diod_log.h"
#include "src/libdiod/diod_sock.h"

static int
_disable_nagle(int fd)
{
    int ret, i = 1;
    socklen_t len = sizeof (i);

    i = 1;
    ret = setsockopt (fd, IPPROTO_TCP, TCP_NODELAY, &i, len);
    if (ret < 0) {
        err ("setsockopt TCP_NODELAY");
        goto done;
    }
done:
    return ret;
}

/* Protect against resource leakage when cluster compute nodes are rebooted
 * without a clean unmount.  Transport read will get ECONNRESET after ~3m
 * if node is rebooted or ECONNABORTED(?) after ~22m if it stays down.
 *
 * Name             Default Diod    Desc
 * SO_KEEPALIVE     0       1       enable/disable keepalive
 * TCP_KEEPIDLE     7200    120     begin keepalives after idle (s)
 * TCP_KEEPINTVL    75      120     interval between keepalives (s)
 * TCP_KEEPCNT      9       9       number of keepalive attempts
 */
static int
_enable_keepalive(int fd)
{
    int ret, i;
    socklen_t len = sizeof (i);

    i = 1;
    ret = setsockopt (fd, SOL_SOCKET, SO_KEEPALIVE, &i, len);
    if (ret < 0) {
        err ("setsockopt SO_KEEPALIVE");
        goto done;
    }
    i = 120;
    ret = setsockopt (fd, IPPROTO_TCP, TCP_KEEPIDLE, &i, len);
    if (ret < 0) {
        err ("setsockopt SO_KEEPIDLE");
        goto done;
    }
    i = 120;
    ret = setsockopt (fd, IPPROTO_TCP, TCP_KEEPINTVL, &i, len);
    if (ret < 0) {
        err ("setsockopt SO_KEEPINTVL");
        goto done;
    }
    i = 9;
    ret = setsockopt (fd, IPPROTO_TCP, TCP_KEEPCNT, &i, len);
    if (ret < 0) {
        err ("setsockopt SO_KEEPCNT");
        goto done;
    }
done:
    return ret;
}

static int
_enable_reuseaddr(int fd)
{
    int ret, i;
    socklen_t len = sizeof (i);

    i = 1;
    ret = setsockopt (fd, SOL_SOCKET, SO_REUSEADDR, &i, len);
    if (ret < 0) {
        err ("setsockopt SO_REUSEADDR");
        goto done;;
    }
done:
    return ret;
}

static int
_poll_add (struct pollfd **fdsp, int *nfdsp, int fd)
{
    int nfds = *nfdsp;
    struct pollfd *fds = *fdsp;

    if (fds)
        fds = realloc (fds, sizeof(struct pollfd) * (nfds + 1));
    else
        fds = malloc (sizeof(struct pollfd) * (nfds + 1));
    if (!fds)
        goto nomem;
    fds[nfds++].fd = fd;
    *fdsp = fds;
    *nfdsp = nfds;
    return 0;
nomem:
    errno = ENOMEM;
    err ("diod_sock_listen");
    return -1;
}

/* Open/bind sockets for all addresses that can be associated with host:port,
 * and expand pollfd array (*fdsp) to contain the new file descriptors,
 * updating its size (*nfdsp) also.
 * Return the number of file descriptors added (can be 0).
 * This is a helper for diod_sock_listen ().
 */
static int
_setup_one_inet (char *host, char *port, struct pollfd **fdsp, int *nfdsp)
{
    struct addrinfo hints, *res = NULL, *r;
    int error, fd;
    int count = 0;

    memset (&hints, 0, sizeof(hints));
    hints.ai_family = PF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    if ((error = getaddrinfo (host, port, &hints, &res))) {
        msg ("getaddrinfo: %s:%s: %s", host, port, gai_strerror(error));
        goto done;
    }
    if (res == NULL) {
        msg_exit ("listen address has no addrinfo: %s:%s", host, port);
        goto done;
    }
    for (r = res; r != NULL; r = r->ai_next) {
        if ((fd = socket (r->ai_family, r->ai_socktype, 0)) < 0) {
            err ("socket: %s:%s", host, port);
            continue;
        }
        (void)_enable_reuseaddr (fd);
        if (bind (fd, r->ai_addr, r->ai_addrlen) < 0) {
            err ("bind: %s:%s", host, port);
            close (fd);
            continue;
        }
        if (_poll_add (fdsp, nfdsp, fd) < 0)
            break;
        count++;
    }
    if (count > 0)
        msg ("Listening on %s:%s", host, port);
done:
    if (res)
        freeaddrinfo (res);
    return count;
}

static int
_setup_one_unix (char *path, struct pollfd **fdsp, int *nfdsp)
{
    struct sockaddr_un addr;
    struct stat sb;
    int e, fd = -1;
    mode_t oldumask;

    if (strlen (path) >= sizeof (addr.sun_path)) {
        msg ("%s: socket path is too long", path);
        goto error;
    }
    if ((fd = socket (AF_UNIX, SOCK_STREAM, 0)) < 0) {
        err ("socket");
        goto error;
    }
    /* Replace a stale socket, but nothing else.
     */
    if (lstat (path, &sb) == 0) {
        if (!S_ISSOCK (sb.st_mode)) {
            msg ("%s: exists and is not a socket", path);
            goto error;
        }
        if (unlink (path) < 0) {
            err ("unlink %s", path);
            goto error;
        }
    }
    else if (errno != ENOENT) {
        err ("%s", path);
        goto error;
    }
    memset (&addr, 0, sizeof (struct sockaddr_un));
    addr.sun_family = AF_UNIX;
    strncpy (addr.sun_path, path, sizeof (addr.sun_path) - 1);

    oldumask = umask (0111);
    e = bind (fd, (struct sockaddr *)&addr, sizeof (struct sockaddr_un));
    umask (oldumask);
    if (e < 0) {
        err ("bind %s", path);
        goto error;
    }
    if (_poll_add (fdsp, nfdsp, fd) < 0)
        goto error;
    msg ("Listening on %s", path);
    return 1;
error:
    if (fd != -1)
        close (fd);
    return 0;
}

int
diod_sock_is_vsock (const char *name)
{
    return name && !strncmp (name, DIOD_SOCK_VSOCK_PREFIX,
                             strlen (DIOD_SOCK_VSOCK_PREFIX));
}

static int
_parse_uint (const char *s, unsigned int *vp)
{
    char *end;
    unsigned long v;

    if (*s < '0' || *s > '9')
        return -1;
    errno = 0;
    v = strtoul (s, &end, 10);
    if (errno != 0 || *end != '\0' || v > UINT32_MAX)
        return -1;
    *vp = v;
    return 0;
}

int
diod_sock_parse_vsock (const char *name, unsigned int default_cid,
                       unsigned int *cid, unsigned int *port)
{
    char *cpy = NULL, *s, *colon;
    unsigned int c = default_cid, p;

    if (!diod_sock_is_vsock (name))
        goto inval;
    if (!(cpy = strdup (name + strlen (DIOD_SOCK_VSOCK_PREFIX))))
        return -1;
    s = cpy;
    if ((colon = strchr (s, ':'))) {
        *colon = '\0';
        if (_parse_uint (s, &c) < 0)
            goto inval;
        s = colon + 1;
    }
    if (_parse_uint (s, &p) < 0)
        goto inval;
    free (cpy);
    *cid = c;
    *port = p;
    return 0;
inval:
    free (cpy);
    errno = EINVAL;
    return -1;
}

#ifdef HAVE_LINUX_VM_SOCKETS_H
static int
_setup_one_vsock (char *name, struct pollfd **fdsp, int *nfdsp)
{
    struct sockaddr_vm addr;
    unsigned int cid, port;
    int fd = -1;

    if (diod_sock_parse_vsock (name, VMADDR_CID_ANY, &cid, &port) < 0) {
        msg ("invalid vsock address: %s", name);
        goto error;
    }
    if ((fd = socket (AF_VSOCK, SOCK_STREAM, 0)) < 0) {
        err ("socket: %s", name);
        goto error;
    }
    memset (&addr, 0, sizeof (addr));
    addr.svm_family = AF_VSOCK;
    addr.svm_cid = cid;
    addr.svm_port = port;
    if (bind (fd, (struct sockaddr *)&addr, sizeof (addr)) < 0) {
        err ("bind: %s", name);
        goto error;
    }
    if (_poll_add (fdsp, nfdsp, fd) < 0)
        goto error;
    msg ("Listening on %s", name);
    return 1;
error:
    if (fd != -1)
        close (fd);
    return 0;
}
#else
static int
_setup_one_vsock (char *name, struct pollfd **fdsp, int *nfdsp)
{
    msg ("vsock is not supported on this platform: %s", name);
    return 0;
}
#endif

static int
_listen_fds (struct pollfd *fds, int nfds)
{
    int i;

    for (i = 0; i < nfds; i++) {
        if (listen (fds[i].fd, 5) < 0) {
            err ("listen");
            return -1;
        }
    }
    return 0;
}

/* Split "host:port" or "[host]:port" into newly allocated host and
 * a pointer to port within it.  Return -1 if 's' is malformed.
 */
static int
_parse_inet (const char *s, char **hostp, char **portp)
{
    char *host, *hostend, *port;

    if (!(host = strdup (s[0] == '[' ? s + 1 : s))) {
        msg ("out of memory");
        return -1;
    }
    hostend = host;
    if (s[0] == '[') {
        if (!(hostend = strchr (host, ']')))
            goto inval;
        *hostend++ = '\0';
        if (*hostend != ':')
            goto inval;
    }
    if (!(port = strchr (hostend, ':')) || port[1] == '\0')
        goto inval;
    *port++ = '\0';
    *hostp = host;
    *portp = port;
    return 0;
inval:
    msg ("invalid listen address: %s (expected host:port)", s);
    free (host);
    return -1;
}

/* Set up listen ports based on list of strings, which can be
 * host:port, vsock:[cid:]port, or /path/to/unix_domain_socket format.
 * Return the number of file descriptors opened, or 0 if any address
 * could not be set up.
 */
int
diod_sock_listen (List l, struct pollfd **fdsp, int *nfdsp)
{
    ListIterator itr;
    char *s, *host, *port;
    int n;

    if (!(itr = list_iterator_create(l))) {
        msg ("out of memory");
        return 0;
    }
    while ((s = list_next(itr))) {
        if (s[0] == '/')
            n = _setup_one_unix (s, fdsp, nfdsp);
        else if (diod_sock_is_vsock (s))
            n = _setup_one_vsock (s, fdsp, nfdsp);
        else if (_parse_inet (s, &host, &port) == 0) {
            n = _setup_one_inet (host, port, fdsp, nfdsp);
            free (host);
        }
        else
            n = 0;
        if (n == 0)
            break;
    }
    list_iterator_destroy(itr);
    if (s != NULL || _listen_fds (*fdsp, *nfdsp) < 0)
        return 0;
    return *nfdsp;
}

void
diod_sock_startfd (Npsrv *srv, int fdin, int fdout, char *client_id, int flags)
{
    Npconn *conn;
    Nptrans *trans;

    trans = np_fdtrans_create (fdin, fdout);
    if (!trans) {
        errn (np_rerror (), "error creating transport for %s", client_id);
        (void)close (fdin);
        if (fdin != fdout)
            (void)close (fdout);
        return;
    }

    conn = np_conn_create (srv, trans, client_id, flags);
    if (!conn) {
        errn (np_rerror (), "error creating connection for %s", client_id);
        /* trans is destroyed in np_conn_create on failure */
        return;
    }
}

/* If 'addr' is an IPv4-mapped IPv6 address (::ffff:a.b.c.d), as an IPv6
 * socket sees an IPv4 client, store the IPv4 address in 'sin' and return
 * it.  Otherwise return 'addr'.
 */
static const struct sockaddr *
_unmap_v4 (const struct sockaddr *addr, struct sockaddr_in *sin)
{
    if (addr->sa_family == AF_INET6) {
        const struct sockaddr_in6 *sin6 = (const struct sockaddr_in6 *)addr;
        if (IN6_IS_ADDR_V4MAPPED (&sin6->sin6_addr)) {
            memset (sin, 0, sizeof (*sin));
            sin->sin_family = AF_INET;
            memcpy (&sin->sin_addr, &sin6->sin6_addr.s6_addr[12], 4);
            return (const struct sockaddr *)sin;
        }
    }
    return addr;
}

/* Return true if 'a' and 'b' are the same IP address.  Ports, and the
 * IPv6 scope ID and flow info, are ignored.
 */
static int
_addr_equal (const struct sockaddr *a, const struct sockaddr *b)
{
    struct sockaddr_in sa, sb;

    a = _unmap_v4 (a, &sa);
    b = _unmap_v4 (b, &sb);
    if (a->sa_family != b->sa_family)
        return 0;
    if (a->sa_family == AF_INET)
        return !memcmp (&((const struct sockaddr_in *)a)->sin_addr,
                        &((const struct sockaddr_in *)b)->sin_addr,
                        sizeof (struct in_addr));
    if (a->sa_family == AF_INET6)
        return !memcmp (&((const struct sockaddr_in6 *)a)->sin6_addr,
                        &((const struct sockaddr_in6 *)b)->sin6_addr,
                        sizeof (struct in6_addr));
    return 0;
}

int
diod_sock_addr_in_list (const struct sockaddr *addr,
                        const struct addrinfo *list)
{
    const struct addrinfo *r;

    for (r = list; r != NULL; r = r->ai_next) {
        if (r->ai_addr && _addr_equal (addr, r->ai_addr))
            return 1;
    }
    return 0;
}

int
diod_sock_name_matches_addr (const char *name, const struct sockaddr *addr)
{
    struct addrinfo hints, *res;
    int match;

    memset (&hints, 0, sizeof (hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo (name, NULL, &hints, &res) != 0)
        return 0;
    match = diod_sock_addr_in_list (addr, res);
    freeaddrinfo (res);
    return match;
}

/* Accept one connection on a ready fd and pass it on to the npfs 9P engine.
 */
void
diod_sock_accept_one (Npsrv *srv, int fd, int lookup)
{
    struct sockaddr_storage addr = {0};
    socklen_t addr_size = sizeof(addr);
    char host[NI_MAXHOST] = "", ip[NI_MAXHOST] = "", svc[NI_MAXSERV];
    int res, port;
    int flags = 0;

    fd = accept (fd, (struct sockaddr *)&addr, &addr_size);
    if (fd < 0) {
        if (!(errno == EWOULDBLOCK || errno == ECONNABORTED || errno == EPROTO
                                                            || errno == EINTR))
            err ("accept");
        return;
    }
    /* N.B. although glibc getnameinfo() sets ip to "localhost" for
     * AF_UNIX, musl libc fails with EAI_FAMILY.  Hence, getnameinfo() is
     * only attempted for non-AF_UNIX.  See also chaos/diod#160
     */
    if (addr.ss_family == AF_UNIX) {
        if (!lookup || gethostname (host, sizeof (host)) < 0)
            snprintf (host, sizeof (host), "localhost");
    }
#ifdef HAVE_LINUX_VM_SOCKETS_H
    /* A vsock peer has no host name or IP address, so identify it by its
     * context ID.  The peer port is not checked for privport: it only
     * shows the peer bound it with privilege in its own (guest) kernel.
     */
    else if (addr.ss_family == AF_VSOCK) {
        struct sockaddr_vm *vm = (struct sockaddr_vm *)&addr;
        snprintf (host, sizeof (host), "vsock:%u", vm->svm_cid);
    }
#endif
    else {
        if ((res = getnameinfo ((struct sockaddr *)&addr, addr_size,
                                ip, sizeof(ip), svc, sizeof(svc),
                                NI_NUMERICHOST | NI_NUMERICSERV))) {
            msg ("getnameinfo: %s", gai_strerror(res));
            close (fd);
            return;
        }
        if (lookup && (res = getnameinfo ((struct sockaddr *)&addr, addr_size,
                                          host, sizeof(host), NULL, 0, 0))) {
            msg ("getnameinfo: %s", gai_strerror(res));
            close (fd);
            return;
        }
        /* If the name does not map back to the address, fall back to
         * the numeric address so the name cannot match an exports
         * hosts attribute.
         */
        if (lookup && strcmp (host, ip) != 0
                   && !diod_sock_name_matches_addr (host,
                                                    (struct sockaddr *)&addr)) {
            msg ("%s: reverse lookup returned %s, which does not resolve"
                 " back to it", ip, host);
            host[0] = '\0';
        }
        port = strtoul (svc, NULL, 10);
        if (port < IPPORT_RESERVED && port >= IPPORT_RESERVED / 2)
            flags |= CONN_FLAGS_PRIVPORT;
        (void)_disable_nagle (fd);
        (void)_enable_keepalive (fd);
    }
    diod_sock_startfd (srv, fd, fd, strlen(host) > 0 ? host : ip, flags);
}

/* Bind socket to a local IPv4 port < 1024.
 */
static int
_bind_priv_inet4 (int sockfd)
{
    struct sockaddr_in in;
    int port;
    int rc = -1;

    memset (&in, 0, sizeof(in));
    in.sin_family = AF_INET;
    in.sin_addr.s_addr = INADDR_ANY;

    for (port = IPPORT_RESERVED - 1; port >= IPPORT_RESERVED / 2; port--) {
        in.sin_port = htons ((ushort)port);
        rc = bind(sockfd, (struct sockaddr *) &in, sizeof(in));
        if (rc == 0 || (rc < 0 && errno != EADDRINUSE))
            break;
    }
    if (rc < 0 && errno == EADDRINUSE)
        errno = EAGAIN;
    return rc;
}

/* Bind socket to a local IPv6 port < 1024.
 */
static int
_bind_priv_inet6 (int sockfd)
{
    struct sockaddr_in6 in;
    int port;
    int rc = -1;

    memset (&in, 0, sizeof(in));
    in.sin6_family = AF_INET6;
    in.sin6_addr = in6addr_any;

    for (port = IPPORT_RESERVED - 1; port >= IPPORT_RESERVED / 2; port--) {
        in.sin6_port = htons ((ushort)port);
        rc = bind(sockfd, (struct sockaddr *) &in, sizeof(in));
        if (rc == 0 || (rc < 0 && errno != EADDRINUSE))
            break;
    }
    if (rc < 0 && errno == EADDRINUSE)
        errno = EAGAIN;
    return rc;
}

/* Connect to host:port.
 * Return fd on success, -1 on failure.
 */
int
diod_sock_connect_inet (char *host, char *port, int flags)
{
    int error, fd = -1;
    struct addrinfo hints, *res = NULL, *r;
    char *errmsg = NULL;
    int errnum = 0;

    memset (&hints, 0, sizeof (hints));
    hints.ai_family = PF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    if ((error = getaddrinfo (host, port, &hints, &res)) != 0) {
        if (!(flags & DIOD_SOCK_QUIET))
            msg ("getaddrinfo %s:%s: %s", host, port, gai_strerror (error));
        goto done;
    }
    if (!res) {
        if (!(flags & DIOD_SOCK_QUIET))
            msg ("could not look up %s:%s", host, port);
        goto done;
    }
    for (r = res; r != NULL; r = r->ai_next) {
        if ((fd = socket (r->ai_family, r->ai_socktype, 0)) < 0) {
            errnum = errno;
            errmsg = "socket";
            continue;
        }
        if (flags & DIOD_SOCK_PRIVPORT) {
            if (r->ai_family == AF_INET) {
                if (_bind_priv_inet4 (fd) < 0) {
                    errnum = errno;
                    errmsg = "_bind_resv_inet4";
                    (void)close (fd);
                    fd = -1;
                    continue;
                }
            } else if (r->ai_family == AF_INET6) {
                if (_bind_priv_inet6 (fd) < 0) {
                    errnum = errno;
                    errmsg = "_bind_resv_inet6";
                    (void)close (fd);
                    fd = -1;
                    continue;
                }
            } else {
                errnum = EINVAL;
                errmsg = "protocol";
                (void)close (fd);
                fd = -1;
                continue;
            }
        }
        (void)_disable_nagle (fd);
        if (connect (fd, r->ai_addr, r->ai_addrlen) < 0) {
            errnum = errno;
            errmsg = "connect";
            (void)close (fd);
            fd = -1;
        }
    }
    if (fd < 0 && errmsg && !(flags & DIOD_SOCK_QUIET))
        errn (errnum, "%s %s", errmsg, host);
    if (res)
        freeaddrinfo (res);
done:
    return fd;
}

int
diod_sock_connect_unix (char *path, int flags)
{
    struct sockaddr_un addr;
    int fd = -1;

    if (strlen (path) >= sizeof (addr.sun_path)) {
        if (!(flags & DIOD_SOCK_QUIET))
            msg ("%s: socket path is too long", path);
        errno = ENAMETOOLONG;
        goto error;
    }
    if ((fd = socket (AF_UNIX, SOCK_STREAM, 0)) < 0) {
        if (!(flags & DIOD_SOCK_QUIET))
            err ("socket");
        goto error;
    }
    memset (&addr, 0, sizeof (struct sockaddr_un));
    addr.sun_family = AF_UNIX;
    strncpy (addr.sun_path, path, sizeof (addr.sun_path) - 1);
    if (connect (fd, (struct sockaddr *)&addr, sizeof (struct sockaddr_un))<0) {
        if (!(flags & DIOD_SOCK_QUIET))
            err ("connect %s", path);
        goto error;
    }
    return fd;
error:
    if (fd != -1)
        close (fd);
    return -1;
}

/* Connect to vsock:[cid:]port.  CID defaults to VMADDR_CID_HOST,
 * i.e. a guest connecting to a server on its host.
 * Return fd on success, -1 on failure.
 */
#ifdef HAVE_LINUX_VM_SOCKETS_H
int
diod_sock_connect_vsock (char *name, int flags)
{
    struct sockaddr_vm addr;
    unsigned int cid, port;
    int fd = -1;

    if (diod_sock_parse_vsock (name, VMADDR_CID_HOST, &cid, &port) < 0) {
        if (!(flags & DIOD_SOCK_QUIET))
            err ("invalid vsock address %s", name);
        goto error;
    }
    if (flags & DIOD_SOCK_PRIVPORT) {
        errno = EINVAL;
        if (!(flags & DIOD_SOCK_QUIET))
            err ("privport is not supported with vsock");
        goto error;
    }
    if ((fd = socket (AF_VSOCK, SOCK_STREAM, 0)) < 0) {
        if (!(flags & DIOD_SOCK_QUIET))
            err ("socket");
        goto error;
    }
    memset (&addr, 0, sizeof (addr));
    addr.svm_family = AF_VSOCK;
    addr.svm_cid = cid;
    addr.svm_port = port;
    if (connect (fd, (struct sockaddr *)&addr, sizeof (addr)) < 0) {
        if (!(flags & DIOD_SOCK_QUIET))
            err ("connect %s", name);
        goto error;
    }
    return fd;
error:
    if (fd != -1)
        close (fd);
    return -1;
}
#else
int
diod_sock_connect_vsock (char *name, int flags)
{
    errno = EAFNOSUPPORT;
    if (!(flags & DIOD_SOCK_QUIET))
        err ("connect %s", name);
    return -1;
}
#endif

static int _diod_sock_connect_inet6(char *name, int flags)
{
    char *hoststart;
    char *hostend;
    char *port;

    hoststart = name + 1;
    if ((hostend = strchr (hoststart, ']'))) {
        port = strchr (hostend, ':');
        *hostend = '\0';
    } else {
        errno = EINVAL;
        if (!(flags & DIOD_SOCK_QUIET))
            err ("diod_sock_connect invalid address %s", name);
        return -1;
    }
    if (port) {
        port++;
        return diod_sock_connect_inet (hoststart, port, flags);
    } else {
        return diod_sock_connect_inet (hoststart, "564", flags);
    }
}

int
diod_sock_connect (char *name, int flags)
{
    int fd = -1;
    char *host = NULL;
    char *port;

    if (!name)
        fd = diod_sock_connect_inet ("localhost", "564", flags);
    else if (name[0] == '/')
        fd = diod_sock_connect_unix (name, flags);
    else if (diod_sock_is_vsock (name))
        fd = diod_sock_connect_vsock (name, flags);
    else if (!strchr (name, ':'))
        fd = diod_sock_connect_inet (name, "564", flags);
    else {
        if (!(host = strdup (name))) {
            errno = ENOMEM;
            if (!(flags & DIOD_SOCK_QUIET))
                err ("diod_sock_connect %s", name);
            goto done;
        }
        if (host[0] == '[') {
            fd = _diod_sock_connect_inet6(host, flags);
            goto done;
        }
        if (!(port = strchr (host, ':'))) {
            errno = EINVAL;
            if (!(flags & DIOD_SOCK_QUIET))
                err ("diod_sock_connect %s", name);
            goto done;
        }
        *port++ = '\0';
        fd = diod_sock_connect_inet (host, port, flags);
    }
done:
    if (host)
        free (host);
    return fd;
}

/*
 * vi:tabstop=4 shiftwidth=4 expandtab
 */
