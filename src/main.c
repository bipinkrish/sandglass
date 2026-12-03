/* Command line.
 *
 * Exit status: 0 ok, 1 error, 2 bad command line, 3 damaged archive,
 * 4 locked by another run, 130 interrupted. */
#define _GNU_SOURCE
#include "sg.h"

#include <getopt.h>

static const char *prog_label;
static int prog_on;
static double prog_last;

static double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void progress(uint64_t raw, uint64_t size)
{
    if (!prog_on)
        return;
    double t = now();
    if (t - prog_last < 0.25)
        return;
    prog_last = t;
    char a[32], b[32];
    sg_human(raw, a, sizeof a);
    sg_human(size, b, sizeof b);
    fprintf(stderr, "\r%s: %s of files, archive is %s   ", prog_label, a, b);
}

static void progress_done(void)
{
    if (prog_on)
        fprintf(stderr, "\r%70s\r", "");
}

static void warn(const char *msg)
{
    fprintf(stderr, "sandglass: warning: %s\n", msg);
}

static void on_sigint(int sig)
{
    (void)sig;
    static const char m[] = "\nsandglass: interrupted. Nothing is lost: run the "
        "same command again to continue, or the opposite command to go back.\n";
    if (write(2, m, sizeof m - 1) < 0) { /* nothing to do */ }
    _exit(130);
}

static int fail(int rc)
{
    fprintf(stderr, "sandglass: %s\n", sg_errmsg());
    switch (rc) {
    case SG_ECORRUPT: return 3;
    case SG_ELOCKED: return 4;
    default: return 1;
    }
}

/* ---- help -------------------------------------------------------------- */

static const char help_main[] =
    "sandglass " SG_VERSION ": an archiver that can work in place\n"
    "\n"
    "Usage: sandglass COMMAND [OPTIONS]\n"
    "\n"
    "Commands:\n"
    "  pack SOURCE... --keep|--delete    put folders or files into an archive\n"
    "  unpack ARCHIVE --keep|--delete    take everything back out of one\n"
    "  extract ARCHIVE PATH...           copy some files out; the archive stays\n"
    "  list ARCHIVE                      show what is inside\n"
    "  test ARCHIVE                      check every block for damage\n"
    "  register, unregister              show .sand files with their icon\n"
    "  help [COMMAND]                    this text, or the options of one command\n"
    "  --version                         print the version\n"
    "\n"
    "pack and unpack must be told what happens to what they read:\n"
    "  --keep    leave it as it is, like zip and unzip.  Needs free space for\n"
    "            the whole result.\n"
    "  --delete  move it, one block at a time: each block is safely on disk\n"
    "            before the data in it is deleted, so it never needs more\n"
    "            free space than one block (1 to 64 MiB).  Once packed, the\n"
    "            folder is gone; once unpacked, the archive is gone.\n"
    "\n"
    "Examples:\n"
    "  sandglass pack photos --keep            make photos.sand, keep photos/\n"
    "  sandglass pack photos --delete          photos/ becomes photos.sand\n"
    "  sandglass unpack photos.sand --delete   photos.sand becomes photos/ again\n"
    "\n"
    "Interrupted (Ctrl-C, killed, power cut)?  Nothing is lost.  With --delete,\n"
    "run the same command again to finish, or the opposite one to go back.\n"
    "With --keep, what was read was never touched: run it again.\n"
    "\n"
    "Exit status: 0 ok, 1 error, 2 bad command line, 3 damaged archive,\n"
    "4 archive or folder in use by another sandglass, 130 interrupted.\n"
    "\n"
    "Run 'sandglass help COMMAND' or 'sandglass COMMAND --help' for details.\n";

