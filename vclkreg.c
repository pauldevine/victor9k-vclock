/*
 * vclkreg.c -- register VCLOCK.SYS as Victor MS-DOS 3.1 clock device.
 *
 * Victor's BIOS CLOCK device routes every non-IOCTL request through a pair
 * of far-pointer "pipes" (tim_strat_pipe / tim_int_pipe -- see MSBIOS.ASM
 * lines 433-443 and 661-670). The standard MS-DOS ATTR_CLOCK retargeting
 * of SYSI_CLOCK does NOT redirect those pipes: the Victor kernel goes to
 * the BIOS clock_header directly for AH=2A/2B/2C/2D, regardless of what
 * SYSI_CLOCK points at. Empirically: with VCLOCK.SYS loaded and SYSI_CLOCK
 * pointing at it, "date 05/02/2026" still leaves DOS at 1-01-1980 because
 * the kernel routed the cmd-8 write to the BIOS, not to VCLOCK.
 *
 * The official escape hatch is the BIOS's tim_ioctl_output handler
 * (MSBIOS.ASM:1194-1235): send an IOCTL OUTPUT (cmd 12) to the BIOS CLOCK
 * with a 12-byte registration packet naming a driver in the device chain.
 * The BIOS calls Find_devname to locate that driver, then copies its
 * strat/int entry points and segment into its own tim_strat_pipe /
 * tim_int_pipe -- after which all subsequent non-IOCTL clock calls fan out
 * to that driver instead.
 *
 * Packet layout (MSBIOS.ASM:1185-1191):
 *   +0  word    0012h      ioctl_type (must be 12h or BIOS rejects)
 *   +2  word    status     0 = ok, -1 = name not found in device chain
 *   +4  8       devname    target driver name, 8-char space-padded
 *
 * Run after VCLOCK.SYS has loaded -- typically from AUTOEXEC.BAT.
 */

#include <stdio.h>
#include <stdint.h>
#include <i86.h>
#include <dos.h>
#include <fcntl.h>

static uint8_t pkt[12] = {
    0x12, 0x00,                              /* type = 0x0012 */
    0x00, 0x00,                              /* status (driver fills) */
    'V','C','L','O','C','K',' ',' '          /* target name */
};

int main(void)
{
    union  REGS  r;
    struct SREGS s;
    int          handle;
    unsigned     ret;
    int          i;

    printf("VCLKREG - Register VCLOCK.SYS as Victor MS-DOS clock\n\n");

    /* Open the built-in CLOCK device. Watcom's _dos_open returns 0 on
     * success and writes the handle through the pointer arg. */
    ret = _dos_open("CLOCK", O_RDWR, &handle);
    if (ret != 0) {
        fprintf(stderr, "_dos_open(\"CLOCK\") failed: errno=%u\n", ret);
        fprintf(stderr, "  (try \"CLOCK$\" if the device-chain name has a $)\n");
        return 1;
    }
    printf("Opened CLOCK (handle=%u)\n", handle);

    /* IOCTL OUTPUT: INT 21h AX=4403h, BX=handle, CX=count, DS:DX=buffer. */
    segread(&s);
    r.x.ax = 0x4403;
    r.x.bx = handle;
    r.x.cx = 12;
    r.x.dx = FP_OFF((uint8_t __far *)pkt);
    s.ds   = FP_SEG((uint8_t __far *)pkt);

    printf("Sending IOCTL OUTPUT cmd 12 with packet:\n  ");
    for (i = 0; i < 12; i++) printf("%02X ", pkt[i]);
    printf("\n");

    intdosx(&r, &r, &s);

    if (r.x.cflag) {
        fprintf(stderr, "IOCTL OUTPUT failed: AX=%04X\n", r.x.ax);
        _dos_close(handle);
        return 2;
    }

    printf("IOCTL OUTPUT returned: %u bytes transferred\n", r.x.ax);
    printf("Packet after call:\n  ");
    for (i = 0; i < 12; i++) printf("%02X ", pkt[i]);
    printf("\n");

    /* Status word at +2: 0 = success (BIOS found our name and patched
     * the pipes), 0xFFFF = name not found in device chain. */
    if (pkt[2] == 0x00 && pkt[3] == 0x00) {
        printf("\nSUCCESS: VCLOCK is now the active Victor clock device.\n");
        printf("         The BIOS's tim_strat_pipe / tim_int_pipe now point at it.\n");
        printf("         Verify with devdump, then run TIME or DATE.\n");
        _dos_close(handle);
        return 0;
    }

    if (pkt[2] == 0xFF && pkt[3] == 0xFF) {
        fprintf(stderr,
            "\nFAILED: BIOS Find_devname could not locate 'VCLOCK  ' in the\n"
            "        device chain. Make sure DEVICE=VCLOCK.SYS is in CONFIG.SYS\n"
            "        and the device header name is exactly 8 chars: 'VCLOCK  '.\n");
        _dos_close(handle);
        return 3;
    }

    fprintf(stderr, "\nUnexpected status word: %02X%02X\n", pkt[3], pkt[2]);
    _dos_close(handle);
    return 4;
}
