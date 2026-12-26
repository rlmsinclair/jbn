#include "detour.h"

#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static int make_writable(void *addr, size_t len)
{
    uintptr_t page = (uintptr_t)addr & ~(uintptr_t)(getpagesize() - 1);
    size_t size = (uintptr_t)addr + len - page;
    return mprotect((void *)page, size, PROT_READ | PROT_WRITE | PROT_EXEC);
}

static void write_abs_jmp(uint8_t *buf, void *dest)
{
    /* mov rax, imm64 */
    buf[0] = 0x48;
    buf[1] = 0xB8;
    memcpy(buf + 2, &dest, 8);
    /* jmp rax */
    buf[10] = 0xFF;
    buf[11] = 0xE0;
    /* NOP padding */
    buf[12] = 0x90;
    buf[13] = 0x90;
}

int jbn_detour_install(jbn_detour_t *d, void *target, void *hook_fn)
{
    if (!target || !hook_fn)
        return -1;

    d->target = target;
    d->hook = hook_fn;
    d->active = 0;

    /* Allocate trampoline (executable memory) */
    d->trampoline = mmap(NULL, JBN_DETOUR_TRAMPOLINE_SIZE,
                         PROT_READ | PROT_WRITE | PROT_EXEC,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (d->trampoline == MAP_FAILED)
        return -1;

    /* Save original bytes */
    memcpy(d->saved, target, 16);

    /* Build trampoline: saved bytes + jmp to original+16 */
    memcpy(d->trampoline, d->saved, 16);
    void *resume = (uint8_t *)target + 16;
    write_abs_jmp((uint8_t *)d->trampoline + 16, resume);

    /* Make target writable and patch it */
    if (make_writable(target, JBN_DETOUR_PATCH_SIZE) != 0) {
        munmap(d->trampoline, JBN_DETOUR_TRAMPOLINE_SIZE);
        return -1;
    }

    write_abs_jmp(target, hook_fn);

    d->active = 1;
    return 0;
}

int jbn_detour_remove(jbn_detour_t *d)
{
    if (!d->active)
        return -1;

    if (make_writable(d->target, 16) != 0)
        return -1;

    memcpy(d->target, d->saved, 16);
    d->active = 0;

    if (d->trampoline && d->trampoline != MAP_FAILED) {
        munmap(d->trampoline, JBN_DETOUR_TRAMPOLINE_SIZE);
        d->trampoline = NULL;
    }

    return 0;
}

void *jbn_detour_original(const jbn_detour_t *d)
{
    return d->trampoline;
}
