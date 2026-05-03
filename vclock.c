/*
 * vclock.c  --  CLOCK$ device driver for the Victor 9000 RAM/Clock board
 *               (Maxim DS1315-5+ Phantom Time Chip).  Open Watcom v2 C,
 *               16-bit, real-mode DOS, small memory model.
 *
 * Pair this with vcstart.asm (which holds the device header at offset 0
 * and the DGROUP / segment definitions).  Build via the Makefile.
 *
 * Hardware
 * --------
 *   - Any CPU access in 80000h-CFFFFh is a DS1315 cycle (the chip has no
 *     address bus); only data bus bit 0 (DQ0) is wired to D/Q.
 *   - During pattern recognition CEO follows CEI, so the underlying SRAM
 *     is also being written; we save and restore the stomped byte.
 *   - During the 64-cycle data transfer CEO is held inactive; SRAM is off
 *     and reads come from the DS1315 on DQ0 only (DQ1..DQ7 float - we mask).
 */

#include <stdint.h>
#include <stddef.h>
#include <i86.h>            /* MK_FP, _disable, _enable, REGS, intdosx */
#include <dos.h>

#define DS_SEG          0x8000
#define DS_OFF          0x0000


/*--------------------------------------------------------------------------
 * DOS device-driver request header (DOS 2.x, character device).  We only
 * touch the fields we care about.  +14 is the transfer address for cmd
 * 4/8/9 (read/write); for cmd 0 (INIT) it overlays the break-address that
 * we hand back to DOS.
 *------------------------------------------------------------------------*/
#pragma pack(push, 1)
typedef struct {
    uint8_t        length;              /* +0  size of this header        */
    uint8_t        unit;                /* +1  unit code                  */
    uint8_t        command;             /* +2  command code               */
    uint16_t       status;              /* +3  status word (return)       */
    uint8_t        reserved[8];         /* +5..12                         */
    uint8_t        media;               /* +13                            */
    void __far    *xfer;                /* +14 transfer / break address   */
    uint16_t       count;               /* +18 byte count                 */
} request_t;

/* DOS CLOCK$ time record (the 6 bytes the driver reads/writes). */
typedef struct {
    uint16_t       days;                /* days since 1980-01-01 */
    uint8_t        minutes;             /* 0..59                 */
    uint8_t        hours;               /* 0..23 (24-hour)       */
    uint8_t        hundredths;          /* 0..99                 */
    uint8_t        seconds;             /* 0..59                 */
} dos_time_t;
#pragma pack(pop)


/*--------------------------------------------------------------------------
 * Constants & state.
 *------------------------------------------------------------------------*/
static const uint8_t pattern[8] = {
    0xC5, 0x3A, 0xA3, 0x5C, 0xC5, 0x3A, 0xA3, 0x5C
};

static const uint16_t month_days[12] = {
      0,  31,  59,  90, 120, 151,
    181, 212, 243, 273, 304, 334
};

static uint8_t  clock_buf[8];                   /* raw DS1315 BCD registers */

static request_t __far *fp_request = NULL;      /* set by DeviceStrategy   */


/*--------------------------------------------------------------------------
 * Inline-asm helpers.
 *------------------------------------------------------------------------*/

/* Read CS.  Used to fill in the INIT break-address. */
extern __segment getCS(void);
#pragma aux getCS = "mov ax, cs" value [ax];

