/* jdosedit - a blue-screen text editor for J-DOS, in the spirit of MS-DOS EDIT
 *
 *   jdosedit [file]
 *
 * Keys: arrows, Home, End, PgUp, PgDn, Backspace, Delete, Enter, Tab
 *       Ctrl+S save (F2)   Ctrl+Q quit   Ctrl+O open   Ctrl+N new
 *       Ctrl+F find (F3 = next)   Ctrl+R replace all   Ctrl+G go to line
 *       Ctrl+K cut line   Ctrl+U paste line   F1 help   F10 or Alt+F/E/S/H menus
 *
 * Build:  gcc -O2 -Wall -static -o jdosedit jdosedit.c
 */
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

#define MAXFILE (8 * 1024 * 1024)
#define TABW 8

/* ------------------------------------------------------------ text buffer */

typedef struct {
    char *s;
    int len, cap;
} Line;

static Line *L = NULL;
static int nl = 0, capl = 0;
static char filename[1024] = "";
static int have_name = 0;
static int modified = 0, crlf = 0, eof_nl = 1;
static int cy = 0, cx = 0, top = 0, left = 0, goal = 0;
static char *clip = NULL;
static char msg[300] = "";
static char lastfind[128] = "";

static void restore_term(void);

static void *xrealloc(void *p, size_t n)
{
    void *q = realloc(p, n ? n : 1);
    if (!q) {
        restore_term();
        fputs("EDIT: out of memory\n", stderr);
        exit(1);
    }
    return q;
}

static void line_ensure(Line *l, int need)
{
    if (need + 1 > l->cap) {
        l->cap = (need + 1 < 32) ? 32 : (need + 1) * 2;
        l->s = xrealloc(l->s, (size_t)l->cap);
    }
}

static void insert_line_at(int at, const char *s, int len)
{
    if (nl + 1 > capl) {
        capl = (nl + 1) * 2 > 64 ? (nl + 1) * 2 : 64;
        L = xrealloc(L, (size_t)capl * sizeof *L);
    }
    memmove(&L[at + 1], &L[at], (size_t)(nl - at) * sizeof *L);
    L[at].s = NULL;
    L[at].len = 0;
    L[at].cap = 0;
    line_ensure(&L[at], len);
    memcpy(L[at].s, s, (size_t)len);
    L[at].s[len] = 0;
    L[at].len = len;
    nl++;
}

static void delete_line_at(int at)
{
    free(L[at].s);
    memmove(&L[at], &L[at + 1], (size_t)(nl - at - 1) * sizeof *L);
    nl--;
    if (nl == 0)
        insert_line_at(0, "", 0);
}

static void free_all(void)
{
    for (int i = 0; i < nl; i++)
        free(L[i].s);
    nl = 0;
}

static void ins_char(int ch)
{
    Line *l = &L[cy];
    line_ensure(l, l->len + 1);
    memmove(l->s + cx + 1, l->s + cx, (size_t)(l->len - cx) + 1);
    l->s[cx] = (char)ch;
    l->len++;
    cx++;
    modified = 1;
}

static void split_line(void)
{
    Line *l = &L[cy];
    int indent = 0, tail = l->len - cx;
    char *buf;
    while (indent < cx && (l->s[indent] == ' ' || l->s[indent] == '\t'))
        indent++;
    buf = xrealloc(NULL, (size_t)(indent + tail) + 1);
    memcpy(buf, l->s, (size_t)indent);
    memcpy(buf + indent, l->s + cx, (size_t)tail);
    l->len = cx;
    l->s[cx] = 0;
    insert_line_at(cy + 1, buf, indent + tail);
    free(buf);
    cy++;
    cx = indent;
    modified = 1;
}

static void backspace(void)
{
    if (cx > 0) {
        Line *l = &L[cy];
        memmove(l->s + cx - 1, l->s + cx, (size_t)(l->len - cx) + 1);
        l->len--;
        cx--;
        modified = 1;
    } else if (cy > 0) {
        Line *p = &L[cy - 1], *c = &L[cy];
        int plen = p->len;
        line_ensure(p, plen + c->len);
        memcpy(p->s + plen, c->s, (size_t)c->len + 1);
        p->len = plen + c->len;
        delete_line_at(cy);
        cy--;
        cx = plen;
        modified = 1;
    }
}

static void del_fwd(void)
{
    Line *l = &L[cy];
    if (cx < l->len) {
        memmove(l->s + cx, l->s + cx + 1, (size_t)(l->len - cx));
        l->len--;
        modified = 1;
    } else if (cy < nl - 1) {
        Line *n = &L[cy + 1];
        line_ensure(l, l->len + n->len);
        memcpy(l->s + l->len, n->s, (size_t)n->len + 1);
        l->len += n->len;
        delete_line_at(cy + 1);
        modified = 1;
    }
}

static int vcol_of(const Line *l, int idx)
{
    int c = 0;
    for (int i = 0; i < idx && i < l->len; i++)
        c = (l->s[i] == '\t') ? (c / TABW + 1) * TABW : c + 1;
    return c;
}

static int idx_of_vcol(const Line *l, int col)
{
    int c = 0, i = 0;
    while (i < l->len) {
        int w = (l->s[i] == '\t') ? TABW - (c % TABW) : 1;
        if (c + w > col)
            break;
        c += w;
        i++;
    }
    return i;
}

static void set_goal(void) { goal = vcol_of(&L[cy], cx); }