static const char help_pack[] =
    "Usage: sandglass pack SOURCE... --keep|--delete [OPTIONS]\n"
    "\n"
    "Put one or more folders or files into an archive.  One of these is\n"
    "required:\n"
    "\n"
    "  --keep      leave the sources as they are.  Needs free space for the\n"
    "              whole archive.  It is written as ARCHIVE.part and renamed\n"
    "              when complete; if interrupted, run it again.\n"
    "  --delete    move the sources into the archive, one block at a time:\n"
    "              each block is written and flushed to disk before the data\n"
    "              in it is deleted, so the extra space needed is at most one\n"
    "              block (see --level).  When it finishes the sources are\n"
    "              gone.  If interrupted, run it again to carry on, or run\n"
    "              'sandglass unpack --delete' on the archive to go back.\n"
    "\n"
    "If the archive already exists, --delete adds the sources to it; --keep\n"
    "refuses, since it always makes a new archive.\n"
    "\n"
    "Options:\n"
    "  -o, --output ARCHIVE    archive to write (default: the first SOURCE plus\n"
    "                          \".sand\", e.g. photos -> photos.sand)\n"
    "  -l, --level 1-9         compression level (default 5):\n"
    "                            level  method      block\n"
    "                            1      zstd -1       1 MiB   fastest, biggest\n"
    "                            2      zstd -3       2 MiB\n"
    "                            3      zstd -6       4 MiB\n"
    "                            4      zstd -9       4 MiB\n"
    "                            5      zstd -12      8 MiB   default\n"
    "                            6      LZMA2 -1     16 MiB\n"
    "                            7      LZMA2 -3     16 MiB\n"
    "                            8      LZMA2 -6     32 MiB\n"
    "                            9      LZMA2 -9e    64 MiB   slowest, smallest\n"
    "                          The block is the extra disk --delete needs.  Data\n"
    "                          that does not compress (photos, video, zip files)\n"
    "                          is stored as it is at every level.\n"
    "  -m, --method NAME       use this compressor instead of the level's: zstd,\n"
    "                          zlib, lzma, bz2 or store (no compression); the\n"
    "                          level still sets the block size\n"
    "  -T, --threads N         blocks compressed at the same time (default 0:\n"
    "                          automatic, one per core, at most 8, within about\n"
    "                          1 GiB of memory).  More threads use more memory,\n"
    "                          never more disk; the archive is the same.\n"
    "      --no-verify         do not decompress each block and compare it with\n"
    "                          the original before going on.  A little faster;\n"
    "                          a compressor fault would then go unnoticed.\n"
    "      --no-sync           do not wait for the data to reach the disk (with\n"
    "                          --delete: before each deletion; with --keep:\n"
    "                          before the archive gets its name).  Faster, but\n"
    "                          a power cut or system crash can then lose data;\n"
    "                          being killed or interrupted is still safe.\n"
    "      --discard-damaged-tail\n"
    "                          with --delete: if the archive's newest block is\n"
    "                          damaged, drop it instead of stopping.  Use it\n"
    "                          only when the error message suggests it, after\n"
    "                          a crash: that block's data is then still in the\n"
    "                          source.\n"
    "  -q, --quiet             print nothing unless something goes wrong\n"
    "  -h, --help              show this help\n";

static const char help_unpack[] =
    "Usage: sandglass unpack ARCHIVE --keep|--delete [OPTIONS]\n"
    "\n"
    "Take everything in an archive back out.  Files and folders of the same\n"
    "name already there are replaced.  One of these is required:\n"
    "\n"
    "  --keep      leave the archive as it is, like unzip.  Needs free space\n"
    "              for everything in it.  If interrupted, run it again.\n"
    "  --delete    move everything out, newest block first: each block's files\n"
    "              are written and flushed to disk before the block is cut off\n"
    "              the end of the archive, so the extra space needed is at\n"
    "              most one block.  When it finishes the archive is gone.  If\n"
    "              interrupted, run it again to carry on, or run 'sandglass\n"
    "              pack --delete' on the same folder to go back.\n"
    "\n"
    "Options:\n"
    "  -C, --directory DIR     where to restore to (default: the folder the\n"
    "                          archive is in); created if it does not exist\n"
    "  -T, --threads N         blocks read and decompressed ahead while one is\n"
    "                          written (default 0: automatic, at most 4)\n"
    "      --skip-damaged      if a block is damaged, report what was lost and go\n"
    "                          on with the rest (with --delete its raw bytes are\n"
    "                          first saved as ARCHIVE.damaged-OFFSET).  Without\n"
    "                          it, unpack stops at the damaged block (exit status\n"
    "                          3); with --delete that block and everything below\n"
    "                          it stay in the archive.\n"
    "      --no-sync           do not wait for the files to reach the disk (with\n"
    "                          --delete: before each block is cut off).  Faster,\n"
    "                          but a power cut or system crash can then lose\n"
    "                          data; being killed is still safe.\n"
    "      --discard-damaged-tail\n"
    "                          if the archive's newest block is damaged, drop it\n"
    "                          (with --keep: skip it) instead of stopping.  Use\n"
    "                          it only when the error message suggests it.\n"
    "  -q, --quiet             print nothing unless something goes wrong\n"
    "  -h, --help              show this help\n";

