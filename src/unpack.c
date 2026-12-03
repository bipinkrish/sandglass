/* Unpack: archive -> folder, shrinking the archive as we go (--delete), or
 * leaving it as it is (--keep).  Also extract (copy chosen paths out,
 * archive unchanged), list and test. */
#define _GNU_SOURCE
#include "sg.h"

struct sg_unpacker {
    sg_archive *ar;
    char *dest;
    int sync;
    int skip_damaged;
    int keep;               /* archive left as it is (ar->readonly) */
    int threads;
    int have_sync;          /* Linux: sync() waits for completion */
    char *last_parent;      /* folder known to exist (cache) */
    char **touched;         /* folders to fsync at the end of a block */
    size_t ntouched, captouched;
    const char *const *want;  /* extract: chosen paths (NULL: all) */
    size_t nwant;
    int *found;
    sg_progress_fn progress;
    sg_unpack_result *r;
};
typedef struct sg_unpacker unpacker;

/* ---- helpers ----------------------------------------------------------- */

static int is_perm(int e) { return e == EACCES || e == EPERM; }

static void touch(unpacker *u, const char *dir)
{
    if (u->ntouched && !strcmp(u->touched[u->ntouched - 1], dir))
        return;
    if (u->ntouched == u->captouched) {
        size_t cap = u->captouched ? u->captouched * 2 : 64;
        char **v = realloc(u->touched, cap * sizeof *v);
        if (!v)
            return;
        u->touched = v;
        u->captouched = cap;
    }
    char *c = sg_strdup(dir);
    if (c)
        u->touched[u->ntouched++] = c;
}

static void touch_parent(unpacker *u, const char *path)
{
    char *d = sg_dirname(path);
    if (d) {
        touch(u, d);
        free(d);
    }
}

/* If permissions get in the way: open up the parent (and the path itself
 * unless it is a link), then the caller retries once. */
static void open_up(const char *path)
{
    char *parent = sg_dirname(path);
    struct stat st;
    if (parent && stat(parent, &st) == 0)
        chmod(parent, (st.st_mode & 07777) | 0700);
    free(parent);
    if (lstat(path, &st) == 0 && !S_ISLNK(st.st_mode))
        chmod(path, (st.st_mode & 07777) | 0600);
}

static int set_meta_fd(int fd, const sg_entry *e)
{
    struct timespec ts[2] = {{e->mtime / 1000000000, e->mtime % 1000000000},
                             {e->mtime / 1000000000, e->mtime % 1000000000}};
    if (ts[0].tv_nsec < 0) {             /* before 1970 */
        ts[0].tv_sec--;
        ts[0].tv_nsec += 1000000000;
        ts[1] = ts[0];
    }
    /* times first: setting them can clear the read-only attribute (Wine) */
    if (futimens(fd, ts) != 0 || fchmod(fd, e->mode & 07777) != 0)
        return sg_fail_errno("cannot set mode or time", NULL);
    return SG_OK;
}

static int set_meta(const char *path, const sg_entry *e, int is_link)
{
    struct timespec ts[2] = {{e->mtime / 1000000000, e->mtime % 1000000000},
                             {e->mtime / 1000000000, e->mtime % 1000000000}};
    if (ts[0].tv_nsec < 0) {
        ts[0].tv_sec--;
        ts[0].tv_nsec += 1000000000;
        ts[1] = ts[0];
    }
    if (is_link) {
        utimensat(AT_FDCWD, path, ts, AT_SYMLINK_NOFOLLOW);
        return SG_OK;
    }
    if (utimensat(AT_FDCWD, path, ts, 0) != 0)    /* first, as above */
        return sg_fail_errno("cannot set time", path);
    if (chmod(path, e->mode & 07777) != 0)
        return sg_fail_errno("cannot set mode", path);
    return SG_OK;
}

static int remove_path(unpacker *u, const char *path, const struct stat *st)
{
    int dir = S_ISDIR(st->st_mode);
    int r = dir ? rmdir(path) : unlink(path);
    if (r != 0 && is_perm(errno)) {
        open_up(path);
        r = dir ? rmdir(path) : unlink(path);
    }
    if (dir) {
        free(u->last_parent);
        u->last_parent = NULL;
    }
    if (r != 0)
        return sg_fail_errno("cannot remove", path);
    return SG_OK;
}

/* Map an archive path into the destination; create parent folders.
 * Refuses anything that could land outside the destination. */
