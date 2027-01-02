/* jdossol - Klondike solitaire for J-DOS (installed as C:\APPS\SOL)
 *
 *   sol            a random deal
 *   sol 1234       deal number 1234 (the same number is always the same deal)
 *
 * Needs jdosedit.c in the same folder (it shares the screen, menu and dialog code).
 * Build:  gcc -O2 -Wall -static -o sol jdossol.c
 */
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#define main edit_main
#include "jdosedit.c"
#undef main

#include <fcntl.h>
#include <time.h>

/* ------------------------------------------------------------ the cards */

enum { STOCK = 0, WASTE = 1, FOUND = 2, TAB = 6, NPILES = 13 };
#define RANK(c) ((c) % 13)
#define SUIT(c) ((c) / 13)
#define ISRED(c) (SUIT(c) < 2) /* hearts, diamonds, clubs, spades */

typedef struct {
    unsigned char n[NPILES];     /* cards in each pile */
    unsigned char c[NPILES][52]; /* the cards, bottom first */
    unsigned char down[7];       /* how many of a column are face down */
    int moves;
} State;

static State G;
static State *undo_buf = NULL;
static int nundo = 0, capundo = 0;

static int draw3 = 0;             /* deal one (0) or three (1) */
static unsigned gameno = 0;
static int started = 0;
static time_t t0 = 0;

static int cur_top = 0, cur_x = 0, cur_i = 0; /* the cursor: top row or a column, and the card in it */
static int pick = -1, pick_i = 0;             /* the pile and card picked up, or -1 */
static int cheer = 0;                         /* the winning animation is running */

static struct { int played, won, best; } st[2];

static const char *const rname[13] = {" A", " 2", " 3", " 4", " 5", " 6", " 7", " 8", " 9", "10", " J", " Q", " K"};

static time_t now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec;
}

/* ------------------------------------------------------------ the score file on C: */

static const char *stats_path(void)
{
    const char *p = getenv("SOL_STATS");
    return p && *p ? p : "/c/sol.dat";
}

static void load_stats(void)
{
    FILE *f = fopen(stats_path(), "r");
    char line[100];
    int a, b, c;
    if (!f)
        return;
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "deal1 %d %d %d", &a, &b, &c) == 3 && a >= 0 && b >= 0 && c >= 0) {
            st[0].played = a; st[0].won = b; st[0].best = c;
        } else if (sscanf(line, "deal3 %d %d %d", &a, &b, &c) == 3 && a >= 0 && b >= 0 && c >= 0) {
            st[1].played = a; st[1].won = b; st[1].best = c;
        } else if (sscanf(line, "mode %d", &a) == 1) {
            draw3 = a == 3;
        }
    }
    fclose(f);
}

static void save_stats(void)
{
    char tmp[300];
    FILE *f;
    int ok;
    snprintf(tmp, sizeof tmp, "%s.new", stats_path());
    f = fopen(tmp, "w");
    if (!f)
        return;
    fprintf(f, "J-DOS Solitaire: games played, won, best time in seconds\n");
    fprintf(f, "deal1 %d %d %d\ndeal3 %d %d %d\nmode %d\n", st[0].played, st[0].won, st[0].best,
            st[1].played, st[1].won, st[1].best, draw3 ? 3 : 1);
    ok = fflush(f) == 0 && fsync(fileno(f)) == 0;
    if (fclose(f) != 0)
        ok = 0;
    if (!ok || rename(tmp, stats_path()) != 0)
        unlink(tmp);
}

/* ------------------------------------------------------------ the rules */

static void push_undo(void)
{
    if (nundo == capundo) {
        capundo = capundo ? capundo * 2 : 64;
        undo_buf = xrealloc(undo_buf, (size_t)capundo * sizeof(State));
    }
    undo_buf[nundo++] = G;
    if (!started) {
        started = 1;
        t0 = now();
        st[draw3].played++;
        save_stats();
    }
}

static unsigned rng;
static unsigned rnd(unsigned n)
{
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return rng % n;
}

