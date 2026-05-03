/*
 * vclktest.c  --  Standalone DS1315 read/write tool for the Victor 9000
 *                 RAM/Clock board.  Open Watcom v2 C, 16-bit, real-mode DOS.
 *
 * Usage:
 *      vclktest                            -- read chip and dump
 *      vclktest set                        -- write current DOS DATE/TIME
 *                                             into the chip, then dump
 *      vclktest set HH:MM:SS YYYY-MM-DD    -- write explicit time, then dump
 *
 * Doesn't touch the DOS system clock when reading; in "set" mode it writes
 * to the chip without involving CLOCK$.  Useful for hardware bring-up and
 * for seeding the chip the first time, before VCLOCK.SYS is installed.
 *
 * If the dump shows all-zeros, all-FF, or non-BCD digits the chip likely
 * isn't responding (check battery, crystal, /RST wiring, JP1 setting).
 * Run the read twice a few seconds apart -- if hundredths/seconds advance,
 * the oscillator is alive.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <i86.h>            /* MK_FP, _disable, _enable */
#include <dos.h>            /* _dos_getdate, _dos_gettime */

#define DS_SEG  0x8000      /* linear 80000h - first byte of EN2 region */
#define DS_OFF  0x0000

static const uint8_t pattern[8] = {
    0xC5, 0x3A, 0xA3, 0x5C, 0xC5, 0x3A, 0xA3, 0x5C
};

static uint8_t clock_buf[8];

#define BIN2BCD(n)      ((uint8_t)((((n) / 10) << 4) | ((n) % 10)))

/* PUSHF/CLI returning prior FLAGS, paired with PUSH/POPF.  Preserves the
 * caller's interrupt-flag state instead of unconditionally re-enabling. */
extern unsigned save_flags_cli(void);
#pragma aux save_flags_cli =    \
    "pushf"                     \
    "pop ax"                    \
    "cli"                       \
    value [ax];

extern void restore_flags(unsigned flags);
#pragma aux restore_flags =     \
    "push ax"                   \
    "popf"                      \
    parm [ax];


/*--------------------------------------------------------------------------
 * Bit-bang the DS1315.  Identical to the protocol in VCLOCK.SYS:
 *   1) one read cycle to reset the comparison-register pointer
 *   2) 64 write cycles carrying the magic pattern (LSB-first)
 *   3) 64 read OR write cycles for the 8 BCD timekeeping registers
 *
 * Only data bus bit 0 is meaningful (DS1315 D/Q is wired only to DQ0).
 * During steps 2-3 the underlying SRAM byte at the magic address is also
 * being written, so we save and restore it.
 *------------------------------------------------------------------------*/
static void read_ds1315(void)
{
    volatile uint8_t __far *p;
    uint8_t saved, b, acc;
    int i, j;

    p = (volatile uint8_t __far *)MK_FP(DS_SEG, DS_OFF);

    {
    unsigned flags = save_flags_cli();
    saved = *p;
    (void)*p;                           /* reset pointer */

    for (i = 0; i < 8; i++) {
        b = pattern[i];
        for (j = 0; j < 8; j++) {
            *p = (uint8_t)(b & 1);
            b >>= 1;
        }
    }

    for (i = 0; i < 8; i++) {
        acc = 0;
        for (j = 0; j < 8; j++) {
            acc >>= 1;
            if (*p & 1) acc |= 0x80;
        }
        clock_buf[i] = acc;
    }

    *p = saved;
    restore_flags(flags);
    }
}

static void write_ds1315(void)
{
    volatile uint8_t __far *p;
    uint8_t saved, b;
    int i, j;

    p = (volatile uint8_t __far *)MK_FP(DS_SEG, DS_OFF);

    {
    unsigned flags = save_flags_cli();
    saved = *p;
    (void)*p;

    for (i = 0; i < 8; i++) {
        b = pattern[i];
        for (j = 0; j < 8; j++) {
            *p = (uint8_t)(b & 1);
            b >>= 1;
        }
    }
    for (i = 0; i < 8; i++) {
        b = clock_buf[i];
        for (j = 0; j < 8; j++) {
            *p = (uint8_t)(b & 1);
            b >>= 1;
        }
    }

    *p = saved;
    restore_flags(flags);
    }
}


