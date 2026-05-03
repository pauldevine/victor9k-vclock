#==============================================================================
# Makefile for the Victor 9000 DS1315 driver and diagnostic.
#
# Modeled on Eduardo Casino's Open Watcom DOS device-driver template
# (as adapted in ~/projects/user_port_v9k/victor9k/src/makefile).
#
# Build:
#       source ~/projects/open-watcom-v2/mysetvars.sh
#       wmake               # build everything
#       wmake clean         # remove build artifacts
#       wmake vclock.sys    # just the device driver
#       wmake vclktest.exe  # just the diagnostic
#
# Targets DOS / 8086 real mode -- the Watcom toolchain is a cross-compiler
# so the host can be macOS, Linux, or DOS itself.
#==============================================================================

CC      = wcc
AS      = wasm
LD      = wlink
CL      = wcl
RM      = rm -f

WATCOM_INC = $(%WATCOM)/h

# ---- compile flags ----------------------------------------------------------
# -0       8086 instruction set
# -bt=dos  DOS target
# -ms      small memory model (CS, DS=SS in same group)
# -q       quiet
# -s       no stack-overflow checks
# -osh     optimize for size, harmless math transforms
# -w4      warning level 4
# -za99    C99
CFLAGS_DRV = -0 -bt=dos -ms -q -s -osh -w4 -za99 -I$(WATCOM_INC)

# Diagnostic .EXE: same model, but bring in the C runtime via wcl.
CFLAGS_EXE = -bcl=dos -0 -ms -q -ot -w4 -za99 -I$(WATCOM_INC)

# ---- assembler flags --------------------------------------------------------
ASFLAGS = -bt=DOS -zq -mt -0

# ---- linker flags for the SYS file ------------------------------------------
# The ORDER directive guarantees the device header lands at offset 0.
# DISABLE 1014 silences the "no stack segment" warning (correct for a driver).
LDFLAGS = SYSTEM dos &
          ORDER clname HEADER clname CODE clname DATA clname BSS clname INIT &
          DISABLE 1014 &
          OPTION QUIET, STATICS, MAP=vclock.map &
          LIBPATH $(%WATCOM)/lib286/dos LIBRARY clibs.lib

DRV_OBJS = vcstart.obj vclock.obj

# Debug-build flags: produce vclkdbg.sys whose buf_to_dos returns a sentinel
# date and dos_to_buf is a no-op, so we can tell at a glance whether DOS is
# even calling our driver for AH=2A/2C.
CFLAGS_DBG = $(CFLAGS_DRV) -DDRIVER_DEBUG_SENTINEL
DBG_OBJS = vcstart.obj vclkdbg.obj

# =============================================================================
all : vclock.sys vclkdbg.sys vclktest.exe devdump.exe vclkreg.exe .SYMBOLIC

clean : .SYMBOLIC
        $(RM) $(DRV_OBJS) vclock.sys vclock.map &
              $(DBG_OBJS) vclkdbg.sys vclkdbg.map &
              vclktest.obj vclktest.exe vclktest.map &
              devdump.obj  devdump.exe  devdump.map  &
              vclkreg.obj  vclkreg.exe  vclkreg.map  *.err

# ---- VCLOCK.SYS (CLOCK$ device driver) --------------------------------------
vclock.sys : $(DRV_OBJS)
        $(LD) $(LDFLAGS) NAME $@ FILE {$(DRV_OBJS)}

# ---- VCLKDBG.SYS (sentinel build of the same driver) ------------------------
vclkdbg.obj : vclock.c
        $(CC) $(CFLAGS_DBG) -fo=$@ vclock.c

vclkdbg.sys : $(DBG_OBJS)
        $(LD) SYSTEM dos &
              ORDER clname HEADER clname CODE clname DATA clname BSS clname INIT &
              DISABLE 1014 &
              OPTION QUIET, STATICS, MAP=vclkdbg.map &
              LIBPATH $(%WATCOM)/lib286/dos LIBRARY clibs.lib &
              NAME $@ FILE {$(DBG_OBJS)}

# ---- VCLKTEST.EXE (standalone diagnostic) -----------------------------------
vclktest.exe : vclktest.c
        $(CL) $(CFLAGS_EXE) -fe=$@ vclktest.c

# ---- DEVDUMP.EXE (device-chain / SYSI_CLOCK inspector) ----------------------
devdump.exe : devdump.c
        $(CL) $(CFLAGS_EXE) -fe=$@ devdump.c

# ---- VCLKREG.EXE (Victor IOCTL-12 clock registration) -----------------------
vclkreg.exe : vclkreg.c
        $(CL) $(CFLAGS_EXE) -fe=$@ vclkreg.c

# ---- inference rules --------------------------------------------------------
.asm.obj : .AUTODEPEND
        $(AS) $(ASFLAGS) -fo=$@ $<

.c.obj : .AUTODEPEND
        $(CC) $(CFLAGS_DRV) -fo=$@ $<