static void new_game(unsigned number)
{
    unsigned char d[52];
    int k = 0;
    if (number == 0) {
        unsigned r = 0;
        int fd = open("/dev/urandom", O_RDONLY);
        if (fd < 0 || read(fd, &r, sizeof r) != (ssize_t)sizeof r)
            r = (unsigned)time(NULL) * 2654435761u ^ (unsigned)getpid();
        if (fd >= 0)
            close(fd);
        number = r % 999999 + 1;
    }
    gameno = number;
    rng = number * 2654435761u ^ 0x4A444F53u;
    if (!rng)
        rng = 1;
    for (int i = 0; i < 20; i++)
        rnd(2);
    for (int i = 0; i < 52; i++)
        d[i] = (unsigned char)i;
    for (int i = 51; i > 0; i--) {
        int j = (int)rnd((unsigned)i + 1);
        unsigned char t = d[i];
        d[i] = d[j];
        d[j] = t;
    }
    memset(&G, 0, sizeof G);
    for (int t = 0; t < 7; t++) {
        for (int i = 0; i <= t; i++)
            G.c[TAB + t][G.n[TAB + t]++] = d[k++];
        G.down[t] = (unsigned char)t;
    }
    while (k < 52)
        G.c[STOCK][G.n[STOCK]++] = d[k++];
    nundo = 0;
    started = 0;
    pick = -1;
    cur_top = 1;
    cur_x = 0;
    cur_i = 0;
}

static int legal(int src, int i, int dst)
{
    int card = G.c[src][i], cnt = G.n[src] - i, t;
    if (src == dst || dst < FOUND)
        return 0;
    if (dst < TAB) {
        if (cnt != 1)
            return 0;
        if (!G.n[dst])
            return RANK(card) == 0;
        t = G.c[dst][G.n[dst] - 1];
        return SUIT(t) == SUIT(card) && RANK(card) == RANK(t) + 1;
    }
    if (!G.n[dst])
        return RANK(card) == 12;
    t = G.c[dst][G.n[dst] - 1];
    return ISRED(t) != ISRED(card) && RANK(card) + 1 == RANK(t);
}

static void move_cards(int src, int i, int dst)
{
    int cnt = G.n[src] - i;
    push_undo();
    memcpy(&G.c[dst][G.n[dst]], &G.c[src][i], (size_t)cnt);
    G.n[dst] = (unsigned char)(G.n[dst] + cnt);
    G.n[src] = (unsigned char)i;
    if (src >= TAB && i > 0 && G.down[src - TAB] >= i)
        G.down[src - TAB] = (unsigned char)(i - 1); /* turn over the next card */
    G.moves++;
    pick = -1;
}

static void deal(void)
{
    int k = draw3 ? 3 : 1;
    pick = -1;
    if (!G.n[STOCK]) {
        if (!G.n[WASTE]) {
            snprintf(msg, sizeof msg, "There are no cards left to deal");
            return;
        }
        push_undo();
        while (G.n[WASTE])
            G.c[STOCK][G.n[STOCK]++] = G.c[WASTE][--G.n[WASTE]];
        snprintf(msg, sizeof msg, "Turned the deck over");
    } else {
        push_undo();
        while (k-- && G.n[STOCK])
            G.c[WASTE][G.n[WASTE]++] = G.c[STOCK][--G.n[STOCK]];
    }
    G.moves++;
}

static void undo(void)
{
    if (!nundo) {
        snprintf(msg, sizeof msg, "Nothing to undo");
        return;
    }
    G = undo_buf[--nundo];
    pick = -1;
}

/* the top pile that takes the last card of src, or -1 */
static int top_for(int src)
{
    if (src >= FOUND && src < TAB)
        return -1;
    if (src != STOCK && G.n[src])
        for (int f = FOUND; f < TAB; f++)
            if (legal(src, G.n[src] - 1, f))
                return f;
    return -1;
}

static int send_up(int src)
{
    int f = top_for(src);
    if (f < 0)
        return 0;
    move_cards(src, G.n[src] - 1, f);
    return 1;
}

static void send_all(void)
{
    int any = 0, more = 1;
    while (more) {
        more = 0;
        for (int p = WASTE; p < NPILES; p++)
            if (send_up(p))
                more = any = 1;
    }
    if (!any)
        snprintf(msg, sizeof msg, "No card can go to the top piles right now");
}

static int won(void) { return G.n[2] + G.n[3] + G.n[4] + G.n[5] == 52; }

static void card_name(int c, char *out, size_t sz)
{
    const char *r = rname[RANK(c)];
    snprintf(out, sz, "%s %c", *r == ' ' ? r + 1 : r, "HDCS"[SUIT(c)]);
}

