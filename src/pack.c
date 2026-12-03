/* Pack: folder -> archive, deleting as we go (--delete), or leaving the
 * sources as they are (--keep).
 *
 * A block goes through: submit (compression starts, maybe on a worker
 * thread) -> retire (strictly in submission order: push + fsync, then run
 * the deletions that waited for it).  With N threads up to N blocks are in
 * RAM at once, but the disk never holds more than one extra block.
 *
 * --keep writes the same blocks in the same order, deletes nothing and
 * flushes once at the end.  It always makes a new archive: it writes
 * ARCHIVE.part and renames it when complete, so an interrupted run leaves
 * the sources untouched and no half archive under the real name. */
#define _GNU_SOURCE
#include "sg.h"

/* ---- deletions that wait for a block ----------------------------------- */

enum { ACT_UNLINK, ACT_RMDIR, ACT_TRUNCATE };

typedef struct {
    int kind;
    char *path;
    uint64_t off;
    mode_t mode;
} action;

typedef struct {
    action *v;
    size_t n, cap;
} actions;

static int acts_add(actions *a, int kind, const char *path, uint64_t off,
                    mode_t mode)
{
    if (a->n == a->cap) {
        size_t cap = a->cap ? a->cap * 2 : 16;
        action *v = realloc(a->v, cap * sizeof *v);
        if (!v)
            return sg_fail(SG_ENOMEM, "out of memory");
        a->v = v;
        a->cap = cap;
    }
    char *p = sg_strdup(path);
    if (!p)
        return sg_fail(SG_ENOMEM, "out of memory");
    a->v[a->n++] = (action){kind, p, off, mode};
    return SG_OK;
}

static void acts_free(actions *a)
{
    for (size_t i = 0; i < a->n; i++)
        free(a->v[i].path);
    free(a->v);
    memset(a, 0, sizeof *a);
}

/* ---- jobs and the worker pool ------------------------------------------ */

typedef struct job {
    sg_entries ents;
    uint8_t *data;
    size_t n;
    actions acts;
    /* result */
    int cid;
    uint8_t *dc;
    size_t dcn;
    int rc;
    char msg[512];
    int done;
    struct job *qnext;        /* worker queue */
} job;

typedef struct {
    sg_archive *ar;
    int codec;
    uint32_t setting;
    uint64_t block;
    int verify;
    int keep;               /* run no deletions; undo our chmods */
    sg_warn_fn warn;
    sg_progress_fn progress;
    int threads;

    /* pending bundle */
    sg_entries entries;
    sg_buf parts;
    actions acts;

    /* in flight, submission order */
    job **inflight;
    size_t nin, capin, head;

    /* worker pool */
    pthread_t *tids;
    int nworkers;
    pthread_mutex_t mu;
    pthread_cond_t cv_work, cv_done;
    job *qhead, *qtail;
    int stop;

    sg_pack_result *r;
} packer;

static void run_job(packer *p, job *j)
{
    j->rc = sg_compress_block(p->codec, p->setting, j->data, j->n, p->verify,
                              &j->cid, &j->dc, &j->dcn);
    if (j->rc)
        snprintf(j->msg, sizeof j->msg, "%s", sg_errmsg());
}

static void *worker(void *arg)
{
    packer *p = arg;
    pthread_mutex_lock(&p->mu);
    for (;;) {
        while (!p->qhead && !p->stop)
            pthread_cond_wait(&p->cv_work, &p->mu);
        if (!p->qhead && p->stop)
            break;
        job *j = p->qhead;
        p->qhead = j->qnext;
        if (!p->qhead)
            p->qtail = NULL;
        pthread_mutex_unlock(&p->mu);
        run_job(p, j);
        pthread_mutex_lock(&p->mu);
        j->done = 1;
        pthread_cond_broadcast(&p->cv_done);
    }
    pthread_mutex_unlock(&p->mu);
    return NULL;
}

static void job_free(job *j)
{
    sg_entries_free(&j->ents);
    free(j->data);
    free(j->dc);
    acts_free(&j->acts);
    free(j);
}

