/* jdosshell - the J-DOS Shell: a two-panel file manager in the spirit of the MS-DOS Shell
 *
 *   jdosshell
 *
 * Needs jdosedit.c in the same folder (it shares the screen, menu and dialog code).
 * Build:  gcc -O2 -Wall -static -o jdosshell jdosshell.c
 *
 * Keys: arrows, PgUp, PgDn, Home, End   move          Tab, Left, Right   other panel
 *       Enter   open a folder, run a .BAT, view a file          Backspace   up a folder
 *       Insert or Space   mark a file       + - *   mark all, unmark all, invert
 *       F2 drives  F3 view  F4 edit  F5 copy  F6 move  F7 new folder  F8 delete  R rename
 *       F10 or Alt+F/V/O/H   menus      Q   quit
 */
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#define main edit_main
#include "jdosedit.c"
#undef main

#include <dirent.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <time.h>

/* ------------------------------------------------------------ panels */

typedef struct {
    char name[256];
    int isdir;
    off_t size;
    time_t mtime;
    int mark;
} Ent;

typedef struct {
    char dir[1024];
    Ent *e;
    int n, cap;
    int sel, scroll;
} Panel;

static Panel P[2];
static int act = 0;
static int sortmode = 0; /* 0 name, 1 extension, 2 size, 3 date */
static int showhidden = 0;
static int quit_shell = 0;
static struct termios shell_raw;

static int is_root_dir(const char *d)
{
    return strcmp(d, "/") == 0 || strcmp(d, "/c") == 0 ||
           (strncmp(d, "/mnt/", 5) == 0 && d[5] && !d[6]);
}

static int cmp_ent(const void *a, const void *b)
{
    const Ent *x = a, *y = b;
    int r = 0;
    if (y->isdir != x->isdir)
        return y->isdir - x->isdir;
    if (strcmp(x->name, "..") == 0)
        return -1;
    if (strcmp(y->name, "..") == 0)
        return 1;
    switch (sortmode) {
    case 1: {
        const char *ex = strrchr(x->name, '.'), *ey = strrchr(y->name, '.');
        r = strcasecmp(ex ? ex : "", ey ? ey : "");
        break;
    }
    case 2:
        r = (x->size < y->size) ? 1 : (x->size > y->size) ? -1 : 0;
        break;
    case 3:
        r = (x->mtime < y->mtime) ? 1 : (x->mtime > y->mtime) ? -1 : 0;
        break;
    }
    if (r)
        return r;
    return strcasecmp(x->name, y->name);
}

static void panel_add(Panel *p, const Ent *e)
{
    if (p->n + 1 > p->cap) {
        p->cap = p->cap ? p->cap * 2 : 64;
        p->e = xrealloc(p->e, (size_t)p->cap * sizeof *p->e);
    }
    p->e[p->n++] = *e;
}

static void load_panel(Panel *p, const char *keep)
{
    DIR *d;
    struct dirent *de;
    Ent e;
    struct stat st;
    char path[2048], keepname[256];

    keepname[0] = 0;
    if (keep)
        snprintf(keepname, sizeof keepname, "%s", keep);
    free(p->e);
    p->e = NULL;
    p->n = p->cap = 0;
    if (!is_root_dir(p->dir)) {
        memset(&e, 0, sizeof e);
        strcpy(e.name, "..");
        e.isdir = 1;
        panel_add(p, &e);
    }
    d = opendir(p->dir);
    if (d) {
        while ((de = readdir(d)) != NULL) {
            if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
                continue;
            if (de->d_name[0] == '.' && !showhidden)
                continue;
            memset(&e, 0, sizeof e);
            snprintf(e.name, sizeof e.name, "%s", de->d_name);
            snprintf(path, sizeof path, "%s/%s", p->dir, de->d_name);
            if (stat(path, &st) == 0) {
                e.isdir = S_ISDIR(st.st_mode) ? 1 : 0;
                e.size = st.st_size;
                e.mtime = st.st_mtime;
            }
            panel_add(p, &e);
        }
        closedir(d);
    } else {
        snprintf(msg, sizeof msg, "Cannot read that folder: %s", strerror(errno));
    }
    qsort(p->e, (size_t)p->n, sizeof *p->e, cmp_ent);
    p->sel = 0;
    p->scroll = 0;
    if (keepname[0])
        for (int i = 0; i < p->n; i++)
            if (strcmp(p->e[i].name, keepname) == 0) {
                p->sel = i;
                break;
            }
}

static void reload_both(void)
{
    char k0[256] = "", k1[256] = "";
    if (P[0].n)
        snprintf(k0, sizeof k0, "%s", P[0].e[P[0].sel].name);
    if (P[1].n)
        snprintf(k1, sizeof k1, "%s", P[1].e[P[1].sel].name);
    load_panel(&P[0], k0);
    load_panel(&P[1], k1);
}

static int marked_count(const Panel *p)
{
    int c = 0;
    for (int i = 0; i < p->n; i++)
        c += p->e[i].mark;
    return c;
}

static void fmt_size(off_t sz, char *out, size_t n)
{
    char tmp[32], o[48];
    int len, k = 0;
    if (sz >= 1000000000) {
        snprintf(out, n, "%.1fG", (double)sz / 1e9);
        return;
    }
    snprintf(tmp, sizeof tmp, "%lld", (long long)sz);
    len = (int)strlen(tmp);
    for (int i = 0; i < len; i++) {
        if (i && (len - i) % 3 == 0)
            o[k++] = ',';
        o[k++] = tmp[i];
    }
    o[k] = 0;
    snprintf(out, n, "%s", o);
}

