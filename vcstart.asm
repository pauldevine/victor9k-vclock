; vcstart.asm  --  Open Watcom startup / device header for VCLOCK.SYS
;
; Modeled on Eduardo Casino's DOS device-driver template.  Defines DGROUP
; with HEADER / _TEXT / _BSS / _INIT so the linker places the 18-byte
; device header at offset 0 of the final binary, ahead of all C-generated
; code and data.  The actual STRATEGY and INTERRUPT entry points live in
; C (vclock.c) and are referenced here as externals.
;
; The _INIT segment is the lowest address that DOS may discard after
; INIT returns; we hand its address back to DOS in r_endaddr.  Even though
; this driver currently has no INIT-only code, having the segment in the
; ORDER directive guarantees a sane "end of resident" marker.
;
; Assemble with:  wasm -bt=DOS -zq -mt -0 vcstart.asm
;
; Linker side:  wlink ... DISABLE 1014 (no stack segment - correct for
;                                       a device driver)

ATTR_CHAR       equ     08000h
ATTR_IOCTL      equ     04000h
ATTR_CLOCK      equ     00008h

; Match the Victor BIOS's built-in CLOCK header (C008h: CHAR+CLOCK+IOCTL).
; Without ATTR_IOCTL set, AH=44h IOCTL traffic to our driver returns an
; error; the standard CLOCK accepts IOCTL, so we should too.
DEVICE_ATTR     equ     ATTR_CHAR or ATTR_CLOCK or ATTR_IOCTL

DGROUP          group   _HEADER, _TEXT, _BSS, _INIT

_BSS    segment word public 'BSS'
_BSS    ends

_TEXT   segment word public 'CODE'
_TEXT   ends

;------------------------------------------------------------------------------
; _INIT segment.  Anything placed here will be discarded after INIT runs.
; transient_data marks the boundary - DOS keeps everything below it.
;------------------------------------------------------------------------------
_INIT   segment word public 'INIT'

        public  _transient_data

_transient_data label near

_INIT   ends

;------------------------------------------------------------------------------
; _HEADER segment.  Must be the FIRST 18 bytes of the loaded image so DOS
; finds the device header at CS:0000.
;------------------------------------------------------------------------------
_HEADER segment word public 'HEADER'

        org     0

_cstart_ label near

        extrn   DeviceStrategy_         : proc
        extrn   DeviceInterrupt_        : proc

        ; --- DOS character-device header ---
        dd      -1                      ; next driver: none
        dw      DEVICE_ATTR             ; 8008h: char + CLOCK
        dw      DeviceStrategy_
        dw      DeviceInterrupt_
        db      'VCLOCK  '              ; 8-char device name, blank-padded
                                        ;   built-in BIOS clock is 'CLOCK   ';
                                        ;   ATTR_CLOCK + a unique name lets
                                        ;   SYSINIT retarget DOSINFO+SYSI_CLOCK
                                        ;   to this header (MSBIOS.ASM:1128 +
                                        ;   SYSINIT1.ASM:1128) without name
                                        ;   collision in device-chain lookups.

_HEADER ends

        end     _cstart_
