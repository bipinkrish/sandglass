/* Windows side of os.h: the POSIX calls sandglass uses, on Win32.
 *
 * Paths are UTF-8 with '/' separators throughout sandglass; here they are
 * turned into UTF-16 with '\' (and the \\?\ prefix when long) for the wide
 * Win32 calls.  Files are opened with FILE_SHARE_DELETE and deleted with
 * POSIX semantics where the system has them, so an open file (the archive
 * while unpack holds it) can be deleted as on Unix.
 *
 * What maps how:
 *   flock      LockFileEx on files; a named mutex on folders (pack locks
 *              the folders it consumes); both go away with the process
 *   fsync      FlushFileBuffers; folders need nothing (NTFS journal)
 *   modes      only the owner-write bit survives, as the read-only
 *              attribute; folders keep none
 *   symlinks   CreateSymbolicLinkW (Developer Mode or admin rights);
 *              junctions are read as links too
 *   mtimes     SetFileTime, 100 ns resolution
 */
#ifdef _WIN32

#include "sg.h"

#include <windows.h>
#include <winioctl.h>
#include <shellapi.h>
#include <shlobj.h>                 /* SHChangeNotify */

/* ---- errors and strings ------------------------------------------------ */

static void set_errno(DWORD e)
{
    switch (e) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_DRIVE:
    case ERROR_BAD_NETPATH:
    case ERROR_BAD_PATHNAME:
        errno = ENOENT;
        break;
    case ERROR_ACCESS_DENIED:
    case ERROR_WRITE_PROTECT:
    case ERROR_CANNOT_MAKE:
        errno = EACCES;
        break;
    case ERROR_PRIVILEGE_NOT_HELD:
        errno = EPERM;
        break;
    case ERROR_FILE_EXISTS:
    case ERROR_ALREADY_EXISTS:
        errno = EEXIST;
        break;
    case ERROR_DIR_NOT_EMPTY:
        errno = ENOTEMPTY;
        break;
    case ERROR_DIRECTORY:
        errno = ENOTDIR;
        break;
    case ERROR_LOCK_VIOLATION:
    case ERROR_SHARING_VIOLATION:
    case ERROR_IO_PENDING:
        errno = EWOULDBLOCK;
        break;
    case ERROR_DISK_FULL:
    case ERROR_HANDLE_DISK_FULL:
        errno = ENOSPC;
        break;
    case ERROR_INVALID_NAME:
    case ERROR_INVALID_PARAMETER:
        errno = EINVAL;
        break;
    case ERROR_NOT_ENOUGH_MEMORY:
    case ERROR_OUTOFMEMORY:
        errno = ENOMEM;
        break;
    case ERROR_FILENAME_EXCED_RANGE:
        errno = ENAMETOOLONG;
        break;
    default:
        errno = EIO;
    }
}

/* UTF-8 path -> malloc'ed UTF-16, '\' separators, \\?\ when long */
static wchar_t *to_w(const char *p)
{
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, p, -1, NULL, 0);
    if (n <= 0) {
        errno = EILSEQ;
        return NULL;
    }
    wchar_t *w = malloc(((size_t)n + 8) * sizeof *w);
    if (!w) {
        errno = ENOMEM;
        return NULL;
    }
    MultiByteToWideChar(CP_UTF8, 0, p, -1, w + 7, n);
    wchar_t *s = w + 7;
    for (wchar_t *c = s; *c; c++)
        if (*c == L'/')
            *c = L'\\';
    int drive = ((s[0] | 0x20) >= L'a' && (s[0] | 0x20) <= L'z' && s[1] == L':' &&
                 s[2] == L'\\');
    int unc = s[0] == L'\\' && s[1] == L'\\' && s[2] != L'?' && s[2] != L'.';
    if (n > 240 && (drive || unc)) {     /* past MAX_PATH: \\?\ form */
        if (drive) {
            s -= 4;
            memcpy(s, L"\\\\?\\", 4 * sizeof *s);
        } else {                         /* \\server -> \\?\UNC\server */
            s -= 6;
            memcpy(s, L"\\\\?\\UNC", 7 * sizeof *s);
        }
    }
    memmove(w, s, (wcslen(s) + 1) * sizeof *w);
    return w;
}

