/* jdosread - a tiny line editor for the JDOS command interpreter
 *
 *   JDOS_PROMPT='C:\>' JDOS_HISTFILE=/c/jdos.his JDOS_COMMANDS='dir cd type' jdosread
 *
 * The screen (prompt, editing, completion list) is drawn on stderr.
 * The finished line is written to stdout.
 * Exit status: 0 = line entered, 1 = end of input (Ctrl+D on an empty line), 130 = Ctrl+C.
 *
 * Keys: Left/Right/Home/End/Delete/Backspace, Up/Down = history,
 *       F3 = repeat the last command, Esc = clear the line,
 *       Tab = complete (press twice to list), Ctrl+A/E/K/U/L.
 *
 * Build:  gcc -O2 -Wall -static -o jdosread jdosread.c
 */
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

#define MAXLINE 255
#define MAXHIST 500
#define MAXCAND 1024

static struct termios orig_tio;
static int raw_on = 0;
static const char *prompt = "C:\\>";
static int plen = 4;
static char buf[MAXLINE + 1];
static int len = 0, pos = 0;
static int cur_row = 0;
static int cols = 80;
static char *hist[MAXHIST];
static int nhist = 0;
static const char *histfile = NULL;

static const char *builtin_default =
    "cls dir cd chdir type copy del erase ren rename md mkdir rd rmdir ver date time mem "
    "drives vol echo set rem call goto if for shift pause help exit shutdown poweroff reboot";

/* ------------------------------------------------------------ terminal */

static void out(const char *s, size_t n)
{
    while (n > 0) {
        ssize_t w = write(2, s, n);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            return;
        }
        s += w;
        n -= (size_t)w;
    }
}

static void outs(const char *s) { out(s, strlen(s)); }

static void restore(void)
{
    if (raw_on) {
        tcsetattr(0, TCSANOW, &orig_tio);
        raw_on = 0;
    }
}

/* returns a byte, -1 at end of input, -2 on timeout (timeout_ms < 0 waits forever) */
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

/* Redraw prompt + line. fresh = 1 means "we are at the start of a new, empty row". */
static void draw(int fresh)
{
    char tmp[32];
    int total, endrow, trow, tcol;

    if (!fresh && cur_row > 0) {
        snprintf(tmp, sizeof tmp, "\033[%dA", cur_row);
        outs(tmp);
    }
    outs("\r\033[J");
    outs(prompt);
    out(buf, (size_t)len);
    total = plen + len;
    if (len > 0 && total % cols == 0)
        outs(" \r"); /* force the pending wrap so row maths stay right */
    endrow = total / cols;
    trow = (plen + pos) / cols;
    tcol = (plen + pos) % cols;
    if (endrow > trow) {
        snprintf(tmp, sizeof tmp, "\033[%dA", endrow - trow);
        outs(tmp);
    }
    outs("\r");
    if (tcol > 0) {
        snprintf(tmp, sizeof tmp, "\033[%dC", tcol);
        outs(tmp);
    }
    cur_row = trow;
}

static void set_line(const char *s)
{
    snprintf(buf, sizeof buf, "%s", s);
    len = (int)strlen(buf);
    pos = len;
    draw(0);
}

/* ------------------------------------------------------------ history */

/* returns 1 if the line was added */
static int hist_add(const char *line)
{
    if (!*line)
        return 0;
    if (nhist > 0 && strcmp(hist[nhist - 1], line) == 0)
        return 0;
    if (nhist == MAXHIST) {
        free(hist[0]);
        memmove(hist, hist + 1, sizeof(char *) * (MAXHIST - 1));
        nhist--;
    }
    hist[nhist++] = strdup(line);
    return 1;
}

static void hist_load(void)
{
    FILE *f;
    char line[MAXLINE + 2];
    int count = 0;

    if (!histfile)
        return;
    f = fopen(histfile, "r");
    if (!f)
        return;
    while (fgets(line, sizeof line, f)) {
        size_t n = strlen(line);
        while (n && (line[n - 1] == '\n' || line[n - 1] == '\r'))
            line[--n] = 0;
        count++;
        hist_add(line);
    }
    fclose(f);
    if (count > MAXHIST * 2) { /* keep the file from growing forever */
        f = fopen(histfile, "w");
        if (f) {
            for (int i = 0; i < nhist; i++)
                fprintf(f, "%s\n", hist[i]);
            fclose(f);
        }
    }
}