static void hint(void)
{
    char a[16];
    for (int p = WASTE; p < NPILES; p++)
        if (top_for(p) >= 0) {
            card_name(G.c[p][G.n[p] - 1], a, sizeof a);
            snprintf(msg, sizeof msg, "Hint: the %s can go to the top piles", a);
            return;
        }
    for (int t = 0; t < 7; t++) { /* moves that turn a card over or empty a column */
        int p = TAB + t, i = G.down[t];
        if (!G.n[p] || (i == 0 && RANK(G.c[p][0]) == 12))
            continue;
        for (int d = TAB; d < NPILES; d++)
            if (legal(p, i, d)) {
                card_name(G.c[p][i], a, sizeof a);
                snprintf(msg, sizeof msg, "Hint: move the %s from column %d to column %d", a, t + 1, d - TAB + 1);
                return;
            }
    }
    if (G.n[WASTE])
        for (int d = TAB; d < NPILES; d++)
            if (legal(WASTE, G.n[WASTE] - 1, d)) {
                card_name(G.c[WASTE][G.n[WASTE] - 1], a, sizeof a);
                snprintf(msg, sizeof msg, "Hint: the %s from the deck fits on column %d", a, d - TAB + 1);
                return;
            }
    if (G.n[STOCK] || G.n[WASTE])
        snprintf(msg, sizeof msg, "Hint: deal from the deck (Space)");
    else
        snprintf(msg, sizeof msg, "No obvious move. Try undo (U) or a new game (N)");
}

/* ------------------------------------------------------------ drawing */

#define CW 6    /* card width */
#define PITCH 8 /* column to column */
#define TOPR 1  /* the row of the deck and the top piles */
#define TABR 5  /* the first row of the columns */

static int left_edge(void) { return (cols - (7 * PITCH - 2)) / 2; }
static int col_x(int x) { return left_edge() + x * PITCH; }

/* mark: 0 plain, 1 under the cursor, 2 picked up */
static int card_attr(int c, int mark)
{
    if (mark == 2)
        return A_G5;
    if (mark == 1)
        return c >= 0 && ISRED(c) ? A_G4 : A_G3;
    if (c < 0)
        return A_G2;
    return ISRED(c) ? A_G1 : A_G0;
}

/* the one line that shows which card it is; c = -1 is a face-down card */
static void card_line(int r, int x, int c, int mark)
{
    char b[16];
    if (c < 0)
        snprintf(b, sizeof b, "|####|");
    else
        snprintf(b, sizeof b, "|%s %c|", rname[RANK(c)], "HDCS"[SUIT(c)]);
    if (mark == 1) {
        b[0] = '>';
        b[5] = '<';
    }
    puts_at(r, x, b, card_attr(c, mark));
}

static void card_rest(int r, int x, int c, int mark, int h)
{
    int a = card_attr(c, mark);
    if (h > 1)
        puts_at(r + 1, x, c < 0 ? "|####|" : "|    |", a);
    if (h > 2)
        puts_at(r + 2, x, "+----+", a);
}

static void empty_slot(int r, int x, const char *text, int mark)
{
    int a = mark ? A_G3 : A_EDIT;
    puts_at(r, x, "+----+", a);
    puts_at(r + 1, x, text, a);
    puts_at(r + 2, x, "+----+", a);
    if (mark) {
        put(r + 1, x, '>', a);
        put(r + 1, x + 5, '<', a);
    }
}

static int top_pile(int x) { return x < 2 ? x : x - 3 + FOUND; }