static int do_action(packer *p, const action *a)
{
    int r;
    if (a->kind == ACT_UNLINK) {
        r = unlink(a->path);
    } else if (a->kind == ACT_RMDIR) {
        r = rmdir(a->path);
        if (r != 0 && errno != ENOENT) {
            char *s = sg_show(a->path), msg[4200];
            snprintf(msg, sizeof msg, "left in place (not empty): %s",
                     s ? s : a->path);
            free(s);
            if (p->warn)
                p->warn(msg);
            return SG_OK;
        }
    } else {
        r = truncate(a->path, (off_t)a->off);
        if (r != 0 && (errno == EACCES || errno == EPERM)) {
            chmod(a->path, (a->mode & 07777) | 0600);
            r = truncate(a->path, (off_t)a->off);
        }
    }
    if (r != 0 && errno != ENOENT)
        return sg_fail_errno(a->kind == ACT_UNLINK ? "cannot delete"
                                                   : "cannot truncate", a->path);
    return SG_OK;
}

/* Push the oldest block in flight, then free what waited for it. */
static int retire(packer *p)
{
    job *j = p->inflight[p->head];
    p->head++;
    if (p->head == p->nin) {
        p->head = p->nin = 0;
    }
    int rc = SG_OK;
    if (j->ents.n) {
        if (p->nworkers) {
            pthread_mutex_lock(&p->mu);
            while (!j->done)
                pthread_cond_wait(&p->cv_done, &p->mu);
            pthread_mutex_unlock(&p->mu);
        }
        if (j->rc) {
            rc = sg_fail(j->rc, "%s", j->msg);
            goto out;
        }
        rc = sg_ar_push(p->ar, &j->ents, j->cid, j->dc ? j->dc : j->data,
                        j->dc ? j->dcn : j->n, j->n);
        if (rc)
            goto out;
        p->r->raw += j->n;
        p->r->blocks++;
        if ((rc = sg_probe("pushed")))
            goto out;
        if (p->progress)
            p->progress(p->r->raw, p->ar->size);
    }
    for (size_t i = 0; !p->keep && i < j->acts.n; i++) {
        if ((rc = do_action(p, &j->acts.v[i])))
            goto out;
        if ((rc = sg_probe("freed")))
            goto out;
    }
out:
    job_free(j);
    return rc;
}

static int drain(packer *p)
{
    while (p->head < p->nin) {
        int rc = retire(p);
        if (rc)
            return rc;
    }
    return SG_OK;
}

static int submit(packer *p, sg_entries *ents, uint8_t *data, size_t n,
                  actions *acts)
{
    job *j = calloc(1, sizeof *j);
    if (!j)
        return sg_fail(SG_ENOMEM, "out of memory");
    j->ents = *ents;
    j->data = data;
    j->n = n;
    j->acts = *acts;
    memset(ents, 0, sizeof *ents);
    memset(acts, 0, sizeof *acts);
    if (p->nin == p->capin && p->head > 0) {     /* compact */
        memmove(p->inflight, p->inflight + p->head,
                (p->nin - p->head) * sizeof *p->inflight);
        p->nin -= p->head;
        p->head = 0;
    }
    if (p->nin == p->capin) {
        size_t cap = p->capin ? p->capin * 2 : 16;
        job **v = realloc(p->inflight, cap * sizeof *v);
        if (!v) {
            job_free(j);
            return sg_fail(SG_ENOMEM, "out of memory");
        }
        p->inflight = v;
        p->capin = cap;
    }
    p->inflight[p->nin++] = j;
    if (j->ents.n) {
        if (p->nworkers) {
            pthread_mutex_lock(&p->mu);
            if (p->qtail)
                p->qtail->qnext = j;
            else
                p->qhead = j;
            p->qtail = j;
            pthread_cond_signal(&p->cv_work);
            pthread_mutex_unlock(&p->mu);
        } else {
            run_job(p, j);
            j->done = 1;
        }
    }
    size_t limit = p->nworkers ? (size_t)p->threads : 0;
    while (p->nin - p->head > limit) {
        int rc = retire(p);
        if (rc)
            return rc;
    }
    return SG_OK;
}

/* Hand the pending bundle on; its files go once it is safely in. */
static int flush(packer *p)
{
    if (!p->entries.n && !p->acts.n)
        return SG_OK;
    uint8_t *data = p->parts.p;
    size_t n = p->parts.n;
    memset(&p->parts, 0, sizeof p->parts);
    return submit(p, &p->entries, data, n, &p->acts);
}