static int prepare(unpacker *u, const sg_entry *e, char **out)
{
    const char *rel = e->path;
    size_t n = e->plen;
    /* every component must be non-empty and not "." or ".." */
    size_t i = 0;
    while (i <= n) {
        size_t j = i;
        while (j < n && rel[j] != '/')
            j++;
        size_t len = j - i;
        if (len == 0 || (len == 1 && rel[i] == '.') ||
            (len == 2 && rel[i] == '.' && rel[i + 1] == '.') ||
            !sg_os_name_ok(rel + i, len)) {
            char *s = sg_show(rel);
            int rc = sg_fail(SG_ECORRUPT, "unsafe path in archive: %s", s);
            free(s);
            return rc;
        }
        i = j + 1;
    }
    char *full = sg_join(u->dest, rel);
    if (!full)
        return sg_fail(SG_ENOMEM, "out of memory");
    char *parent = sg_dirname(full);
    if (!parent) {
        free(full);
        return sg_fail(SG_ENOMEM, "out of memory");
    }
    size_t dl = strlen(u->dest);
    if (strlen(parent) > dl &&
        (!u->last_parent || strcmp(parent, u->last_parent) != 0)) {
        for (char *p = parent + dl + 1; ; p++) {
            if (*p != '/' && *p != 0)
                continue;
            char save = *p;
            *p = 0;
            struct stat st;
            if (lstat(parent, &st) != 0) {
                int r = mkdir(parent, 0777);
                if (r != 0 && is_perm(errno)) {
                    open_up(parent);
                    r = mkdir(parent, 0777);
                }
                if (r != 0) {
                    int rc = sg_fail_errno("cannot create folder", parent);
                    free(parent);
                    free(full);
                    return rc;
                }
                touch_parent(u, parent);
            } else if (!S_ISDIR(st.st_mode)) {
                char *s = sg_show(parent);
                int rc = sg_fail(SG_EUSAGE, "%s is in the way and is not a "
                                 "folder", s);
                free(s);
                free(parent);
                free(full);
                return rc;
            }
            *p = save;
            if (!save)
                break;
        }
        free(u->last_parent);
        u->last_parent = parent;
    } else {
        free(parent);
    }
    *out = full;
    return SG_OK;
}

/* ---- the four entry kinds ---------------------------------------------- */

static int put_file(unpacker *u, const char *path, const sg_entry *e,
                    const uint8_t *chunk)
{
    struct stat st;
    int rc;
    if (lstat(path, &st) == 0 && !S_ISREG(st.st_mode) &&
        (rc = remove_path(u, path, &st)))
        return rc;
    int flags = O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW;
    int fd = open(path, flags, 0600);
    if (fd < 0 && is_perm(errno)) {
        open_up(path);
        fd = open(path, flags, 0600);
    }
    if (fd < 0)
        return sg_fail_errno("cannot write", path);
    rc = sg_write_all(fd, chunk, (size_t)e->size);
    /* metadata through the open descriptor, so one fsync covers it all */
    if (!rc)
        rc = set_meta_fd(fd, e);
    if (!rc && u->sync && !u->have_sync && fsync(fd) != 0)
        rc = sg_fail_errno("fsync", path);
    close(fd);
    if (!rc)
        u->r->files++;
    return rc;
}

static int same_bytes(const char *path, uint64_t off, const uint8_t *chunk,
                      size_t n, int *same)
{
    int fd = open(path, O_RDONLY | O_NOFOLLOW);
    if (fd < 0 && is_perm(errno)) {
        open_up(path);
        fd = open(path, O_RDONLY | O_NOFOLLOW);
    }
    if (fd < 0)
        return sg_fail_errno("cannot read", path);
    uint8_t *buf = malloc(n ? n : 1);
    size_t got = 0;
    int rc = buf ? sg_read_at(fd, off, buf, n, &got)
                 : sg_fail(SG_ENOMEM, "out of memory");
    close(fd);
    *same = !rc && got == n && memcmp(buf, chunk, n) == 0;
    free(buf);
    return rc;
}

/* Restore bytes [offset, offset+size) of a large file.  Segments come off
 * the archive in ascending offset order, so this is an append; repeating it
 * after a crash, or against a file partly there, gives the right bytes. */