static void entry_path(const Panel *p, int i, char *out, size_t n)
{
    snprintf(out, n, "%s/%s", p->dir, p->e[i].name);
}

/* ------------------------------------------------------------ drawing */

static void draw_panel(int idx, int c0, int w, int h)
{
    Panel *p = &P[idx];
    int inner = h - 2, nw = w - 22, r, c;
    char title[PATH_MAX + 8], shown[PATH_MAX + 8];

    if (nw < 6)
        nw = 6;
    if (p->sel >= p->n)
        p->sel = p->n ? p->n - 1 : 0;
    if (p->sel < p->scroll)
        p->scroll = p->sel;
    if (p->sel >= p->scroll + inner)
        p->scroll = p->sel - inner + 1;
    if (p->scroll < 0)
        p->scroll = 0;

    for (r = 0; r < h; r++)
        for (c = 0; c < w; c++) {
            int ch = ' ';
            if (r == 0 || r == h - 1)
                ch = (c == 0 || c == w - 1) ? '+' : '-';
            else if (c == 0 || c == w - 1)
                ch = '|';
            put(1 + r, c0 + c, ch, A_EDIT);
        }
    dos_display(p->dir, shown, sizeof shown);
    if ((int)strlen(shown) > w - 6)
        snprintf(title, sizeof title, " ..%s ", shown + strlen(shown) - (w - 9));
    else
        snprintf(title, sizeof title, " %s ", shown);
    puts_at(1, c0 + 2, title, idx == act ? A_BARSEL : A_EDIT);

    for (int i = 0; i < inner; i++) {
        int k = p->scroll + i, attr = A_EDIT;
        char line[400], nm[300], sz[32], dt[16];
        Ent *e;
        if (k >= p->n)
            continue;
        e = &p->e[k];
        for (r = 0; e->name[r] && r < 255; r++)
            nm[r] = (char)toupper((unsigned char)e->name[r]);
        nm[r] = 0;
        if ((int)strlen(nm) > nw) {
            nm[nw - 1] = '~';
            nm[nw] = 0;
        }
        if (e->isdir)
            snprintf(sz, sizeof sz, "<DIR>");
        else
            fmt_size(e->size, sz, sizeof sz);
        dt[0] = 0;
        if (strcmp(e->name, "..") != 0) {
            struct tm *tmv = localtime(&e->mtime);
            if (tmv)
                strftime(dt, sizeof dt, "%m-%d-%y", tmv);
        }
        snprintf(line, sizeof line, "%c%-*s %9s %8s", e->mark ? '*' : ' ', nw, nm, sz, dt);
        if (e->mark)
            attr = A_HILITE;
        if (k == p->sel)
            attr = (idx == act) ? A_DLGSEL : A_BAR;
        fill(2 + i, c0 + 1, c0 + w - 1, attr);
        puts_at(2 + i, c0 + 1, line, attr);
    }
}

static void draw_shell(int hi)
{
    int h = rows - 3, w1 = cols / 2, w2 = cols - w1, r;
    int x = 1;
    static const char *keys[][2] = {{"1", "Help"}, {"2", "Drive"}, {"3", "View"}, {"4", "Edit"},
                                    {"5", "Copy"}, {"6", "Move"}, {"7", "MkDir"}, {"8", "Del"},
                                    {"10", "Menu"}};
    Panel *p = &P[act];

    for (r = 0; r < rows; r++)
        fill(r, 0, cols, A_EDIT);
    fill(0, 0, cols, A_BAR);
    for (int m = 0; m < 4; m++) {
        char t[16];
        snprintf(t, sizeof t, " %s ", mtitle[m]);
        puts_at(0, mx[m] - 1, t, m == hi ? A_BARSEL : A_BAR);
    }
    puts_at(0, cols - 16 > 40 ? cols - 16 : 40, "J-DOS Shell", A_BAR);

    if (h >= 5) {
        draw_panel(0, 0, w1, h);
        draw_panel(1, w1, w2, h);
    }

    fill(rows - 2, 0, cols, A_BAR);
    if (msg[0]) {
        puts_at(rows - 2, 1, msg, A_BAR);
    } else if (marked_count(p) > 0) {
        off_t tot = 0;
        char b[32], t[100];
        for (int i = 0; i < p->n; i++)
            if (p->e[i].mark && !p->e[i].isdir)
                tot += p->e[i].size;
        fmt_size(tot, b, sizeof b);
        snprintf(t, sizeof t, "%d marked, %s bytes", marked_count(p), b);
        puts_at(rows - 2, 1, t, A_BAR);
    } else if (p->n) {
        Ent *e = &p->e[p->sel];
        char t[200], b[32], dt[32] = "";
        struct tm *tmv = localtime(&e->mtime);
        if (tmv && strcmp(e->name, "..") != 0)
            strftime(dt, sizeof dt, "%m-%d-%Y %H:%M", tmv);
        if (e->isdir) {
            snprintf(t, sizeof t, "%s   <DIR>   %s", e->name, dt);
        } else {
            fmt_size(e->size, b, sizeof b);
            snprintf(t, sizeof t, "%s   %s bytes   %s", e->name, b, dt);
        }
        puts_at(rows - 2, 1, t, A_BAR);
    }

    fill(rows - 1, 0, cols, A_BAR);
    for (int i = 0; i < 9; i++) {
        puts_at(rows - 1, x, keys[i][0], A_DLGSEL);
        x += (int)strlen(keys[i][0]);
        puts_at(rows - 1, x, keys[i][1], A_BAR);
        x += (int)strlen(keys[i][1]) + 1;
    }
}