static int add_entry(packer *p, const sg_entry *e, const uint8_t *data,
                     size_t n)
{
    int rc;
    if (p->entries.n >= SG_MAX_ENTRIES && (rc = flush(p)))
        return rc;
    if ((rc = sg_entries_add(&p->entries, e)))
        return rc;
    return sg_buf_put(&p->parts, data, n);
}

/* ---- walking the tree -------------------------------------------------- */

static int64_t mtime_ns(const struct stat *st)
{
#ifdef __APPLE__
    return (int64_t)st->st_mtimespec.tv_sec * 1000000000 +
           st->st_mtimespec.tv_nsec;
#else
    return (int64_t)st->st_mtim.tv_sec * 1000000000 + st->st_mtim.tv_nsec;
#endif
}

static int cmp_names(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static int read_small(const char *path, mode_t mode, uint8_t **out, size_t *n)
{
    int fd = open(path, O_RDONLY | O_NOFOLLOW);
    int fixed = 0;
    if (fd < 0 && (errno == EACCES || errno == EPERM)) {
        chmod(path, (mode & 07777) | 0400);
        fixed = 1;
        fd = open(path, O_RDONLY | O_NOFOLLOW);
    }
    if (fd < 0) {
        int rc = sg_fail_errno("cannot read", path);
        if (fixed)
            chmod(path, mode & 07777);
        return rc;
    }
    struct stat st;
    sg_buf b = {0};
    int rc = fstat(fd, &st) == 0 ? sg_buf_reserve(&b, (size_t)st.st_size + 1)
                                 : sg_fail_errno("stat", path);
    while (!rc) {
        if ((rc = sg_buf_reserve(&b, 65536)))
            break;
        ssize_t r = read(fd, b.p + b.n, b.cap - b.n);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            rc = sg_fail_errno("cannot read", path);
        } else if (r == 0) {
            break;
        } else {
            b.n += (size_t)r;
        }
    }
    close(fd);
    if (fixed)
        chmod(path, mode & 07777);
    if (rc) {
        sg_buf_free(&b);
        return rc;
    }
    *out = b.p;
    *n = b.n;
    return SG_OK;
}

static int pack_large(packer *p, const char *path, const char *rel,
                      const struct stat *st)
{
    uint64_t total = (uint64_t)st->st_size;
    /* A file with other hard links cannot be truncated without destroying
     * the data seen through those links, so it is copied instead. */
    int can_truncate = st->st_nlink == 1;
    int fd = open(path, O_RDONLY | O_NOFOLLOW), fixed = 0;
    if (fd < 0 && (errno == EACCES || errno == EPERM)) {
        chmod(path, (st->st_mode & 07777) | 0400);
        fixed = 1;
        fd = open(path, O_RDONLY | O_NOFOLLOW);
    }
    /* with --delete the file goes anyway; with --keep it is left as found */
    if (fixed && p->keep)
        chmod(path, st->st_mode & 07777);
    if (fd < 0)
        return sg_fail_errno("cannot read", path);
    uint64_t pos = total;
    int rc = SG_OK;
    while (pos > 0) {
        uint64_t off = ((pos - 1) / p->block) * p->block;
        size_t n = (size_t)(pos - off);
        uint8_t *chunk = malloc(n);
        if (!chunk) {
            rc = sg_fail(SG_ENOMEM, "out of memory");
            break;
        }
        size_t got = 0;
        if ((rc = sg_read_at(fd, off, chunk, n, &got))) {
            free(chunk);
            break;
        }
        if (got != n) {
            free(chunk);
            char *s = sg_show(path);
            rc = sg_fail(SG_EIO, "%s changed while it was being packed", s);
            free(s);
            break;
        }
        sg_entries ents = {0};
        actions acts = {0};
        sg_entry e = {.kind = 'S', .mode = (uint32_t)st->st_mode,
                      .mtime = mtime_ns(st), .size = n, .offset = off,
                      .total = total, .path = (char *)rel, .plen = strlen(rel)};
        rc = sg_entries_add(&ents, &e);
        if (!rc && can_truncate)
            rc = acts_add(&acts, ACT_TRUNCATE, path, off, st->st_mode);
        if (!rc && off == 0)
            rc = acts_add(&acts, ACT_UNLINK, path, 0, 0);
        if (rc) {
            free(chunk);
            sg_entries_free(&ents);
            acts_free(&acts);
            break;
        }
        if ((rc = submit(p, &ents, chunk, n, &acts)))
            break;
        pos = off;
    }
    close(fd);
    return rc;
}