/* UTF-16 -> malloc'ed UTF-8 with '/' separators */
static char *from_w(const wchar_t *w)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    if (n <= 0) {
        errno = EILSEQ;
        return NULL;
    }
    char *s = malloc((size_t)n);
    if (!s) {
        errno = ENOMEM;
        return NULL;
    }
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL);
    for (char *c = s; *c; c++)
        if (*c == '\\')
            *c = '/';
    if (!strncmp(s, "//?/UNC/", 8)) {
        memmove(s + 1, s + 7, strlen(s + 7) + 1);   /* -> //server/... */
        s[0] = '/';
    } else if (!strncmp(s, "//?/", 4)) {
        memmove(s, s + 4, strlen(s + 4) + 1);
    }
    return s;
}

static HANDLE fd_handle(int fd)
{
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    if (h == INVALID_HANDLE_VALUE)
        errno = EBADF;
    return h;
}

/* open a path for its attributes only */
static HANDLE open_meta(const char *path, DWORD access, int nofollow)
{
    wchar_t *w = to_w(path);
    if (!w)
        return INVALID_HANDLE_VALUE;
    HANDLE h = CreateFileW(w, access,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS |
                           (nofollow ? FILE_FLAG_OPEN_REPARSE_POINT : 0), NULL);
    if (h == INVALID_HANDLE_VALUE)
        set_errno(GetLastError());
    free(w);
    return h;
}

static int is_link_tag(DWORD attr, DWORD tag)
{
    return (attr & FILE_ATTRIBUTE_REPARSE_POINT) &&
           (tag == IO_REPARSE_TAG_SYMLINK || tag == IO_REPARSE_TAG_MOUNT_POINT);
}

/* ---- stat ---------------------------------------------------------------- */

#define EPOCH_DIFF 116444736000000000LL     /* 1601 -> 1970, 100 ns units */

static int fill_stat(HANDLE h, struct sg_w_stat *st, int as_link)
{
    BY_HANDLE_FILE_INFORMATION bi;
    FILE_ATTRIBUTE_TAG_INFO ti = {0};
    if (!GetFileInformationByHandle(h, &bi)) {
        set_errno(GetLastError());
        return -1;
    }
    if (!GetFileInformationByHandleEx(h, FileAttributeTagInfo, &ti, sizeof ti))
        ti.ReparseTag = 0;
    memset(st, 0, sizeof *st);
    DWORD a = bi.dwFileAttributes;
    if (as_link && is_link_tag(a, ti.ReparseTag))
        st->st_mode = S_IFLNK | 0777;
    else if (a & FILE_ATTRIBUTE_DIRECTORY)
        st->st_mode = S_IFDIR | 0755;
    else
        st->st_mode = S_IFREG | ((a & FILE_ATTRIBUTE_READONLY) ? 0444 : 0644);
    if (S_ISREG(st->st_mode))
        st->st_size = ((uint64_t)bi.nFileSizeHigh << 32) | bi.nFileSizeLow;
    st->st_nlink = bi.nNumberOfLinks;
    st->st_dev = bi.dwVolumeSerialNumber;
    st->st_ino = ((uint64_t)bi.nFileIndexHigh << 32) | bi.nFileIndexLow;
    int64_t t = (int64_t)(((uint64_t)bi.ftLastWriteTime.dwHighDateTime << 32) |
                          bi.ftLastWriteTime.dwLowDateTime) - EPOCH_DIFF;
    int64_t sec = t / 10000000, rest = t % 10000000;
    if (rest < 0) {
        sec--;
        rest += 10000000;
    }
    st->st_mtim.tv_sec = (time_t)sec;
    st->st_mtim.tv_nsec = (long)(rest * 100);
    return 0;
}

static int stat_path(const char *path, struct sg_w_stat *st, int nofollow)
{
    HANDLE h = open_meta(path, FILE_READ_ATTRIBUTES, nofollow);
    if (h == INVALID_HANDLE_VALUE)
        return -1;
    int r = fill_stat(h, st, nofollow);
    CloseHandle(h);
    return r;
}