/* ------------------------------------------------------------ menus */

enum { S_VIEW = 101, S_EDIT, S_OPEN, S_COPY, S_MOVE, S_RENAME, S_MKDIR, S_DELETE, S_QUIT,
       S_SNAME, S_SEXT, S_SSIZE, S_SDATE, S_HIDDEN, S_SWAP, S_REFRESH,
       S_ALL, S_NONE, S_INVERT, S_DRIVE, S_KEYS, S_ABOUT };

static const struct mitem s0[] = {{"Open / run", "Enter", S_OPEN}, {"View", "F3", S_VIEW},
                                  {"Edit", "F4", S_EDIT}, {"Copy", "F5", S_COPY},
                                  {"Move", "F6", S_MOVE}, {"Rename", "R", S_RENAME},
                                  {"New folder", "F7", S_MKDIR}, {"Delete", "F8", S_DELETE},
                                  {"", "", 0}, {"Exit", "Q", S_QUIT}, {NULL, NULL, 0}};
static const struct mitem s1[] = {{"Sort by name", "", S_SNAME}, {"Sort by extension", "", S_SEXT},
                                  {"Sort by size", "", S_SSIZE}, {"Sort by date", "", S_SDATE},
                                  {"", "", 0}, {"Show hidden files", "", S_HIDDEN},
                                  {"Swap panels", "Ctrl+U", S_SWAP}, {"Refresh", "Ctrl+L", S_REFRESH},
                                  {NULL, NULL, 0}};
static const struct mitem s2[] = {{"Select all", "+", S_ALL}, {"Unselect all", "-", S_NONE},
                                  {"Invert selection", "*", S_INVERT}, {"Change drive...", "F2", S_DRIVE},
                                  {NULL, NULL, 0}};
static const struct mitem s3[] = {{"Keys", "F1", S_KEYS}, {"About", "", S_ABOUT}, {NULL, NULL, 0}};

static const char *const shell_help[] = {
    "Moving:   arrows, PgUp, PgDn, Home, End       Tab / Left / Right: other panel",
    "Enter     open a folder, run a .BAT, or view a file    Backspace: up a folder",
    "Insert or Space marks a file     +  mark all    -  unmark all    *  invert",
    "F2 drives   F3 view   F4 edit   F5 copy   F6 move   F7 new folder   F8 delete",
    "R rename    F10 or Alt+F/V/O/H menus      Q quit      Ctrl+U swap panels",
    "Copy and Move send the marked files (or the one under the bar) to the other panel.",
    "D: and up are locked until you UNLOCK them. Names you type are made lowercase, like everywhere in J-DOS.",
    NULL};
static const char *const shell_about[] = {
    "J-DOS Shell", "", "A two-panel file manager for J-DOS.", NULL};

/* ------------------------------------------------------------ file work */

static int ow_policy = 0; /* 0 ask, 1 overwrite all */
static int op_abort = 0;

static int ask_overwrite(const char *name)
{
    int w = 56, r0 = rows / 2 - 2, c0 = (cols - w) / 2;
    char t[120];
    if (w > cols - 2)
        w = cols - 2;
    c0 = (cols - w) / 2;
    snprintf(t, sizeof t, "%.40s already exists. Replace it?", name);
    for (;;) {
        int k;
        bg_paint(-1);
        draw_box(r0, c0, 5, w, "J-DOS Shell");
        puts_at(r0 + 1, c0 + 2, t, A_DLG);
        puts_at(r0 + 3, c0 + 2, "[Y]es   [N]o   [A]ll   [C]ancel", A_DLGSEL);
        flush_frame(0, 0, 0);
        k = readkey();
        if (k == 'y' || k == 'Y')
            return 'y';
        if (k == 'n' || k == 'N')
            return 'n';
        if (k == 'a' || k == 'A')
            return 'a';
        if (k == 'c' || k == 'C' || k == K_ESC)
            return 'c';
    }
}

static void working(const char *what)
{
    int w = 36, r0 = rows / 2 - 1, c0 = (cols - w) / 2;
    bg_paint(-1);
    draw_box(r0, c0, 3, w, NULL);
    puts_at(r0 + 1, c0 + 2, what, A_DLG);
    flush_frame(0, 0, 0);
}

static int copy_file(const char *src, const char *dst)
{
    int in = open(src, O_RDONLY), out;
    struct stat st;
    char buf[65536];
    ssize_t n;

    if (in < 0)
        return -1;
    if (fstat(in, &st) != 0)
        st.st_mode = 0644;
    out = open(dst, O_WRONLY | O_CREAT | O_TRUNC, st.st_mode & 0777);
    if (out < 0) {
        int e = errno;
        close(in);
        errno = e;
        return -1;
    }
    while ((n = read(in, buf, sizeof buf)) > 0) {
        char *q = buf;
        while (n > 0) {
            ssize_t w = write(out, q, (size_t)n);
            if (w < 0) {
                int e;
                if (errno == EINTR)
                    continue;
                e = errno;
                close(in);
                close(out);
                errno = e;
                return -1;
            }
            q += w;
            n -= w;
        }
    }
    if (n < 0) {
        int e = errno;
        close(in);
        close(out);
        errno = e;
        return -1;
    }
    close(in);
    return close(out);
}