static void draw_sol(int hi)
{
    char b[120];
    int on, avail = rows - 1 - TABR;

    for (int r = 1; r < rows - 1; r++)
        fill(r, 0, cols, A_EDIT);
    fill(0, 0, cols, A_BAR);
    for (int m = 0; m < 4; m++) {
        snprintf(b, sizeof b, " %s ", mtitle[m]);
        puts_at(0, mx[m] - 1, b, m == hi ? A_BARSEL : A_BAR);
    }
    {
        long s = started ? (long)(now() - t0) : 0;
        snprintf(b, sizeof b, "Game %u   Moves %d   %ld:%02ld", gameno, G.moves, s / 60, s % 60);
        puts_at(0, cols - (int)strlen(b) - 1, b, A_BAR);
    }

    /* the deck */
    on = cur_top && cur_x == 0 && !cheer;
    if (G.n[STOCK]) {
        card_line(TOPR, col_x(0), -1, on);
        card_rest(TOPR, col_x(0), -1, on, 3);
        snprintf(b, sizeof b, "%2d", G.n[STOCK]);
        puts_at(TOPR + 1, col_x(0) + 2, b, card_attr(-1, on));
    } else {
        empty_slot(TOPR, col_x(0), G.n[WASTE] ? "|turn|" : "|    |", on);
    }

    /* the dealt cards: one, or the last three side by side */
    on = cur_top && cur_x == 1 && !cheer;
    if (G.n[WASTE]) {
        int show = draw3 ? (G.n[WASTE] < 3 ? G.n[WASTE] : 3) : 1;
        for (int k = 0; k < show; k++) {
            int c = G.c[WASTE][G.n[WASTE] - show + k];
            int mk = k == show - 1 ? (pick == WASTE ? 2 : on) : 0;
            card_line(TOPR, col_x(1) + 5 * k, c, mk);
            card_rest(TOPR, col_x(1) + 5 * k, c, mk, 3);
        }
    } else {
        empty_slot(TOPR, col_x(1), "|    |", on);
    }

    /* the four top piles */
    for (int f = 0; f < 4; f++) {
        int p = FOUND + f, mk = pick == p ? 2 : (cur_top && cur_x == 3 + f && !cheer);
        if (G.n[p]) {
            card_line(TOPR, col_x(3 + f), G.c[p][G.n[p] - 1], mk);
            card_rest(TOPR, col_x(3 + f), G.c[p][G.n[p] - 1], mk, 3);
        } else {
            empty_slot(TOPR, col_x(3 + f), "| A  |", mk);
        }
    }

    /* the seven columns; if one is too long for the screen its face-down cards are squeezed away */
    for (int t = 0; t < 7; t++) {
        int p = TAB + t, n = G.n[p], skip = n > avail ? n - avail : 0, r = TABR;
        int here = !cur_top && cur_x == t && !cheer;
        if (!n) {
            empty_slot(TABR, col_x(t), "|    |", here);
            continue;
        }
        for (int i = skip; i < n; i++, r++) {
            int c = i < G.down[t] ? -1 : G.c[p][i];
            int mk = (here && i == cur_i) ? 1 : (pick == p && i >= pick_i) ? 2 : 0;
            card_line(r, col_x(t), c, mk);
            if (i == n - 1)
                card_rest(r, col_x(t), c, mk, rows - 1 - r);
        }
    }

    fill(rows - 1, 0, cols, A_BAR);
    if (msg[0]) {
        puts_at(rows - 1, 1, msg, A_BAR);
    } else if (pick >= 0) {
        char a[16];
        int cnt = G.n[pick] - pick_i;
        card_name(G.c[pick][pick_i], a, sizeof a);
        if (cnt > 1)
            snprintf(b, sizeof b, "Holding the %s and %d more.   Enter=Drop   Esc=Put back", a, cnt - 1);
        else
            snprintf(b, sizeof b, "Holding the %s.   Enter=Drop   Esc=Put back", a);
        puts_at(rows - 1, 1, b, A_BAR);
    } else {
        puts_at(rows - 1, 1, "Enter=Pick up  Space=Deal  A=Send to top  U=Undo  H=Hint  F1=Help  F10=Menu", A_BAR);
    }
}

/* the cards jump off the top piles; any key stops it */
static void celebrate(void)
{
    unsigned keep = rng;
    cheer = 1;
    msg[0] = 0;
    draw_sol(-1);
    flush_frame(0, 0, 0);
    rng = (unsigned)G.moves * 7919u + gameno + 1u;
    for (int rank = 12; rank >= 7; rank--)
        for (int f = 0; f < 4; f++) {
            int c = G.c[FOUND + f][rank], x = col_x(3 + f) * 16, y = TOPR * 16, vy = 0;
            int vx = (int)rnd(20) + 10;
            if (rnd(3))
                vx = -vx;
            for (int step = 0; step < 90 && x > -CW * 16 && x < cols * 16; step++) {
                for (int k = 0; k < 2; k++) {
                    int r = y / 16 + k;
                    if (r > 0 && r < rows - 1)
                        puts_at(r, x / 16, k ? "+----+" : "", card_attr(c, 0));
                }
                if (y / 16 > 0 && y / 16 < rows - 1)
                    card_line(y / 16, x / 16, c, 0);
                flush_frame(0, 0, 0);
                x += vx;
                vy += 2;
                y += vy;
                if (y > (rows - 3) * 16) {
                    y = (rows - 3) * 16;
                    vy = -vy * 3 / 4;
                }
                if (getbyte(12) != -2) {
                    while (getbyte(20) >= 0)
                        ;
                    goto done;
                }
            }
        }
done:
    rng = keep;
    cheer = 0;
}