int sg_w_stat(const char *path, struct sg_w_stat *st)
{
    return stat_path(path, st, 0);
}

int sg_w_lstat(const char *path, struct sg_w_stat *st)
{
    return stat_path(path, st, 1);
}

int sg_w_fstat(int fd, struct sg_w_stat *st)
{
    HANDLE h = fd_handle(fd);
    return h == INVALID_HANDLE_VALUE ? -1 : fill_stat(h, st, 1);
}

/* ---- open, read, size -------------------------------------------------- */

int sg_w_open(const char *path, int flags, ...)
{
    int mode = 0666;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, int);
        va_end(ap);
    }
    wchar_t *w = to_w(path);
    if (!w)
        return -1;
    int am = flags & (O_RDONLY | O_WRONLY | O_RDWR);
    DWORD access = am == O_WRONLY ? GENERIC_WRITE
                 : am == O_RDWR ? GENERIC_READ | GENERIC_WRITE : GENERIC_READ;
    DWORD disp = (flags & O_CREAT) && (flags & O_EXCL) ? CREATE_NEW
               : (flags & O_CREAT) && (flags & O_TRUNC) ? CREATE_ALWAYS
               : (flags & O_CREAT) ? OPEN_ALWAYS
               : (flags & O_TRUNC) ? TRUNCATE_EXISTING : OPEN_EXISTING;
    DWORD fl = FILE_FLAG_BACKUP_SEMANTICS;
    if (flags & O_NOFOLLOW)
        fl |= FILE_FLAG_OPEN_REPARSE_POINT;
    if ((flags & O_CREAT) && !(mode & 0200))
        fl |= FILE_ATTRIBUTE_READONLY;
    HANDLE h = CreateFileW(w, access,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, disp, fl, NULL);
    DWORD err = GetLastError();
    free(w);
    if (h == INVALID_HANDLE_VALUE) {
        set_errno(err);
        return -1;
    }
    if (flags & O_NOFOLLOW) {
        FILE_ATTRIBUTE_TAG_INFO ti;
        if (GetFileInformationByHandleEx(h, FileAttributeTagInfo, &ti, sizeof ti) &&
            is_link_tag(ti.FileAttributes, ti.ReparseTag)) {
            CloseHandle(h);
            errno = ELOOP;
            return -1;
        }
    }
    int fd = _open_osfhandle((intptr_t)h, (am == O_RDONLY ? _O_RDONLY : 0) |
                             (flags & O_APPEND ? _O_APPEND : 0));
    if (fd < 0) {
        CloseHandle(h);
        errno = EMFILE;
        return -1;
    }
    _setmode(fd, _O_BINARY);
    return fd;
}

ssize_t sg_w_pread(int fd, void *buf, size_t n, off_t pos)
{
    HANDLE h = fd_handle(fd);
    if (h == INVALID_HANDLE_VALUE)
        return -1;
    OVERLAPPED ov = {0};
    ov.Offset = (DWORD)((uint64_t)pos & 0xffffffffu);
    ov.OffsetHigh = (DWORD)((uint64_t)pos >> 32);
    DWORD want = n > (1u << 30) ? (1u << 30) : (DWORD)n, got = 0;
    if (!ReadFile(h, buf, want, &got, &ov)) {
        DWORD e = GetLastError();
        if (e == ERROR_HANDLE_EOF)
            return 0;
        set_errno(e);
        return -1;
    }
    return (ssize_t)got;
}

int sg_w_ftruncate(int fd, off_t size)
{
    errno_t e = _chsize_s(fd, (long long)size);
    if (e) {
        errno = e;
        return -1;
    }
    return 0;
}

int sg_w_truncate(const char *path, off_t size)
{
    int fd = sg_w_open(path, O_WRONLY);
    if (fd < 0)
        return -1;
    int r = sg_w_ftruncate(fd, size);
    int e = errno;
    sg_w_close(fd);
    errno = e;
    return r;
}

/* ---- locks and close --------------------------------------------------- */
/* LockFileEx locks go with the handle.  Folders cannot be locked that way,
 * so a folder lock is a named mutex derived from its full path, kept in
 * this table until the descriptor is closed. */

