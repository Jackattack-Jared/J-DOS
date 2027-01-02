/* drivecheck - looks at a drive, without changing anything, to see if it is safe to write to it
 *
 *   drivecheck /dev/sda2 [folder where it is mounted]
 *
 * Exit code: 0 safe, 10 Windows is only asleep, 11 needs a check in Windows, 12 not understood, 13 encrypted
 * Build:  gcc -O2 -Wall -static -o drivecheck drivecheck.c
 *
 * Why: when Windows "shuts down" with Fast Startup, or hibernates, it remembers what was on its disks. Changing
 * them behind its back destroys files. An NTFS drive shows this in its journal ($LogFile): the version there is
 * 2.0 while Windows still holds the drive, and 1.1 after Windows has really let go of it. This is the same test
 * that ntfs-3g uses.
 */
#define _FILE_OFFSET_BITS 64
#include <dirent.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

enum { SAFE = 0, ASLEEP = 10, DIRTY = 11, UNKNOWN = 12, CRYPT = 13 };

static int fd;

static uint16_t g2(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t g4(const uint8_t *p) { return (uint32_t)g2(p) | (uint32_t)g2(p + 2) << 16; }
static uint64_t g8(const uint8_t *p) { return (uint64_t)g4(p) | (uint64_t)g4(p + 4) << 32; }

static int rd(uint64_t off, void *b, size_t n)
{
    return off < (1ull << 62) && pread(fd, b, n, (off_t)off) == (ssize_t)n;
}

static int say(int code, const char *text)
{
    printf("%s\n", text);
    return code;
}

/* put back the bytes NTFS swaps out at the end of every 512 bytes */
static int fixup(uint8_t *r, size_t len, const char *magic)
{
    unsigned ofs = g2(r + 4), cnt = g2(r + 6);
    if (memcmp(r, magic, 4) != 0 || cnt < 2 || (cnt - 1) * 512u > len || ofs + cnt * 2u > 510)
        return 0;
    for (unsigned i = 1; i < cnt; i++) {
        uint8_t *end = r + i * 512 - 2;
        if (memcmp(end, r + ofs, 2) != 0)
            return 0;
        memcpy(end, r + ofs + i * 2, 2);
    }
    return 1;
}

/* the first unnamed attribute of that type in a file record */
static const uint8_t *attr(const uint8_t *r, size_t len, uint32_t type)
{
    size_t p = g2(r + 0x14);
    while (p + 24 <= len) {
        uint32_t t = g4(r + p), l = g4(r + p + 4);
        if (t == 0xFFFFFFFFu || l < 24 || l > len - p)
            return NULL;
        if (t == type && r[p + 9] == 0)
            return r + p;
        p += l;
    }
    return NULL;
}

/* one page at the start of the journal: 0 not there, 1 read */
struct page { int there, major, minor, clean; uint64_t lsn; };
static void restart_page(const uint8_t *p, size_t len, struct page *o)
{
    unsigned ra = g2(p + 0x18);
    memset(o, 0, sizeof *o);
    if (memcmp(p, "RSTR", 4) != 0 || ra < 0x1E || ra + 48u > 510 || len < 512)
        return;
    o->there = 1;
    o->minor = g2(p + 0x1A);
    o->major = g2(p + 0x1C);
    o->lsn = g8(p + ra);
    o->clean = g2(p + ra + 12) == 0xFFFF || (g2(p + ra + 14) & 2);
}

static int check_ntfs(const uint8_t *b)
{
    unsigned bps = g2(b + 0x0B), spc = b[0x0D];
    int8_t rs = (int8_t)b[0x40];
    uint64_t cl, mft, lcn = 0;
    size_t rec;
    uint8_t *r, *log;
    const uint8_t *a, *run;
    unsigned nl, no, flags;
    struct page p1, p2, *p;
    uint32_t ps;

    if (spc > 0x80)
        spc = 256 - spc <= 12 ? 1u << (256 - spc) : 0; /* 0 is refused below */
    if (bps < 256 || bps > 4096 || (bps & (bps - 1)) || !spc || (spc & (spc - 1)))
        return say(UNKNOWN, "The drive's layout is not one that J-DOS understands.");
    cl = (uint64_t)bps * spc;
    rec = rs < 0 ? (rs < -16 ? 0 : (size_t)1 << -rs) : (size_t)(cl * (unsigned)rs);
    if (rec < 512 || rec > 65536 || cl > (2u << 20))
        return say(UNKNOWN, "The drive's layout is not one that J-DOS understands.");
    mft = g8(b + 0x30) * cl;
    r = calloc(1, rec);
    log = calloc(1, 65536 + 4096);
    if (!r || !log)
        return say(UNKNOWN, "Not enough memory to check the drive.");

    /* file 3 is $Volume: it has the "needs chkdsk" mark */
    if (!rd(mft + 3 * rec, r, rec) || !fixup(r, rec, "FILE") || !(a = attr(r, rec, 0x70)) || a[8] || g4(a + 0x10) < 12 ||
        g2(a + 0x14) + 12u > g4(a + 4))
        return say(UNKNOWN, "The drive's volume information cannot be read.");
    flags = g2(a + g2(a + 0x14) + 10);

    /* file 2 is $LogFile, the journal: find where it starts */
    if (!rd(mft + 2 * rec, r, rec) || !fixup(r, rec, "FILE") || !(a = attr(r, rec, 0x80)) || !a[8] || g4(a + 4) < 0x48 ||
        g2(a + 0x20) + 1u >= g4(a + 4))
        return say(UNKNOWN, "The drive's journal cannot be found.");
    run = a + g2(a + 0x20);
    nl = run[0] & 15;
    no = run[0] >> 4;
    if (!nl || nl > 8 || !no || no > 8 || run + 1 + nl + no > a + g4(a + 4))
        return say(UNKNOWN, "The drive's journal cannot be found.");
    for (unsigned i = 0; i < no; i++)
        lcn |= (uint64_t)run[1 + nl + i] << (8 * i);
    if (!rd(lcn * cl, log, 65536 + 4096))
        return say(UNKNOWN, "The drive's journal cannot be read.");

    if (memcmp(log, "\xFF\xFF\xFF\xFF", 4) == 0) { /* emptied by Linux after a clean finish */
        printf("NTFS: journal empty, volume flags %04x\n", flags);
    } else {
        restart_page(log, 4096, &p1);
        ps = g4(log + 0x10);
        memset(&p2, 0, sizeof p2);
        if (p1.there && ps >= 512 && ps <= 65536 && !(ps & (ps - 1)))
            restart_page(log + ps, 4096, &p2);
        else if (!p1.there)
            restart_page(log + 4096, 4096, &p2);
        if (!p1.there && !p2.there)
            return say(UNKNOWN, "The drive's journal is not one that J-DOS understands.");
        p = !p2.there || (p1.there && p1.lsn > p2.lsn) ? &p1 : &p2;
        printf("NTFS: journal %d.%d%s, volume flags %04x\n", p->major, p->minor, p->clean ? "" : " (busy)", flags);
        if (p->major == 2)
            return say(ASLEEP, "Windows did not let go of this drive: it is asleep, or was not shut down properly.");
        if (p->major != 1)
            return say(UNKNOWN, "The drive's journal is from a version J-DOS does not know.");
        if (!p->clean)
            return say(DIRTY, "The drive was not closed properly the last time it was used.");
    }
    if (flags & 1)
        return say(DIRTY, "The drive is marked as needing a check.");
    if (flags & 0x4006)
        return say(DIRTY, "Windows has unfinished work on this drive.");
    return SAFE;
}

/* the main Windows drive also has a file that says if Windows is asleep */
static int check_hiberfil(const char *dir)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    int res = SAFE;
    if (!d)
        return SAFE;
    while ((e = readdir(d)) != NULL) {
        char path[1024];
        uint8_t h[4] = {0};
        int f;
        if (strcasecmp(e->d_name, "hiberfil.sys") != 0)
            continue;
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        f = open(path, O_RDONLY);
        if (f < 0 || read(f, h, 4) != 4)
            res = say(ASLEEP, "Windows' sleep file cannot be read, so Windows may only be asleep.");
        else if (strncasecmp((char *)h, "hibr", 4) == 0 || strncasecmp((char *)h, "rstr", 4) == 0)
            res = say(ASLEEP, "Windows is only asleep (Fast Startup or hibernation), not shut down.");
        if (f >= 0)
            close(f);
        break;
    }
    closedir(d);
    return res;
}

int main(int argc, char **argv)
{
    uint8_t b[512];
    int r;
    if (argc < 2) {
        fputs("Usage: drivecheck device [folder]\n", stderr);
        return UNKNOWN;
    }
    fd = open(argv[1], O_RDONLY);
    if (fd < 0 || !rd(0, b, sizeof b))
        return say(UNKNOWN, "The drive cannot be read.");
    if (memcmp(b + 3, "-FVE-FS-", 8) == 0)
        return say(CRYPT, "The drive is encrypted with BitLocker.");
    if (memcmp(b + 3, "NTFS    ", 8) == 0) {
        r = check_ntfs(b);
        if (r == SAFE && argc > 2)
            r = check_hiberfil(argv[2]);
        return r;
    }
    if (b[510] == 0x55 && b[511] == 0xAA && (memcmp(b + 0x52, "FAT32", 5) == 0 || memcmp(b + 0x36, "FAT1", 4) == 0)) {
        int d = b[memcmp(b + 0x52, "FAT32", 5) == 0 ? 0x41 : 0x25] & 1;
        printf("FAT: %s\n", d ? "it was not ejected properly last time - check it in Windows when you can" : "clean");
    }
    return SAFE;
}
