#ifndef JBN_DETOUR_H
#define JBN_DETOUR_H

#include <stdint.h>

/*
 * x86_64 inline function hooking via trampoline detours.
 *
 * Overwrites the first 14 bytes of the target function with:
 *   mov rax, <64-bit address>   ; 48 B8 xx xx xx xx xx xx xx xx (10 bytes)
 *   jmp rax                     ; FF E0 (2 bytes)
 *   [2 bytes NOP padding]       ; 90 90
 *
 * A trampoline is allocated that contains:
 *   [saved original 16 bytes]
 *   jmp <original + 16>
 */

#define JBN_DETOUR_PATCH_SIZE  14
#define JBN_DETOUR_TRAMPOLINE_SIZE 32

typedef struct jbn_detour {
    void    *target;        /* Original function address */
    void    *hook;          /* Replacement function */
    void    *trampoline;    /* Trampoline to call original */
    uint8_t  saved[16];     /* Saved original bytes */
    int      active;
} jbn_detour_t;

/* Install a detour: target is hooked to call hook_fn instead.
 * Returns a trampoline pointer that calls the original function. */
int  jbn_detour_install(jbn_detour_t *d, void *target, void *hook_fn);

/* Remove a detour, restoring original bytes */
int  jbn_detour_remove(jbn_detour_t *d);

/* Get the trampoline (use to call the original function) */
void *jbn_detour_original(const jbn_detour_t *d);

#endif