static const char help_extract[] =
    "Usage: sandglass extract ARCHIVE PATH... [OPTIONS]\n"
    "\n"
    "Copy files or folders out of an archive without changing it.  PATH is a\n"
    "name as 'sandglass list' shows it; a folder brings everything inside it.\n"
    "Only the blocks holding those paths are read.  Needs free space for what\n"
    "is copied, since the archive keeps its copy.\n"
    "\n"
    "Options:\n"
    "  -C, --directory DIR     where to put them (default: the current folder);\n"
    "                          created if it does not exist\n"
    "  -q, --quiet             print nothing unless something goes wrong\n"
    "  -h, --help              show this help\n"
    "\n"
    "Example:\n"
    "  sandglass extract photos.sand photos/2024/beach.jpg -C restored\n";

static const char help_list[] =
    "Usage: sandglass list ARCHIVE\n"
    "\n"
    "Show what is in an archive, one line per item: its kind (file, dir or\n"
    "link), its size in bytes and its path; a link also shows its target.\n"
    "Reads only the contents lists, so it is fast.  Changes nothing.\n";

static const char help_test[] =
    "Usage: sandglass test ARCHIVE\n"
    "\n"
    "Read every block of an archive, check its checksum and decompress it.\n"
    "Changes nothing.  Exit status 0 if the archive is fine, 3 if a block is\n"
    "damaged ('sandglass unpack --skip-damaged' can then recover the rest).\n";

static const char help_register[] =
    "Usage: sandglass register\n"
    "       sandglass unregister\n"
    "\n"
    "Make the file manager show .sand files with the sandglass icon and the\n"
    "name \"sandglass archive\", or stop it.  Only for you: no administrator\n"
    "rights are needed, and nothing else on the system changes.\n"
    "\n"
    "  Linux    adds the file type application/x-sandglass and its icon under\n"
    "           $XDG_DATA_HOME (normally ~/.local/share).\n"
    "  Windows  adds the .sand file type to your part of the registry.  The\n"
    "           icon is inside sandglass.exe: register again if you move it.\n"
    "  macOS    Sandglass.app does this (a command-line tool cannot): put it\n"
    "           in Applications and open it once.\n";

static const struct {
    const char *name, *help, *usage;
} commands[] = {
    {"pack", help_pack, "sandglass pack SOURCE... --keep|--delete [-o ARCHIVE] [-l 1-9] [OPTIONS]"},
    {"unpack", help_unpack, "sandglass unpack ARCHIVE --keep|--delete [-C DIR] [OPTIONS]"},
    {"extract", help_extract, "sandglass extract ARCHIVE PATH... [-C DIR] [-q]"},
    {"list", help_list, "sandglass list ARCHIVE"},
    {"test", help_test, "sandglass test ARCHIVE"},
    {"register", help_register, "sandglass register"},
    {"unregister", help_register, "sandglass unregister"},
};
#define NCOMMANDS (sizeof commands / sizeof commands[0])

static const char *cur_cmd;         /* the command being run, for messages */

static int find_command(const char *name)
{
    for (size_t i = 0; i < NCOMMANDS; i++)
        if (!strcmp(commands[i].name, name))
            return (int)i;
    return -1;
}

