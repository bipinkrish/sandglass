/* 'sandglass register' and 'unregister': make the file manager show .sand
 * files with their own icon and the name "sandglass archive", for the
 * current user only, so no administrator rights are needed.
 *
 *   Linux (freedesktop)  the MIME type application/x-sandglass and its icon
 *                        under $XDG_DATA_HOME (normally ~/.local/share)
 *   Windows              the .sand type in the user's registry, with the
 *                        icon built into sandglass.exe (sg_w_register)
 *   macOS                file types belong to applications: Sandglass.app
 *                        declares .sand, a command-line tool cannot
 */
#include "sg.h"

#ifdef _WIN32

int sg_register(int add, char *note, size_t n)
{
    int rc = sg_w_register(add);
    if (!rc)
        snprintf(note, n, add ? "the .sand type and its icon (inside this sandglass.exe; run "
                                "'sandglass register' again if you move it)"
                              : "the .sand type");
    return rc;
}

#else

static const char mime_xml[] =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
    "<!-- written by 'sandglass register'; 'sandglass unregister' removes it -->\n"
    "<mime-info xmlns=\"http://www.freedesktop.org/standards/shared-mime-info\">\n"
    "  <mime-type type=\"application/x-sandglass\">\n"
    "    <comment>sandglass archive</comment>\n"
    "    <icon name=\"application-x-sandglass\"/>\n"
    "    <glob pattern=\"*.sand\"/>\n"
    "    <magic priority=\"60\"><match type=\"string\" offset=\"0\" value=\"SANDGLS\"/></magic>\n"
    "  </mime-type>\n"
    "</mime-info>\n";

/* assets/sand-file.svg, turned into a C string by the Makefile */
static const char icon_svg[] =
#include "icon_svg.h"
    ;

#define MIME_FILE "/mime/packages/sandglass.xml"
#define ICON_FILE "/icons/hicolor/scalable/mimetypes/application-x-sandglass.svg"

extern char **environ;

/* run a helper program quietly; -1 if it is not installed */
static int run_quiet(const char *prog, const char *a1, const char *a2, const char *a3)
{
    char *argv[] = {(char *)prog, (char *)a1, (char *)a2, (char *)a3, NULL};
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    pid_t pid;
    int e = posix_spawnp(&pid, prog, &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    if (e)
        return -1;
    int st;
    while (waitpid(pid, &st, 0) < 0)
        if (errno != EINTR)
            return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

/* every folder above path */
static int make_parents(char *path)
{
    for (char *p = path + 1; *p; p++) {
        if (*p != '/')
            continue;
        *p = 0;
        int bad = mkdir(path, 0755) != 0 && errno != EEXIST;
        *p = '/';
        if (bad)
            return sg_fail_errno("cannot create folder", path);
    }
    return SG_OK;
}

/* write a whole file under a temporary name, then rename it into place */
static int put_file(char *path, const char *text)
{
    int rc = make_parents(path);
    if (rc)
        return rc;
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return sg_fail_errno("cannot write", tmp);
    rc = sg_write_all(fd, text, strlen(text));
    if (close(fd) != 0 && !rc)
        rc = sg_fail_errno("cannot write", tmp);
    if (!rc && rename(tmp, path) != 0)
        rc = sg_fail_errno("cannot rename", tmp);
    if (rc)
        unlink(tmp);
    return rc;
}

static int xdg_register(const char *home, int add, char *note, size_t n)
{
    char mime[PATH_MAX], icon[PATH_MAX], db[PATH_MAX], theme[PATH_MAX];
    snprintf(mime, sizeof mime, "%s" MIME_FILE, home);
    snprintf(icon, sizeof icon, "%s" ICON_FILE, home);
    snprintf(db, sizeof db, "%s/mime", home);
    snprintf(theme, sizeof theme, "%s/icons/hicolor", home);
    int rc, had = 0;
    if (add) {
        if ((rc = put_file(mime, mime_xml)) || (rc = put_file(icon, icon_svg)))
            return rc;
    } else {
        for (char *p = mime; p; p = p == mime ? icon : NULL) {
            if (unlink(p) == 0)
                had = 1;
            else if (errno != ENOENT)
                return sg_fail_errno("cannot remove", p);
        }
    }
    /* Both helpers come with every desktop; without them the change shows
     * after the next login. */
    int db_ok = run_quiet("update-mime-database", db, NULL, NULL) == 0;
    run_quiet("gtk-update-icon-cache", "-q", "-t", theme);
    if (add)
        snprintf(note, n, "the type application/x-sandglass and its icon, in %s%s", home,
                 db_ok ? "" : " (update-mime-database was not found: it shows after the next login)");
    else
        snprintf(note, n, had ? "the type application/x-sandglass and its icon, from %s"
                              : "nothing: .sand was not registered in %s", home);
    return SG_OK;
}

int sg_register(int add, char *note, size_t n)
{
    const char *home = NULL;
#ifdef SG_TESTHOOKS
    home = getenv("SANDGLASS_XDG_TEST");    /* lets the tests run this on macOS */
#endif
#ifdef __APPLE__
    if (!home)
        return sg_fail(SG_EUSAGE, "on macOS, .sand files get their icon from Sandglass.app: "
                                  "put it in Applications and open it once");
#endif
    char buf[PATH_MAX];
    if (!home) {
        const char *x = getenv("XDG_DATA_HOME"), *h = getenv("HOME");
        if (x && x[0] == '/')
            home = x;
        else if (h && h[0] == '/') {
            snprintf(buf, sizeof buf, "%s/.local/share", h);
            home = buf;
        } else {
            return sg_fail(SG_EUSAGE, "neither XDG_DATA_HOME nor HOME is set");
        }
    }
    return xdg_register(home, add, note, n);
}

#endif