static int put_segment(unpacker *u, const char *path, const sg_entry *e,
                       const uint8_t *chunk)
{
    uint64_t end = e->offset + e->size;
    struct stat st;
    int exists = lstat(path, &st) == 0, rc;
    if (exists && !S_ISREG(st.st_mode)) {
        if (e->offset) {
            char *s = sg_show(path);
            rc = sg_fail(SG_EUSAGE, "%s is in the way", s);
            free(s);
            return rc;
        }
        if ((rc = remove_path(u, path, &st)))
            return rc;
        exists = 0;
    }
    uint64_t cur = exists ? (uint64_t)st.st_size : 0;
    if (cur < e->offset && u->skip_damaged) {
        /* the segments before this one were in a block that was skipped
         * with an unreadable contents list: leave zeros there */
        int fd = open(path, O_RDWR | O_CREAT | O_NOFOLLOW, 0600);
        if (fd < 0 && is_perm(errno)) {
            open_up(path);
            fd = open(path, O_RDWR | O_CREAT | O_NOFOLLOW, 0600);
        }
        if (fd < 0)
            return sg_fail_errno("cannot write", path);
        rc = ftruncate(fd, (off_t)e->offset) ? sg_fail_errno("truncate", path)
                                             : SG_OK;
        close(fd);
        if (rc)
            return rc;
        sg_unpack_result *r = u->r;
        sg_hole *h = realloc(r->holes, (r->nholes + 1) * sizeof *h);
        if (!h)
            return sg_fail(SG_ENOMEM, "out of memory");
        r->holes = h;
        h[r->nholes++] = (sg_hole){cur, e->offset - cur, sg_strdup(e->path)};
        exists = lstat(path, &st) == 0;
        cur = e->offset;
    }
    if (cur < e->offset) {
        char *s = sg_show(path);
        rc = sg_fail(SG_EUSAGE, "%s: the first %llu bytes should already be "
                     "on disk but only %llu are; the archive was left "
                     "untouched", s, (unsigned long long)e->offset,
                     (unsigned long long)cur);
        free(s);
        return rc;
    }
    int already = 0;
    if (exists && cur >= end &&
        (rc = same_bytes(path, e->offset, chunk, (size_t)e->size, &already)))
        return rc;
    if (!already) {
        if (exists && cur > e->offset && st.st_nlink > 1) {
            char *s = sg_show(path);
            rc = sg_fail(SG_EUSAGE, "%s already exists with different contents "
                         "and has other hard links; move it away first", s);
            free(s);
            return rc;
        }
        int flags = O_RDWR | O_CREAT | O_NOFOLLOW;
        int fd = open(path, flags, 0600);
        if (fd < 0 && is_perm(errno)) {
            open_up(path);
            fd = open(path, flags, 0600);
        }
        if (fd < 0)
            return sg_fail_errno("cannot write", path);
        rc = SG_OK;
        if (cur > e->offset && ftruncate(fd, (off_t)e->offset) != 0)
            rc = sg_fail_errno("truncate", path);
        if (!rc && lseek(fd, (off_t)e->offset, SEEK_SET) < 0)
            rc = sg_fail_errno("seek", path);
        if (!rc)
            rc = sg_write_all(fd, chunk, (size_t)e->size);
        if (!rc && u->sync)
            rc = sg_fsync_full(fd);
        close(fd);
        if (rc)
            return rc;
        if (!exists && u->sync) {
            char *d = sg_dirname(path);
            if (d)
                sg_fsync_dir(d, 1);
            free(d);
        }
    }
    if (end == e->total) {
        if (lstat(path, &st) == 0 && (uint64_t)st.st_size != e->total) {
            int r = truncate(path, (off_t)e->total);
            if (r != 0 && is_perm(errno)) {
                open_up(path);
                r = truncate(path, (off_t)e->total);
            }
            if (r != 0)
                return sg_fail_errno("truncate", path);
        }
        if ((rc = set_meta(path, e, 0)))
            return rc;
        u->r->files++;
    }
    return SG_OK;
}

static int put_link(unpacker *u, const char *path, const sg_entry *e)
{
    struct stat st;
    int rc;
    if (lstat(path, &st) == 0 && (rc = remove_path(u, path, &st)))
        return rc;
    int r = symlink(e->target, path);
    if (r != 0 && is_perm(errno)) {
        open_up(path);
        r = symlink(e->target, path);
    }
    if (r != 0)
        return sg_fail_errno("cannot create link", path);
    set_meta(path, e, 1);
    u->r->files++;
    return SG_OK;
}

static int put_dir(unpacker *u, const char *path, const sg_entry *e)
{
    struct stat st;
    int exists = lstat(path, &st) == 0, rc;
    if (exists && !S_ISDIR(st.st_mode)) {
        if ((rc = remove_path(u, path, &st)))
            return rc;
        exists = 0;
    }
    if (!exists) {
        int r = mkdir(path, 0777);
        if (r != 0 && is_perm(errno)) {
            open_up(path);
            r = mkdir(path, 0777);
        }
        if (r != 0 && errno != EEXIST)
            return sg_fail_errno("cannot create folder", path);
    }
    return set_meta(path, e, 0);
}

/* ---- applying a block -------------------------------------------------- */

static int wanted(unpacker *u, const sg_entry *e)
{
    if (!u->want)
        return 1;
    int hit = 0;
    for (size_t i = 0; i < u->nwant; i++) {
        size_t wl = strlen(u->want[i]);
        if ((e->plen == wl && !memcmp(e->path, u->want[i], wl)) ||
            (e->plen > wl && !memcmp(e->path, u->want[i], wl) &&
             e->path[wl] == '/')) {
            u->found[i] = 1;
            hit = 1;
        }
    }
    return hit;
}