/* ------------------------------------------------------------ menus */

enum { S_NEW = 1, S_AGAIN, S_NUMBER, S_EXIT, S_DEAL, S_UNDO, S_UP, S_HINT, S_ONE, S_THREE, S_KEYS, S_RULES, S_STATS,
       S_ABOUT };

static const struct mitem g0[] = {{"New game", "N", S_NEW}, {"Same deal again", "", S_AGAIN},
                                  {"Pick a deal...", "", S_NUMBER}, {"", "", 0}, {"Exit", "Q", S_EXIT},
                                  {NULL, NULL, 0}};
static const struct mitem g1[] = {{"Deal", "Space", S_DEAL}, {"Undo", "U", S_UNDO},
                                  {"Send cards to the top", "A", S_UP}, {"Hint", "H", S_HINT}, {NULL, NULL, 0}};
static struct mitem g2[] = {{"", "", S_ONE}, {"", "", S_THREE}, {NULL, NULL, 0}};
static const struct mitem g3[] = {{"Keys", "F1", S_KEYS}, {"How to play", "", S_RULES}, {"Scores", "", S_STATS},
                                  {"About", "", S_ABOUT}, {NULL, NULL, 0}};

static const char *const sol_keys[] = {
    "Arrows      move around            1 to 7   jump to a column",
    "Enter       pick up a card, and Enter again to drop it",
    "Esc         put it back",
    "Space       deal from the deck",
    "A           send every card that fits to the top piles",
    "F           send just the card under the cursor",
    "U  undo     H  hint     N  new game     Q  quit",
    "F10 or Alt+G / Alt+M / Alt+O / Alt+H open the menus", NULL};
static const char *const sol_rules[] = {
    "Get all 52 cards onto the four top piles: one pile for each suit,",
    "from the ace (A) up to the king (K).", "",
    "In the seven columns, build down in turns of red and black:",
    "a black 9 goes on a red 10. H and D are red, C and S are black.",
    "You can move a whole run of cards at once. Only a king, or a run",
    "that starts with one, can go in an empty column.", "",
    "Deal from the deck when you are stuck. You can go through it as",
    "often as you like. The Options menu has one or three at a time.", NULL};
static const char *const sol_about[] = {"Solitaire for J-DOS", "",
    "The same deal number is always the same cards, so you can", "race a friend:  SOL 1234", NULL};

/* 1 if it is fine to drop the current game */
static int may_leave(const char *q)
{
    if (!started || won())
        return 1;
    return ask_ync(q) == 'y';
}

static void set_mode(int three)
{
    if (draw3 == three)
        return;
    if (!may_leave("This starts a new game. Go on?"))
        return;
    draw3 = three;
    save_stats();
    new_game(0);
    snprintf(msg, sizeof msg, "Dealing %s at a time", three ? "three cards" : "one card");
}