static void hist_save(const char *line)
{
    if (hist_add(line) && histfile) {
        FILE *f = fopen(histfile, "a");
        if (f) {
            fprintf(f, "%s\n", line);
            fclose(f);
        }
    }
}

/* ------------------------------------------------------------ completion */

struct cand {
    char name[256];
    int isdir;
};
static struct cand cands[MAXCAND];
static int ncand;

static void add_cand(const char *name, int isdir)
{
    char up[256];
    int i;
    for (i = 0; name[i] && i < 255; i++)
        up[i] = (char)toupper((unsigned char)name[i]);
    up[i] = 0;
    if (ncand >= MAXCAND)
        return;
    for (i = 0; i < ncand; i++)
        if (strcmp(cands[i].name, up) == 0)
            return;
    strcpy(cands[ncand].name, up);
    cands[ncand].isdir = isdir;
    ncand++;
}

static int cmp_cand(const void *a, const void *b)
{
    return strcmp(((const struct cand *)a)->name, ((const struct cand *)b)->name);
}

/* DOS path -> Linux path (the same rules as the interpreter's unixpath) */
static void map_path(const char *in, char *out_path, size_t outsz)
{
    char p[512] = {0};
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
    if (p[0] == '/') { /* \dir = root of the current drive */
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

static int is_sep(char c) { return c == '\\' || c == '/'; }

static void list_cands(void)
{
    int maxw = 0, perrow, i;
    char cell[320], item[300];

    outs("\r\n");
    for (i = 0; i < ncand; i++) {
        int w = (int)strlen(cands[i].name) + (cands[i].isdir ? 1 : 0);
        if (w > maxw)
            maxw = w;
    }
    maxw += 2;
    perrow = cols / maxw;
    if (perrow < 1)
        perrow = 1;
    for (i = 0; i < ncand; i++) {
        snprintf(item, sizeof item, "%.255s%s", cands[i].name, cands[i].isdir ? "\\" : "");
        snprintf(cell, sizeof cell, "%-*s", maxw, item);
        outs(cell);
        if ((i + 1) % perrow == 0 || i == ncand - 1)
            outs("\r\n");
    }
    cur_row = 0;
    draw(1);
}

static void complete(int second_tab)
{
    int start = pos, first_word = 1, sp = -1, i;
    char word[MAXLINE + 1], dirpart[MAXLINE + 1], namepart[MAXLINE + 1];
    char common[256], repl[2 * MAXLINE + 2];
    size_t wl, nl, rl;

    while (start > 0 && buf[start - 1] != ' ')
        start--;
    wl = (size_t)(pos - start);
    memcpy(word, buf + start, wl);
    word[wl] = 0;
    for (i = 0; i < start; i++)
        if (buf[i] != ' ') {
            first_word = 0;
            break;
        }

    for (i = 0; i < (int)wl; i++)
        if (is_sep(word[i]) || (word[i] == ':' && i == 1))
            sp = i;
    if (sp >= 0) {
        memcpy(dirpart, word, (size_t)sp + 1);
        dirpart[sp + 1] = 0;
        strcpy(namepart, word + sp + 1);
    } else {
        dirpart[0] = 0;
        strcpy(namepart, word);
    }
    nl = strlen(namepart);

    ncand = 0;
    if (first_word && sp < 0) {
        /* commands: built-ins first, then batch files here, then programs on the PATH */
        const char *list = getenv("JDOS_COMMANDS");
        char tmp[2048];
        DIR *d;
        if (!list || !*list)
            list = builtin_default;
        snprintf(tmp, sizeof tmp, "%s", list);
        for (char *t = strtok(tmp, " "); t; t = strtok(NULL, " "))
            if (strncasecmp(t, namepart, nl) == 0)
                add_cand(t, 0);
        d = opendir(".");
        if (d) {
            struct dirent *e;
            while ((e = readdir(d))) {
                size_t n = strlen(e->d_name);
                if (n > 4 && strcasecmp(e->d_name + n - 4, ".bat") == 0) {
                    char base[256];
                    memcpy(base, e->d_name, n - 4);
                    base[n - 4] = 0;
                    if (strncasecmp(base, namepart, nl) == 0)
                        add_cand(base, 0);
                }
            }
            closedir(d);
        }
        if (ncand == 0 && nl > 0) {
            const char *path = getenv("PATH");
            char pcopy[1024];
            snprintf(pcopy, sizeof pcopy, "%s", path ? path : "/bin");
            for (char *dir = strtok(pcopy, ":"); dir; dir = strtok(NULL, ":")) {
                d = opendir(dir);
                if (!d)
                    continue;
                struct dirent *e;
                while ((e = readdir(d)))
                    if (strncasecmp(e->d_name, namepart, nl) == 0)
                        add_cand(e->d_name, 0);
                closedir(d);
            }
        }
    } else {
        char mapped[1024], full[2048];
        DIR *d;
        if (dirpart[0])
            map_path(dirpart, mapped, sizeof mapped);
        else
            strcpy(mapped, ".");
        if (mapped[0] == 0)
            strcpy(mapped, "/");
        d = opendir(mapped);
        if (d) {
            struct dirent *e;
            struct stat st;
            while ((e = readdir(d))) {
                const char *nm = e->d_name;
                if (strcmp(nm, ".") == 0 || strcmp(nm, "..") == 0)
                    continue;
                if (nm[0] == '.' && namepart[0] != '.')
                    continue;
                if (strncasecmp(nm, namepart, nl) != 0)
                    continue;
                snprintf(full, sizeof full, "%s/%s", mapped, nm);
                add_cand(nm, (stat(full, &st) == 0 && S_ISDIR(st.st_mode)) ? 1 : 0);
            }
            closedir(d);
        }
    }

    if (ncand == 0) {
        outs("\a");
        return;
    }
    qsort(cands, (size_t)ncand, sizeof cands[0], cmp_cand);

    strcpy(common, cands[0].name);
    for (i = 1; i < ncand; i++) {
        size_t k = 0;
        while (common[k] && toupper((unsigned char)common[k]) == toupper((unsigned char)cands[i].name[k]))
            k++;
        common[k] = 0;
    }

    if (ncand == 1) {
        snprintf(repl, sizeof repl, "%s%s%s", dirpart, cands[0].name, cands[0].isdir ? "\\" : " ");
    } else if (strlen(common) > nl) {
        snprintf(repl, sizeof repl, "%s%s", dirpart, common);
    } else {
        if (second_tab)
            list_cands();
        else
            outs("\a");
        return;
    }

    rl = strlen(repl);
    if ((size_t)len - wl + rl > MAXLINE) {
        outs("\a");
        return;
    }
    memmove(buf + start + rl, buf + pos, (size_t)(len - pos) + 1);
    memcpy(buf + start, repl, rl);
    len = (int)((size_t)len - wl + rl);
    pos = start + (int)rl;
    draw(0);
}

/* ------------------------------------------------------------ main */

static void finish_line(void)
{
    outs("\r\n");
    while (len > 0 && buf[len - 1] == ' ') /* Tab leaves a trailing space */
        len--;
    buf[len] = 0;
    hist_save(buf);
    if (write(1, buf, (size_t)len) < 0 || write(1, "\n", 1) < 0) {
        /* nothing sensible to do */
    }
}

int main(void)
{
    const char *p = getenv("JDOS_PROMPT");
    struct termios raw;
    struct winsize ws;
    char saved[MAXLINE + 1] = "";
    int hidx, last_tab = 0;

    if (p && *p)
        prompt = p;
    plen = (int)strlen(prompt);
    if (getenv("JDOS_PROMPT_WIDTH") && atoi(getenv("JDOS_PROMPT_WIDTH")) > 0)
        plen = atoi(getenv("JDOS_PROMPT_WIDTH"));
    histfile = getenv("JDOS_HISTFILE");
    if (histfile && !*histfile)
        histfile = NULL;
    hist_load();

    /* not a terminal (a pipe, a test): plain line input */
    if (!isatty(0) || tcgetattr(0, &orig_tio) != 0) {
        char line[MAXLINE + 2];
        size_t n;
        outs(prompt);
        if (!fgets(line, sizeof line, stdin))
            return 1;
        n = strlen(line);
        while (n && (line[n - 1] == '\n' || line[n - 1] == '\r'))
            line[--n] = 0;
        hist_save(line);
        puts(line);
        return 0;
    }

    if (ioctl(2, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 20)
        cols = ws.ws_col;
    else if (ioctl(0, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 20)
        cols = ws.ws_col;

    raw = orig_tio;
    raw.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ISIG | IEXTEN);
    raw.c_iflag &= ~(tcflag_t)(IXON | ICRNL | INLCR);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    tcsetattr(0, TCSANOW, &raw);
    raw_on = 1;
    atexit(restore);

    hidx = nhist;
    draw(1);

    for (;;) {
        int c = getbyte(-1);
        int was_tab = last_tab;
        last_tab = 0;

        if (c < 0) {
            restore();
            return 1;
        }

        if (c == 3) { /* Ctrl+C */
            outs("^C\r\n");
            restore();
            return 130;
        } else if (c == 4) { /* Ctrl+D */
            if (len == 0) {
                restore();
                return 1;
            }
            if (pos < len) {
                memmove(buf + pos, buf + pos + 1, (size_t)(len - pos));
                len--;
                draw(0);
            }
        } else if (c == '\r' || c == '\n') {
            finish_line();
            restore();
            return 0;
        } else if (c == 127 || c == 8) { /* Backspace */
            if (pos > 0) {
                memmove(buf + pos - 1, buf + pos, (size_t)(len - pos) + 1);
                pos--;
                len--;
                draw(0);
            }
        } else if (c == 1) { /* Ctrl+A */
            pos = 0;
            draw(0);
        } else if (c == 5) { /* Ctrl+E */
            pos = len;
            draw(0);
        } else if (c == 11) { /* Ctrl+K */
            len = pos;
            buf[len] = 0;
            draw(0);
        } else if (c == 21) { /* Ctrl+U */
            len = pos = 0;
            buf[0] = 0;
            draw(0);
        } else if (c == 12) { /* Ctrl+L */
            outs("\033[2J\033[H");
            cur_row = 0;
            draw(1);
        } else if (c == 9) { /* Tab */
            complete(was_tab);
            last_tab = 1;
        } else if (c == 27) { /* Escape or an escape sequence */
            int c2 = getbyte(60);
            if (c2 < 0) { /* a lone Esc clears the line, like DOS */
                len = pos = 0;
                buf[0] = 0;
                draw(0);
            } else if (c2 == '[' || c2 == 'O') {
                int c3 = getbyte(60);
                char params[16];
                int np = 0, key = 0;

                if (c2 == '[' && c3 == '[') { /* F1..F5 on the Linux console: ESC [ [ A..E */
                    int c4 = getbyte(60);
                    if (c4 == 'C')
                        key = 'R'; /* F3 */
                } else {
                    while (c3 >= 0 && !(c3 >= 0x40 && c3 <= 0x7e)) {
                        if (np < 15)
                            params[np++] = (char)c3;
                        c3 = getbyte(60);
                    }
                    params[np] = 0;
                    if (c3 == '~') {
                        switch (atoi(params)) {
                        case 1:
                        case 7:
                            key = 'H';
                            break;
                        case 4:
                        case 8:
                            key = 'F';
                            break;
                        case 3:
                            key = 'X'; /* Delete */
                            break;
                        }
                    } else if (c3 >= 0) {
                        key = c3;
                    }
                }

                switch (key) {
                case 'A': /* Up */
                    if (hidx > 0) {
                        if (hidx == nhist)
                            snprintf(saved, sizeof saved, "%s", buf);
                        hidx--;
                        set_line(hist[hidx]);
                    }
                    break;
                case 'B': /* Down */
                    if (hidx < nhist) {
                        hidx++;
                        set_line(hidx == nhist ? saved : hist[hidx]);
                    }
                    break;
                case 'C': /* Right */
                    if (pos < len) {
                        pos++;
                        draw(0);
                    }
                    break;
                case 'D': /* Left */
                    if (pos > 0) {
                        pos--;
                        draw(0);
                    }
                    break;
                case 'H': /* Home */
                    pos = 0;
                    draw(0);
                    break;
                case 'F': /* End */
                    pos = len;
                    draw(0);
                    break;
                case 'X': /* Delete */
                    if (pos < len) {
                        memmove(buf + pos, buf + pos + 1, (size_t)(len - pos));
                        len--;
                        draw(0);
                    }
                    break;
                case 'R': /* F3: repeat the last command */
                    if (nhist > 0)
                        set_line(hist[nhist - 1]);
                    break;
                }
            }
        } else if (c >= 32 && c < 127) { /* a normal character */
            if (len < MAXLINE) {
                memmove(buf + pos + 1, buf + pos, (size_t)(len - pos) + 1);
                buf[pos] = (char)c;
                len++;
                pos++;
                if (pos == len && (plen + len) % cols != 0) {
                    char ch = (char)c;
                    out(&ch, 1);
                } else {
                    draw(0);
                }
            } else {
                outs("\a");
            }
        }
    }
}