static int visit(packer *p, const char *path, const char *rel)
{
    struct stat st;
    if (lstat(path, &st) != 0)
        return sg_fail_errno("cannot read", path);
    sg_entry e = {.mode = (uint32_t)st.st_mode, .mtime = mtime_ns(&st),
                  .path = (char *)rel, .plen = strlen(rel)};
    int rc;
    if (S_ISDIR(st.st_mode)) {
        /* The directory entry goes in BEFORE its children, so that on
         * unpack (which runs backwards) it is restored AFTER them and its
         * timestamp sticks. */
        e.kind = 'D';
        if ((rc = add_entry(p, &e, NULL, 0)))
            return rc;
        int opened = 0;
        if (access(path, R_OK | W_OK | X_OK) != 0) {
            /* record the real mode durably before changing it (--keep
             * cuts the block here too, so both write the same archive) */
            if ((rc = flush(p)) || (rc = drain(p)))
                return rc;
            /* --keep only needs to read it, and puts the mode back after */
            if (!p->keep || access(path, R_OK | X_OK) != 0) {
                if (chmod(path, (st.st_mode & 07777) | (p->keep ? 0500 : 0700)) != 0)
                    return sg_fail_errno("cannot open up", path);
                opened = 1;
            }
        }
        DIR *d = opendir(path);
        if (!d) {
            if (opened && p->keep)
                chmod(path, st.st_mode & 07777);
            return sg_fail_errno("cannot list", path);
        }
        char **names = NULL;
        size_t nn = 0, cap = 0;
        struct dirent *de;
        rc = SG_OK;
        while ((de = readdir(d))) {
            if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
                continue;
            if (nn == cap) {
                cap = cap ? cap * 2 : 32;
                char **v = realloc(names, cap * sizeof *v);
                if (!v) {
                    rc = sg_fail(SG_ENOMEM, "out of memory");
                    break;
                }
                names = v;
            }
            if (!(names[nn] = sg_strdup(de->d_name))) {
                rc = sg_fail(SG_ENOMEM, "out of memory");
                break;
            }
            nn++;
        }
        closedir(d);
        qsort(names, nn, sizeof *names, cmp_names);  /* byte order */
        for (size_t i = 0; !rc && i < nn; i++) {
            char *cp = sg_join(path, names[i]);
            size_t rl = strlen(rel), cl = strlen(names[i]);
            char *cr = malloc(rl + 1 + cl + 1);
            if (!cp || !cr) {
                rc = sg_fail(SG_ENOMEM, "out of memory");
            } else {
                memcpy(cr, rel, rl);
                cr[rl] = '/';
                memcpy(cr + rl + 1, names[i], cl + 1);
                rc = visit(p, cp, cr);
            }
            free(cp);
            free(cr);
        }
        for (size_t i = 0; i < nn; i++)
            free(names[i]);
        free(names);
        if (opened && p->keep)
            chmod(path, st.st_mode & 07777);
        if (rc)
            return rc;
        return acts_add(&p->acts, ACT_RMDIR, path, 0, 0);
    }
    if (S_ISLNK(st.st_mode)) {
        char target[65536];
        ssize_t tn = readlink(path, target, sizeof target - 1);
        if (tn < 0)
            return sg_fail_errno("cannot read link", path);
        e.kind = 'L';
        e.size = (uint64_t)tn;
        e.target = target;
        if ((rc = add_entry(p, &e, NULL, 0)))
            return rc;
        p->r->files++;
        return acts_add(&p->acts, ACT_UNLINK, path, 0, 0);
    }
    if (S_ISREG(st.st_mode)) {
        p->r->files++;
        if ((uint64_t)st.st_size >= p->block) {
            if ((rc = flush(p)))
                return rc;
            return pack_large(p, path, rel, &st);
        }
        if (p->entries.n && p->parts.n + (uint64_t)st.st_size > p->block &&
            (rc = flush(p)))
            return rc;
        uint8_t *data = NULL;
        size_t n = 0;
        if ((rc = read_small(path, st.st_mode, &data, &n)))
            return rc;
        e.kind = 'F';
        e.size = n;
        rc = add_entry(p, &e, data, n);
        free(data);
        if (rc)
            return rc;
        return acts_add(&p->acts, ACT_UNLINK, path, 0, 0);
    }
    p->r->skipped++;
    if (p->warn) {
        char *s = sg_show(path), msg[4200];
        snprintf(msg, sizeof msg, "skipped (not a file, folder or link): %s",
                 s ? s : path);
        free(s);
        p->warn(msg);
    }
    return SG_OK;
}