/* returns 1 to quit */
static int sol_cmd(int cmd)
{
    switch (cmd) {
    case S_NEW:
        if (may_leave("Give up this game and start a new one?"))
            new_game(0);
        break;
    case S_AGAIN:
        if (may_leave("Start this deal again from the beginning?"))
            new_game(gameno);
        break;
    case S_NUMBER: {
        char in[12] = "";
        if (prompt_input("Pick a deal", "Deal number (1 to 999999):", in, 7) && in[0]) {
            int v = atoi(in);
            if (v < 1 || v > 999999)
                snprintf(msg, sizeof msg, "That is not a number from 1 to 999999");
            else if (may_leave("Give up this game and start that one?"))
                new_game((unsigned)v);
        }
        break;
    }
    case S_EXIT: return may_leave("Give up this game and quit?");
    case S_DEAL: deal(); break;
    case S_UNDO: undo(); break;
    case S_UP: pick = -1; send_all(); break;
    case S_HINT: hint(); break;
    case S_ONE: set_mode(0); break;
    case S_THREE: set_mode(1); break;
    case S_KEYS: show_text("Keys", sol_keys); break;
    case S_RULES: show_text("How to play", sol_rules); break;
    case S_ABOUT: show_text("About", sol_about); break;
    case S_STATS: {
        char l[4][70];
        const char *v[6];
        snprintf(l[0], sizeof l[0], "                Played     Won   Best time");
        for (int m = 0; m < 2; m++) {
            char best[20] = "-";
            if (st[m].best)
                snprintf(best, sizeof best, "%d:%02d", st[m].best / 60, st[m].best % 60);
            snprintf(l[m + 1], sizeof l[0], "%-15s %6d  %6d  %10s", m ? "Deal three" : "Deal one", st[m].played,
                     st[m].won, best);
        }
        snprintf(l[3], sizeof l[3], "%s", access("/tmp/jdos-persist", F_OK) == 0 ? "Saved in C:\\SOL.DAT"
                                          : "C: is in memory, so these are lost at shutdown");
        v[0] = l[0]; v[1] = l[1]; v[2] = l[2]; v[3] = ""; v[4] = l[3]; v[5] = NULL;
        show_text("Scores", v);
        break;
    }
    }
    return 0;
}

static int open_menu(int m)
{
    int c;
    g2[0].label = draw3 ? "    Deal one card" : "[x] Deal one card";
    g2[1].label = draw3 ? "[x] Deal three cards" : "    Deal three cards";
    msg[0] = 0;
    c = run_menu(m);
    return c ? sol_cmd(c) : 0;
}

/* ------------------------------------------------------------ the cursor */

static void cur_last(void)
{
    int n = G.n[TAB + cur_x];
    cur_i = n ? n - 1 : 0;
}

/* keep the cursor on a real, face-up card after anything changed */
static void cur_fix(void)
{
    int n;
    if (cur_top)
        return;
    n = G.n[TAB + cur_x];
    if (cur_i > n - 1)
        cur_last();
    if (n && cur_i < G.down[cur_x])
        cur_i = G.down[cur_x];
}

static void move_cursor(int k)
{
    if (cur_top) {
        if (k == K_LEFT || k == K_RIGHT) {
            int d = k == K_LEFT ? 6 : 1;
            do
                cur_x = (cur_x + d) % 7;
            while (cur_x == 2);
        } else if (k == K_DOWN) {
            cur_top = 0;
            cur_last();
        }
        return;
    }
    if (k == K_LEFT || k == K_RIGHT) {
        cur_x = (cur_x + (k == K_LEFT ? 6 : 1)) % 7;
        cur_last();
    } else if (k == K_DOWN) {
        if (cur_i < G.n[TAB + cur_x] - 1)
            cur_i++;
    } else if (pick < 0 && G.n[TAB + cur_x] && cur_i > G.down[cur_x]) {
        cur_i--;
    } else {
        cur_top = 1;
        if (cur_x == 2)
            cur_x = 1;
    }
}

static void press_enter(void)
{
    int p = cur_top ? top_pile(cur_x) : TAB + cur_x;
    if (pick >= 0) {
        if (p == pick) {
            pick = -1;
        } else if (p == STOCK) {
            deal();
        } else if (legal(pick, pick_i, p)) {
            move_cards(pick, pick_i, p);
            if (!cur_top)
                cur_last();
        } else {
            char a[16];
            card_name(G.c[pick][pick_i], a, sizeof a);
            snprintf(msg, sizeof msg, "The %s does not go there   (Esc puts it back)", a);
        }
        return;
    }
    if (p == STOCK) {
        deal();
    } else if (G.n[p]) {
        pick = p;
        pick_i = cur_top ? G.n[p] - 1 : cur_i;
    }
}