/* Critical section: PUSHF / CLI returning prior FLAGS in AX, paired with
 * a PUSH/POPF restore.  This is the only safe way to nest a "disable
 * interrupts" region: unconditional STI on exit would clobber the IF
 * state of any caller that already had interrupts disabled (e.g. the
 * driver was entered from inside another ISR via INT 21h).
 *
 * The DS1315 datasheet REQUIRES interrupts to stay off across the entire
 * 1+64+64 = 129-cycle protocol: any read cycle to 80000h-CFFFFh during
 * pattern recognition aborts the sequence and resets the comparison-
 * register pointer.  An unrelated ISR touching that region (even a stray
 * code-fetch if some BIOS code lived there) would corrupt our state. */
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
 * Internal stack.
 *
 * DOS gives a device driver only ~30-50 bytes of stack when it FAR-calls
 * Strategy/Interrupt.  Watcom's compiled function prologues, nested helper
 * calls (read_ds1315 -> bit-bang loops -> buf_to_dos -> BCD2BIN/calendar
 * math), and even printf-style INT 21h sequences blow through that easily,
 * silently overflowing into whatever happens to live below DOS's SP --
 * commonly DOS's own time-of-day storage and our own static buffers.
 *
 * The fix: at the top of DeviceInterrupt, save DOS's SS:SP and switch to
 * a 1 KB stack of our own.  Restore on the way out.  Same pattern Eduardo
 * Casino uses in the user_port_v9k template.  CS == DS in our small-model
 * layout (everything's in DGROUP) so [cs:label] and [ds:label] hit the
 * same memory; the asm uses [cs:...] so it works even before loadds runs.
 *------------------------------------------------------------------------*/
#define DRIVER_STACK_SIZE 1024

static uint8_t  our_stack[DRIVER_STACK_SIZE];
uint8_t        *stack_top = our_stack + DRIVER_STACK_SIZE; /* grows down */
uint32_t        dos_stack;                                 /* saved SS:SP */
uint16_t        saved_iflag;                               /* IF across swap */

/* DS=DGROUP setup, the relocation-free way.
 *
 * Watcom's `loadds` pragma emits `mov ax, DGROUP:CONST; mov ds, ax`, which
 * relies on a load-time segment relocation. The DOS .EXE loader processes
 * those relocations; the .SYS device-driver loader does NOT (verified
 * against this driver: the linker's reloc table at MZ+0x20 stays as bytes
 * `b8 00 00` in memory after load, so DS becomes 0). Eduardo Casino's
 * user_port_v9k template avoids loadds for the same reason and uses an
 * explicit `push cs; pop ds` instead -- which is just two opcode bytes,
 * with no segment immediate to relocate. Match that pattern. */
extern void enter_ds(void);
#pragma aux enter_ds =                                  \
    "push ds"                                           \
    "push cs"                                           \
    "pop  ds";

extern void leave_ds(void);
#pragma aux leave_ds =                                  \
    "pop  ds";

/* CLI is required around the SS:SP write (otherwise an interrupt taken with
 * inconsistent SS:SP would push to a random address), but the prior caller's
 * IF state must be preserved -- DOS may have entered us with interrupts off,
 * and an unconditional STI on exit would clobber that. Strategy: stash FLAGS
 * to a memory variable (NOT the stack -- we're about to switch stacks),
 * disable, swap, then push/popf the saved value back on the new stack.
 *
 * The DS swap is folded in here too: caller's DS is saved on OUR stack
 * (after the SS:SP swap, before re-enabling interrupts), then DS is set to
 * CS so the function body can access static data via DS-relative loads. */
extern void switch_stack(void);
#pragma aux switch_stack =                              \
    "pushf"                                             \
    "pop  word ptr [cs:saved_iflag]"                    \
    "cli"                                               \
    "mov  word ptr [cs:dos_stack],   sp"                \
    "mov  word ptr [cs:dos_stack+2], ss"                \
    "push cs"                                           \
    "pop  ss"                                           \
    "mov  sp, word ptr [cs:stack_top]"                  \
    "push ds"                                           \
    "push cs"                                           \
    "pop  ds"                                           \
    "push word ptr [cs:saved_iflag]"                    \
    "popf";

extern void restore_stack(void);
#pragma aux restore_stack =                             \
    "pushf"                                             \
    "pop  word ptr [cs:saved_iflag]"                    \
    "cli"                                               \
    "pop  ds"                                           \
    "mov  sp, word ptr [cs:dos_stack]"                  \
    "mov  ss, word ptr [cs:dos_stack+2]"                \
    "push word ptr [cs:saved_iflag]"                    \
    "popf";

/* Start of the (currently empty) _INIT segment, defined by vcstart.asm.
   Linker order is HEADER -> CODE -> DATA -> BSS -> INIT, so &transient_data
   is the lowest address DOS may discard after INIT returns -- exactly the
   "end of resident" marker we hand back to DOS. */
extern void *transient_data;


/*==========================================================================
 * Bit-banging the DS1315
 *
 * CRITICAL placement constraint: the entire driver -- both code AND data --
 * must be loaded outside 0x80000-0xCFFFF. The DS1315 sees every CPU bus
 * cycle in that region (instruction fetches, DS-relative data reads, and
 * stack pushes alike) and uses them to drive its 64-cycle pattern-recognition
 * state machine. Any access in the chip region between successive
 * pattern-bit writes resets the comparison register before we finish the
 * magic pattern -- the chip never enters transfer mode and reads return
 * DQ0=0 indefinitely (clock_buf comes back all zeros).
 *
 * On the Victor 9000, DOS allocates resident drivers descending from just
 * below the BIOS data area (around 0xD8000) toward low memory, so a driver
 * loaded LATE in CONFIG.SYS lands inside 0x80000-0xCFFFF. Loading
 * VCLOCK.SYS as the FIRST `device=` line puts it just below the BIOS, at
 * a segment >= 0xD000, where instruction fetches and DGROUP-relative
 * loads do not hit the chip.
 *
 * INIT (cmd 0) verifies our load segment and refuses to install with a
 * clear error message if we landed inside the chip region. We can't fix
 * the placement at runtime: AH=48h (allocate memory) is documented as
 * unsafe during driver INIT (only AH=01-0Ch, 1Ah, 25h, 30h, 35h are
 * guaranteed available), and self-relocation would require modifying
 * DOS's view of our device header in ways DOS doesn't support. Refusing
 * to install gives the user actionable feedback at boot time.
 *========================================================================*/

static void read_ds1315(void)
{
    volatile uint8_t __far *p;
    unsigned flags;
    uint8_t saved, b, acc;
    int i, j;

    p = (volatile uint8_t __far *)MK_FP(DS_SEG, DS_OFF);

    flags = save_flags_cli();           /* PUSHF; CLI -- preserve caller's IF */

    saved = *p;                         /* save SRAM byte we'll stomp */
    (void)*p;                           /* reset comparison-register pointer */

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
            if (*p & 1) acc |= 0x80;    /* DQ1..7 are float garbage */
        }
        clock_buf[i] = acc;
    }

    *p = saved;                         /* restore SRAM */

    restore_flags(flags);               /* PUSH/POPF -- IF back to whatever */
}

