/************************************************************\
 * Copyright 2010 Lawrence Livermore National Security, LLC
 * (c.f. AUTHORS, NOTICE.LLNS, COPYING)
 *
 * This file is part of the diod 9P server project.
 * For details, see https://github.com/chaos/diod.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
\************************************************************/

#ifndef LIBDIOD_DIOD_CONF_H
#define LIBDIOD_DIOD_CONF_H

#include "src/liblsd/list.h"

#define DFLT_DEBUGLEVEL         0
#define DFLT_NWTHREADS          16
#define MAX_NWTHREADS           1024
#define DFLT_MAXMMAP            0
#define DFLT_AUTH_REQUIRED      1
#define DFLT_HOSTNAME_LOOKUP    1
#define DFLT_STATFS_PASSTHRU    0
#define DFLT_ALLSQUASH          0
#define DFLT_SQUASHUSER         "nobody"
#define DFLT_RUNASUID           0
#define DFLT_LISTEN             "0.0.0.0:564"
#define DFLT_EXPORTALL          0
#ifdef HAVE_CONFIG_FILE
#define DFLT_CONFIGPATH     X_SYSCONFDIR "/diod.conf"
#endif
#define DFLT_LOGDEST            "stderr"

void	diod_conf_init (void);
void	diod_conf_fini (void);
void    diod_conf_init_config_file (char *path);

/* Reread the config file.  If it is not valid, log why and return -1
 * with the current settings unchanged.
 */
int     diod_conf_reload_config_file (void);

/* Hold a read lock while using the exports list or a string returned
 * by a diod_conf_get_*() function, and while calling
 * diod_conf_get_mounts(), since reloading the config file frees them.
 * Don't take it recursively.
 */
void    diod_conf_rdlock (void);
void    diod_conf_unlock (void);

char   *diod_conf_get_logdest (void);
int     diod_conf_opt_logdest (void);
void    diod_conf_set_logdest (char *s);

char   *diod_conf_get_configpath (void);
int     diod_conf_opt_configpath (void);

int     diod_conf_get_debuglevel (void);
int     diod_conf_opt_debuglevel (void);
void    diod_conf_set_debuglevel (int i);

int     diod_conf_get_nwthreads (void);
int     diod_conf_opt_nwthreads (void);
void    diod_conf_set_nwthreads (int i);
int     diod_conf_valid_nwthreads (long n);

int     diod_conf_get_auth_required (void);
int     diod_conf_opt_auth_required (void);
void    diod_conf_set_auth_required (int i);

int     diod_conf_get_hostname_lookup (void);
int     diod_conf_opt_hostname_lookup (void);
void    diod_conf_set_hostname_lookup (int i);

int     diod_conf_get_statfs_passthru (void);
int     diod_conf_opt_statfs_passthru (void);
void    diod_conf_set_statfs_passthru (int i);

int     diod_conf_get_allsquash (void);
int     diod_conf_opt_allsquash (void);
void    diod_conf_set_allsquash (int i);

char   *diod_conf_get_squashuser(void);
int     diod_conf_opt_squashuser(void);
void    diod_conf_set_squashuser(char *user);

uid_t   diod_conf_get_runasuid (void);
int     diod_conf_opt_runasuid (void);
void    diod_conf_set_runasuid (uid_t uid);

List    diod_conf_get_listen (void);
int     diod_conf_opt_listen (void);
void    diod_conf_clr_listen (void);
void    diod_conf_add_listen (char *s);

#define XFLAGS_RO           0x01
#define XFLAGS_SUPPRESS     0x02
#define XFLAGS_PRIVPORT     0x08
#define XFLAGS_NOAUTH       0x10

typedef struct {
    char         *path;
    char         *opts;
    int          oflags;
    char         *users;
    char         *hosts;
} Export;

List    diod_conf_get_exports (void); /* list-o-Export (caller must NOT free) */
int     diod_conf_opt_exports (void);
void    diod_conf_clr_exports (void);
void    diod_conf_add_exports (char *path);
void    diod_conf_validate_exports (void);
List    diod_conf_get_mounts (void); /* list-o-Export (caller must free) */

int     diod_conf_get_exportall (void);
int     diod_conf_opt_exportall (void);
void    diod_conf_set_exportall (int i);

char   *diod_conf_get_exportopts(void);
int     diod_conf_opt_exportopts(void);
void    diod_conf_set_exportopts(char *opts);

#endif

/*
 * vi:tabstop=4 shiftwidth=4 expandtab
 */
