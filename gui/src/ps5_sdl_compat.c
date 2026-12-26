/*
 * Stub implementations for symbols required by libSDL2.a on PS5
 * that are not provided by the PS5 payload SDK.
 *
 * - hid_* functions: FreeBSD libusbhid, used by SDL2's BSD joystick backend.
 *   The PS5 joystick backend (scePad) is used at runtime instead, so these
 *   stubs are only needed to satisfy the linker.
 *
 * - wcs* functions: wide-character helpers that FreeBSD libc provides but
 *   the PS5 SDK libc does not expose.
 */

#ifdef __PS5__

#include <stddef.h>
#include <wctype.h>

/* ---- libusbhid stubs -------------------------------------------------- */

typedef struct report_desc *report_desc_t;
typedef struct hid_data   *hid_data_t;
typedef struct hid_item    hid_item_t;

int hid_init(void *data, int len) {
    (void)data; (void)len;
    return -1;
}

report_desc_t hid_get_report_desc(int fd) {
    (void)fd;
    return NULL;
}

int hid_get_report_id(int fd) {
    (void)fd;
    return -1;
}

void hid_dispose_report_desc(report_desc_t r) {
    (void)r;
}

hid_data_t hid_start_parse(report_desc_t r, int kind, int id) {
    (void)r; (void)kind; (void)id;
    return NULL;
}

int hid_get_item(hid_data_t d, hid_item_t *item) {
    (void)d; (void)item;
    return 0;
}

int hid_get_data(const void *buf, const hid_item_t *item) {
    (void)buf; (void)item;
    return 0;
}

void hid_end_parse(hid_data_t d) {
    (void)d;
}

int hid_report_size(report_desc_t r, int kind, int id) {
    (void)r; (void)kind; (void)id;
    return 0;
}

/* ---- missing wchar stubs ----------------------------------------------- */

int wcscasecmp(const wchar_t *s1, const wchar_t *s2) {
    while (*s1 && *s2) {
        wchar_t c1 = towlower(*s1);
        wchar_t c2 = towlower(*s2);
        if (c1 != c2) return (int)(c1 - c2);
        s1++; s2++;
    }
    return (int)(towlower(*s1) - towlower(*s2));
}

int wcsncasecmp(const wchar_t *s1, const wchar_t *s2, size_t n) {
    while (n-- && *s1 && *s2) {
        wchar_t c1 = towlower(*s1);
        wchar_t c2 = towlower(*s2);
        if (c1 != c2) return (int)(c1 - c2);
        s1++; s2++;
    }
    if (n == (size_t)-1) return 0;
    return (int)(towlower(*s1) - towlower(*s2));
}

size_t wcslcat(wchar_t *dst, const wchar_t *src, size_t siz) {
    wchar_t *d = dst;
    const wchar_t *s = src;
    size_t n = siz;
    size_t dlen;

    while (n-- && *d) d++;
    dlen = (size_t)(d - dst);
    n = siz - dlen;
    if (n == 0) {
        while (*s++) ;
        return dlen + (size_t)(s - src - 1);
    }
    while (*s) {
        if (n != 1) { *d++ = *s; n--; }
        s++;
    }
    *d = L'\0';
    return dlen + (size_t)(s - src);
}

size_t wcslcpy(wchar_t *dst, const wchar_t *src, size_t siz) {
    wchar_t *d = dst;
    const wchar_t *s = src;
    size_t n = siz;

    if (n != 0) {
        while (--n != 0) {
            if ((*d++ = *s++) == L'\0') break;
        }
    }
    if (n == 0) {
        if (siz != 0) *d = L'\0';
        while (*s++) ;
    }
    return (size_t)(s - src - 1);
}

#endif /* __PS5__ */