static struct { int fd; HANDLE mutex; } held[64];
static pthread_mutex_t held_mu = PTHREAD_MUTEX_INITIALIZER;

int sg_w_close(int fd)
{
    pthread_mutex_lock(&held_mu);
    for (int i = 0; i < 64; i++)
        if (held[i].mutex && held[i].fd == fd) {
            ReleaseMutex(held[i].mutex);
            CloseHandle(held[i].mutex);
            held[i].mutex = NULL;
        }
    pthread_mutex_unlock(&held_mu);
    return _close(fd);
}

int sg_w_flock(int fd, int op)
{
    HANDLE h = fd_handle(fd);
    if (h == INVALID_HANDLE_VALUE)
        return -1;
    BY_HANDLE_FILE_INFORMATION bi;
    if (!GetFileInformationByHandle(h, &bi)) {
        set_errno(GetLastError());
        return -1;
    }
    if (bi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
        /* volume serial + file index name the folder exactly */
        wchar_t name[96];
        _snwprintf(name, 96, L"Local\\sandglass-%08lx-%08lx%08lx",
                 (unsigned long)bi.dwVolumeSerialNumber,
                 (unsigned long)bi.nFileIndexHigh, (unsigned long)bi.nFileIndexLow);
        HANDLE m = CreateMutexW(NULL, TRUE, name);
        if (!m) {
            set_errno(GetLastError());
            return -1;
        }
        if (GetLastError() == ERROR_ALREADY_EXISTS) {
            CloseHandle(m);
            errno = EWOULDBLOCK;
            return -1;
        }
        pthread_mutex_lock(&held_mu);
        for (int i = 0; i < 64; i++)
            if (!held[i].mutex) {
                held[i].fd = fd;
                held[i].mutex = m;
                break;
            }
        pthread_mutex_unlock(&held_mu);
        return 0;
    }
    OVERLAPPED ov = {0};
    if (op & LOCK_UN)
        return UnlockFileEx(h, 0, MAXDWORD, MAXDWORD, &ov) ? 0 : -1;
    DWORD fl = (op & LOCK_EX ? LOCKFILE_EXCLUSIVE_LOCK : 0) |
               (op & LOCK_NB ? LOCKFILE_FAIL_IMMEDIATELY : 0);
    if (!LockFileEx(h, fl, 0, MAXDWORD, MAXDWORD, &ov)) {
        set_errno(GetLastError());
        return -1;
    }
    return 0;
}

int sg_w_fsync(int fd)
{
    HANDLE h = fd_handle(fd);
    if (h == INVALID_HANDLE_VALUE)
        return -1;
    if (!FlushFileBuffers(h)) {
        DWORD e = GetLastError();
        if (e == ERROR_ACCESS_DENIED || e == ERROR_INVALID_HANDLE)
            return 0;       /* read-only handle: nothing of ours to flush */
        set_errno(e);
        return -1;
    }
    return 0;
}

void sg_w_sync(void) {}

/* ---- delete, create ---------------------------------------------------- */

#define SG_FileDispositionInfoEx ((FILE_INFO_BY_HANDLE_CLASS)21)
#define SG_DISP_DELETE 0x1
#define SG_DISP_POSIX 0x2
#define SG_DISP_IGNORE_READONLY 0x10