static int starts_inside(const char *path, const char *dir)
{
    size_t n = strlen(dir);
    return strncmp(path, dir, n) == 0 && (path[n] == '/' || path[n] == 0);
}

/* copies a file or a whole folder; returns 0 on success, -1 on error (errno set) */
static int copy_tree(const char *src, const char *dst)
{
    struct stat st, dt;
    if (op_abort)
        return 0;
    if (lstat(src, &st) != 0)
        return -1;
    if (S_ISDIR(st.st_mode)) {
        DIR *d;
        struct dirent *de;
        if (starts_inside(dst, src)) {
            errno = EINVAL;
            return -1;
        }
        if (mkdir(dst, st.st_mode & 0777) != 0 && errno != EEXIST)
            return -1;
        d = opendir(src);
        if (!d)
            return -1;
        while ((de = readdir(d)) != NULL) {
            char s2[2048], d2[2048];
            if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
                continue;
            snprintf(s2, sizeof s2, "%s/%s", src, de->d_name);
            snprintf(d2, sizeof d2, "%s/%s", dst, de->d_name);
            if (copy_tree(s2, d2) != 0) {
                int e = errno;
                closedir(d);
                errno = e;
                return -1;
            }
            if (op_abort)
                break;
        }
        closedir(d);
        return 0;
    }
    if (!S_ISREG(st.st_mode))
        return 0; /* links and devices are skipped */
    if (lstat(dst, &dt) == 0) {
        if (!ow_policy) {
            int a = ask_overwrite(strrchr(dst, '/') ? strrchr(dst, '/') + 1 : dst);
            if (a == 'n')
                return 0;
            if (a == 'c') {
                op_abort = 1;
                return 0;
            }
            if (a == 'a')
                ow_policy = 1;
        }
    }
    return copy_file(src, dst);
}

static int remove_tree(const char *path)
{
    struct stat st;
    if (lstat(path, &st) != 0)
        return -1;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        struct dirent *de;
        if (!d)
            return -1;
        while ((de = readdir(d)) != NULL) {
            char sub[2048];
            if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
                continue;
            snprintf(sub, sizeof sub, "%s/%s", path, de->d_name);
            if (remove_tree(sub) != 0) {
                int e = errno;
                closedir(d);
                errno = e;
                return -1;
            }
        }
        closedir(d);
        return rmdir(path);
    }
    return unlink(path);
}

/* the system folders are not for deleting or moving */
static int changeable(const char *path)
{
    if (starts_inside(path, "/c/dos") || starts_inside(path, "/c/apps"))
        return 0;
    return starts_inside(path, "/c") || starts_inside(path, "/tmp") ||
           (strncmp(path, "/mnt/", 5) == 0 && path[5] >= 'd' && path[5] <= 'y' && path[6] == '/');
}

static int move_path(const char *src, const char *dst)
{
    struct stat dt;
    if (lstat(dst, &dt) != 0) {
        if (rename(src, dst) == 0)
            return 0;
        if (errno != EXDEV)
            return -1;
    }
    if (copy_tree(src, dst) != 0)
        return -1;
    if (op_abort)
        return 0;
    return remove_tree(src);
}

/* the marked entries, or the one under the bar; returns how many */
static int targets(Panel *p, int *idx, int max)
{
    int n = 0;
    for (int i = 0; i < p->n && n < max; i++)
        if (p->e[i].mark && strcmp(p->e[i].name, "..") != 0)
            idx[n++] = i;
    if (n == 0 && p->n && strcmp(p->e[p->sel].name, "..") != 0)
        idx[n++] = p->sel;
    return n;
}

static void op_copy_move(int move)
{
    Panel *s = &P[act], *d = &P[1 - act];
    static int idx[100000];
    int n = targets(s, idx, 100000), done = 0;
    char q[100];

    if (!n) {
        snprintf(msg, sizeof msg, "Nothing selected");
        return;
    }
    if (strcmp(s->dir, d->dir) == 0) {
        snprintf(msg, sizeof msg, "Both panels show the same folder - pick another folder first");
        return;
    }
    snprintf(q, sizeof q, "%s %d item(s) to the other panel?", move ? "Move" : "Copy", n);
    if (ask_ync(q) != 'y')
        return;
    ow_policy = 0;
    op_abort = 0;
    for (int i = 0; i < n && !op_abort; i++) {
        char sp[2048], dp[2048];
        entry_path(s, idx[i], sp, sizeof sp);
        snprintf(dp, sizeof dp, "%s/%s", d->dir, s->e[idx[i]].name);
        working(move ? "Moving..." : "Copying...");
        if (move && !changeable(sp)) {
            snprintf(msg, sizeof msg, "%s is a system file and cannot be moved", s->e[idx[i]].name);
            break;
        }
        if ((move ? move_path(sp, dp) : copy_tree(sp, dp)) != 0) {
            snprintf(msg, sizeof msg, "%s failed: %s%s", move ? "Move" : "Copy", strerror(errno),
                     errno == EROFS ? " (locked - see HELP UNLOCK)" : "");
            break;
        }
        done++;
    }
    sync();
    for (int i = 0; i < s->n; i++)
        s->e[i].mark = 0;
    if (!msg[0])
        snprintf(msg, sizeof msg, "%s %d item(s)%s", move ? "Moved" : "Copied", done,
                 op_abort ? " (cancelled)" : "");
    reload_both();
}