static int cmp_str_desc(const void *a, const void *b)
{
    return -strcmp(*(char *const *)a, *(char *const *)b);
}

static int apply(unpacker *u, const sg_entries *es, const uint8_t *data,
                 uint64_t data_len)
{
    uint64_t *offs = malloc((es->n ? es->n : 1) * sizeof *offs);
    if (!offs)
        return sg_fail(SG_ENOMEM, "out of memory");
    uint64_t pos = 0;
    for (size_t i = 0; i < es->n; i++) {
        offs[i] = pos;
        if (es->v[i].kind == 'F' || es->v[i].kind == 'S')
            pos += es->v[i].size;
    }
    if (pos != data_len) {
        free(offs);
        return sg_fail(SG_ECORRUPT, "block contents do not match its manifest");
    }
    int rc = SG_OK, need_sync = 0;
    /* Backwards: the reverse of the order in which they were packed. */
    for (size_t k = es->n; k-- > 0 && !rc;) {
        const sg_entry *e = &es->v[k];
        if (!wanted(u, e))
            continue;
        char *path = NULL;
        if ((rc = prepare(u, e, &path)))
            break;
        touch_parent(u, path);
        switch (e->kind) {
        case 'F':
            rc = put_file(u, path, e, data + offs[k]);
            need_sync = 1;
            break;
        case 'S':
            rc = put_segment(u, path, e, data + offs[k]);
            if (e->offset + e->size == e->total) {
                need_sync = 1;           /* final size, mode and mtime */
                touch(u, path);
            }
            break;
        case 'L':
            rc = put_link(u, path, e);
            need_sync = 1;
            break;
        default:
            rc = put_dir(u, path, e);
            touch(u, path);
            need_sync = 1;
        }
        free(path);
        if (!rc)
            rc = sg_probe("entry");
    }
    free(offs);
    if (!rc && u->sync && need_sync) {
        if (u->have_sync) {
            sync();
        } else {
            /* sync() does not wait here: fsync every folder touched
             * (children first), then one drive-cache barrier */
            qsort(u->touched, u->ntouched, sizeof *u->touched, cmp_str_desc);
            for (size_t i = 0; i < u->ntouched; i++)
                if (i == 0 || strcmp(u->touched[i], u->touched[i - 1]))
                    sg_fsync_dir(u->touched[i], 0);
            sg_fsync_dir(u->dest, 1);
        }
    }
    for (size_t i = 0; i < u->ntouched; i++)
        free(u->touched[i]);
    u->ntouched = 0;
    return rc;
}

/* ---- --skip-damaged ---------------------------------------------------- */