/* want_dir: 1 rmdir, 0 unlink (a link to a folder counts as a file) */
static int remove_path(const char *path, int want_dir)
{
    HANDLE h = open_meta(path, DELETE | FILE_READ_ATTRIBUTES, 1);
    if (h == INVALID_HANDLE_VALUE)
        return -1;
    FILE_ATTRIBUTE_TAG_INFO ti = {0};
    GetFileInformationByHandleEx(h, FileAttributeTagInfo, &ti, sizeof ti);
    int link = is_link_tag(ti.FileAttributes, ti.ReparseTag);
    int dir = (ti.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !link;
    if (dir != want_dir) {
        CloseHandle(h);
        errno = want_dir ? ENOTDIR : EPERM;
        return -1;
    }
    DWORD flags = SG_DISP_DELETE | SG_DISP_POSIX | SG_DISP_IGNORE_READONLY;
    BOOL ok = SetFileInformationByHandle(h, SG_FileDispositionInfoEx, &flags,
                                         sizeof flags);
    if (!ok) {                       /* older Windows, FAT: classic delete */
        FILE_DISPOSITION_INFO d = {TRUE};
        ok = SetFileInformationByHandle(h, FileDispositionInfo, &d, sizeof d);
    }
    DWORD e = GetLastError();
    CloseHandle(h);
    if (!ok) {
        set_errno(e);
        return -1;
    }
    return 0;
}

int sg_w_unlink(const char *path) { return remove_path(path, 0); }

int sg_w_rename(const char *from, const char *to)
{
    wchar_t *wf = to_w(from), *wt = to_w(to);
    BOOL ok = wf && wt &&
              MoveFileExW(wf, wt, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    DWORD e = GetLastError();
    free(wf);
    free(wt);
    if (!ok) {
        set_errno(e);
        return -1;
    }
    return 0;
}
int sg_w_rmdir(const char *path) { return remove_path(path, 1); }

int sg_w_mkdir(const char *path, int mode)
{
    (void)mode;
    wchar_t *w = to_w(path);
    if (!w)
        return -1;
    BOOL ok = CreateDirectoryW(w, NULL);
    DWORD e = GetLastError();
    free(w);
    if (!ok) {
        set_errno(e);
        return -1;
    }
    return 0;
}

/* ---- modes and times --------------------------------------------------- */

int sg_w_chmod(const char *path, int mode)
{
    wchar_t *w = to_w(path);
    if (!w)
        return -1;
    DWORD a = GetFileAttributesW(w);
    BOOL ok = TRUE;
    if (a == INVALID_FILE_ATTRIBUTES) {
        ok = FALSE;
    } else if (!(a & FILE_ATTRIBUTE_DIRECTORY)) {
        DWORD n = (mode & 0200) ? (a & ~FILE_ATTRIBUTE_READONLY)
                                : (a | FILE_ATTRIBUTE_READONLY);
        if (n != a)
            ok = SetFileAttributesW(w, n ? n : FILE_ATTRIBUTE_NORMAL);
    }
    DWORD e = GetLastError();
    free(w);
    if (!ok) {
        set_errno(e);
        return -1;
    }
    return 0;
}

int sg_w_fchmod(int fd, int mode)
{
    HANDLE h = fd_handle(fd);
    if (h == INVALID_HANDLE_VALUE)
        return -1;
    FILE_BASIC_INFO bi;
    if (!GetFileInformationByHandleEx(h, FileBasicInfo, &bi, sizeof bi)) {
        set_errno(GetLastError());
        return -1;
    }
    if (bi.FileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        return 0;
    DWORD n = (mode & 0200) ? (bi.FileAttributes & ~FILE_ATTRIBUTE_READONLY)
                            : (bi.FileAttributes | FILE_ATTRIBUTE_READONLY);
    if (n == bi.FileAttributes)
        return 0;
    FILE_BASIC_INFO set = {0};               /* zero times: left alone */
    set.FileAttributes = n ? n : FILE_ATTRIBUTE_NORMAL;
    if (!SetFileInformationByHandle(h, FileBasicInfo, &set, sizeof set)) {
        set_errno(GetLastError());
        return -1;
    }
    return 0;
}

int sg_w_access(const char *path, int mode)
{
    (void)mode;                 /* Windows ACLs: try the operation instead */
    wchar_t *w = to_w(path);
    if (!w)
        return -1;
    DWORD a = GetFileAttributesW(w);
    DWORD e = GetLastError();
    free(w);
    if (a == INVALID_FILE_ATTRIBUTES) {
        set_errno(e);
        return -1;
    }
    return 0;
}

static FILETIME to_filetime(const struct timespec *t)
{
    int64_t v = (int64_t)t->tv_sec * 10000000 + t->tv_nsec / 100 + EPOCH_DIFF;
    if (v < 0)
        v = 0;
    FILETIME f = {(DWORD)((uint64_t)v & 0xffffffffu), (DWORD)((uint64_t)v >> 32)};
    return f;
}

static int set_times(HANDLE h, const struct timespec ts[2])
{
    FILETIME a = to_filetime(&ts[0]), m = to_filetime(&ts[1]);
    if (!SetFileTime(h, NULL, &a, &m)) {
        set_errno(GetLastError());
        return -1;
    }
    return 0;
}

int sg_w_utimensat(int dirfd, const char *path, const struct timespec ts[2],
                   int flags)
{
    (void)dirfd;
    HANDLE h = open_meta(path, FILE_WRITE_ATTRIBUTES,
                         flags & AT_SYMLINK_NOFOLLOW);
    if (h == INVALID_HANDLE_VALUE)
        return -1;
    int r = set_times(h, ts);
    CloseHandle(h);
    return r;
}

int sg_w_futimens(int fd, const struct timespec ts[2])
{
    HANDLE h = fd_handle(fd);
    return h == INVALID_HANDLE_VALUE ? -1 : set_times(h, ts);
}

/* ---- symbolic links ---------------------------------------------------- */

#ifndef SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE
#define SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE 0x2
#endif

int sg_w_symlink(const char *target, const char *path)
{
    /* Windows needs to know whether the target is a folder.  It may not
     * exist yet (unpack restores links before what they point to); then
     * a trailing '/' is the only hint. */
    int absolute = target[0] == '/' || (target[0] && target[1] == ':');
    char *dir = sg_dirname(path);
    char *full = absolute ? sg_strdup(target) : sg_join(dir ? dir : ".", target);
    free(dir);
    DWORD flags = SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE;
    size_t tl = strlen(target);
    if (full) {
        wchar_t *wf = to_w(full);
        DWORD a = wf ? GetFileAttributesW(wf) : INVALID_FILE_ATTRIBUTES;
        if ((a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) ||
            (tl && target[tl - 1] == '/'))
            flags |= SYMBOLIC_LINK_FLAG_DIRECTORY;
        free(wf);
        free(full);
    }
    /* the target is stored as given, only with '\' separators */
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, target, -1, NULL, 0);
    wchar_t *wt = n > 0 ? malloc((size_t)n * sizeof *wt) : NULL;
    wchar_t *wp = to_w(path);
    if (!wt || !wp) {
        free(wt);
        free(wp);
        errno = n > 0 ? ENOMEM : EILSEQ;
        return -1;
    }
    MultiByteToWideChar(CP_UTF8, 0, target, -1, wt, n);
    for (wchar_t *c = wt; *c; c++)
        if (*c == L'/')
            *c = L'\\';
    BOOL ok = CreateSymbolicLinkW(wp, wt, flags);
    if (!ok && GetLastError() == ERROR_INVALID_PARAMETER)   /* before 1703 */
        ok = CreateSymbolicLinkW(wp, wt,
                                 flags & ~SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE);
    DWORD e = GetLastError();
    free(wt);
    free(wp);
    if (!ok) {
        set_errno(e);
        return -1;
    }
    return 0;
}

typedef struct {
    ULONG tag;
    USHORT len, reserved;
    USHORT sub_off, sub_len, print_off, print_len;
    union {
        struct { ULONG flags; WCHAR buf[1]; } sym;
        struct { WCHAR buf[1]; } mount;
    } u;
} reparse_buf;

ssize_t sg_w_readlink(const char *path, char *buf, size_t n)
{
    HANDLE h = open_meta(path, FILE_READ_ATTRIBUTES, 1);
    if (h == INVALID_HANDLE_VALUE)
        return -1;
    union { reparse_buf r; char raw[MAXIMUM_REPARSE_DATA_BUFFER_SIZE]; } rb;
    DWORD got = 0;
    BOOL ok = DeviceIoControl(h, FSCTL_GET_REPARSE_POINT, NULL, 0, &rb, sizeof rb,
                              &got, NULL);
    DWORD e = GetLastError();
    CloseHandle(h);
    if (!ok) {
        if (e == ERROR_NOT_A_REPARSE_POINT)
            errno = EINVAL;
        else
            set_errno(e);
        return -1;
    }
    const WCHAR *base;
    if (rb.r.tag == IO_REPARSE_TAG_SYMLINK)
        base = rb.r.u.sym.buf;
    else if (rb.r.tag == IO_REPARSE_TAG_MOUNT_POINT)
        base = rb.r.u.mount.buf;
    else {
        errno = EINVAL;
        return -1;
    }
    USHORT off = rb.r.print_len ? rb.r.print_off : rb.r.sub_off;
    USHORT len = rb.r.print_len ? rb.r.print_len : rb.r.sub_len;
    size_t wl = len / sizeof(WCHAR);
    wchar_t *w = malloc((wl + 1) * sizeof *w);
    if (!w) {
        errno = ENOMEM;
        return -1;
    }
    memcpy(w, (const char *)base + off, len);
    w[wl] = 0;
    wchar_t *start = w;
    if (!wcsncmp(start, L"\\??\\", 4))
        start += 4;
    char *s = from_w(start);
    free(w);
    if (!s)
        return -1;
    size_t sl = strlen(s);
    if (sl > n)
        sl = n;
    memcpy(buf, s, sl);
    free(s);
    return (ssize_t)sl;
}

/* ---- paths ------------------------------------------------------------- */

char *sg_w_fullpath(const char *p)
{
    wchar_t *w = to_w(p);
    if (!w)
        return NULL;
    DWORD n = GetFullPathNameW(w, 0, NULL, NULL);
    wchar_t *f = n ? malloc((n + 1) * sizeof *f) : NULL;
    if (!f || !GetFullPathNameW(w, n + 1, f, NULL)) {
        free(w);
        free(f);
        errno = ENOENT;
        return NULL;
    }
    free(w);
    char *s = from_w(f);
    free(f);
    if (s) {                         /* no trailing '/', except "C:/" */
        size_t l = strlen(s);
        while (l > 3 && s[l - 1] == '/')
            s[--l] = 0;
    }
    return s;
}

char *sg_w_realpath(const char *path, char *resolved)
{
    wchar_t *w = to_w(path);
    if (!w)
        return NULL;
    DWORD a = GetFileAttributesW(w);
    DWORD e = GetLastError();
    free(w);
    if (a == INVALID_FILE_ATTRIBUTES) {
        set_errno(e);
        return NULL;
    }
    char *s = sg_w_fullpath(path);
    if (!s || !resolved)
        return s;
    size_t l = strlen(s);
    if (l >= 4096) {
        free(s);
        errno = ENAMETOOLONG;
        return NULL;
    }
    memcpy(resolved, s, l + 1);
    free(s);
    return resolved;
}

char *sg_w_getcwd_utf8(void)
{
    DWORD n = GetCurrentDirectoryW(0, NULL);
    wchar_t *w = n ? malloc((n + 1) * sizeof *w) : NULL;
    if (!w || !GetCurrentDirectoryW(n + 1, w)) {
        free(w);
        return NULL;
    }
    char *s = from_w(w);
    free(w);
    return s;
}

int sg_os_name_ok(const char *c, size_t n)
{
    static const char *reserved[] = {"CON", "PRN", "AUX", "NUL", "COM1", "COM2",
        "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9", "LPT1", "LPT2",
        "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9", "CONIN$",
        "CONOUT$"};
    if (!n)
        return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)c[i];
        if (ch < 32 || strchr("<>:\"\\|?*", ch))
            return 0;
    }
    if (c[n - 1] == '.' || c[n - 1] == ' ')
        return 0;
    size_t base = 0;                 /* "con.txt" is CON too */
    while (base < n && c[base] != '.')
        base++;
    while (base > 0 && c[base - 1] == ' ')
        base--;
    for (size_t r = 0; r < sizeof reserved / sizeof *reserved; r++)
        if (strlen(reserved[r]) == base && !_strnicmp(c, reserved[r], base))
            return 0;
    return 1;
}