static void op_delete(void)
{
    Panel *s = &P[act];
    static int idx[100000];
    int n = targets(s, idx, 100000), done = 0;
    char q[100];

    if (!n) {
        snprintf(msg, sizeof msg, "Nothing selected");
        return;
    }
    snprintf(q, sizeof q, "Delete %d item(s)? This cannot be undone.", n);
    if (ask_ync(q) != 'y')
        return;
    for (int i = 0; i < n; i++) {
        char sp[2048];
        entry_path(s, idx[i], sp, sizeof sp);
        working("Deleting...");
        if (!changeable(sp)) {
            snprintf(msg, sizeof msg, "%s is a system file and cannot be deleted", s->e[idx[i]].name);
            break;
        }
        if (remove_tree(sp) != 0) {
            snprintf(msg, sizeof msg, "Delete failed: %s%s", strerror(errno),
                     errno == EROFS ? " (locked - see HELP UNLOCK)" : "");
            break;
        }
        done++;
    }
    sync();
    if (!msg[0])
        snprintf(msg, sizeof msg, "Deleted %d item(s)", done);
    reload_both();
}

static void lowercase(char *s)
{
    for (; *s; s++)
        *s = (char)tolower((unsigned char)*s);
}

static void op_mkdir(void)
{
    char in[256] = "", path[2048];
    Panel *p = &P[act];
    if (!prompt_input("New folder", "Folder name:", in, sizeof in) || !in[0])
        return;
    if (strchr(in, '/') || strchr(in, '\\')) {
        snprintf(msg, sizeof msg, "Type just a name, not a path");
        return;
    }
    lowercase(in);
    snprintf(path, sizeof path, "%s/%s", p->dir, in);
    if (mkdir(path, 0755) != 0)
        snprintf(msg, sizeof msg, "Cannot make folder: %s%s", strerror(errno),
                 errno == EROFS ? " (locked - see HELP UNLOCK)" : "");
    sync();
    reload_both();
    for (int i = 0; i < p->n; i++)
        if (strcmp(p->e[i].name, in) == 0)
            p->sel = i;
}

static void op_rename(void)
{
    Panel *p = &P[act];
    char in[256], sp[2048], dp[2048];
    if (!p->n || strcmp(p->e[p->sel].name, "..") == 0)
        return;
    snprintf(in, sizeof in, "%s", p->e[p->sel].name);
    entry_path(p, p->sel, sp, sizeof sp);
    if (!changeable(sp)) {
        snprintf(msg, sizeof msg, "That is a system file and cannot be renamed");
        return;
    }
    if (!prompt_input("Rename", "New name:", in, sizeof in) || !in[0])
        return;
    if (strchr(in, '/') || strchr(in, '\\')) {
        snprintf(msg, sizeof msg, "Type just a name, not a path");
        return;
    }
    lowercase(in);
    snprintf(dp, sizeof dp, "%s/%s", p->dir, in);
    if (access(dp, F_OK) == 0) {
        snprintf(msg, sizeof msg, "A file with that name already exists");
        return;
    }
    if (rename(sp, dp) != 0)
        snprintf(msg, sizeof msg, "Rename failed: %s", strerror(errno));
    sync();
    reload_both();
    for (int i = 0; i < p->n; i++)
        if (strcmp(p->e[i].name, in) == 0)
            p->sel = i;
}

/* ------------------------------------------------------------ viewer */