/*--------------------------------------------------------------------------
 * Compose CLOCK_BUF for a write.  Year is windowed: 1980-1999 stored as
 * BCD 80..99, 2000-2079 stored as BCD 00..79.  Hours are stored in
 * 24-hour format (bit 7 = 0); bit 5 of the hours register is the "+20"
 * bit so 20..23 -> bit5 set + BCD of (h-20).
 *------------------------------------------------------------------------*/
static void compose_buf(uint8_t hr,  uint8_t mn,  uint8_t sc,  uint8_t hs,
                        uint16_t yr, uint8_t mo,  uint8_t dy,  uint8_t dow)
{
    uint8_t y;

    clock_buf[0] = BIN2BCD(hs);
    clock_buf[1] = BIN2BCD(sc);
    clock_buf[2] = BIN2BCD(mn);

    if (hr >= 20) clock_buf[3] = (uint8_t)(0x20 | BIN2BCD(hr - 20));
    else          clock_buf[3] = BIN2BCD(hr);

    /* Reg 4: dow (low 3 bits) | RST=1 (ignore /RST pin) | OSC=0 (run) */
    clock_buf[4] = (uint8_t)((dow & 0x07) | 0x10);

    clock_buf[5] = BIN2BCD(dy);
    clock_buf[6] = BIN2BCD(mo);

    if (yr < 2000) y = (uint8_t)(yr - 1900);    /* 80..99 */
    else           y = (uint8_t)(yr - 2000);    /* 00..79 */
    clock_buf[7] = BIN2BCD(y);
}

/* Day-of-week for a Gregorian date (Sakamoto's method).  Returns 1=Sun..7=Sat. */
static uint8_t dow_for(uint16_t y, uint8_t m, uint8_t d)
{
    static const int t[] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    if (m < 3) y -= 1;
    return (uint8_t)((y + y/4 - y/100 + y/400 + t[m-1] + d) % 7 + 1);
}


/*--------------------------------------------------------------------------
 * Pull current DOS date/time and load CLOCK_BUF.
 *------------------------------------------------------------------------*/
static void from_dos_clock(void)
{
    struct dosdate_t d;
    struct dostime_t t;

    _dos_getdate(&d);
    _dos_gettime(&t);

    /* dosdate_t.dayofweek is 0=Sun..6=Sat; DS1315 wants 1=Sun..7=Sat */
    compose_buf(t.hour, t.minute, t.second, t.hsecond,
                d.year, d.month, d.day, (uint8_t)(d.dayofweek + 1));
}


/*--------------------------------------------------------------------------
 * Decode CLOCK_BUF into a calendar date/time and push it into the DOS
 * system clock via INT 21h AH=2Bh (set date) and AH=2Dh (set time).
 *
 * Why this is necessary on the Victor 9000:
 * Unlike IBM PC-DOS, Victor MS-DOS 3.1 does NOT find a CLOCK$ replacement
 * loaded via DEVICE= in CONFIG.SYS.  Its built-in CLOCK device pipes all
 * non-IOCTL calls through a function-pointer pair (tim_strat_pipe /
 * tim_int_pipe) that initially points at its own handlers; the only way
 * to retarget those pointers is to send IOCTL OUTPUT (cmd 12) to the
 * built-in CLOCK device with a registration packet.  Until vclock.sys
 * implements that handshake, the simplest way to get the chip's time
 * into DOS at boot is to read the chip and shove the values into DOS
 * via the documented public API.
 *
 * Returns 0 on success, non-zero if CLOCK_BUF decodes to garbage.
 *------------------------------------------------------------------------*/