/* ---- directories ------------------------------------------------------- */

struct sg_w_dir {
    HANDLE h;
    WIN32_FIND_DATAW fd;
    int first;
    struct sg_w_dirent ent;
};

sg_w_dir *sg_w_opendir(const char *path)
{
    char *pat = sg_join(path, "*");
    wchar_t *w = pat ? to_w(pat) : NULL;
    free(pat);
    if (!w)
        return NULL;
    sg_w_dir *d = calloc(1, sizeof *d);
    if (!d) {
        free(w);
        errno = ENOMEM;
        return NULL;
    }
    d->h = FindFirstFileExW(w, FindExInfoBasic, &d->fd, FindExSearchNameMatch,
                            NULL, FIND_FIRST_EX_LARGE_FETCH);
    DWORD e = GetLastError();
    free(w);
    if (d->h == INVALID_HANDLE_VALUE) {
        free(d);
        set_errno(e);
        return NULL;
    }
    d->first = 1;
    return d;
}

struct sg_w_dirent *sg_w_readdir(sg_w_dir *d)
{
    for (;;) {
        if (!d->first && !FindNextFileW(d->h, &d->fd))
            return NULL;
        d->first = 0;
        int n = WideCharToMultiByte(CP_UTF8, 0, d->fd.cFileName, -1, d->ent.d_name,
                                    (int)sizeof d->ent.d_name, NULL, NULL);
        if (n > 0)
            return &d->ent;
        /* a name that is not valid UTF-16 cannot be stored: skip it */
    }
}