static void view_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    unsigned char *buf;
    size_t n = 0, cap = 1 << 20, r;
    int binary = 0, nlines = 0, *starts, topl = 0, lx = 0, total;
    char shown[PATH_MAX + 8];

    if (!f) {
        snprintf(msg, sizeof msg, "Cannot open the file: %s", strerror(errno));
        return;
    }
    buf = xrealloc(NULL, cap);
    while ((r = fread(buf + n, 1, cap - n, f)) > 0) {
        n += r;
        if (n == cap) {
            if (cap >= (size_t)(16 << 20))
                break; /* only show the first 16 MB */
            cap *= 2;
            buf = xrealloc(buf, cap);
        }
    }
    fclose(f);
    for (size_t i = 0; i < n && i < 4096; i++)
        if (buf[i] == 0)
            binary = 1;
    starts = xrealloc(NULL, sizeof(int) * ((size_t)n + 2));
    starts[nlines++] = 0;
    if (!binary)
        for (size_t i = 0; i < n; i++)
            if (buf[i] == '\n' && i + 1 < n)
                starts[nlines++] = (int)i + 1;
    total = binary ? (int)((n + 15) / 16) : nlines;
    if (total < 1)
        total = 1;
    dos_display(path, shown, sizeof shown);

    for (;;) {
        int text_rows = rows - 2, k;
        char st[120];
        if (topl > total - 1)
            topl = total - 1;
        if (topl < 0)
            topl = 0;
        for (int r2 = 0; r2 < rows; r2++)
            fill(r2, 0, cols, A_EDIT);
        fill(0, 0, cols, A_BAR);
        puts_at(0, 1, shown, A_BAR);
        puts_at(0, cols - 16 > 40 ? cols - 16 : 40, binary ? "hex view" : "text view", A_BAR);
        for (int r2 = 0; r2 < text_rows; r2++) {
            int li = topl + r2;
            if (li >= total)
                break;
            if (binary) {
                char line[160];
                int o = li * 16, k2, pos;
                pos = snprintf(line, sizeof line, "%08X  ", o);
                for (k2 = 0; k2 < 16; k2++)
                    pos += (o + k2 < (int)n) ? snprintf(line + pos, sizeof line - (size_t)pos, "%02X ", buf[o + k2])
                                             : snprintf(line + pos, sizeof line - (size_t)pos, "   ");
                pos += snprintf(line + pos, sizeof line - (size_t)pos, " ");
                for (k2 = 0; k2 < 16 && o + k2 < (int)n; k2++) {
                    unsigned char ch = buf[o + k2];
                    line[pos++] = (ch >= 32 && ch < 127) ? (char)ch : '.';
                }
                line[pos] = 0;
                puts_at(1 + r2, 1, line, A_EDIT);
            } else {
                int s = starts[li], e = (li + 1 < nlines) ? starts[li + 1] - 1 : (int)n, col = 0;
                for (int i = s; i < e; i++) {
                    unsigned char ch = buf[i];
                    int wdt = (ch == '\t') ? TABW - (col % TABW) : 1;
                    if (ch == '\r' && i == e - 1)
                        break;
                    for (int q = 0; q < wdt; q++) {
                        int sc = col + q - lx;
                        if (sc >= 0 && sc < cols)
                            put(1 + r2, sc, ch == '\t' ? ' ' : (ch >= 32 && ch < 127 ? ch : '?'), A_EDIT);
                    }
                    col += wdt;
                    if (col - lx >= cols)
                        break;
                }
            }
        }
        fill(rows - 1, 0, cols, A_BAR);
        snprintf(st, sizeof st, "%s %d/%d   Up/Down/PgUp/PgDn/Home/End   Esc=close",
                 binary ? "Row" : "Line", topl + 1, total);
        puts_at(rows - 1, 1, st, A_BAR);
        flush_frame(0, 0, 0);
        k = readkey();
        if (k == K_ESC || k == K_F3 || k == K_F10 || k == 'q' || k == 'Q' || k == K_ENTER || k < 0)
            break;
        if (k == K_UP)
            topl--;
        else if (k == K_DOWN)
            topl++;
        else if (k == K_PGUP)
            topl -= text_rows;
        else if (k == K_PGDN || k == ' ')
            topl += text_rows;
        else if (k == K_HOME || k == K_CHOME)
            topl = 0;
        else if (k == K_END || k == K_CEND)
            topl = total - 1;
        else if (k == K_LEFT && !binary && lx > 0)
            lx -= 8;
        else if (k == K_RIGHT && !binary)
            lx += 8;
    }
    free(buf);
    free(starts);
}

/* ------------------------------------------------------------ drives, editor, running */

static void choose_drive(void)
{
    char letters[28], labels[28][80];
    int n = 0, sel = 0;
    FILE *f;
    char line[300];

    letters[n] = 'c';
    snprintf(labels[n++], 80, "C:  %s", access("/tmp/jdos-persist", F_OK) == 0 ? "JDOS (saved disk)" : "RAMDISK");
    letters[n] = 'z';
    snprintf(labels[n++], 80, "Z:  JDOS SYSTEM (RAM)");
    f = fopen("/tmp/drives", "r");
    if (f) {
        while (fgets(line, sizeof line, f) && n < 27) {
            char l, dev[128], type[32], label[128] = "";
            if (sscanf(line, "%c %127s %31s %127[^\n]", &l, dev, type, label) >= 3 && l >= 'd' && l <= 'y') {
                letters[n] = l;
                snprintf(labels[n++], 80, "%c:  %.40s (%s)", toupper((unsigned char)l), label, type);
            }
        }
        fclose(f);
    }
    for (;;) {
        int w = 50, h = n + 4, r0, c0, k;
        if (w > cols - 2)
            w = cols - 2;
        r0 = (rows - h) / 2;
        c0 = (cols - w) / 2;
        bg_paint(-1);
        draw_box(r0, c0, h, w, "Change drive");
        for (int i = 0; i < n; i++) {
            int attr = (i == sel) ? A_DLGSEL : A_DLG;
            fill(r0 + 1 + i, c0 + 1, c0 + w - 1, attr);
            puts_at(r0 + 1 + i, c0 + 2, labels[i], attr);
        }
        puts_at(r0 + h - 2, c0 + 2, "Enter=go   Esc=cancel   or press the drive letter", A_DLG);
        flush_frame(0, 0, 0);
        k = readkey();
        if (k == K_ESC || k < 0)
            return;
        if (k == K_UP && sel > 0)
            sel--;
        else if (k == K_DOWN && sel < n - 1)
            sel++;
        else if (k == K_ENTER || (k < 128 && isalpha(k))) {
            if (k != K_ENTER) {
                int found = -1;
                for (int i = 0; i < n; i++)
                    if (letters[i] == tolower(k))
                        found = i;
                if (found < 0)
                    continue;
                sel = found;
            }
            {
                Panel *p = &P[act];
                char l = letters[sel];
                if (l == 'c')
                    snprintf(p->dir, sizeof p->dir, "/c");
                else if (l == 'z')
                    snprintf(p->dir, sizeof p->dir, "/");
                else
                    snprintf(p->dir, sizeof p->dir, "/mnt/%c", l);
                load_panel(p, NULL);
            }
            return;
        }
    }
}