static int sync_to_dos(void)
{
    union  REGS  r;
    uint8_t b, hr, yr_bcd;
    uint8_t mn, sc, hs, mo, dy;
    uint16_t yr;
    uint16_t ax_settime, ax_setdate;

    #define BCD2BIN(x) ((uint8_t)((((x) >> 4) * 10) + ((x) & 0x0F)))

    /* Sanity-check seconds and minutes. */
    b = clock_buf[1] & 0x7F;
    if (((b & 0x0F) > 9) || ((b >> 4) > 5)) return 1;
    b = clock_buf[2] & 0x7F;
    if (((b & 0x0F) > 9) || ((b >> 4) > 5)) return 1;

    /* Decode hours: handle 12-hour and 24-hour storage formats. */
    b = clock_buf[3];
    if (b & 0x80) {
        hr = BCD2BIN(b & 0x1F);
        if (b & 0x20) { if (hr != 12) hr = (uint8_t)(hr + 12); }
        else          { if (hr == 12) hr = 0; }
    } else {
        hr = BCD2BIN(b & 0x1F);
        if (b & 0x20) hr = (uint8_t)(hr + 20);
    }

    yr_bcd = BCD2BIN(clock_buf[7]);
    yr = (yr_bcd >= 80) ? (uint16_t)(1900 + yr_bcd)
                        : (uint16_t)(2000 + yr_bcd);

    mn = BCD2BIN(clock_buf[2] & 0x7F);
    sc = BCD2BIN(clock_buf[1] & 0x7F);
    hs = BCD2BIN(clock_buf[0]);
    mo = BCD2BIN(clock_buf[6] & 0x1F);
    dy = BCD2BIN(clock_buf[5] & 0x3F);

    printf("Decoded chip:  %04u-%02u-%02u %02u:%02u:%02u.%02u\n",
           yr, mo, dy, hr, mn, sc, hs);

    /* INT 21h AH=2Dh -- set system time.  CH=hr CL=min DH=sec DL=hsec.
     * AL on return: 00 = ok, FF = invalid (DOS doesn't update its clock). */
    r.h.ah = 0x2D;
    r.h.ch = hr;
    r.h.cl = mn;
    r.h.dh = sc;
    r.h.dl = hs;
    intdos(&r, &r);
    ax_settime = r.x.ax;
    printf("INT 21h AH=2Dh (set time): AX=%04X  AL=%02X (%s)\n",
           ax_settime, r.h.al, r.h.al == 0 ? "OK" : "REJECTED");
    if (r.h.al != 0) { fprintf(stderr, "  -> DOS rejected the time values\n"); return 2; }

    /* INT 21h AH=2Bh -- set system date.  CX=yr DH=mo DL=dy. */
    r.h.ah = 0x2B;
    r.x.cx = yr;
    r.h.dh = mo;
    r.h.dl = dy;
    intdos(&r, &r);
    ax_setdate = r.x.ax;
    printf("INT 21h AH=2Bh (set date): AX=%04X  AL=%02X (%s)\n",
           ax_setdate, r.h.al, r.h.al == 0 ? "OK" : "REJECTED");
    if (r.h.al != 0) { fprintf(stderr, "  -> DOS rejected the date values\n"); return 3; }

    /* Read back via the public API to confirm DOS actually accepted the
     * write. If these values disagree with what we just set, then either
     * the kernel's CLOCK device is rejecting the write silently or some
     * other code is stomping on DOS's time-of-day immediately afterwards. */
    r.h.ah = 0x2C;          /* get time: CH=hr CL=min DH=sec DL=hsec */
    intdos(&r, &r);
    printf("Read-back AH=2Ch:          %02u:%02u:%02u.%02u\n",
           r.h.ch, r.h.cl, r.h.dh, r.h.dl);

    r.h.ah = 0x2A;          /* get date: CX=yr DH=mo DL=dy AL=dow */
    intdos(&r, &r);
    printf("Read-back AH=2Ah:          %04u-%02u-%02u  (dow=%u)\n",
           r.x.cx, r.h.dh, r.h.dl, r.h.al);

    return 0;
}


