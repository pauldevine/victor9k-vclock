/*
 * devdump.c -- dump Victor 9000 MS-DOS 3.1 device chain and SYSI_CLOCK.
 *
 * Walks DOS list-of-lists (INT 21h AH=52h), prints the bclock far pointer
 * (= SYSI_CLOCK at LoL+8 -- the CLOCK device the kernel actually invokes
 * for INT 21h AH=2A/2B/2C/2D), and walks every device header in the chain
 * starting at LoL+22h.
 *
 * Used to verify whether VCLOCK.SYS is properly registered as the kernel's
 * clock device after CONFIG.SYS load. Expected output AFTER successful
 * install:
 *   - SYSI_CLOCK -> the segment of vclock.sys, name 'VCLOCK  '
 *   - the chain contains BOTH the BIOS 'CLOCK   ' header AND your
 *     'VCLOCK  ' header (both with the CLOCK attribute bit set)
 *
 * If SYSI_CLOCK still points at 'CLOCK   ', SYSINIT did NOT honor the
 * standard ATTR_CLOCK retargeting -- in which case fall back to the
 * Victor IOCTL-12 mechanism (MSBIOS.ASM:1194-1235).
 *
 * LoL layout (from MSBIOS.ASM Sysinitvar STRUC, lines 286-307):
 *   +00 dd  dpbhead
 *   +04 dd  sft_addr
 *   +08 dd  bclock           <-- SYSI_CLOCK
 *   +0C dd  bcon
 *   +10 dw  maxsec
 *   +12 dd  buffhead
 *   +16 dd  SYSI_CDS
 *   +1A dd  SYSI_FCB
 *   +1E dw  SYSI_KEEP
 *   +20 db  SYSI_NUMIO
 *   +21 db  SYSI_NCDS
 *   +22 dd  devhead          <-- chain head far ptr (matches standard
 *                                MS-DOS 3.x NUL device link offset)
 */

#include <stdio.h>
#include <stdint.h>
#include <i86.h>
#include <dos.h>

#pragma pack(push, 1)
typedef struct {
    uint16_t link_off;
    uint16_t link_seg;
    uint16_t attrib;
    uint16_t strat;
    uint16_t intr;
    uint8_t  name[8];
} dev_t;
#pragma pack(pop)

static void print_name(const uint8_t __far *n)
{
    int i;
    for (i = 0; i < 8; i++) {
        uint8_t c = n[i];
        putchar((c >= 32 && c < 127) ? c : '?');
    }
}

static void describe_attr(uint16_t a)
{
    if (a & 0x8000) {
        printf("CHAR");
        if (a & 0x0001) printf("+STDIN");
        if (a & 0x0002) printf("+STDOUT");
        if (a & 0x0004) printf("+NUL");
        if (a & 0x0008) printf("+CLOCK");
        if (a & 0x0010) printf("+SPECIAL");
        if (a & 0x4000) printf("+IOCTL");
        if (a & 0x2000) printf("+OUT_BUSY");
    } else {
        printf("BLOCK");
        if (a & 0x0800) printf("+OPEN_CLOSE");
        if (a & 0x2000) printf("+NON_IBM");
        if (a & 0x4000) printf("+IOCTL");
    }
}

int main(void)
{
    union  REGS  r;
    struct SREGS s;
    uint8_t __far *lol;
    uint16_t bclock_off, bclock_seg;
    uint16_t devh_off,  devh_seg;
    dev_t __far *p;
    int i;

    printf("DEVDUMP - Victor 9000 device-chain inspector\n\n");

    /* INT 21h AH=52h: get list-of-lists pointer in ES:BX. */
    segread(&s);
    r.h.ah = 0x52;
    intdosx(&r, &r, &s);
    lol = (uint8_t __far *)MK_FP(s.es, r.x.bx);
    printf("DOS list-of-lists at %04X:%04X\n", FP_SEG(lol), FP_OFF(lol));

    /* SYSI_CLOCK / bclock at LoL+8 -- far pointer to the CLOCK device the
     * DOS kernel routes AH=2A/2B/2C/2D through. */
    bclock_off = *(uint16_t __far *)(lol + 8);
    bclock_seg = *(uint16_t __far *)(lol + 10);
    printf("SYSI_CLOCK / bclock  -> %04X:%04X", bclock_seg, bclock_off);
    if (bclock_seg | bclock_off) {
        dev_t __far *clk = (dev_t __far *)MK_FP(bclock_seg, bclock_off);
        printf("  name='");
        print_name(clk->name);
        printf("'  attr=%04X (", clk->attrib);
        describe_attr(clk->attrib);
        printf(")\n");
    } else {
        printf("  (null)\n");
    }
    printf("\n");

    /* Device chain head at LoL+22h (Victor's devhead; same byte offset as
     * the standard MS-DOS 3.x NUL device link, so the walk works on both). */
    devh_off = *(uint16_t __far *)(lol + 0x22);
    devh_seg = *(uint16_t __far *)(lol + 0x24);
    printf("Device chain head    -> %04X:%04X\n\n", devh_seg, devh_off);

    printf("  Address       Name      Attr  Strat Int   Type\n");
    printf("  ------------  --------  ----  ----- ----  ------\n");

    p = (dev_t __far *)MK_FP(devh_seg, devh_off);
    for (i = 0; i < 32; i++) {
        printf("  %04X:%04X     ", FP_SEG(p), FP_OFF(p));
        print_name(p->name);
        printf("  %04X  %04X  %04X  ", p->attrib, p->strat, p->intr);
        describe_attr(p->attrib);
        printf("\n");

        /* If this is the Victor BIOS's built-in CLOCK device, dump the 8
         * trailing bytes (tim_strat_pipe + tim_int_pipe) that come right
         * after the 8-byte name. Per MSBIOS.ASM:433-443, the BIOS lays
         * those out immediately after the device header proper, and they
         * hold the far pointers that pipe non-IOCTL clock calls to the
         * registered driver (or back to the BIOS's own handlers). */
        if (p->name[0] == 'C' && p->name[1] == 'L' &&
            p->name[2] == 'O' && p->name[3] == 'C' &&
            p->name[4] == 'K' && (p->attrib & 0x0008)) {
            uint16_t __far *extra = (uint16_t __far *)((uint8_t __far *)p + 18);
            printf("                tim_strat_pipe -> %04X:%04X\n",
                   extra[1], extra[0]);
            printf("                tim_int_pipe   -> %04X:%04X\n",
                   extra[3], extra[2]);
        }

        if (p->link_off == 0xFFFF && p->link_seg == 0xFFFF) break;
        p = (dev_t __far *)MK_FP(p->link_seg, p->link_off);
    }

    if (i == 32) printf("\n  (chain walk truncated at 32 entries)\n");

    return 0;
}
