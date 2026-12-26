#ifndef JBN_SFO_PARSER_H
#define JBN_SFO_PARSER_H

#include <stddef.h>
#include <stdint.h>

/*
 * Minimal PS4/PS5 SFO (param.sfo) parser.
 *
 * SFO (System File Object) is a binary key-value format used by PlayStation
 * to store metadata such as TITLE_ID, TITLE, APP_VER, etc. Located at
 * /app0/sce_sys/param.sfo inside each game's sandbox.
 *
 * Binary layout:
 *   Header (20 bytes):
 *     magic        u32  = 0x00505346 ("\0PSF")
 *     version      u32  = 0x00000101 (1.1)
 *     key_offset   u32  offset to key table from start of file
 *     data_offset  u32  offset to data table from start of file
 *     entry_count  u32  number of index entries
 *
 *   Index table (entry_count * 16 bytes):
 *     key_off      u16  offset into key table
 *     data_fmt     u16  0x0204 = UTF-8 string, 0x0404 = uint32
 *     data_len     u32  actual data length
 *     data_maxlen  u32  maximum data length (padded)
 *     data_off     u32  offset into data table
 *
 *   Key table: null-terminated ASCII strings, back to back
 *   Data table: values, aligned and padded to data_maxlen
 */

#define SFO_MAGIC       0x00505346u
#define SFO_FMT_STRING  0x0204u
#define SFO_FMT_UINT32  0x0404u

#define SFO_TITLE_ID_MAX  16  /* CUSA/PPSA IDs are 9 chars + null */

typedef struct sfo_header {
    uint32_t magic;
    uint32_t version;
    uint32_t key_offset;
    uint32_t data_offset;
    uint32_t entry_count;
} sfo_header_t;

typedef struct sfo_entry {
    uint16_t key_off;
    uint16_t data_fmt;
    uint32_t data_len;
    uint32_t data_maxlen;
    uint32_t data_off;
} sfo_entry_t;

/*
 * Extract TITLE_ID from an SFO file.
 *
 * path:     path to param.sfo (e.g. "/app0/sce_sys/param.sfo")
 * out_id:   buffer to receive the null-terminated title ID string
 * out_len:  size of out_id buffer (must be >= SFO_TITLE_ID_MAX)
 *
 * Returns 0 on success, -1 on error (file not found, bad format, no TITLE_ID).
 */
int sfo_read_title_id(const char *path, char *out_id, size_t out_len);

/*
 * Extract a named string value from an SFO file.
 *
 * path:     path to param.sfo
 * key:      key name to look up (e.g. "TITLE_ID", "TITLE", "APP_VER")
 * out_val:  buffer to receive the null-terminated string value
 * out_len:  size of out_val buffer
 *
 * Returns 0 on success, -1 on error.
 */
int sfo_read_string(const char *path, const char *key,
                    char *out_val, size_t out_len);

#endif
