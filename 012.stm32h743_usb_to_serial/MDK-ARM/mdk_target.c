/*
 * mdk_target.c - ARMCC / ARMCLANG semihosting suppression for Keil MDK-ARM.
 *
 * WHY THIS FILE MUST STAY IN THE uvprojx (Application/User/Core group):
 *   app/lwip/arch/cc.h defines LWIP_PLATFORM_ASSERT as an active printf(...)
 *   call. Without semihosting suppression ARMCLANG links the C-library
 *   semihosting backend, and that printf reaches _sys_open/_sys_write which
 *   execute a BKPT instruction -> the CPU stops dead at run time (the build
 *   itself still reports 0 errors). Keep this file, always.
 *
 * GCC does not need it: app/syscalls.c supplies a strong _write() there.
 */

#include <stdio.h>

#if defined(__CC_ARM)
/* ---- ARMCC 5 (AC5) ---- */
#pragma import(__use_no_semihosting)

struct __FILE
{
	int handle;
};
#else
/* ---- ARMCLANG (AC6) ----
 * These two declarations are UNCONDITIONAL on purpose.  They used to sit behind
 * `#if !defined(__OPTIMIZE__)`, which silently skipped them in every optimised
 * build (__OPTIMIZE__ is defined from -O1 upwards) - so the suppression was
 * switched off exactly in the Release image that ships.
 *
 * It is latent today: this firmware calls no stdio, so the C library never
 * pulls the semihosting backend in and `fromelf --text -s` shows no
 * _sys_open/_sys_write.  The moment a printf()/fopen() appears, that backend
 * gets linked and its first call executes a BKPT - the CPU stops dead while
 * the build still reports 0 errors.  Keeping the declaration unconditional
 * removes that trap.
 *
 * __ARM_use_no_argv also has to be declared here: ARMCLANG 6.14 does not emit
 * the weak symbol itself, so without it the linker reports
 *   "Undefined symbol __ARM_use_no_argv (referred from mdk_target.o)".
 */
__asm(".global __use_no_semihosting");

__asm(".global __ARM_use_no_argv");

#endif

FILE __stdout;     
void _sys_exit(int x) 
{ 
	x = x; 
}

void _ttywrch(int ch)
{
    ch = ch;
}