/* the full help of the current command (or the main help), on stdout */
static int help(void)
{
    int i = cur_cmd ? find_command(cur_cmd) : -1;
    fputs(i < 0 ? help_main : commands[i].help, stdout);
    return 0;
}

/* a bad command line: the problem, the short usage, where to read more */
static int usage(const char *msg)
{
    int i = cur_cmd ? find_command(cur_cmd) : -1;
    if (msg)
        fprintf(stderr, "sandglass: %s\n", msg);
    if (i < 0) {
        fputs("usage: sandglass pack|unpack|extract|list|test|register ... (or --version)\n"
              "Run 'sandglass help' for details.\n", stderr);
    } else {
        fprintf(stderr, "usage: %s\nRun 'sandglass %s --help' for details.\n",
                commands[i].usage, commands[i].name);
    }
    return 2;
}

static int is_help(const char *a)
{
    return !strcmp(a, "-h") || !strcmp(a, "--help");
}

enum { O_NOVERIFY = 1000, O_NOSYNC, O_DISCARD, O_SKIP, O_KEEP, O_DELETE };

static const struct option longopts[] = {
    {"output", required_argument, 0, 'o'},
    {"level", required_argument, 0, 'l'},
    {"method", required_argument, 0, 'm'},
    {"threads", required_argument, 0, 'T'},
    {"directory", required_argument, 0, 'C'},
    {"quiet", no_argument, 0, 'q'},
    {"no-verify", no_argument, 0, O_NOVERIFY},
    {"no-sync", no_argument, 0, O_NOSYNC},
    {"discard-damaged-tail", no_argument, 0, O_DISCARD},
    {"skip-damaged", no_argument, 0, O_SKIP},
    {"keep", no_argument, 0, O_KEEP},
    {"delete", no_argument, 0, O_DELETE},
    {"help", no_argument, 0, 'h'},
    {0, 0, 0, 0},
};

typedef struct {
    const char *output, *dir;
    int level, method, threads, quiet, verify, sync, discard, skip, keep, del;
} opts;

/* an option that exists, but not for this command */
static int not_valid(const char *arg)
{
    char msg[160];
    size_t n = strcspn(arg, "=");
    snprintf(msg, sizeof msg, "%.*s is not an option of '%s'", (int)(n < 60 ? n : 60),
             arg, cur_cmd ? cur_cmd : "");
    return usage(msg);
}

static int parse(int argc, char **argv, opts *o, const char *allowed)
{
    *o = (opts){.level = SG_DEFAULT_LEVEL, .method = -1, .verify = 1,
                .sync = 1};
    optind = 1;
    int c;
    while ((c = getopt_long(argc, argv, "+o:l:m:T:C:qh", longopts, NULL)) != -1) {
        if (c == 'h')
            exit(help());
        if (c < 1000 && c != '?' && !strchr(allowed, c))
            return not_valid(argv[optind - 1]);
        switch (c) {
        case 'o': o->output = optarg; break;
        case 'l': {
            char *end;
            long v = strtol(optarg, &end, 10);
            if (*end || v < 1 || v > 9)
                return usage("level must be 1-9");
            o->level = (int)v;
            break;
        }
        case 'm':
            o->method = sg_codec_by_name(optarg);
            if (o->method < 0)
                return usage("unknown method");
            break;
        case 'T': {
            char *end;
            long v = strtol(optarg, &end, 10);
            if (*end || v < 0 || v > 256)
                return usage("threads must be 0-256");
            o->threads = (int)v;
            break;
        }
        case 'C': o->dir = optarg; break;
        case 'q': o->quiet = 1; break;
        case O_NOVERIFY: o->verify = 0; break;
        case O_NOSYNC: o->sync = 0; break;
        case O_DISCARD: o->discard = 1; break;
        case O_SKIP: o->skip = 1; break;
        case O_KEEP: o->keep = 1; break;
        case O_DELETE: o->del = 1; break;
        default: return usage(NULL);
        }
        static const char long_keys[] = "VSDKkd";  /* O_NOVERIFY ... O_DELETE */
        if (c >= 1000 && !strchr(allowed, long_keys[c - 1000]))
            return not_valid(argv[optind - 1]);
    }
    if (strchr(allowed, 'k')) {
        if (o->keep && o->del)
            return usage("--keep and --delete exclude each other");
        if (!o->keep && !o->del)
            return usage(cur_cmd && !strcmp(cur_cmd, "pack")
                ? "choose --keep (leave the sources as they are, like zip) or\n"
                  "  --delete (move them into the archive, needing almost no free space)"
                : "choose --keep (leave the archive as it is, like unzip) or\n"
                  "  --delete (move everything out of it, needing almost no free space)");
    }
    return 0;
}