static int salvage(unpacker *u, const char *why)
{
    sg_archive *ar = u->ar;
    uint64_t end = ar->size, start;
    int rc = sg_ar_damaged_start(ar, &start);
    if (rc)
        return rc;
    if (end - start > SG_MAX_FRAME)
        return sg_fail(SG_ECORRUPT, "%s; the damage could not be narrowed down "
                       "to one block, so nothing was skipped", why);
    sg_damage d = {.offset = start, .bytes = end - start};
    d.error = sg_strdup(why);
    size_t sl = strlen(ar->path) + 40;
    d.saved_as = u->keep ? NULL : malloc(sl);
    if (!d.error || (!u->keep && !d.saved_as)) {
        free(d.error);
        free(d.saved_as);
        return sg_fail(SG_ENOMEM, "out of memory");
    }
    if (d.saved_as)
        snprintf(d.saved_as, sl, "%s.damaged-%llu", ar->path,
                 (unsigned long long)start);
    sg_entries ents = {0};
    int readable = sg_ar_manifest_between(ar, start, end, &ents);
    if (readable < 0) {
        free(d.error);
        free(d.saved_as);
        return readable;
    }
    d.readable = readable;
    /* save the raw bytes first: nothing is thrown away (with --keep they
     * simply stay in the archive) */
    int out = u->keep ? -1 : open(d.saved_as, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (out < 0 && !u->keep)
        rc = sg_fail_errno("cannot save the damaged block", d.saved_as);
    uint8_t *buf = rc || u->keep ? NULL : malloc(8 * MiB);
    if (!rc && !u->keep && !buf)
        rc = sg_fail(SG_ENOMEM, "out of memory");
    for (uint64_t pos = start; !rc && !u->keep && pos < end;) {
        size_t n = (size_t)(end - pos < 8 * MiB ? end - pos : 8 * MiB), got;
        if (!(rc = sg_read_at(ar->fd, pos, buf, n, &got)))
            rc = sg_write_all(out, buf, got);
        pos += n;
    }
    free(buf);
    if (out >= 0) {
        if (!rc && u->sync)
            rc = sg_fsync_full(out);
        close(out);
    }
    if (!rc && u->sync && !u->keep) {
        char *dir = sg_dirname(d.saved_as);
        if (dir)
            sg_fsync_dir(dir, 1);
        free(dir);
    }
    if (!rc && readable) {
        sg_entries keep = {0};
        uint64_t zn = 0;
        for (size_t i = 0; !rc && i < ents.n; i++) {
            sg_entry *e = &ents.v[i];
            if (e->kind == 'F') {
                rc = sg_entries_add(&d.lost, e);
                continue;
            }
            if (e->kind == 'S') {
                rc = sg_entries_add(&d.zeroed, e);
                zn += e->size;
            }
            if (!rc)
                rc = sg_entries_add(&keep, e);
        }
        uint8_t *zeros = rc ? NULL : calloc(1, zn ? zn : 1);
        if (!rc && !zeros)
            rc = sg_fail(SG_ENOMEM, "out of memory");
        if (!rc)
            rc = apply(u, &keep, zeros, zn);
        free(zeros);
        sg_entries_free(&keep);
    }
    sg_entries_free(&ents);
    if (!rc) {
        sg_unpack_result *r = u->r;
        sg_damage *v = realloc(r->damaged, (r->ndamaged + 1) * sizeof *v);
        if (!v)
            rc = sg_fail(SG_ENOMEM, "out of memory");
        else {
            r->damaged = v;
            v[r->ndamaged++] = d;
        }
    }
    if (rc) {
        free(d.error);
        free(d.saved_as);
        sg_entries_free(&d.lost);
        sg_entries_free(&d.zeroed);
        return rc;
    }
    if ((rc = sg_probe("salvaged")))
        return rc;
    return sg_ar_pop_to(ar, start);
}

/* ---- read-ahead -------------------------------------------------------- */
/* Blocks below the top are never changed until they reach the top, so they
 * can be read and decompressed early on other threads.  Applying, syncing
 * and cutting the archive stay on this thread, in order. */

typedef struct task {
    uint64_t end;
    int direct;             /* trailer unreadable: read it on the main thread */
    sg_frame fr;
    int rc;
    char msg[512];
    int started, done, cancelled;
    struct task *qnext;
} task;

typedef struct {
    sg_archive *ar;
    pthread_mutex_t mu;
    pthread_cond_t cv_work, cv_done;
    task *qhead, *qtail;
    int stop;
} pool;

static void *reader(void *arg)
{
    pool *p = arg;
    pthread_mutex_lock(&p->mu);
    for (;;) {
        while (!p->qhead && !p->stop)
            pthread_cond_wait(&p->cv_work, &p->mu);
        if (!p->qhead)
            break;
        task *t = p->qhead;
        p->qhead = t->qnext;
        if (!p->qhead)
            p->qtail = NULL;
        if (t->cancelled) {
            t->done = 1;
            pthread_cond_broadcast(&p->cv_done);
            continue;
        }
        t->started = 1;
        pthread_mutex_unlock(&p->mu);
        t->rc = sg_ar_frame_at(p->ar, t->end, SG_FRAME_FULL, &t->fr);
        if (t->rc)
            snprintf(t->msg, sizeof t->msg, "%s", sg_errmsg());
        pthread_mutex_lock(&p->mu);
        t->done = 1;
        pthread_cond_broadcast(&p->cv_done);
    }
    pthread_mutex_unlock(&p->mu);
    return NULL;
}

static int frame_done(unpacker *u, sg_frame *fr)
{
    int rc = apply(u, &fr->entries, fr->data, fr->raw_len);
    if (!rc)
        rc = sg_probe("applied");
    /* Only now, with the block's contents safely on disk, is the block
     * removed from the archive. */
    if (!rc)
        rc = sg_ar_pop_to(u->ar, fr->start);
    if (!rc)
        rc = sg_probe("popped");
    if (!rc) {
        u->r->raw += fr->raw_len;
        u->r->blocks++;
        if (u->progress)
            u->progress(u->r->raw, u->ar->size);
    }
    return rc;
}

static int run_serial(unpacker *u)
{
    while (!sg_ar_empty(u->ar)) {
        sg_frame fr;
        int rc = sg_ar_frame_at(u->ar, u->ar->size, SG_FRAME_FULL, &fr);
        if (rc == SG_ECORRUPT && u->skip_damaged) {
            char why[1024];
            snprintf(why, sizeof why, "%s", sg_errmsg());
            if ((rc = salvage(u, why)))
                return rc;
            continue;
        }
        if (rc)
            return rc;
        rc = frame_done(u, &fr);
        sg_frame_free(&fr);
        if (rc)
            return rc;
    }
    return SG_OK;
}

static int run_ahead(unpacker *u)
{
    pool p = {.ar = u->ar};
    pthread_mutex_init(&p.mu, NULL);
    pthread_cond_init(&p.cv_work, NULL);
    pthread_cond_init(&p.cv_done, NULL);
    int nt = u->threads, started = 0, rc = SG_OK;
    pthread_t *tids = calloc((size_t)nt, sizeof *tids);
    if (!tids)
        rc = sg_fail(SG_ENOMEM, "out of memory");
    for (int i = 0; !rc && i < nt; i++) {
        if (pthread_create(&tids[i], NULL, reader, &p) != 0)
            break;
        started++;
    }
    if (!rc && !started)
        rc = sg_fail(SG_EIO, "cannot start a thread");
    size_t qcap = (size_t)nt + 1;
    task **q = calloc(qcap, sizeof *q);
    size_t qh = 0, qn = 0;              /* ring buffer */
    if (!rc && !q)
        rc = sg_fail(SG_ENOMEM, "out of memory");
    uint64_t cursor = u->ar->size;
    int cursor_ok = 1;

    while (!rc) {
        while (qn < qcap && cursor_ok && cursor > SG_SIG_LEN) {
            task *t = calloc(1, sizeof *t);
            if (!t) {
                rc = sg_fail(SG_ENOMEM, "out of memory");
                break;
            }
            t->end = cursor;
            uint64_t below;
            if (sg_ar_frame_start(u->ar, cursor, &below) != SG_OK) {
                t->direct = 1;
                cursor_ok = 0;
            } else {
                cursor = below;
                pthread_mutex_lock(&p.mu);
                if (p.qtail)
                    p.qtail->qnext = t;
                else
                    p.qhead = t;
                p.qtail = t;
                pthread_cond_signal(&p.cv_work);
                pthread_mutex_unlock(&p.mu);
            }
            q[(qh + qn++) % qcap] = t;
            if (t->direct)
                break;
        }
        if (rc || !qn)
            break;
        task *t = q[qh];
        qh = (qh + 1) % qcap;
        qn--;
        if (t->direct) {
            t->rc = sg_ar_frame_at(u->ar, t->end, SG_FRAME_FULL, &t->fr);
            if (t->rc)
                snprintf(t->msg, sizeof t->msg, "%s", sg_errmsg());
        } else {
            pthread_mutex_lock(&p.mu);
            while (!t->done)
                pthread_cond_wait(&p.cv_done, &p.mu);
            pthread_mutex_unlock(&p.mu);
        }
        if (t->end != u->ar->size) {
            sg_frame_free(&t->fr);
            free(t);
            rc = sg_fail(SG_EIO, "internal error: read-ahead out of step");
            break;
        }
        if (t->rc == SG_ECORRUPT && u->skip_damaged) {
            /* drop what was read ahead, salvage, start afresh below */
            pthread_mutex_lock(&p.mu);
            for (size_t i = 0; i < qn; i++)
                q[(qh + i) % qcap]->cancelled = 1;
            for (size_t i = 0; i < qn; i++) {
                task *o = q[(qh + i) % qcap];
                while (!o->direct && !o->done)
                    pthread_cond_wait(&p.cv_done, &p.mu);
            }
            pthread_mutex_unlock(&p.mu);
            for (size_t i = 0; i < qn; i++) {
                task *o = q[(qh + i) % qcap];
                sg_frame_free(&o->fr);
                free(o);
            }
            qn = 0;
            rc = salvage(u, t->msg);
            sg_frame_free(&t->fr);
            free(t);
            cursor = u->ar->size;
            cursor_ok = 1;
            continue;
        }
        if (t->rc) {
            rc = sg_fail(t->rc, "%s", t->msg);
            sg_frame_free(&t->fr);
            free(t);
            break;
        }
        rc = frame_done(u, &t->fr);
        sg_frame_free(&t->fr);
        free(t);
    }
    /* stop the readers; wait for anything still queued */
    pthread_mutex_lock(&p.mu);
    for (size_t i = 0; q && i < qn; i++)
        q[(qh + i) % qcap]->cancelled = 1;
    p.stop = 1;
    pthread_cond_broadcast(&p.cv_work);
    pthread_mutex_unlock(&p.mu);
    for (int i = 0; i < started; i++)
        pthread_join(tids[i], NULL);
    for (size_t i = 0; q && i < qn; i++) {
        task *o = q[(qh + i) % qcap];
        sg_frame_free(&o->fr);
        free(o);
    }
    free(q);
    free(tids);
    pthread_mutex_destroy(&p.mu);
    pthread_cond_destroy(&p.cv_work);
    pthread_cond_destroy(&p.cv_done);
    return rc;
}

/* ---- public ------------------------------------------------------------ */

int sg_auto_unpack_threads(uint64_t block)
{
    if (block < MiB)
        block = MiB;
    long t = (long)((1024 * MiB) / (3 * block));
    long c = sg_cpus();
    if (t > c)
        t = c;
    if (t > 4)
        t = 4;
    return t < 1 ? 1 : (int)t;
}

static void unpacker_free(unpacker *u)
{
    free(u->dest);
    free(u->last_parent);
    for (size_t i = 0; i < u->ntouched; i++)
        free(u->touched[i]);
    free(u->touched);
}

void sg_unpack_result_free(sg_unpack_result *r)
{
    for (size_t i = 0; i < r->ndamaged; i++) {
        free(r->damaged[i].error);
        free(r->damaged[i].saved_as);
        sg_entries_free(&r->damaged[i].lost);
        sg_entries_free(&r->damaged[i].zeroed);
    }
    free(r->damaged);
    for (size_t i = 0; i < r->nholes; i++)
        free(r->holes[i].path);
    free(r->holes);
    memset(r, 0, sizeof *r);
}

int sg_unpack(const char *archive, const sg_unpack_opts *o,
              sg_unpack_result *r)
{
    memset(r, 0, sizeof *r);
    sg_archive ar;
    /* --keep: read only, shared with list/test/extract; a half-written or
     * damaged newest block is skipped in memory, never cut off */
    int rc = sg_ar_open(&ar, archive, 0, o->keep ? 0 : o->sync,
                        o->keep ? SG_LOCK_SH : SG_LOCK_EX);
    if (rc)
        return rc;
    ar.readonly = o->keep;
    rc = sg_ar_repair_tail(&ar, o->discard_damaged_tail, &r->repaired);
    if (rc == SG_ECORRUPT && o->skip_damaged)
        rc = SG_OK;                     /* the newest block: salvage it */
    /* With --keep nothing waits for a block to be on disk (the archive
     * still holds it), so there is no flush per block, only at the end. */
    unpacker u = {.ar = &ar, .sync = o->keep ? 0 : o->sync,
                  .skip_damaged = o->skip_damaged, .keep = o->keep,
                  .progress = o->progress, .r = r};
#ifdef __linux__
    u.have_sync = 1;
#endif
    char *destdir = o->dest ? sg_strdup(o->dest) : sg_dirname(archive);
    u.dest = destdir ? sg_abspath(destdir) : NULL;
    free(destdir);
    if (!rc && !u.dest)
        rc = sg_fail(SG_ENOMEM, "out of memory");
    if (!rc && mkdir(u.dest, 0777) != 0 && errno != EEXIST)
        rc = sg_fail_errno("cannot create folder", u.dest);
    if (!rc) {
        int threads = o->threads;
        if (threads <= 0) {
            uint64_t block = MiB;
            sg_frame fr;
            if (!sg_ar_empty(&ar)) {
                if (sg_ar_frame_at(&ar, ar.size, SG_FRAME_MANIFEST, &fr) == 0)
                    block = fr.raw_len;
                else
                    block = SG_MAX_FRAME;
                sg_frame_free(&fr);
            }
            threads = sg_auto_unpack_threads(block);
        }
        u.threads = threads;
        r->threads = threads;
        rc = threads > 1 ? run_ahead(&u) : run_serial(&u);
    }
    if (!rc && o->keep && o->sync) {
        sync();
        sg_fsync_dir(u.dest, 1);
    }
    /* removed while still locked, so no other run can open it meanwhile */
    if (!rc && !o->keep && unlink(archive) != 0)
        rc = sg_fail_errno("cannot remove the archive", archive);
    unpacker_free(&u);
    sg_ar_close(&ar);
    return rc;
}

int sg_extract(const char *archive, const char *const *paths, size_t npaths,
               const char *dest, uint64_t *files, uint64_t *blocks)
{
    sg_archive ar;
    int rc = sg_ar_open(&ar, archive, 0, 0, SG_LOCK_SH);
    if (rc)
        return rc;
    sg_unpack_result r = {0};
    unpacker u = {.ar = &ar, .sync = 0, .r = &r, .nwant = npaths};
    /* chosen paths without trailing slashes */
    char **want = calloc(npaths ? npaths : 1, sizeof *want);
    u.found = calloc(npaths ? npaths : 1, sizeof *u.found);
    u.dest = sg_abspath(dest ? dest : ".");
    if (!want || !u.found || !u.dest)
        rc = sg_fail(SG_ENOMEM, "out of memory");
    for (size_t i = 0; !rc && i < npaths; i++) {
        want[i] = sg_strdup(paths[i]);
        if (!want[i]) {
            rc = sg_fail(SG_ENOMEM, "out of memory");
            break;
        }
        size_t l = strlen(want[i]);
        while (l > 1 && want[i][l - 1] == '/')
            want[i][--l] = 0;
    }
    u.want = (const char *const *)want;
    /* walk the contents lists only; remember the blocks that matter */
    uint64_t *hits = NULL;
    size_t nh = 0;
    uint64_t end = ar.size;
    while (!rc && end > SG_SIG_LEN) {
        sg_frame fr;
        if ((rc = sg_ar_frame_at(&ar, end, SG_FRAME_MANIFEST, &fr)))
            break;
        int hit = 0;
        for (size_t i = 0; i < fr.entries.n; i++)
            hit |= wanted(&u, &fr.entries.v[i]);   /* marks every path */
        if (hit) {
            uint64_t *v = realloc(hits, (nh + 1) * sizeof *v);
            if (!v)
                rc = sg_fail(SG_ENOMEM, "out of memory");
            else {
                hits = v;
                hits[nh++] = end;
            }
        }
        end = fr.start;
        sg_frame_free(&fr);
    }
    if (!rc) {
        sg_buf miss = {0};
        for (size_t i = 0; i < npaths; i++) {
            if (!u.found[i]) {
                char *s = sg_show(want[i]);
                if (miss.n)
                    sg_buf_put(&miss, ", ", 2);
                sg_buf_put(&miss, s, strlen(s));
                free(s);
            }
        }
        if (miss.n) {
            sg_buf_put(&miss, "", 1);
            rc = sg_fail(SG_EUSAGE, "not in the archive: %s", (char *)miss.p);
        }
        sg_buf_free(&miss);
    }
    if (!rc && mkdir(u.dest, 0777) != 0 && errno != EEXIST)
        rc = sg_fail_errno("cannot create folder", u.dest);
    uint64_t nb = 0;
    for (size_t i = 0; !rc && i < nh; i++) {      /* top of the stack first */
        sg_frame fr;
        if ((rc = sg_ar_frame_at(&ar, hits[i], SG_FRAME_FULL, &fr)))
            break;
        rc = apply(&u, &fr.entries, fr.data, fr.raw_len);
        sg_frame_free(&fr);
        nb++;
    }
    if (files)
        *files = r.files;
    if (blocks)
        *blocks = nb;
    free(hits);
    for (size_t i = 0; want && i < npaths; i++)
        free(want[i]);
    free(want);
    free(u.found);
    unpacker_free(&u);
    sg_unpack_result_free(&r);
    sg_ar_close(&ar);
    return rc;
}

int sg_list(const char *archive, sg_entries *out)
{
    memset(out, 0, sizeof *out);
    sg_archive ar;
    int rc = sg_ar_open(&ar, archive, 0, 0, SG_LOCK_SH);
    if (rc)
        return rc;
    sg_entries rev = {0};
    uint64_t end = ar.size;
    while (!rc && end > SG_SIG_LEN) {
        sg_frame fr;
        if ((rc = sg_ar_frame_at(&ar, end, SG_FRAME_MANIFEST, &fr)))
            break;
        for (size_t i = fr.entries.n; !rc && i-- > 0;) {
            sg_entry *e = &fr.entries.v[i];
            if (e->kind == 'S' && e->offset + e->size != e->total)
                continue;               /* show a large file once */
            rc = sg_entries_add(&rev, e);
        }
        end = fr.start;
        sg_frame_free(&fr);
    }
    sg_ar_close(&ar);
    if (rc) {
        sg_entries_free(&rev);
        return rc;
    }
    for (size_t i = 0; i < rev.n / 2; i++) {      /* packing order */
        sg_entry t = rev.v[i];
        rev.v[i] = rev.v[rev.n - 1 - i];
        rev.v[rev.n - 1 - i] = t;
    }
    *out = rev;
    return SG_OK;
}

int sg_test(const char *archive, uint64_t *blocks, uint64_t *raw,
            uint64_t *size)
{
    sg_archive ar;
    int rc = sg_ar_open(&ar, archive, 0, 0, SG_LOCK_SH);
    if (rc)
        return rc;
    *blocks = *raw = 0;
    *size = ar.size;
    uint64_t end = ar.size;
    while (!rc && end > SG_SIG_LEN) {
        sg_frame fr;
        if ((rc = sg_ar_frame_at(&ar, end, SG_FRAME_FULL, &fr)))
            break;
        (*blocks)++;
        *raw += fr.raw_len;
        end = fr.start;
        sg_frame_free(&fr);
    }
    sg_ar_close(&ar);
    return rc;
}