/* ---- public ------------------------------------------------------------ */

/* realpath of a path that may not exist yet (its folder must) */
static char *real_maybe(const char *path)
{
    char buf[4096];
    if (realpath(path, buf))
        return sg_strdup(buf);
    char *dir = sg_dirname(path);
    char *res = NULL;
    if (dir && realpath(dir, buf))
        res = sg_join(buf, sg_basename_ptr(path));
    free(dir);
    return res;
}

int sg_pack(const char *const *sources, size_t nsources, const char *archive,
            const sg_pack_opts *o, sg_pack_result *r)
{
    memset(r, 0, sizeof *r);
    if (o->level < 1 || o->level > 9)
        return sg_fail(SG_EUSAGE, "level must be 1-9");
    struct stat ast;
    if (o->keep && lstat(archive, &ast) == 0) {
        char *s = sg_show(archive);
        int rc = sg_fail(SG_EUSAGE, "%s already exists: --keep always makes a "
                         "new archive (to add to this one, use --delete)", s);
        free(s);
        return rc;
    }
    char *arch = real_maybe(archive);
    for (size_t i = 0; i < nsources; i++) {
        struct stat st;
        if (lstat(sources[i], &st) != 0) {
            free(arch);
            if (!o->keep && access(archive, F_OK) == 0)
                return sg_fail(SG_EUSAGE, "no such file or folder: %s (if you "
                               "are continuing an interrupted pack: it had "
                               "already finished)", sources[i]);
            return sg_fail(SG_EUSAGE, "no such file or folder: %s", sources[i]);
        }
        char *real = real_maybe(sources[i]);
        if (arch && real) {
            size_t rl = strlen(real);
            while (rl > 1 && real[rl - 1] == '/')
                rl--;
            if (!strcmp(arch, real) ||
                (!strncmp(arch, real, rl) && arch[rl] == '/')) {
                free(real);
                free(arch);
                return sg_fail(SG_EUSAGE, "the archive cannot live inside the "
                               "folder being packed");
            }
        }
        free(real);
    }
    free(arch);

    /* Lock the sources first: two packs of the same folder would each
     * delete what the other still needs.  Before the archive is created, so
     * a refused run leaves nothing behind.  --keep only reads them: a shared
     * lock, so that a --delete pack cannot empty them meanwhile. */
    int *held = calloc(nsources ? nsources : 1, sizeof *held);
    if (!held)
        return sg_fail(SG_ENOMEM, "out of memory");
    int rc = SG_OK;
    for (size_t i = 0; i < nsources; i++)
        held[i] = -1;
    for (size_t i = 0; i < nsources; i++) {
        held[i] = open(sources[i], O_RDONLY | O_NOFOLLOW);
        if (held[i] >= 0 && (rc = sg_lock(held[i], !o->keep, sources[i])))
            break;
    }
    sg_archive ar = {.fd = -1};
    char *part = NULL;
    if (!rc && o->keep) {
        /* a .part left by an interrupted --keep run is started afresh,
         * unless another run is writing it right now */
        size_t n = strlen(archive);
        part = malloc(n + 6);
        if (!part) {
            rc = sg_fail(SG_ENOMEM, "out of memory");
        } else {
            memcpy(part, archive, n);
            memcpy(part + n, ".part", 6);
            int fd = open(part, O_RDWR | O_NOFOLLOW);
            if (fd >= 0) {
                rc = sg_lock(fd, 1, part);
                if (!rc && ftruncate(fd, 0) != 0)
                    rc = sg_fail_errno("cannot start afresh", part);
                close(fd);
            }
        }
    }
    int own_part = 0;
    if (!rc)
        rc = sg_ar_open(&ar, part ? part : archive, 1, o->keep ? 0 : o->sync,
                        SG_LOCK_EX);
    own_part = !rc && part;
    if (!rc && !o->keep)
        rc = sg_ar_repair_tail(&ar, o->discard_damaged_tail, &r->repaired);

    packer p = {0};
    p.ar = &ar;
    p.r = r;
    p.codec = SG_LEVELS[o->level].codec;
    p.setting = SG_LEVELS[o->level].setting;
    p.block = SG_LEVELS[o->level].block;
    if (o->codec >= 0 && o->codec != p.codec) {
        p.codec = o->codec;
        p.setting = sg_default_setting(o->codec);
    }
    p.verify = o->verify;
    p.keep = o->keep;
    p.warn = o->warn;
    p.progress = o->progress;
    p.threads = o->threads > 0 ? o->threads
                               : sg_auto_pack_threads(p.codec, p.setting, p.block);
    r->threads = p.threads;
    r->block_size = p.block;
    pthread_mutex_init(&p.mu, NULL);
    pthread_cond_init(&p.cv_work, NULL);
    pthread_cond_init(&p.cv_done, NULL);
    if (!rc && p.threads > 1) {
        p.tids = calloc((size_t)p.threads, sizeof *p.tids);
        if (!p.tids)
            rc = sg_fail(SG_ENOMEM, "out of memory");
        for (int i = 0; !rc && i < p.threads; i++) {
            if (pthread_create(&p.tids[i], NULL, worker, &p) != 0)
                rc = sg_fail(SG_EIO, "cannot start a thread");
            else
                p.nworkers++;
        }
    }
    for (size_t i = 0; !rc && i < nsources; i++) {
        char *abs = sg_abspath(sources[i]);
        if (!abs) {
            rc = sg_fail(SG_ENOMEM, "out of memory");
            break;
        }
        const char *name = sg_basename_ptr(abs);
        if (!*name) {
            free(abs);
            rc = sg_fail(SG_EUSAGE, "cannot pack a filesystem root");
            break;
        }
        rc = visit(&p, abs, name);
        if (!rc)
            rc = flush(&p);
        if (!rc)
            rc = drain(&p);
        free(abs);
    }
    /* shut the pool down; anything still in flight is dropped unpushed,
     * and its sources were never touched */
    if (p.nworkers) {
        pthread_mutex_lock(&p.mu);
        p.stop = 1;
        pthread_cond_broadcast(&p.cv_work);
        pthread_mutex_unlock(&p.mu);
        for (int i = 0; i < p.nworkers; i++)
            pthread_join(p.tids[i], NULL);
    }
    free(p.tids);
    for (size_t i = p.head; i < p.nin; i++)
        job_free(p.inflight[i]);
    free(p.inflight);
    sg_entries_free(&p.entries);
    sg_buf_free(&p.parts);
    acts_free(&p.acts);
    pthread_mutex_destroy(&p.mu);
    pthread_cond_destroy(&p.cv_work);
    pthread_cond_destroy(&p.cv_done);
    r->archive = ar.size;
    if (!rc && part) {
        /* complete: on disk first, then under its real name */
        if (o->sync)
            rc = sg_fsync_full(ar.fd);
        if (!rc)
            rc = sg_probe("written");
        if (!rc && rename(part, archive) != 0)
            rc = sg_fail_errno("cannot rename to the archive", part);
        if (!rc && o->sync) {
            char *dir = sg_dirname(archive);
            if (dir)
                sg_fsync_dir(dir, 1);
            free(dir);
        }
    }
    if (rc && own_part)
        unlink(part);       /* our own half archive; the sources are intact */
    if (ar.fd >= 0)
        sg_ar_close(&ar);
    free(part);
    for (size_t i = 0; i < nsources; i++)
        if (held[i] >= 0)
            close(held[i]);
    free(held);
    return rc;
}