/* getopt stops at the first non-option with "+"; we allow options after
 * operands too, by moving operands to the end first. */
static int collect(int argc, char **argv, char ***ops, int *nops)
{
    static const char *with_arg = "olmTC";
    char **args = malloc(sizeof(char *) * (size_t)(argc + 1));
    char **pos = malloc(sizeof(char *) * (size_t)(argc + 1));
    int na = 1, np = 0;
    args[0] = argv[0];
    int dashdash = 0;
    for (int i = 1; i < argc; i++) {
        char *a = argv[i];
        if (dashdash || a[0] != '-' || !a[1]) {
            pos[np++] = a;
            continue;
        }
        if (!strcmp(a, "--")) {
            dashdash = 1;
            continue;
        }
        args[na++] = a;
        int takes = 0;
        if (a[1] == '-') {
            takes = !strchr(a, '=') &&
                (!strcmp(a, "--output") || !strcmp(a, "--level") ||
                 !strcmp(a, "--method") || !strcmp(a, "--threads") ||
                 !strcmp(a, "--directory"));
        } else {
            takes = strchr(with_arg, a[strlen(a) - 1]) && strlen(a) == 2;
        }
        if (takes && i + 1 < argc)
            args[na++] = argv[++i];
    }
    args[na] = NULL;
    memcpy(argv, args, sizeof(char *) * (size_t)na);
    argv[na] = NULL;
    free(args);
    *ops = pos;
    *nops = np;
    return na;
}

static int cmd_pack(int argc, char **argv)
{
    char **ops;
    int nops;
    argc = collect(argc, argv, &ops, &nops);
    opts o;
    int u = parse(argc, argv, &o, "olmTqVSDkd");
    if (u) {
        free(ops);
        return u;
    }
    if (nops < 1) {
        free(ops);
        return usage("pack needs a folder or file");
    }
    char *archive;
    if (o.output) {
        archive = sg_strdup(o.output);
    } else {
        size_t n = strlen(ops[0]);
        while (n > 1 && ops[0][n - 1] == '/')
            n--;
        archive = malloc(n + 6);
        memcpy(archive, ops[0], n);
        memcpy(archive + n, ".sand", 6);
    }
    sg_pack_opts po = {.level = o.level, .codec = o.method, .sync = o.sync,
                       .verify = o.verify, .discard_damaged_tail = o.discard,
                       .threads = o.threads, .keep = o.keep, .warn = warn,
                       .progress = progress};
    prog_label = "packing";
    prog_on = !o.quiet && isatty(2);
    sg_pack_result r;
    int rc = sg_pack((const char *const *)ops, (size_t)nops, archive, &po, &r);
    progress_done();
    free(ops);
    if (rc) {
        free(archive);
        return fail(rc);
    }
    if (!o.quiet) {
        char a[32], b[32], c[32];
        if (r.repaired) {
            sg_human(r.repaired, a, sizeof a);
            printf("removed an unfinished block (%s) left by an interrupted run\n", a);
        }
        sg_human(r.raw, a, sizeof a);
        sg_human(r.archive, b, sizeof b);
        double pct = r.raw ? 100.0 * (double)r.archive / (double)r.raw : 100.0;
        printf("packed %llu items: %s -> %s (%.1f%%), %llu blocks, %d thread%s\n",
               (unsigned long long)r.files, a, b, pct,
               (unsigned long long)r.blocks, r.threads, r.threads == 1 ? "" : "s");
        sg_human(r.block_size, c, sizeof c);
        if (o.keep)
            printf("sources left as they are\n");
        else
            printf("extra disk space needed at any moment: at most %s\n", c);
        printf("archive: %s\n", archive);
    }
    free(archive);
    return 0;
}