static void write_ds1315(void)
{
    volatile uint8_t __far *p;
    unsigned flags;
    uint8_t saved, b;
    int i, j;

    p = (volatile uint8_t __far *)MK_FP(DS_SEG, DS_OFF);

    flags = save_flags_cli();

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


/*==========================================================================
 * BCD <-> binary, calendar math
 *========================================================================*/

#define BCD2BIN(b)      ((uint8_t)((((b) >> 4) * 10) + ((b) & 0x0F)))
#define BIN2BCD(n)      ((uint8_t)((((n) / 10) << 4) | ((n) % 10)))

static int bcd_valid(uint8_t b)
{
    return ((b & 0x0F) <= 9) && (((b >> 4) & 0x0F) <= 9);
}

/* Days since 1980-01-01.  Valid 1980..2099; leap rule: yo % 4 == 0. */
static uint16_t ymd_to_days(uint8_t yo, uint8_t mo, uint8_t dy)
{
    uint16_t d;

    d  = (uint16_t)yo * 365u;
    d += (uint16_t)((yo + 3) / 4);
    d += month_days[mo - 1];
    if (((yo & 3) == 0) && (mo > 2))
        d += 1;
    d += (uint16_t)(dy - 1);
    return d;
}

static void days_to_ymd(uint16_t days,
                        uint8_t *yo, uint8_t *mo, uint8_t *dy)
{
    uint16_t y = 0;
    uint16_t diy;
    int m;

    for (;;) {
        diy = ((y & 3) == 0) ? 366 : 365;
        if (days < diy) break;
        days -= diy;
        y++;
    }
    *yo = (uint8_t)y;

    if ((y & 3) == 0) {
        if (days == 59) { *mo = 2; *dy = 29; return; }
        if (days >  59) days--;
    }

    for (m = 12; m >= 1; m--) {
        if (days >= month_days[m - 1]) {
            *mo = (uint8_t)m;
            *dy = (uint8_t)(days - month_days[m - 1] + 1);
            return;
        }
    }
}


/*==========================================================================
 * CLOCK_BUF (raw DS1315) <-> DOS CLOCK$ time record
 *========================================================================*/

static void buf_to_dos(dos_time_t __far *t)
{
#ifdef DRIVER_DEBUG_SENTINEL
    /* Diagnostic. read_ds1315() has just been called -- if it actually
     * read the chip in driver context, clock_buf[1..7] hold BCD time/date
     * bytes (per the user's standalone vclktest dump, which proves the
     * chip is alive). We expose those bytes through DOS's time/date fields
     * so they show up directly in TIME/DATE output:
     *
     *   DATE field carries clock_buf[6] (BCD month) and clock_buf[5] (day).
     *   TIME hours = clock_buf[3] & 0x1F (BCD hours, low 5 bits)
     *   TIME minutes = clock_buf[2] & 0x7F (BCD minutes)
     *   TIME seconds = clock_buf[1] & 0x7F (BCD seconds)
     *   TIME hundredths = clock_buf[0] (BCD hundredths)
     *
     * Decode: DOS interprets these as decimal, but they were written as
     * BCD. So if the chip held 26-05-03 10:42:24.65 (your last standalone
     * dump), DOS will display:
     *   TIME 0x10:0x42:0x24.0x65 = "16:66:36.101" -- DOS may clamp invalid
     *   ranges, but ANY non-zero values mean read_ds1315 reached the chip.
     *   All zeros = read_ds1315 ran but produced an empty buffer.
     *
     * If non-zero: the bug is in buf_to_dos's BCD validation (probably
     * on a byte that's actually valid but the predicate rejects).
     * If all zero: read_ds1315 itself isn't reading the chip in driver
     * context (DGROUP issue, segment override, MK_FP, or interrupt
     * shadowing). */
    uint16_t days_marker = ((uint16_t)clock_buf[6] << 8) | clock_buf[5];
    t->days       = days_marker;
    t->minutes    = clock_buf[2] & 0x7F;
    t->hours      = clock_buf[3] & 0x1F;
    t->hundredths = clock_buf[0];
    t->seconds    = clock_buf[1] & 0x7F;
    return;
#else
    uint8_t b, hr, yr_bcd, yo, mo, dy;

    /* Sanity: invalid BCD or out-of-range -> hand DOS the 1980 epoch. */
    b = clock_buf[1] & 0x7F;
    if (!bcd_valid(b) || (b & 0xF0) >= 0x60) goto bad;
    b = clock_buf[2] & 0x7F;
    if (!bcd_valid(b) || (b & 0xF0) >= 0x60) goto bad;

    t->seconds    = BCD2BIN(clock_buf[1] & 0x7F);
    t->hundredths = BCD2BIN(clock_buf[0]);
    t->minutes    = BCD2BIN(clock_buf[2] & 0x7F);

    b = clock_buf[3];
    if (b & 0x80) {
        /* 12-hour: bits 4..0 = 1..12 BCD, bit5 = PM */
        hr = BCD2BIN(b & 0x1F);
        if (b & 0x20) {
            if (hr != 12) hr = (uint8_t)(hr + 12);
        } else {
            if (hr == 12) hr = 0;
        }
    } else {
        /* 24-hour: bits 4..0 = 0..19 BCD, bit5 = +20 */
        hr = BCD2BIN(b & 0x1F);
        if (b & 0x20) hr = (uint8_t)(hr + 20);
    }
    t->hours = hr;

    /* Y2K window: BCD year 80..99 -> 1980..1999, 00..79 -> 2000..2079. */
    yr_bcd = BCD2BIN(clock_buf[7]);
    yo = (yr_bcd >= 80) ? (uint8_t)(yr_bcd - 80)
                        : (uint8_t)(yr_bcd + 20);

    mo = BCD2BIN(clock_buf[6] & 0x1F);
    if (mo == 0 || mo > 12) goto bad;

    dy = BCD2BIN(clock_buf[5] & 0x3F);
    if (dy == 0 || dy > 31) goto bad;

    t->days = ymd_to_days(yo, mo, dy);
    return;

bad:
    t->days       = 0;
    t->minutes    = 0;
    t->hours      = 0;
    t->hundredths = 0;
    t->seconds    = 0;
#endif /* !DRIVER_DEBUG_SENTINEL */
}

static void dos_to_buf(const dos_time_t __far *t)
{
#ifdef DRIVER_DEBUG_SENTINEL
    /* Sentinel build: don't touch the chip while diagnosing. */
    (void)t;
    return;
#else
    uint8_t yo, mo, dy, h, yr;

    clock_buf[0] = BIN2BCD(t->hundredths);
    clock_buf[1] = BIN2BCD(t->seconds);
    clock_buf[2] = BIN2BCD(t->minutes);

    h = t->hours;
    if (h >= 20) clock_buf[3] = (uint8_t)(0x20 | BIN2BCD(h - 20));
    else         clock_buf[3] = BIN2BCD(h);

    days_to_ymd(t->days, &yo, &mo, &dy);

    clock_buf[5] = BIN2BCD(dy);
    clock_buf[6] = BIN2BCD(mo);
    yr = (yo < 20) ? (uint8_t)(yo + 80)
                   : (uint8_t)(yo - 20);
    clock_buf[7] = BIN2BCD(yr);

    /* Reg 4: dow (low 3 bits, 1=Sun..7=Sat) | RST=1 (ignore /RST pin) | OSC=0 */
    clock_buf[4] = (uint8_t)((((t->days + 2) % 7) + 1) | 0x10);
#endif /* !DRIVER_DEBUG_SENTINEL */
}


/*==========================================================================
 * INIT-time placement check.
 *
 * Returns 0 if the driver landed in a usable spot (entirely outside the
 * 0x80000-0xCFFFF chip region), nonzero otherwise.
 *========================================================================*/

#define CHIP_BASE     0x80000UL
#define CHIP_LIMIT    0xCFFFFUL
#define DRIVER_RESIDENT_BYTES 0x1000U  /* generous upper bound */

static int placement_is_safe(void)
{
    uint32_t base, last;

    base = ((uint32_t)getCS()) << 4;
    last = base + (uint32_t)DRIVER_RESIDENT_BYTES - 1UL;

    /* Reject if any part of the driver's resident image overlaps the
     * chip region. (Both endpoints inclusive.) */
    if (base <= CHIP_LIMIT && last >= CHIP_BASE) return 0;
    return 1;
}

static void show_placement_error(void)
{
    static const char msg[] =
        "VCLOCK.SYS *INSTALL FAILED*: driver loaded inside the DS1315\r\n"
        "region (0x80000-0xCFFFF). Every CPU bus cycle there is fed to\r\n"
        "the chip's pattern detector, so our own instruction fetches\r\n"
        "would corrupt the bit-bang protocol.\r\n"
        "\r\n"
        "FIX: move 'device=vclock.sys' to be the FIRST device line in\r\n"
        "CONFIG.SYS so DOS allocates VCLOCK at a segment >= 0xD000\r\n"
        "(just below the BIOS, outside the chip region), then reboot.\r\n$";
    union  REGS  r;
    struct SREGS s;

    segread(&s);
    s.ds   = FP_SEG((const char __far *)msg);
    r.x.dx = FP_OFF((const char __far *)msg);
    r.h.ah = 0x09;
    intdosx(&r, &r, &s);
}


/*==========================================================================
 * Sign-on banner (printed once during INIT only).
 *========================================================================*/

static void show_banner(void)
{
    static const char msg[] =
        "VCLOCK.SYS - Victor 9000 DS1315 Phantom Time Chip\r\n"
        "Florian Reitz RAM/Clock board, mapped at 8000:0000\r\n$";
    union  REGS  r;
    struct SREGS s;

    segread(&s);
    s.ds   = FP_SEG((const char __far *)msg);
    r.x.dx = FP_OFF((const char __far *)msg);
    r.h.ah = 0x09;
    intdosx(&r, &r, &s);
}


/*==========================================================================
 * DOS device-driver entry points.
 *
 * DOS calls Strategy FAR with ES:BX -> request header, then later calls
 * Interrupt FAR with no args.  The #pragma aux __parm directives tell
 * Watcom to use the right calling convention (FAR call, args in those
 * specific registers).
 *========================================================================*/

/* DS handling note: NO `loadds` -- see enter_ds() above. Strategy uses an
 * explicit enter_ds()/leave_ds() pair; Interrupt gets DS set by switch_stack
 * (which folds the push-cs/pop-ds in alongside the SS:SP swap). */
void __far DeviceStrategy(request_t __far *req);
#pragma aux DeviceStrategy __parm [__es __bx]

void __far DeviceInterrupt(void);
#pragma aux DeviceInterrupt __parm []

void __far DeviceStrategy(request_t __far *req)
{
    enter_ds();
    fp_request = req;
    leave_ds();
}

void __far DeviceInterrupt(void)
{
    switch_stack();                     /* private stack, see comment above */

    switch (fp_request->command) {
    case 0:                             /* INIT */
        if (!placement_is_safe()) {
            /* Refuse to install: report end-of-resident == load segment
             * offset 0, which DOS treats as "driver failed to install"
             * and unloads. Returns the user to a clean state with a
             * clear error message in the boot output. */
            show_placement_error();
            fp_request->xfer = (void __far *)MK_FP(getCS(), 0);
            fp_request->status = 0x810C;        /* done|err|general failure */
            break;
        }

        /* Tell DOS how much memory to keep resident.  transient_data is
           a label at the start of the _INIT segment in vcstart.asm; the
           linker places _INIT after HEADER/CODE/DATA/BSS so its address
           is exactly the end-of-resident boundary. */
        fp_request->xfer = (void __far *)MK_FP(getCS(), &transient_data);
        show_banner();
        fp_request->status = 0x0100;            /* done, no error */
        break;

    case 4:                             /* INPUT (READ) */
        read_ds1315();
        buf_to_dos((dos_time_t __far *)fp_request->xfer);
        fp_request->status = 0x0100;
        break;

    case 8:                             /* OUTPUT (WRITE) */
    case 9:                             /* OUTPUT WITH VERIFY */
        dos_to_buf((const dos_time_t __far *)fp_request->xfer);
        write_ds1315();
        fp_request->status = 0x0100;
        break;

    default:
        /* MEDIA CHECK / IOCTL / STATUS / FLUSH / etc. -- all NOPs */
        fp_request->status = 0x0100;
        break;
    }

    restore_stack();                    /* back to DOS's stack */
}