static void run_app(const char *app, const char *path)
{
    pid_t pid;
    int status;
    if (access(app, X_OK) != 0) {
        snprintf(msg, sizeof msg, "%s is not installed", app);
        return;
    }
    restore_term();
    pid = fork();
    if (pid == 0) {
        execl(app, app, path, (char *)NULL);
        _exit(127);
    }
    if (pid > 0)
        waitpid(pid, &status, 0);
    tcsetattr(0, TCSANOW, &shell_raw);
    raw_on = 1;
    alloc_frame();
    reload_both();
}

static int is_program(const char *path)
{
    unsigned char b[4];
    int fd = open(path, O_RDONLY), n;
    if (fd < 0)
        return 0;
    n = (int)read(fd, b, 4);
    close(fd);
    return n >= 2 && ((b[0] == '#' && b[1] == '!') || (n >= 4 && b[0] == 0x7f && b[1] == 'E' && b[2] == 'L' && b[3] == 'F'));
}

/* Enter on the entry under the bar */
static void open_entry(void)
{
    Panel *p = &P[act];
    Ent *e;
    char path[2048];
    size_t len;

    if (!p->n)
        return;
    e = &p->e[p->sel];
    if (e->isdir) {
        if (strcmp(e->name, "..") == 0) {
            char child[256], *slash;
            slash = strrchr(p->dir, '/');
            snprintf(child, sizeof child, "%s", slash ? slash + 1 : "");
            if (slash && slash != p->dir)
                *slash = 0;
            else
                snprintf(p->dir, sizeof p->dir, "/");
            load_panel(p, child);
        } else {
            char rp[PATH_MAX + 1];
            entry_path(p, p->sel, path, sizeof path);
            if (realpath(path, rp))
                snprintf(p->dir, sizeof p->dir, "%s", rp);
            else
                snprintf(p->dir, sizeof p->dir, "%s", path);
            load_panel(p, NULL);
        }
        return;
    }
    entry_path(p, p->sel, path, sizeof path);
    len = strlen(e->name);
    if (len > 4 && strcasecmp(e->name + len - 4, ".csv") == 0) {
        run_app("/apps/sheet", path);
        return;
    }
    if ((len > 4 && strcasecmp(e->name + len - 4, ".bat") == 0) || is_program(path)) {
        FILE *f = fopen("/tmp/jdos-run", "w");
        if (f) {
            if (len > 4 && strcasecmp(e->name + len - 4, ".bat") == 0) {
                char shown[PATH_MAX + 8];
                dos_display(path, shown, sizeof shown);
                fprintf(f, "CALL %s\n", shown);
            } else {
                fprintf(f, "%s\n", path);
            }
            fclose(f);
            quit_shell = 1;
        }
        return;
    }
    view_file(path);
}

static void go_up(void)
{
    Panel *p = &P[act];
    int i;
    for (i = 0; i < p->n; i++)
        if (strcmp(p->e[i].name, "..") == 0) {
            p->sel = i;
            open_entry();
            return;
        }
}

static void mark_all(int how) /* 0 none, 1 all, 2 invert */
{
    Panel *p = &P[act];
    for (int i = 0; i < p->n; i++) {
        if (strcmp(p->e[i].name, "..") == 0 || p->e[i].isdir)
            continue;
        p->e[i].mark = how == 0 ? 0 : how == 1 ? 1 : !p->e[i].mark;
    }
}

static void do_cmd(int cmd)
{
    Panel *p = &P[act];
    char path[2048];
    switch (cmd) {
    case S_OPEN: open_entry(); break;
    case S_VIEW:
        if (p->n && !p->e[p->sel].isdir) {
            entry_path(p, p->sel, path, sizeof path);
            view_file(path);
        }
        break;
    case S_EDIT:
        if (p->n && !p->e[p->sel].isdir) {
            entry_path(p, p->sel, path, sizeof path);
            run_app("/apps/edit", path);
        }
        break;
    case S_COPY: op_copy_move(0); break;
    case S_MOVE: op_copy_move(1); break;
    case S_RENAME: op_rename(); break;
    case S_MKDIR: op_mkdir(); break;
    case S_DELETE: op_delete(); break;
    case S_QUIT: quit_shell = 1; break;
    case S_SNAME: sortmode = 0; reload_both(); break;
    case S_SEXT: sortmode = 1; reload_both(); break;
    case S_SSIZE: sortmode = 2; reload_both(); break;
    case S_SDATE: sortmode = 3; reload_both(); break;
    case S_HIDDEN:
        showhidden = !showhidden;
        reload_both();
        snprintf(msg, sizeof msg, showhidden ? "Showing hidden files" : "Hiding hidden files");
        break;
    case S_SWAP: {
        Panel t = P[0];
        P[0] = P[1];
        P[1] = t;
        break;
    }
    case S_REFRESH: alloc_frame(); reload_both(); break;
    case S_ALL: mark_all(1); break;
    case S_NONE: mark_all(0); break;
    case S_INVERT: mark_all(2); break;
    case S_DRIVE: choose_drive(); break;
    case S_KEYS: show_text("Keys", shell_help); break;
    case S_ABOUT: show_text("About", shell_about); break;
    }
}