static int cmd_unpack(int argc, char **argv)
{
    char **ops;
    int nops;
    argc = collect(argc, argv, &ops, &nops);
    opts o;
    int u = parse(argc, argv, &o, "CTqSDKkd");
    if (u || nops != 1) {
        free(ops);
        return u ? u : usage("unpack needs one archive");
    }
    sg_unpack_opts uo = {.dest = o.dir, .sync = o.sync,
                         .discard_damaged_tail = o.discard,
                         .skip_damaged = o.skip, .threads = o.threads,
                         .keep = o.keep,
                         .progress = progress};
    prog_label = "unpacking";
    prog_on = !o.quiet && isatty(2);
    sg_unpack_result r;
    int rc = sg_unpack(ops[0], &uo, &r);
    progress_done();
    free(ops);
    char msg[8192];
    for (size_t i = 0; i < r.ndamaged; i++) {
        sg_damage *d = &r.damaged[i];
        char h[32];
        sg_human(d->bytes, h, sizeof h);
        if (d->saved_as)
            snprintf(msg, sizeof msg, "skipped a damaged block (%s at offset %llu: "
                     "%s); its raw bytes are in %s", h,
                     (unsigned long long)d->offset, d->error, d->saved_as);
        else
            snprintf(msg, sizeof msg, "skipped a damaged block (%s at offset %llu: "
                     "%s); it stays in the archive", h,
                     (unsigned long long)d->offset, d->error);
        warn(msg);
        if (!d->readable)
            warn("  its contents list is unreadable too: small files in it are "
                 "lost without a name");
        for (size_t k = 0; k < d->lost.n; k++) {
            char *s = sg_show(d->lost.v[k].path);
            snprintf(msg, sizeof msg, "  lost: %s", s);
            free(s);
            warn(msg);
        }
        for (size_t k = 0; k < d->zeroed.n; k++) {
            sg_entry *e = &d->zeroed.v[k];
            char *s = sg_show(e->path);
            snprintf(msg, sizeof msg, "  zero-filled: %s bytes %llu-%llu", s,
                     (unsigned long long)e->offset,
                     (unsigned long long)(e->offset + e->size));
            free(s);
            warn(msg);
        }
    }
    for (size_t i = 0; i < r.nholes; i++) {
        char *s = sg_show(r.holes[i].path);
        snprintf(msg, sizeof msg, "zero-filled (lost in an unreadable block): "
                 "%s bytes %llu-%llu", s, (unsigned long long)r.holes[i].offset,
                 (unsigned long long)(r.holes[i].offset + r.holes[i].length));
        free(s);
        warn(msg);
    }
    if (rc) {
        sg_unpack_result_free(&r);
        return fail(rc);
    }
    if (!o.quiet) {
        char a[32];
        if (r.repaired) {
            sg_human(r.repaired, a, sizeof a);
            printf("%s an unfinished block (%s) left by an interrupted run\n",
                   o.keep ? "skipped" : "removed", a);
        }
        sg_human(r.raw, a, sizeof a);
        printf("unpacked %llu items, %s; the archive is %s\n",
               (unsigned long long)r.files, a, o.keep ? "kept" : "gone");
    }
    sg_unpack_result_free(&r);
    return 0;
}

static int cmd_extract(int argc, char **argv)
{
    char **ops;
    int nops;
    argc = collect(argc, argv, &ops, &nops);
    opts o;
    int u = parse(argc, argv, &o, "Cq");
    if (u || nops < 2) {
        free(ops);
        return u ? u : usage("extract needs an archive and at least one path");
    }
    uint64_t files = 0, blocks = 0;
    int rc = sg_extract(ops[0], (const char *const *)ops + 1, (size_t)nops - 1,
                        o.dir ? o.dir : ".", &files, &blocks);
    free(ops);
    if (rc)
        return fail(rc);
    if (!o.quiet)
        printf("copied %llu items out of %llu blocks; the archive is unchanged\n",
               (unsigned long long)files, (unsigned long long)blocks);
    return 0;
}