static char *ci_find(const char *h, const char *n)
{
    size_t m = strlen(n);
    if (!m)
        return (char *)h;
    for (; *h; h++)
        if (strncasecmp(h, n, m) == 0)
            return (char *)h;
    return NULL;
}

/* ------------------------------------------------------------ paths and files */

/* DOS path -> Linux path (the same rules as the interpreter) */
static void map_path(const char *in, char *out_path, size_t outsz)
{
    char p[1024] = {0};
    size_t i, n;
    int dos = (strchr(in, '\\') != NULL) || (isalpha((unsigned char)in[0]) && in[1] == ':');

    n = strlen(in);
    if (n > sizeof p - 1)
        n = sizeof p - 1;
    for (i = 0; i < n; i++) {
        char c = (char)tolower((unsigned char)in[i]);
        p[i] = (c == '\\') ? '/' : c;
    }
    p[n] = 0;

    if (!dos) {
        snprintf(out_path, outsz, "%s", p);
        return;
    }
    if (isalpha((unsigned char)p[0]) && p[1] == ':') {
        char root[16];
        const char *rest = p + 2;
        if (p[0] == 'c')
            strcpy(root, "/c");
        else if (p[0] == 'z')
            root[0] = 0;
        else
            snprintf(root, sizeof root, "/mnt/%c", p[0]);
        if (*rest == 0)
            snprintf(out_path, outsz, "%s", root[0] ? root : "/");
        else if (*rest == '/')
            snprintf(out_path, outsz, "%s%s", root, rest);
        else
            snprintf(out_path, outsz, "%s/%s", root, rest);
        return;
    }
    if (p[0] == '/') {
        char cwd[512], rootbuf[16];
        const char *root = "";
        if (getcwd(cwd, sizeof cwd)) {
            if (strcmp(cwd, "/c") == 0 || strncmp(cwd, "/c/", 3) == 0) {
                root = "/c";
            } else if (strncmp(cwd, "/mnt/", 5) == 0 && cwd[5] >= 'd' && cwd[5] <= 'y' &&
                       (cwd[6] == 0 || cwd[6] == '/')) {
                snprintf(rootbuf, sizeof rootbuf, "/mnt/%c", cwd[5]);
                root = rootbuf;
            }
        }
        snprintf(out_path, outsz, "%s%s", root, p);
        return;
    }
    snprintf(out_path, outsz, "%s", p);
}

/* Linux path -> DOS style name for the title bar */
static void dos_display(const char *path, char *out, size_t sz)
{
    char abs_path[PATH_MAX + 1], rp[PATH_MAX + 1], tmp[PATH_MAX + 8];
    const char *p;
    size_t i, k = 0;

    if (!path[0]) {
        snprintf(out, sz, "UNTITLED");
        return;
    }
    if (path[0] == '/') {
        snprintf(abs_path, sizeof abs_path, "%s", path);
    } else {
        char cwd[PATH_MAX];
        if (!getcwd(cwd, sizeof cwd))
            cwd[0] = 0;
        snprintf(abs_path, sizeof abs_path, "%s/%s", cwd, path);
    }
    p = realpath(abs_path, rp) ? rp : abs_path;
    if (strcmp(p, "/c") == 0 || strncmp(p, "/c/", 3) == 0) {
        snprintf(tmp, sizeof tmp, "C:%s", p + 2);
    } else if (strncmp(p, "/mnt/", 5) == 0 && p[5] >= 'd' && p[5] <= 'y' && (p[6] == 0 || p[6] == '/')) {
        snprintf(tmp, sizeof tmp, "%c:%s", toupper((unsigned char)p[5]), p + 6);
    } else {
        snprintf(tmp, sizeof tmp, "Z:%s", p);
    }
    for (i = 0; tmp[i] && k + 1 < sz; i++)
        out[k++] = (tmp[i] == '/') ? '\\' : (char)toupper((unsigned char)tmp[i]);
    if (k == 2 && k + 1 < sz) /* "C:" -> "C:\" */
        out[k++] = '\\';
    out[k] = 0;
}

/* 0 = loaded, 1 = new file, -1 = error (errno), -2 = binary, -3 = too large */
static int load_file(const char *path)
{
    struct stat st;
    FILE *f;
    char *buf;
    size_t n = 0, cap = 65536, r, start = 0, i;
    int nterm = 0, ncr = 0;

    if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) {
        errno = EISDIR;
        return -1;
    }
    f = fopen(path, "rb");
    if (!f) {
        if (errno == ENOENT) {
            free_all();
            insert_line_at(0, "", 0);
            crlf = 0;
            eof_nl = 1;
            return 1;
        }
        return -1;
    }
    buf = xrealloc(NULL, cap);
    while ((r = fread(buf + n, 1, cap - n, f)) > 0) {
        n += r;
        if (n == cap) {
            if (cap >= MAXFILE) {
                free(buf);
                fclose(f);
                return -3;
            }
            cap *= 2;
            buf = xrealloc(buf, cap);
        }
    }
    fclose(f);
    if (memchr(buf, 0, n)) {
        free(buf);
        return -2;
    }
    for (i = 0; i < n; i++)
        if (buf[i] == '\n') {
            nterm++;
            if (i > start && buf[i - 1] == '\r')
                ncr++;
            start = i + 1;
        }
    crlf = (nterm > 0 && ncr == nterm);
    free_all();
    start = 0;
    for (i = 0; i < n; i++)
        if (buf[i] == '\n') {
            size_t e = i;
            if (crlf)
                e--;
            insert_line_at(nl, buf + start, (int)(e - start));
            start = i + 1;
        }
    if (start < n)
        insert_line_at(nl, buf + start, (int)(n - start));
    eof_nl = (n == 0 || buf[n - 1] == '\n');
    if (nl == 0)
        insert_line_at(0, "", 0);
    free(buf);
    return 0;
}

