/* Operating system layer.
 *
 * Every source file gets its system headers from here.  On POSIX systems
 * that is all this file does.  On Windows it maps the POSIX calls the code
 * uses (open, lstat, flock, pread, symlink, utimensat, opendir, ...) onto
 * Win32 in os_win32.c, with paths in UTF-8 as everywhere else.
 */
#ifndef SG_OS_H
#define SG_OS_H

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <pthread.h>

#ifndef _WIN32

#include <dirent.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef O_BINARY
#define O_BINARY 0
#endif
/* every path component an archive may name is fine on POSIX systems */
static inline int sg_os_name_ok(const char *c, size_t n)
{
    (void)c;
    (void)n;
    return 1;
}

#else /* _WIN32 ------------------------------------------------------------ */

#include <io.h>
#include <direct.h>
#include <unistd.h>
#include <pthread_time.h>           /* clock_gettime */

/* stat: our own struct, filled from GetFileInformationByHandle */
#undef stat
#undef lstat
#undef fstat
struct sg_w_stat {
    uint32_t st_mode;
    uint64_t st_size;
    uint32_t st_nlink;
    uint64_t st_dev, st_ino;
    struct timespec st_mtim;
};
#define stat sg_w_stat            /* both "struct stat" and "stat()" */
#define lstat sg_w_lstat
#define fstat sg_w_fstat
int sg_w_stat(const char *path, struct sg_w_stat *st);
int sg_w_lstat(const char *path, struct sg_w_stat *st);
int sg_w_fstat(int fd, struct sg_w_stat *st);

#ifndef S_IFLNK
#define S_IFLNK 0120000
#endif
#ifndef S_ISLNK
#define S_ISLNK(m) (((m) & S_IFMT) == S_IFLNK)
#endif

/* flags */
#define O_NOFOLLOW 0x10000000     /* checked by sg_w_open */
#ifndef ELOOP
#define ELOOP 114
#endif
#ifndef EWOULDBLOCK
#define EWOULDBLOCK 140
#endif
#define AT_FDCWD (-100)
#define AT_SYMLINK_NOFOLLOW 0x100
#define LOCK_SH 1
#define LOCK_EX 2
#define LOCK_NB 4
#define LOCK_UN 8
#define R_OK 4
#define W_OK 2
#define X_OK 1

#undef open
#undef close
#undef unlink
#undef rmdir
#undef mkdir
#undef chmod
#undef access
#undef ftruncate
#undef truncate
#undef fsync
#undef realpath
#undef rename
#define open(...) sg_w_open(__VA_ARGS__)
#define close(...) sg_w_close(__VA_ARGS__)
#define pread(...) sg_w_pread(__VA_ARGS__)
#define ftruncate(...) sg_w_ftruncate(__VA_ARGS__)
#define truncate(...) sg_w_truncate(__VA_ARGS__)
#define unlink(...) sg_w_unlink(__VA_ARGS__)
#define rmdir(...) sg_w_rmdir(__VA_ARGS__)
#define mkdir(...) sg_w_mkdir(__VA_ARGS__)
#define chmod(...) sg_w_chmod(__VA_ARGS__)
#define fchmod(...) sg_w_fchmod(__VA_ARGS__)
#define access(...) sg_w_access(__VA_ARGS__)
#define symlink(...) sg_w_symlink(__VA_ARGS__)
#define readlink(...) sg_w_readlink(__VA_ARGS__)
#define utimensat(...) sg_w_utimensat(__VA_ARGS__)
#define futimens(...) sg_w_futimens(__VA_ARGS__)
#define fsync(...) sg_w_fsync(__VA_ARGS__)
#define sync() sg_w_sync()
#define flock(...) sg_w_flock(__VA_ARGS__)
#define realpath(...) sg_w_realpath(__VA_ARGS__)
#define rename(...) sg_w_rename(__VA_ARGS__)
#define strtok_r(...) strtok_s(__VA_ARGS__)

int sg_w_open(const char *path, int flags, ...);
int sg_w_close(int fd);            /* also releases a folder lock */
ssize_t sg_w_pread(int fd, void *buf, size_t n, off_t pos);
int sg_w_ftruncate(int fd, off_t size);
int sg_w_truncate(const char *path, off_t size);
int sg_w_unlink(const char *path);
int sg_w_rmdir(const char *path);
int sg_w_mkdir(const char *path, int mode);
int sg_w_chmod(const char *path, int mode);
int sg_w_fchmod(int fd, int mode);
int sg_w_access(const char *path, int mode);
int sg_w_symlink(const char *target, const char *path);
ssize_t sg_w_readlink(const char *path, char *buf, size_t n);
int sg_w_utimensat(int dirfd, const char *path, const struct timespec ts[2],
                   int flags);
int sg_w_futimens(int fd, const struct timespec ts[2]);
int sg_w_fsync(int fd);
void sg_w_sync(void);
int sg_w_flock(int fd, int op);
char *sg_w_realpath(const char *path, char *resolved);
int sg_w_rename(const char *from, const char *to);   /* replaces `to` */
int sg_w_register(int add);    /* the .sand file type in the user's registry */

/* directories */
#undef DIR
#undef dirent
#define DIR sg_w_dir
#define dirent sg_w_dirent
#define opendir(...) sg_w_opendir(__VA_ARGS__)
#define readdir(...) sg_w_readdir(__VA_ARGS__)
#define closedir(...) sg_w_closedir(__VA_ARGS__)
struct sg_w_dirent {
    char d_name[1024];
};
typedef struct sg_w_dir sg_w_dir;
sg_w_dir *sg_w_opendir(const char *path);
struct sg_w_dirent *sg_w_readdir(sg_w_dir *d);
int sg_w_closedir(sg_w_dir *d);

/* Windows refuses some names (CON, a:b, trailing dot, ...) or reads them
 * as something else; an archive naming one is refused, not obeyed. */
int sg_os_name_ok(const char *c, size_t n);

/* helpers used directly */
char *sg_w_getcwd_utf8(void);        /* malloc'ed, '/' separators */
char *sg_w_fullpath(const char *p);  /* malloc'ed, '/' separators */
int sg_w_cpus(void);
void sg_w_kill_self(void);
/* argv as UTF-8, separators '/' for path-like arguments left as given */
char **sg_w_utf8_argv(int *argc);

#endif /* _WIN32 */
#endif