static int cmd_list(int argc, char **argv)
{
    if (argc == 2 && is_help(argv[1]))
        return help();
    if (argc != 2)
        return usage("list needs one archive");
    sg_entries es;
    int rc = sg_list(argv[1], &es);
    if (rc)
        return fail(rc);
    for (size_t i = 0; i < es.n; i++) {
        sg_entry *e = &es.v[i];
        const char *kind = e->kind == 'D' ? "dir " : e->kind == 'L' ? "link"
                                                                     : "file";
        uint64_t size = e->kind == 'S' ? e->total : e->kind == 'F' ? e->size : 0;
        char *s = sg_show(e->path);
        printf("%s %14llu  %s", kind, (unsigned long long)size, s);
        free(s);
        if (e->kind == 'L') {
            char *t = sg_show(e->target);
            printf(" -> %s", t);
            free(t);
        }
        putchar('\n');
    }
    sg_entries_free(&es);
    return 0;
}

static int cmd_test(int argc, char **argv)
{
    if (argc == 2 && is_help(argv[1]))
        return help();
    if (argc != 2)
        return usage("test needs one archive");
    uint64_t blocks, raw, size;
    int rc = sg_test(argv[1], &blocks, &raw, &size);
    if (rc)
        return fail(rc);
    char a[32], b[32];
    sg_human(raw, a, sizeof a);
    sg_human(size, b, sizeof b);
    printf("ok: %llu blocks, %s of data in %s\n", (unsigned long long)blocks, a, b);
    return 0;
}

static int cmd_register(int argc, char **argv, int add)
{
    if (argc == 2 && is_help(argv[1]))
        return help();
    if (argc != 1)
        return usage(add ? "register takes no arguments" : "unregister takes no arguments");
    char note[PATH_MAX + 200];
    int rc = sg_register(add, note, sizeof note);
    if (rc)
        return fail(rc);
    printf("%s %s\n", add ? "registered" : "removed", note);
    return 0;
}

int main(int argc, char **argv)
{
#ifdef _WIN32
    /* UTF-8 arguments (the C runtime gives the ANSI code page) and
     * '/' separators like every path inside sandglass */
    argv = sg_w_utf8_argv(&argc);
#endif
    if (argc < 2) {
        fputs(help_main, stderr);
        return 2;
    }
    if (!strcmp(argv[1], "--version")) {
        puts(SG_VERSION);
        return 0;
    }
    if (is_help(argv[1]) || !strcmp(argv[1], "help")) {
        if (argc < 3)
            return help();
        if (find_command(argv[2]) < 0) {
            fprintf(stderr, "sandglass: no command '%s'\n", argv[2]);
            return usage(NULL);
        }
        cur_cmd = argv[2];
        return help();
    }
    signal(SIGINT, on_sigint);
#ifdef SIGPIPE
    signal(SIGPIPE, SIG_IGN);
#endif
    const char *cmd = argv[1];
    if (find_command(cmd) < 0) {
        fprintf(stderr, "sandglass: no command '%s'\n", cmd);
        return usage(NULL);
    }
    cur_cmd = cmd;
    argv[1] = argv[0];
    argc--;
    argv++;
    if (!strcmp(cmd, "pack"))
        return cmd_pack(argc, argv);
    if (!strcmp(cmd, "unpack"))
        return cmd_unpack(argc, argv);
    if (!strcmp(cmd, "extract"))
        return cmd_extract(argc, argv);
    if (!strcmp(cmd, "list"))
        return cmd_list(argc, argv);
    if (!strcmp(cmd, "test"))
        return cmd_test(argc, argv);
    if (!strcmp(cmd, "register") || !strcmp(cmd, "unregister"))
        return cmd_register(argc, argv, cmd[0] == 'r');
    return usage(NULL);
}
