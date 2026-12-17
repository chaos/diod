AM_CFLAGS = @WARNING_CFLAGS@

AM_CPPFLAGS = \
	-I$(top_srcdir) \
	$(MUNGE_CFLAGS) \
	$(CAP_CFLAGS) \
	$(LUA_CFLAGS)

noinst_LIBRARIES = libdiod.a

libdiod_a_SOURCES = \
	diod_auth.c \
	diod_auth.h \
	diod_log.c \
	diod_log.h \
	diod_conf.c \
	diod_conf.h \
	diod_sock.c \
	diod_sock.h \
	diod_fid.c \
	diod_fid.h \
	diod_ioctx.c \
	diod_ioctx.h \
	diod_xattr.c \
	diod_xattr.h \
	diod_exp.c \
	diod_exp.h \
	diod_ops.c \
	diod_ops.h \
	lsderr.c

if RDMA
libdiod_a_SOURCES += diod_rdma.c diod_rdma.h
endif

test_ldadd = \
	$(top_builddir)/src/libtest/libtest.a \
	$(builddir)/libdiod.a \
	$(top_builddir)/src/libnpclient/libnpclient.a \
	$(top_builddir)/src/libnpfs/libnpfs.a \
	$(top_builddir)/src/libhostlist/libhostlist.a \
	$(top_builddir)/src/liblsd/liblsd.a \
	$(builddir)/libdiod.a \
	$(top_builddir)/src/libtap/libtap.a \
	$(LUA_LIBS) \
	$(CAP_LIBS) \
	$(MUNGE_LIBS) \
	$(LIBPTHREAD)

TESTS = \
	test_configfile.t \
	test_read.t \
	test_directory.t \
	test_rename.t \
	test_stream.t \
	test_lock.t \
	test_multiuser.t \
	test_fcrdns.t \
	test_log.t \
	test_protocol.t

check_PROGRAMS = $(TESTS)
TEST_EXTENSIONS = .t
T_LOG_DRIVER = env AM_TAP_AWK='$(AWK)' $(SHELL) \
	$(top_srcdir)/config/tap-driver.sh

test_configfile_t_SOURCES = test/configfile.c
test_configfile_t_LDADD = $(test_ldadd)

test_read_t_SOURCES = test/read.c
test_read_t_LDADD = $(test_ldadd)

test_directory_t_SOURCES = test/directory.c
test_directory_t_LDADD = $(test_ldadd)

test_rename_t_SOURCES = test/rename.c
test_rename_t_LDADD = $(test_ldadd)

test_stream_t_SOURCES = test/stream.c
test_stream_t_LDADD = $(test_ldadd)

test_lock_t_SOURCES = test/lock.c
test_lock_t_LDADD = $(test_ldadd)

test_multiuser_t_SOURCES = test/multiuser.c
test_multiuser_t_LDADD = $(test_ldadd)

test_fcrdns_t_SOURCES = test/fcrdns.c
test_fcrdns_t_LDADD = $(test_ldadd)

test_log_t_SOURCES = test/log.c
test_log_t_LDADD = $(test_ldadd)

test_protocol_t_SOURCES = test/protocol.c
test_protocol_t_LDADD = $(test_ldadd)