/* ------------------------------------------------------------ main */

int main(void)
{
    char cwd[1024];
    int m;

    if (!isatty(0) || !isatty(1)) {
        fputs("DOSSHELL needs a terminal.\n", stderr);
        return 1;
    }
    if (!getcwd(cwd, sizeof cwd))
        snprintf(cwd, sizeof cwd, "/c");
    snprintf(P[0].dir, sizeof P[0].dir, "%s", cwd);
    if (strcmp(cwd, "/c") != 0 && access("/c", F_OK) == 0)
        snprintf(P[1].dir, sizeof P[1].dir, "/c");
    else if (access("/mnt/d", F_OK) == 0)
        snprintf(P[1].dir, sizeof P[1].dir, "/mnt/d");
    else
        snprintf(P[1].dir, sizeof P[1].dir, "%s", cwd);

    mtitle[0] = "File";
    mtitle[1] = "View";
    mtitle[2] = "Options";
    mtitle[3] = "Help";
    mx[0] = 1;
    mx[1] = 8;
    mx[2] = 15;
    mx[3] = 25;
    mitems[0] = s0;
    mitems[1] = s1;
    mitems[2] = s2;
    mitems[3] = s3;
    bg_paint = draw_shell;
    dlg_title = "J-DOS Shell";

    if (tcgetattr(0, &orig_tio) != 0) {
        fputs("DOSSHELL needs a terminal.\n", stderr);
        return 1;
    }
    shell_raw = orig_tio;
    shell_raw.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ISIG | IEXTEN);
    shell_raw.c_iflag &= ~(tcflag_t)(IXON | ICRNL | INLCR);
    shell_raw.c_cc[VMIN] = 1;
    shell_raw.c_cc[VTIME] = 0;
    tcsetattr(0, TCSANOW, &shell_raw);
    raw_on = 1;
    atexit(restore_term);
    get_size();
    alloc_frame();
    load_panel(&P[0], NULL);
    load_panel(&P[1], NULL);

    while (!quit_shell) {
        Panel *p;
        int k;

        get_size();
        if (rows != frows || cols != fcols)
            alloc_frame();
        draw_shell(-1);
        flush_frame(0, 0, 0);
        k = readkey();
        if (k < 0)
            break;
        msg[0] = 0;
        p = &P[act];
        switch (k) {
        case K_UP:
            if (p->sel > 0)
                p->sel--;
            break;
        case K_DOWN:
            if (p->sel < p->n - 1)
                p->sel++;
            break;
        case K_PGUP:
            p->sel -= rows - 5;
            if (p->sel < 0)
                p->sel = 0;
            break;
        case K_PGDN:
            p->sel += rows - 5;
            if (p->sel > p->n - 1)
                p->sel = p->n - 1;
            break;
        case K_HOME: case K_CHOME: p->sel = 0; break;
        case K_END: case K_CEND: p->sel = p->n ? p->n - 1 : 0; break;
        case K_TAB: act = 1 - act; break;
        case K_LEFT: act = 0; break;
        case K_RIGHT: act = 1; break;
        case K_ENTER: open_entry(); break;
        case K_BS: go_up(); break;
        case K_INS: case ' ':
            if (p->n && strcmp(p->e[p->sel].name, "..") != 0) {
                p->e[p->sel].mark = !p->e[p->sel].mark;
                if (p->sel < p->n - 1)
                    p->sel++;
            }
            break;
        case '+': mark_all(1); break;
        case '-': mark_all(0); break;
        case '*': mark_all(2); break;
        case K_F1: do_cmd(S_KEYS); break;
        case K_F2: do_cmd(S_DRIVE); break;
        case K_F3: do_cmd(S_VIEW); break;
        case K_F4: do_cmd(S_EDIT); break;
        case K_F5: do_cmd(S_COPY); break;
        case K_F6: do_cmd(S_MOVE); break;
        case K_F7: do_cmd(S_MKDIR); break;
        case K_F8: do_cmd(S_DELETE); break;
        case 'r': case 'R': do_cmd(S_RENAME); break;
        case 'q': case 'Q': quit_shell = 1; break;
        case 21: do_cmd(S_SWAP); break;           /* Ctrl+U */
        case 12: do_cmd(S_REFRESH); break;        /* Ctrl+L */
        case K_F10:
            m = run_menu(0);
            if (m)
                do_cmd(m);
            break;
        default:
            if (k >= K_ALT + 'a' && k <= K_ALT + 'z')
                k -= 32;
            if (k == K_ALT + 'F' || k == K_ALT + 'V' || k == K_ALT + 'O' || k == K_ALT + 'H') {
                int mi = (k == K_ALT + 'F') ? 0 : (k == K_ALT + 'V') ? 1 : (k == K_ALT + 'O') ? 2 : 3;
                m = run_menu(mi);
                if (m)
                    do_cmd(m);
            } else if (k == K_ALT + 'X') {
                quit_shell = 1;
            }
            break;
        }
    }

    /* tell the interpreter where we ended up */
    {
        FILE *f = fopen("/tmp/jdos-cd", "w");
        if (f) {
            fprintf(f, "%s\n", P[act].dir);
            fclose(f);
        }
    }
    restore_term();
    return 0;
}