static int save_file(const char *path)
{
    char tmp[1100];
    FILE *f;
    struct stat st;
    int have_st = (stat(path, &st) == 0), direct = 0;
    const char *eol = crlf ? "\r\n" : "\n";

    snprintf(tmp, sizeof tmp, "%s.jdostmp", path);
    f = fopen(tmp, "wb");
    if (!f) {
        f = fopen(path, "wb");
        direct = 1;
        if (!f)
            return -1;
    }
    if (have_st && !direct)
        if (fchmod(fileno(f), st.st_mode & 07777) != 0) {
            /* not fatal */
        }
    if (!(nl == 1 && L[0].len == 0)) {
        for (int i = 0; i < nl; i++) {
            fwrite(L[i].s, 1, (size_t)L[i].len, f);
            if (i < nl - 1 || eof_nl)
                fwrite(eol, 1, strlen(eol), f);
        }
    }
    if (fflush(f) != 0 || ferror(f)) {
        int e = errno ? errno : EIO;
        fclose(f);
        if (!direct)
            remove(tmp);
        errno = e;
        return -1;
    }
    fsync(fileno(f));
    fclose(f);
    if (!direct && rename(tmp, path) != 0) {
        int e = errno;
        remove(tmp);
        errno = e;
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------ terminal and frame */

static struct termios orig_tio;
static int raw_on = 0;
static int rows = 25, cols = 80;

static void restore_term(void)
{
    if (raw_on) {
        const char *s = "\033[0m\033[?25h\033[2J\033[H";
        if (write(1, s, strlen(s)) < 0) {
            /* nothing to do */
        }
        tcsetattr(0, TCSANOW, &orig_tio);
        raw_on = 0;
    }
}

enum { A_EDIT, A_BAR, A_BARSEL, A_DLG, A_DLGSEL, A_INPUT, A_HILITE,
       A_G0, A_G1, A_G2, A_G3, A_G4, A_G5, A_G6, A_G7, A_COUNT };
static const char *sgr[A_COUNT] = {
    "\033[0;1;37;44m", /* edit area: bright white on blue */
    "\033[0;30;47m",   /* menu bar and status line: black on grey */
    "\033[0;37;40m",   /* selected menu title */
    "\033[0;30;47m",   /* dialog */
    "\033[0;1;37;40m", /* selected dialog item */
    "\033[0;30;46m",   /* input field */
    "\033[0;1;33;44m", /* highlight */
};

static unsigned char *fch, *fat, *pch, *pat;
static int frows = 0, fcols = 0;

static void get_size(void)
{
    struct winsize ws;
    if (ioctl(1, TIOCGWINSZ, &ws) == 0 && ws.ws_col >= 20 && ws.ws_row >= 5) {
        rows = ws.ws_row;
        cols = ws.ws_col;
    } else {
        rows = 25;
        cols = 80;
    }
}

static void alloc_frame(void)
{
    size_t n = (size_t)rows * (size_t)cols;
    free(fch);
    free(fat);
    free(pch);
    free(pat);
    fch = xrealloc(NULL, n);
    fat = xrealloc(NULL, n);
    pch = xrealloc(NULL, n);
    pat = xrealloc(NULL, n);
    memset(pch, 0, n);
    memset(pat, 255, n); /* never equal: forces a full repaint */
    frows = rows;
    fcols = cols;
    if (write(1, "\033[0m\033[2J", 8) < 0) {
        /* nothing to do */
    }
}

static void put(int r, int c, int ch, int attr)
{
    if (r < 0 || r >= rows || c < 0 || c >= cols)
        return;
    fch[r * cols + c] = (unsigned char)((ch >= 32 && ch < 127) ? ch : ' ');
    fat[r * cols + c] = (unsigned char)attr;
}

static void fill(int r, int c0, int c1, int attr)
{
    for (int c = c0; c < c1; c++)
        put(r, c, ' ', attr);
}

static void puts_at(int r, int c, const char *s, int attr)
{
    for (; *s; s++, c++)
        put(r, c, (unsigned char)*s, attr);
}

static void flush_frame(int crow, int ccol, int show_cursor)
{
    size_t cap = (size_t)rows * (size_t)cols * 14 + (size_t)rows * 16 + 64;
    char *o = xrealloc(NULL, cap);
    size_t pos = 0;
    int cur = -1;

    pos += (size_t)sprintf(o + pos, "\033[?25l");
    for (int r = 0; r < rows; r++) {
        size_t base = (size_t)r * (size_t)cols;
        if (memcmp(fch + base, pch + base, (size_t)cols) == 0 &&
            memcmp(fat + base, pat + base, (size_t)cols) == 0)
            continue;
        pos += (size_t)sprintf(o + pos, "\033[%d;1H", r + 1);
        for (int c = 0; c < cols; c++) {
            int a = fat[base + (size_t)c];
            if (a != cur) {
                size_t k = strlen(sgr[a]);
                memcpy(o + pos, sgr[a], k);
                pos += k;
                cur = a;
            }
            o[pos++] = (char)fch[base + (size_t)c];
        }
    }
    memcpy(pch, fch, (size_t)rows * (size_t)cols);
    memcpy(pat, fat, (size_t)rows * (size_t)cols);
    if (show_cursor)
        pos += (size_t)sprintf(o + pos, "\033[%d;%dH\033[?25h", crow + 1, ccol + 1);
    for (size_t off = 0; off < pos;) {
        ssize_t w = write(1, o + off, pos - off);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        off += (size_t)w;
    }
    free(o);
}

/* ------------------------------------------------------------ keys */

enum {
    K_ENTER = 13, K_TAB = 9, K_BS = 127, K_ESC = 27,
    K_UP = 1000, K_DOWN, K_LEFT, K_RIGHT, K_HOME, K_END, K_PGUP, K_PGDN, K_DEL, K_INS,
    K_CLEFT, K_CRIGHT, K_CHOME, K_CEND,
    K_F1 = 1100, K_F2, K_F3, K_F4, K_F5, K_F6, K_F7, K_F8, K_F9, K_F10, K_F11, K_F12,
    K_ALT = 2000
};

static int getbyte(int timeout_ms)
{
    unsigned char c;
    for (;;) {
        if (timeout_ms >= 0) {
            fd_set fds;
            struct timeval tv;
            int r;
            FD_ZERO(&fds);
            FD_SET(0, &fds);
            tv.tv_sec = timeout_ms / 1000;
            tv.tv_usec = (timeout_ms % 1000) * 1000;
            r = select(1, &fds, NULL, NULL, &tv);
            if (r == 0)
                return -2;
            if (r < 0) {
                if (errno == EINTR)
                    continue;
                return -1;
            }
        }
        ssize_t n = read(0, &c, 1);
        if (n == 1)
            return c;
        if (n < 0 && errno == EINTR)
            continue;
        return -1;
    }
}

static int readkey(void)
{
    int c = getbyte(-1);
    if (c < 0)
        return -1;
    if (c == 8)
        return K_BS;
    if (c != 27)
        return c;
    {
        int c2 = getbyte(60);
        if (c2 < 0)
            return K_ESC;
        if (c2 == '[' || c2 == 'O') {
            int c3 = getbyte(60), np = 0, mod = 0, num = 0;
            char params[24];
            if (c2 == '[' && c3 == '[') { /* F1..F5 on the Linux console */
                int c4 = getbyte(60);
                if (c4 >= 'A' && c4 <= 'E')
                    return K_F1 + (c4 - 'A');
                return 0;
            }
            if (c2 == 'O') {
                if (c3 >= 'P' && c3 <= 'S')
                    return K_F1 + (c3 - 'P');
                if (c3 == 'H')
                    return K_HOME;
                if (c3 == 'F')
                    return K_END;
                if (c3 >= 'A' && c3 <= 'D')
                    return K_UP + (c3 == 'A' ? 0 : c3 == 'B' ? 1 : c3 == 'C' ? 3 : 2);
                return 0;
            }
            while (c3 >= 0 && !(c3 >= 0x40 && c3 <= 0x7e)) {
                if (np < 23)
                    params[np++] = (char)c3;
                c3 = getbyte(60);
            }
            params[np] = 0;
            num = atoi(params);
            {
                char *semi = strchr(params, ';');
                if (semi)
                    mod = atoi(semi + 1);
            }
            switch (c3) {
            case 'A': return K_UP;
            case 'B': return K_DOWN;
            case 'C': return mod == 5 ? K_CRIGHT : K_RIGHT;
            case 'D': return mod == 5 ? K_CLEFT : K_LEFT;
            case 'H': return mod == 5 ? K_CHOME : K_HOME;
            case 'F': return mod == 5 ? K_CEND : K_END;
            case '~':
                switch (num) {
                case 1: case 7: return K_HOME;
                case 4: case 8: return K_END;
                case 2: return K_INS;
                case 3: return K_DEL;
                case 5: return K_PGUP;
                case 6: return K_PGDN;
                case 11: case 12: case 13: case 14: return K_F1 + (num - 11);
                case 15: return K_F5;
                case 17: case 18: case 19: case 20: case 21: return K_F6 + (num - 17);
                case 23: return K_F11;
                case 24: return K_F12;
                }
                return 0;
            }
            return 0;
        }
        if (c2 >= 32 && c2 < 127)
            return K_ALT + c2;
        return 0;
    }
}

/* ------------------------------------------------------------ drawing */

static const char *mtitle[4] = {"File", "Edit", "Search", "Help"};
static int mx[4] = {1, 8, 15, 24};

enum { C_NEW = 1, C_OPEN, C_SAVE, C_SAVEAS, C_EXIT, C_CUT, C_PASTE, C_GOTO, C_FIND, C_FINDNEXT,
       C_REPLACE, C_HELP, C_ABOUT };

struct mitem {
    const char *label, *key;
    int cmd;
};
static const struct mitem m0[] = {{"New", "Ctrl+N", C_NEW}, {"Open...", "Ctrl+O", C_OPEN},
                                  {"Save", "Ctrl+S", C_SAVE}, {"Save As...", "", C_SAVEAS},
                                  {"", "", 0}, {"Exit", "Ctrl+Q", C_EXIT}, {NULL, NULL, 0}};
static const struct mitem m1[] = {{"Cut line", "Ctrl+K", C_CUT}, {"Paste line", "Ctrl+U", C_PASTE},
                                  {"Go to line...", "Ctrl+G", C_GOTO}, {NULL, NULL, 0}};
static const struct mitem m2[] = {{"Find...", "Ctrl+F", C_FIND}, {"Find next", "F3", C_FINDNEXT},
                                  {"Replace all...", "Ctrl+R", C_REPLACE}, {NULL, NULL, 0}};
static const struct mitem m3[] = {{"Keys", "F1", C_HELP}, {"About", "", C_ABOUT}, {NULL, NULL, 0}};
static const struct mitem *mitems[4] = {m0, m1, m2, m3};

static void draw_base(int hi)
{
    int text_rows = rows - 2, r, c;
    char shown[PATH_MAX + 16], buf[64];
    int vc = vcol_of(&L[cy], cx);

    /* keep the cursor on screen */
    if (cy < top)
        top = cy;
    if (cy >= top + text_rows)
        top = cy - text_rows + 1;
    if (vc < left)
        left = vc;
    if (vc >= left + cols)
        left = vc - cols + 1;

    /* menu bar */
    fill(0, 0, cols, A_BAR);
    for (int m = 0; m < 4; m++) {
        char t[16];
        snprintf(t, sizeof t, " %s ", mtitle[m]);
        puts_at(0, mx[m] - 1, t, m == hi ? A_BARSEL : A_BAR);
    }
    dos_display(have_name ? filename : "", shown, sizeof shown);
    if (modified)
        strcat(shown, " *");
    {
        int w = (int)strlen(shown);
        if (cols - w - 1 > 34)
            puts_at(0, cols - w - 1, shown, A_BAR);
    }

    /* text */
    for (r = 0; r < text_rows; r++) {
        int li = top + r, col = 0;
        fill(r + 1, 0, cols, A_EDIT);
        if (li >= nl)
            continue;
        for (int i = 0; i < L[li].len; i++) {
            unsigned char ch = (unsigned char)L[li].s[i];
            int w = (ch == '\t') ? TABW - (col % TABW) : 1;
            for (int k = 0; k < w; k++) {
                int sc = col + k - left;
                if (sc >= 0 && sc < cols)
                    put(r + 1, sc, ch == '\t' ? ' ' : ((ch >= 32 && ch < 127) ? ch : '?'), A_EDIT);
            }
            col += w;
            if (col - left >= cols)
                break;
        }
    }

    /* status line */
    fill(rows - 1, 0, cols, A_BAR);
    if (msg[0])
        puts_at(rows - 1, 1, msg, A_BAR);
    else
        puts_at(rows - 1, 1, "F1=Help  Ctrl+S=Save  Ctrl+Q=Quit  F10=Menu", A_BAR);
    snprintf(buf, sizeof buf, "Line %d/%d  Col %d", cy + 1, nl, vc + 1);
    c = cols - (int)strlen(buf) - 1;
    if (c > 46 || !msg[0])
        puts_at(rows - 1, c, buf, A_BAR);
    (void)r;
}

/* what is painted behind dialogs and menus, and their title (the DOS Shell swaps these) */
static void (*bg_paint)(int hi) = draw_base;
static const char *dlg_title = "J-DOS EDIT";

static void draw_box(int r0, int c0, int h, int w, const char *title)
{
    for (int r = 0; r < h; r++)
        for (int c = 0; c < w; c++) {
            int ch = ' ';
            if (r == 0 || r == h - 1)
                ch = (c == 0 || c == w - 1) ? '+' : '-';
            else if (c == 0 || c == w - 1)
                ch = '|';
            put(r0 + r, c0 + c, ch, A_DLG);
        }
    if (title && *title) {
        char t[80];
        snprintf(t, sizeof t, " %s ", title);
        puts_at(r0, c0 + 2, t, A_DLG);
    }
}

static void cursor_screen(int *r, int *c)
{
    *r = 1 + (cy - top);
    *c = vcol_of(&L[cy], cx) - left;
}

static void show_text(const char *title, const char *const *lines)
{
    int n = 0, w = (int)strlen(title) + 4, h, r0, c0;
    for (; lines[n]; n++)
        if ((int)strlen(lines[n]) + 4 > w)
            w = (int)strlen(lines[n]) + 4;
    if (w > cols - 2)
        w = cols - 2;
    h = n + 4;
    if (h > rows - 2)
        h = rows - 2;
    r0 = (rows - h) / 2;
    c0 = (cols - w) / 2;
    bg_paint(-1);
    draw_box(r0, c0, h, w, title);
    for (int i = 0; i < n && i < h - 4; i++)
        puts_at(r0 + 1 + i, c0 + 2, lines[i], A_DLG);
    puts_at(r0 + h - 2, c0 + 2, "Press any key", A_DLGSEL);
    flush_frame(0, 0, 0);
    (void)readkey();
}

/* a one-line question: returns 1 on Enter, 0 on Esc */
static int prompt_input(const char *title, const char *label, char *buf, int bufsz)
{
    int len = (int)strlen(buf), w = cols - 6 > 60 ? 60 : cols - 6, r0 = rows / 2 - 2, c0 = (cols - w) / 2;
    for (;;) {
        int fw = w - 4, start = len > fw - 1 ? len - (fw - 1) : 0;
        bg_paint(-1);
        draw_box(r0, c0, 5, w, title);
        puts_at(r0 + 1, c0 + 2, label, A_DLG);
        fill(r0 + 2, c0 + 2, c0 + 2 + fw, A_INPUT);
        puts_at(r0 + 2, c0 + 2, buf + start, A_INPUT);
        puts_at(r0 + 3, c0 + 2, "Enter=OK   Esc=Cancel", A_DLG);
        flush_frame(r0 + 2, c0 + 2 + (len - start), 1);
        int k = readkey();
        if (k == K_ENTER)
            return 1;
        if (k == K_ESC)
            return 0;
        if (k == K_BS && len > 0)
            buf[--len] = 0;
        else if (k == 21) {
            len = 0;
            buf[0] = 0;
        } else if (k >= 32 && k < 127 && len < bufsz - 1) {
            buf[len++] = (char)k;
            buf[len] = 0;
        }
    }
}

/* Yes / No / Cancel: returns 'y', 'n' or 'c' */
static int ask_ync(const char *text)
{
    int w = (int)strlen(text) + 6, r0 = rows / 2 - 2, c0;
    if (w < 40)
        w = 40;
    if (w > cols - 2)
        w = cols - 2;
    c0 = (cols - w) / 2;
    for (;;) {
        bg_paint(-1);
        draw_box(r0, c0, 5, w, dlg_title);
        puts_at(r0 + 1, c0 + 2, text, A_DLG);
        puts_at(r0 + 3, c0 + 2, "[Y]es    [N]o    [C]ancel", A_DLGSEL);
        flush_frame(0, 0, 0);
        int k = readkey();
        if (k == 'y' || k == 'Y')
            return 'y';
        if (k == 'n' || k == 'N')
            return 'n';
        if (k == 'c' || k == 'C' || k == K_ESC)
            return 'c';
    }
}

static int run_menu(int m)
{
    int sel = 0;
    for (;;) {
        const struct mitem *it = mitems[m];
        int n = 0, wl = 0, wk = 0, w, r;
        for (; it[n].label; n++) {
            if ((int)strlen(it[n].label) > wl)
                wl = (int)strlen(it[n].label);
            if ((int)strlen(it[n].key) > wk)
                wk = (int)strlen(it[n].key);
        }
        w = wl + wk + 7;
        bg_paint(m);
        draw_box(1, mx[m] - 1, n + 2, w, NULL);
        for (r = 0; r < n; r++) {
            char line[80];
            int attr = (r == sel) ? A_DLGSEL : A_DLG;
            if (it[r].label[0] == 0) {
                for (int c = 1; c < w - 1; c++)
                    put(2 + r, mx[m] - 1 + c, '-', A_DLG);
                continue;
            }
            fill(2 + r, mx[m], mx[m] - 1 + w - 1, attr);
            snprintf(line, sizeof line, "%-*s  %*s", wl, it[r].label, wk, it[r].key);
            puts_at(2 + r, mx[m] + 1, line, attr);
        }
        flush_frame(0, 0, 0);
        int k = readkey();
        if (k == K_ESC || k == K_F10)
            return 0;
        if (k == K_LEFT) {
            m = (m + 3) % 4;
            sel = 0;
        } else if (k == K_RIGHT) {
            m = (m + 1) % 4;
            sel = 0;
        } else if (k == K_DOWN || k == K_UP) {
            int d = (k == K_DOWN) ? 1 : -1, tries = 0;
            do {
                sel = (sel + d + n) % n;
                tries++;
            } while (it[sel].label[0] == 0 && tries <= n);
        } else if (k == K_ENTER) {
            return it[sel].cmd;
        }
    }
}

/* ------------------------------------------------------------ commands */

static int do_save(void)
{
    char shown[PATH_MAX + 16];
    if (save_file(filename) == 0) {
        modified = 0;
        dos_display(filename, shown, sizeof shown);
        snprintf(msg, sizeof msg, "Saved %d line(s) to %.200s", nl, shown);
        return 1;
    }
    {
        int e = errno;
        snprintf(msg, sizeof msg, "Cannot save: %s%s", strerror(e),
                 e == EROFS ? " (locked - see HELP UNLOCK)" : "");
    }
    return 0;
}

static int save_as(void)
{
    char in[1024], mapped[1024];
    if (have_name)
        dos_display(filename, in, sizeof in);
    else
        in[0] = 0;
    if (!prompt_input("Save As", "File name:", in, sizeof in) || !in[0]) {
        msg[0] = 0;
        return 0;
    }
    map_path(in, mapped, sizeof mapped);
    snprintf(filename, sizeof filename, "%s", mapped);
    have_name = 1;
    return do_save();
}

static int cmd_save(void)
{
    if (!have_name)
        return save_as();
    return do_save();
}

/* returns 1 if it is fine to throw the buffer away */
static int confirm_discard(void)
{
    int a;
    if (!modified)
        return 1;
    a = ask_ync("Save changes before continuing?");
    if (a == 'c')
        return 0;
    if (a == 'y')
        return cmd_save();
    return 1;
}

static void new_buffer(void)
{
    free_all();
    insert_line_at(0, "", 0);
    cy = cx = top = left = goal = 0;
    modified = 0;
    crlf = 0;
    eof_nl = 1;
    have_name = 0;
    filename[0] = 0;
}

static void open_named(const char *mapped)
{
    int r = load_file(mapped);
    if (r == -1) {
        snprintf(msg, sizeof msg, "Cannot open file: %s", strerror(errno));
        return;
    }
    if (r == -2) {
        snprintf(msg, sizeof msg, "That looks like a binary file - not opened");
        return;
    }
    if (r == -3) {
        snprintf(msg, sizeof msg, "That file is too big to edit here");
        return;
    }
    snprintf(filename, sizeof filename, "%s", mapped);
    have_name = 1;
    cy = cx = top = left = goal = 0;
    modified = 0;
    if (r == 1)
        snprintf(msg, sizeof msg, "New file");
}

static int do_find(int from_next)
{
    int m = (int)strlen(lastfind);
    if (!m)
        return 0;
    for (int i = 0; i <= nl; i++) {
        int li = (cy + i) % nl, start = (i == 0) ? cx + (from_next ? 1 : 0) : 0;
        char *p;
        if (start > L[li].len)
            continue;
        p = ci_find(L[li].s + start, lastfind);
        if (p) {
            cy = li;
            cx = (int)(p - L[li].s);
            set_goal();
            return 1;
        }
    }
    return 0;
}

static int replace_all(const char *pat, const char *rep)
{
    int count = 0, plen = (int)strlen(pat), rlen = (int)strlen(rep);
    if (!plen)
        return 0;
    for (int i = 0; i < nl; i++) {
        Line *l = &L[i];
        int m = 0, newlen;
        char *p, *nb, *q, *src;
        for (p = ci_find(l->s, pat); p; p = ci_find(p + plen, pat))
            m++;
        if (!m)
            continue;
        newlen = l->len + m * (rlen - plen);
        nb = xrealloc(NULL, (size_t)newlen + 1);
        q = nb;
        src = l->s;
        while ((p = ci_find(src, pat)) != NULL) {
            memcpy(q, src, (size_t)(p - src));
            q += p - src;
            memcpy(q, rep, (size_t)rlen);
            q += rlen;
            src = p + plen;
        }
        strcpy(q, src);
        free(l->s);
        l->s = nb;
        l->len = newlen;
        l->cap = newlen + 1;
        count += m;
    }
    if (count) {
        modified = 1;
        if (cx > L[cy].len)
            cx = L[cy].len;
    }
    return count;
}

static const char *const help_lines[] = {
    "Moving:    arrows, Home, End, PgUp, PgDn, Ctrl+Home, Ctrl+End",
    "Editing:   Backspace, Delete, Enter, Tab",
    "Ctrl+K     cut the current line        Ctrl+U   paste it back",
    "Ctrl+F     find     F3 find next       Ctrl+R   replace all",
    "Ctrl+G     go to a line number",
    "Ctrl+N new   Ctrl+O open   Ctrl+S or F2 save   Ctrl+Q quit",
    "F10 or Alt+F / Alt+E / Alt+S / Alt+H open the menus",
    NULL};
static const char *const about_lines[] = {
    "J-DOS EDIT", "", "A small text editor for J-DOS.",
    "Keeps Windows (CRLF) line endings as they are.", NULL};

/* returns 1 when the editor should quit */
static int exec_cmd(int cmd)
{
    char in[300], in2[300];
    switch (cmd) {
    case C_NEW:
        if (confirm_discard())
            new_buffer();
        break;
    case C_OPEN: {
        in[0] = 0;
        if (!confirm_discard())
            break;
        if (prompt_input("Open", "File name:", in, sizeof in) && in[0]) {
            char mapped[1024];
            map_path(in, mapped, sizeof mapped);
            open_named(mapped);
        }
        break;
    }
    case C_SAVE:
        cmd_save();
        break;
    case C_SAVEAS:
        save_as();
        break;
    case C_EXIT:
        if (confirm_discard())
            return 1;
        break;
    case C_CUT:
        free(clip);
        clip = xrealloc(NULL, (size_t)L[cy].len + 1);
        memcpy(clip, L[cy].s, (size_t)L[cy].len + 1);
        delete_line_at(cy);
        if (cy >= nl)
            cy = nl - 1;
        cx = 0;
        set_goal();
        modified = 1;
        break;
    case C_PASTE:
        if (!clip) {
            snprintf(msg, sizeof msg, "Nothing to paste - cut a line first with Ctrl+K");
        } else {
            insert_line_at(cy, clip, (int)strlen(clip));
            cy++;
            modified = 1;
        }
        break;
    case C_GOTO:
        in[0] = 0;
        if (prompt_input("Go to line", "Line number:", in, sizeof in) && in[0]) {
            int n = atoi(in);
            if (n < 1)
                n = 1;
            if (n > nl)
                n = nl;
            cy = n - 1;
            cx = 0;
            set_goal();
        }
        break;
    case C_FIND:
        snprintf(in, sizeof in, "%s", lastfind);
        if (prompt_input("Find", "Find what:", in, sizeof in) && in[0]) {
            snprintf(lastfind, sizeof lastfind, "%s", in);
            if (!do_find(0))
                snprintf(msg, sizeof msg, "Not found: %s", lastfind);
        }
        break;
    case C_FINDNEXT:
        if (!lastfind[0])
            exec_cmd(C_FIND);
        else if (!do_find(1))
            snprintf(msg, sizeof msg, "Not found: %s", lastfind);
        break;
    case C_REPLACE:
        snprintf(in, sizeof in, "%s", lastfind);
        in2[0] = 0;
        if (prompt_input("Replace all", "Find what:", in, sizeof in) && in[0] &&
            prompt_input("Replace all", "Replace with:", in2, sizeof in2)) {
            int n = replace_all(in, in2);
            snprintf(lastfind, sizeof lastfind, "%s", in);
            snprintf(msg, sizeof msg, "Replaced %d time(s)", n);
        }
        break;
    case C_HELP:
        show_text("Keys", help_lines);
        break;
    case C_ABOUT:
        show_text("About", about_lines);
        break;
    }
    set_goal();
    return 0;
}

/* ------------------------------------------------------------ main */

static int is_word(int c) { return isalnum(c) || c == '_'; }

int main(int argc, char **argv)
{
    struct termios raw;
    int quit = 0;

    if (!isatty(0) || !isatty(1)) {
        fputs("EDIT needs a terminal.\n", stderr);
        return 1;
    }
    insert_line_at(0, "", 0);
    if (argc > 1 && argv[1][0]) {
        int r;
        snprintf(filename, sizeof filename, "%s", argv[1]);
        have_name = 1;
        r = load_file(filename);
        if (r == -1) {
            fprintf(stderr, "Cannot open %s: %s\n", argv[1], strerror(errno));
            return 1;
        }
        if (r == -2) {
            fprintf(stderr, "%s looks like a binary file - not opened.\n", argv[1]);
            return 1;
        }
        if (r == -3) {
            fprintf(stderr, "%s is too big to edit here.\n", argv[1]);
            return 1;
        }
        if (r == 1)
            snprintf(msg, sizeof msg, "New file");
    }

    if (tcgetattr(0, &orig_tio) != 0) {
        fputs("EDIT needs a terminal.\n", stderr);
        return 1;
    }
    raw = orig_tio;
    raw.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ISIG | IEXTEN);
    raw.c_iflag &= ~(tcflag_t)(IXON | ICRNL | INLCR);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    tcsetattr(0, TCSANOW, &raw);
    raw_on = 1;
    atexit(restore_term);

    get_size();
    alloc_frame();

    while (!quit) {
        int r, c, k;

        get_size();
        if (rows != frows || cols != fcols)
            alloc_frame();
        draw_base(-1);
        cursor_screen(&r, &c);
        flush_frame(r, c, 1);

        k = readkey();
        if (k < 0)
            break;
        msg[0] = 0;
        switch (k) {
        case K_UP:
            if (cy > 0) {
                cy--;
                cx = idx_of_vcol(&L[cy], goal);
            }
            break;
        case K_DOWN:
            if (cy < nl - 1) {
                cy++;
                cx = idx_of_vcol(&L[cy], goal);
            }
            break;
        case K_LEFT:
            if (cx > 0)
                cx--;
            else if (cy > 0) {
                cy--;
                cx = L[cy].len;
            }
            set_goal();
            break;
        case K_RIGHT:
            if (cx < L[cy].len)
                cx++;
            else if (cy < nl - 1) {
                cy++;
                cx = 0;
            }
            set_goal();
            break;
        case K_HOME:
            cx = 0;
            set_goal();
            break;
        case K_END:
            cx = L[cy].len;
            set_goal();
            break;
        case K_PGUP:
            cy -= rows - 2;
            if (cy < 0)
                cy = 0;
            cx = idx_of_vcol(&L[cy], goal);
            break;
        case K_PGDN:
            cy += rows - 2;
            if (cy > nl - 1)
                cy = nl - 1;
            cx = idx_of_vcol(&L[cy], goal);
            break;
        case K_CHOME:
            cy = cx = 0;
            set_goal();
            break;
        case K_CEND:
            cy = nl - 1;
            cx = L[cy].len;
            set_goal();
            break;
        case K_CLEFT:
            while (cx > 0 && !is_word((unsigned char)L[cy].s[cx - 1]))
                cx--;
            while (cx > 0 && is_word((unsigned char)L[cy].s[cx - 1]))
                cx--;
            set_goal();
            break;
        case K_CRIGHT:
            while (cx < L[cy].len && is_word((unsigned char)L[cy].s[cx]))
                cx++;
            while (cx < L[cy].len && !is_word((unsigned char)L[cy].s[cx]))
                cx++;
            set_goal();
            break;
        case K_ENTER:
            split_line();
            set_goal();
            break;
        case K_BS:
            backspace();
            set_goal();
            break;
        case K_DEL:
            del_fwd();
            set_goal();
            break;
        case K_TAB:
            ins_char('\t');
            set_goal();
            break;
        case 14: quit = exec_cmd(C_NEW); break;      /* Ctrl+N */
        case 15: quit = exec_cmd(C_OPEN); break;     /* Ctrl+O */
        case 19: quit = exec_cmd(C_SAVE); break;     /* Ctrl+S */
        case K_F2: quit = exec_cmd(C_SAVE); break;
        case 17: quit = exec_cmd(C_EXIT); break;     /* Ctrl+Q */
        case 6: quit = exec_cmd(C_FIND); break;      /* Ctrl+F */
        case K_F3: quit = exec_cmd(C_FINDNEXT); break;
        case 18: quit = exec_cmd(C_REPLACE); break;  /* Ctrl+R */
        case 7: quit = exec_cmd(C_GOTO); break;      /* Ctrl+G */
        case 11: quit = exec_cmd(C_CUT); break;      /* Ctrl+K */
        case 21: quit = exec_cmd(C_PASTE); break;    /* Ctrl+U */
        case K_F1: quit = exec_cmd(C_HELP); break;
        case 12:                                     /* Ctrl+L repaint */
            alloc_frame();
            break;
        case K_F10: {
            int cmd = run_menu(0);
            if (cmd)
                quit = exec_cmd(cmd);
            break;
        }
        default:
            if (k >= K_ALT + 'a' && k <= K_ALT + 'z')
                k -= 32;
            if (k == K_ALT + 'F' || k == K_ALT + 'E' || k == K_ALT + 'S' || k == K_ALT + 'H') {
                int m = (k == K_ALT + 'F') ? 0 : (k == K_ALT + 'E') ? 1 : (k == K_ALT + 'S') ? 2 : 3;
                int cmd = run_menu(m);
                if (cmd)
                    quit = exec_cmd(cmd);
            } else if (k == K_ALT + 'X') {
                quit = exec_cmd(C_EXIT);
            } else if (k >= 32 && k < 127) {
                ins_char(k);
                set_goal();
            }
            break;
        }
    }
    restore_term();
    return 0;
}