int main(int argc, char **argv)
{
    unsigned number = 0;
    int quit = 0;

    if (!isatty(0) || !isatty(1)) {
        fputs("SOL needs a terminal.\n", stderr);
        return 1;
    }
    if (argc > 1) {
        int v = atoi(argv[1]);
        if (v < 1 || v > 999999) {
            fputs("Usage: SOL [deal number from 1 to 999999]\n", stderr);
            return 1;
        }
        number = (unsigned)v;
    }

    mtitle[0] = "Game"; mtitle[1] = "Move"; mtitle[2] = "Options"; mtitle[3] = "Help";
    mx[0] = 1; mx[1] = 8; mx[2] = 15; mx[3] = 25;
    mitems[0] = g0; mitems[1] = g1; mitems[2] = g2; mitems[3] = g3;
    bg_paint = draw_sol;
    dlg_title = "Solitaire";
    sgr[A_EDIT] = "\033[0;1;37;42m"; /* the green table */
    sgr[A_G0] = "\033[0;30;47m";     /* black card */
    sgr[A_G1] = "\033[0;31;47m";     /* red card */
    sgr[A_G2] = "\033[0;1;37;44m";   /* card back */
    sgr[A_G3] = "\033[0;1;37;40m";   /* under the cursor */
    sgr[A_G4] = "\033[0;1;31;40m";   /* under the cursor, red */
    sgr[A_G5] = "\033[0;1;33;45m";   /* picked up */

    if (tcgetattr(0, &orig_tio) != 0) {
        fputs("SOL needs a terminal.\n", stderr);
        return 1;
    }
    {
        struct termios t = orig_tio;
        t.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ISIG | IEXTEN);
        t.c_iflag &= ~(tcflag_t)(IXON | ICRNL | INLCR);
        t.c_cc[VMIN] = 1;
        t.c_cc[VTIME] = 0;
        tcsetattr(0, TCSANOW, &t);
    }
    raw_on = 1;
    atexit(restore_term);
    get_size();
    alloc_frame();
    load_stats();
    new_game(number);

    while (!quit) {
        int k;
        fd_set fds;
        struct timeval tv = {1, 0};

        get_size();
        if (rows != frows || cols != fcols)
            alloc_frame();
        if (rows < 20 || cols < 78) {
            restore_term();
            fputs("SOL needs a screen of at least 78 by 20.\n", stderr);
            return 1;
        }
        cur_fix();
        draw_sol(-1);
        flush_frame(0, 0, 0);

        FD_ZERO(&fds);
        FD_SET(0, &fds);
        if (select(1, &fds, NULL, NULL, &tv) <= 0) /* once a second, for the clock */
            continue;
        k = readkey();
        if (k < 0)
            break;
        msg[0] = 0;
        switch (k) {
        case K_UP: case K_DOWN: case K_LEFT: case K_RIGHT: move_cursor(k); break;
        case K_ENTER: press_enter(); break;
        case K_ESC: pick = -1; break;
        case ' ': sol_cmd(S_DEAL); break;
        case 'u': case 'U': case 26: sol_cmd(S_UNDO); break;
        case 'a': case 'A': sol_cmd(S_UP); break;
        case 'h': case 'H': sol_cmd(S_HINT); break;
        case 'n': case 'N': sol_cmd(S_NEW); break;
        case 'q': case 'Q': case 17: case K_ALT + 'x': case K_ALT + 'X': quit = sol_cmd(S_EXIT); break;
        case 'f': case 'F': {
            int p = cur_top ? top_pile(cur_x) : TAB + cur_x;
            pick = -1;
            if (!send_up(p))
                snprintf(msg, sizeof msg, "That card cannot go to the top piles yet");
            break;
        }
        case '1': case '2': case '3': case '4': case '5': case '6': case '7':
            cur_top = 0;
            cur_x = k - '1';
            cur_last();
            break;
        case K_F1: sol_cmd(S_KEYS); break;
        case 12: alloc_frame(); break;
        case K_F10: quit = open_menu(0); break;
        case K_ALT + 'g': case K_ALT + 'G': quit = open_menu(0); break;
        case K_ALT + 'm': case K_ALT + 'M': quit = open_menu(1); break;
        case K_ALT + 'o': case K_ALT + 'O': quit = open_menu(2); break;
        case K_ALT + 'h': case K_ALT + 'H': quit = open_menu(3); break;
        }

        if (!quit && won()) {
            int s = (int)(now() - t0), record;
            char q[120];
            if (s < 1)
                s = 1;
            record = !st[draw3].best || s < st[draw3].best;
            st[draw3].won++;
            if (record)
                st[draw3].best = s;
            save_stats();
            celebrate();
            snprintf(q, sizeof q, "You won in %d:%02d with %d moves%s Play again?", s / 60, s % 60, G.moves,
                     record ? " - your best time!" : ".");
            if (ask_ync(q) == 'y')
                new_game(0);
            else
                quit = 1;
        }
    }
    restore_term();
    free(undo_buf);
    free_all();
    return 0;
}