/*--------------------------------------------------------------------------
 * Pretty-print CLOCK_BUF (raw + decoded).
 *------------------------------------------------------------------------*/
static void dump(void)
{
    int i;
    uint8_t hr;

    printf("Raw : ");
    for (i = 0; i < 8; i++) printf("%02X ", clock_buf[i]);
    printf("\n");

    /* BCD digits print as their face value, no decode needed */
    hr = clock_buf[3] & 0x3F;
    printf("Time: %02X:%02X:%02X.%02X  %02X-%02X-%02X\n",
           hr,
           clock_buf[2] & 0x7F,
           clock_buf[1] & 0x7F,
           clock_buf[0],
           clock_buf[7],
           clock_buf[6] & 0x1F,
           clock_buf[5] & 0x3F);

    printf("Mode: %s\n",
           (clock_buf[3] & 0x80) ? "12-hour" : "24-hour");
    printf("Reg4: %02X  (bit5=OSC, bit4=RST, low3=dow)\n",
           clock_buf[4]);
}


/*--------------------------------------------------------------------------
 * Parse "HH:MM:SS" and "YYYY-MM-DD".  Returns 0 on success.
 *------------------------------------------------------------------------*/
static int parse_set_args(const char *tstr, const char *dstr,
                          uint8_t *hr, uint8_t *mn, uint8_t *sc,
                          uint16_t *yr, uint8_t *mo, uint8_t *dy)
{
    int h, m, s, y, mo_, d;

    if (sscanf(tstr, "%d:%d:%d", &h, &m, &s) != 3) return 1;
    if (sscanf(dstr, "%d-%d-%d", &y, &mo_, &d) != 3) return 1;

    if (h < 0 || h > 23 || m < 0 || m > 59 || s < 0 || s > 59) return 1;
    if (y < 1980 || y > 2079 || mo_ < 1 || mo_ > 12 || d < 1 || d > 31) return 1;

    *hr = (uint8_t)h; *mn = (uint8_t)m; *sc = (uint8_t)s;
    *yr = (uint16_t)y; *mo = (uint8_t)mo_; *dy = (uint8_t)d;
    return 0;
}


static void usage(void)
{
    printf("Usage:\n");
    printf("  vclktest                          read chip and dump\n");
    printf("  vclktest sync                     read chip and set DOS time/date\n");
    printf("                                    (put this in AUTOEXEC.BAT)\n");
    printf("  vclktest set                      write current DOS time to chip\n");
    printf("  vclktest set HH:MM:SS YYYY-MM-DD  write explicit time to chip\n");
}


int main(int argc, char *argv[])
{
    int writing  = 0;
    int syncing  = 0;

    printf("VCLKTEST - DS1315 Phantom Time Chip tool\n");

    if (argc > 1) {
        if (strcmp(argv[1], "sync") == 0) {
            syncing = 1;
        } else if (strcmp(argv[1], "set") == 0) {
            if (argc == 2) {
                from_dos_clock();
                writing = 1;
            } else if (argc == 4) {
                uint8_t  hr, mn, sc, mo, dy, dow;
                uint16_t yr;
                if (parse_set_args(argv[2], argv[3],
                                   &hr, &mn, &sc, &yr, &mo, &dy)) {
                    fprintf(stderr, "vclktest: bad arguments\n");
                    usage();
                    return 1;
                }
                dow = dow_for(yr, mo, dy);
                compose_buf(hr, mn, sc, 0, yr, mo, dy, dow);
                writing = 1;
            } else {
                usage();
                return 1;
            }
        } else {
            usage();
            return (strcmp(argv[1], "help") == 0) ? 0 : 1;
        }
    }

    if (writing) {
        write_ds1315();
        printf("Wrote DS1315.  Reading back:\n");
    }

    read_ds1315();
    dump();

    if (syncing) {
        return sync_to_dos();
    }
    return 0;
}