int sg_w_closedir(sg_w_dir *d)
{
    if (d) {
        FindClose(d->h);
        free(d);
    }
    return 0;
}

/* ---- process ----------------------------------------------------------- */

int sg_w_cpus(void)
{
    DWORD n = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    return n ? (int)n : 1;
}

void sg_w_kill_self(void)
{
    TerminateProcess(GetCurrentProcess(), 137);
}

/* ---- file type ---------------------------------------------------------- */

#define SG_PROGID L"sandglass.archive"

static int reg_set(const wchar_t *key, const wchar_t *name, const wchar_t *value)
{
    LSTATUS e = RegSetKeyValueW(HKEY_CURRENT_USER, key, name, REG_SZ, value,
                                (DWORD)((wcslen(value) + 1) * sizeof(wchar_t)));
    if (e != ERROR_SUCCESS) {
        SetLastError((DWORD)e);
        return sg_fail(SG_EIO, "cannot write to the registry (error %lu)", (unsigned long)e);
    }
    return SG_OK;
}

/* .sand -> sandglass.archive, whose icon is resource 2 of this program
 * (src/sandglass.rc).  Under HKEY_CURRENT_USER: no administrator needed. */
int sg_w_register(int add)
{
    int rc = SG_OK;
    if (add) {
        wchar_t exe[32768], icon[32800];
        DWORD n = GetModuleFileNameW(NULL, exe, 32768);
        if (n == 0 || n >= 32768)
            return sg_fail(SG_EIO, "cannot find the path of sandglass.exe");
        swprintf(icon, 32800, L"%ls,-2", exe);
        if ((rc = reg_set(L"Software\\Classes\\.sand", NULL, SG_PROGID)) ||
            (rc = reg_set(L"Software\\Classes\\.sand", L"Content Type", L"application/x-sandglass")) ||
            (rc = reg_set(L"Software\\Classes\\" SG_PROGID, NULL, L"sandglass archive")) ||
            (rc = reg_set(L"Software\\Classes\\" SG_PROGID L"\\DefaultIcon", NULL, icon)))
            return rc;
    } else {
        RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\" SG_PROGID);
        /* .sand itself only if it still points to us */
        wchar_t cur[64];
        DWORD sz = sizeof cur;
        if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Classes\\.sand", NULL, RRF_RT_REG_SZ,
                         NULL, cur, &sz) == ERROR_SUCCESS && !wcscmp(cur, SG_PROGID))
            RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\.sand");
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);   /* Explorer redraws icons */
    return rc;
}

char **sg_w_utf8_argv(int *argc)
{
    SetConsoleOutputCP(CP_UTF8);
    int n = 0;
    wchar_t **wv = CommandLineToArgvW(GetCommandLineW(), &n);
    if (!wv)
        return NULL;
    char **v = calloc((size_t)n + 1, sizeof *v);
    for (int i = 0; v && i < n; i++)
        v[i] = from_w(wv[i]);          /* also turns '\' into '/' */
    LocalFree(wv);
    *argc = n;
    return v;
}

#endif /* _WIN32 */
