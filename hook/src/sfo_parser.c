#include "sfo_parser.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * SFO parser implementation.
 *
 * Reads the binary SFO format used by PS4/PS5 for game metadata.
 * All multi-byte fields are little-endian, which matches x86_64 natively.
 */

/* Read a little-endian uint16 from a byte buffer */
static uint16_t read_le16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

/* Read a little-endian uint32 from a byte buffer */
static uint32_t read_le32(const uint8_t *p)
{
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

/*
 * Parse the SFO header from raw bytes.
 * Returns 0 on success, -1 if the buffer is too small or magic is wrong.
 */
static int sfo_parse_header(const uint8_t *buf, size_t buf_len,
                            sfo_header_t *hdr)
{
    if (buf_len < 20)
        return -1;

    hdr->magic       = read_le32(buf + 0);
    hdr->version     = read_le32(buf + 4);
    hdr->key_offset  = read_le32(buf + 8);
    hdr->data_offset = read_le32(buf + 12);
    hdr->entry_count = read_le32(buf + 16);

    if (hdr->magic != SFO_MAGIC)
        return -1;

    return 0;
}

/*
 * Parse a single index table entry at the given position.
 * Each entry is 16 bytes.
 */
static int sfo_parse_entry(const uint8_t *buf, size_t buf_len,
                           uint32_t index, sfo_entry_t *entry)
{
    /* Index table starts at offset 20, each entry is 16 bytes */
    size_t offset = 20 + (size_t)index * 16;
    if (offset + 16 > buf_len)
        return -1;

    entry->key_off     = read_le16(buf + offset + 0);
    entry->data_fmt    = read_le16(buf + offset + 2);
    entry->data_len    = read_le32(buf + offset + 4);
    entry->data_maxlen = read_le32(buf + offset + 8);
    entry->data_off    = read_le32(buf + offset + 12);

    return 0;
}

/*
 * Read a file entirely into a malloc'd buffer.
 * Sets *out_len to the file size. Caller must free the returned pointer.
 * Returns NULL on failure.
 */
static uint8_t *read_file(const char *path, size_t *out_len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;

    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }

    long len = ftell(f);
    if (len <= 0 || len > 1024 * 1024) { /* SFO files are small; cap at 1 MB */
        fclose(f);
        return NULL;
    }

    rewind(f);

    uint8_t *buf = (uint8_t *)malloc((size_t)len);
    if (!buf) {
        fclose(f);
        return NULL;
    }

    size_t nread = fread(buf, 1, (size_t)len, f);
    fclose(f);

    if (nread != (size_t)len) {
        free(buf);
        return NULL;
    }

    *out_len = (size_t)len;
    return buf;
}

int sfo_read_string(const char *path, const char *key,
                    char *out_val, size_t out_len)
{
    if (!path || !key || !out_val || out_len == 0)
        return -1;

    size_t buf_len = 0;
    uint8_t *buf = read_file(path, &buf_len);
    if (!buf)
        return -1;

    sfo_header_t hdr;
    if (sfo_parse_header(buf, buf_len, &hdr) != 0) {
        free(buf);
        return -1;
    }

    /* Sanity-check: entry count shouldn't be absurd */
    if (hdr.entry_count > 256) {
        free(buf);
        return -1;
    }

    int found = -1;

    for (uint32_t i = 0; i < hdr.entry_count; i++) {
        sfo_entry_t entry;
        if (sfo_parse_entry(buf, buf_len, i, &entry) != 0)
            continue;

        /* Resolve the key string from the key table */
        size_t key_abs = (size_t)hdr.key_offset + entry.key_off;
        if (key_abs >= buf_len)
            continue;

        const char *entry_key = (const char *)(buf + key_abs);

        /* Ensure the key string is null-terminated within the buffer */
        size_t max_key_len = buf_len - key_abs;
        size_t key_len = strnlen(entry_key, max_key_len);
        if (key_len == max_key_len)
            continue; /* No null terminator found */

        if (strcmp(entry_key, key) != 0)
            continue;

        /* Found the key. Only handle string format. */
        if (entry.data_fmt != SFO_FMT_STRING)
            break;

        /* Resolve the data value from the data table */
        size_t data_abs = (size_t)hdr.data_offset + entry.data_off;
        if (data_abs + entry.data_len > buf_len)
            break;

        /* data_len includes the null terminator for strings */
        size_t copy_len = entry.data_len;
        if (copy_len > out_len)
            copy_len = out_len;

        memcpy(out_val, buf + data_abs, copy_len);

        /* Ensure null termination */
        if (copy_len > 0)
            out_val[copy_len - 1] = '\0';
        else
            out_val[0] = '\0';

        found = 0;
        break;
    }

    free(buf);
    return found;
}

int sfo_read_title_id(const char *path, char *out_id, size_t out_len)
{
    return sfo_read_string(path, "TITLE_ID", out_id, out_len);
}
