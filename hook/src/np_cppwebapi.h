#ifndef JBN_NP_CPPWEBAPI_H
#define JBN_NP_CPPWEBAPI_H

#include <stdint.h>
#include <stddef.h>

/*
 * PS5 CppWebApi matchmaking type definitions.
 *
 * Newer PS5 games (2023+) use sce::Np::CppWebApi::Matchmaking::V1 instead of
 * the older NpMatching2 API. This interface wraps PSN RESTful matchmaking
 * endpoints with a C++ API. The exported functions are C++ mangled names
 * resolved by NID on PS5.
 *
 * Session-based model:
 *   - Sessions replace "rooms" (session_id is a 36-char UUID string)
 *   - Attributes are key-value JSON objects
 *   - Events delivered via registered callback
 *   - Members identified by account ID (uint64_t) rather than slot index
 *
 * We hook these calls and translate them into the same IPC commands the daemon
 * already handles (room_create, room_join, room_search, etc.).
 */

/* Maximum session ID length (UUID format: 8-4-4-4-12 + null) */
#define SCE_NP_CPPWEBAPI_SESSION_ID_MAX 40

/* Maximum session members (matches JBN_MAX_ROOM_MEMBERS) */
#define SCE_NP_CPPWEBAPI_MAX_MEMBERS 16

/* Maximum attribute key/value lengths */
#define SCE_NP_CPPWEBAPI_ATTR_KEY_MAX   64
#define SCE_NP_CPPWEBAPI_ATTR_VALUE_MAX 256

/* Maximum number of attributes per session */
#define SCE_NP_CPPWEBAPI_MAX_ATTRS 16

/* Request handle returned to the caller for async tracking */
typedef int32_t SceNpCppWebApiRequestId;

/* --- Session attribute (key-value pair) --- */
typedef struct SceNpCppWebApiSessionAttr {
    char key[SCE_NP_CPPWEBAPI_ATTR_KEY_MAX];
    char value[SCE_NP_CPPWEBAPI_ATTR_VALUE_MAX];
} SceNpCppWebApiSessionAttr;

/* --- Create session request --- */
typedef struct SceNpCppWebApiCreateSessionRequest {
    uint32_t                     max_members;
    uint32_t                     flag_attr;
    SceNpCppWebApiSessionAttr   *attrs;
    uint32_t                     attr_count;
    const char                  *session_type;    /* e.g. "match", "party" */
    const char                  *session_name;
    int                          joinable;        /* whether session is publicly joinable */
    const void                  *custom_data;
    size_t                       custom_data_len;
} SceNpCppWebApiCreateSessionRequest;

/* --- Create session response (filled by hook) --- */
typedef struct SceNpCppWebApiCreateSessionResponse {
    char     session_id[SCE_NP_CPPWEBAPI_SESSION_ID_MAX];
    uint64_t account_id;   /* creator's account ID */
    int      is_host;
} SceNpCppWebApiCreateSessionResponse;

/* --- Join session request --- */
typedef struct SceNpCppWebApiJoinSessionRequest {
    char  session_id[SCE_NP_CPPWEBAPI_SESSION_ID_MAX];
} SceNpCppWebApiJoinSessionRequest;

/* --- Leave session request --- */
typedef struct SceNpCppWebApiLeaveSessionRequest {
    char  session_id[SCE_NP_CPPWEBAPI_SESSION_ID_MAX];
} SceNpCppWebApiLeaveSessionRequest;

/* --- Delete session request --- */
typedef struct SceNpCppWebApiDeleteSessionRequest {
    char  session_id[SCE_NP_CPPWEBAPI_SESSION_ID_MAX];
} SceNpCppWebApiDeleteSessionRequest;

/* --- Update session request --- */
typedef struct SceNpCppWebApiUpdateSessionRequest {
    char                         session_id[SCE_NP_CPPWEBAPI_SESSION_ID_MAX];
    SceNpCppWebApiSessionAttr   *attrs;
    uint32_t                     attr_count;
    int                          joinable;        /* -1 = don't change */
    uint32_t                     max_members;     /* 0 = don't change */
} SceNpCppWebApiUpdateSessionRequest;

/* --- Get session list (search) request --- */
typedef struct SceNpCppWebApiGetSessionListRequest {
    const char                  *session_type;    /* filter by type */
    SceNpCppWebApiSessionAttr   *filter_attrs;
    uint32_t                     filter_attr_count;
    int32_t                      offset;
    int32_t                      limit;
} SceNpCppWebApiGetSessionListRequest;

/* --- Session list entry returned in search results --- */
typedef struct SceNpCppWebApiSessionListEntry {
    char     session_id[SCE_NP_CPPWEBAPI_SESSION_ID_MAX];
    uint32_t max_members;
    uint32_t cur_members;
    int      joinable;
    char     session_name[128];
} SceNpCppWebApiSessionListEntry;

/* --- Session list response --- */
typedef struct SceNpCppWebApiGetSessionListResponse {
    SceNpCppWebApiSessionListEntry *entries;
    uint32_t                        count;
    uint32_t                        total_count;   /* total matching, may exceed count */
} SceNpCppWebApiGetSessionListResponse;

/* --- Send session message request --- */
typedef struct SceNpCppWebApiSendSessionMessageRequest {
    char         session_id[SCE_NP_CPPWEBAPI_SESSION_ID_MAX];
    const void  *data;
    size_t       data_len;
    uint64_t    *dst_account_ids;    /* NULL = broadcast to all members */
    uint32_t     dst_count;
} SceNpCppWebApiSendSessionMessageRequest;

/* --- Session member info --- */
typedef struct SceNpCppWebApiSessionMember {
    uint64_t account_id;
    int      is_host;
    char     online_id[20];     /* PSN online ID, truncated */
} SceNpCppWebApiSessionMember;

/* --- Get session members response --- */
typedef struct SceNpCppWebApiGetSessionMembersResponse {
    SceNpCppWebApiSessionMember members[SCE_NP_CPPWEBAPI_MAX_MEMBERS];
    uint32_t                    count;
} SceNpCppWebApiGetSessionMembersResponse;

/* --- Session event types --- */
typedef enum SceNpCppWebApiSessionEventType {
    SCE_NP_CPPWEBAPI_SESSION_EVENT_MEMBER_JOINED   = 0x01,
    SCE_NP_CPPWEBAPI_SESSION_EVENT_MEMBER_LEFT     = 0x02,
    SCE_NP_CPPWEBAPI_SESSION_EVENT_SESSION_UPDATED = 0x03,
    SCE_NP_CPPWEBAPI_SESSION_EVENT_SESSION_DELETED = 0x04,
    SCE_NP_CPPWEBAPI_SESSION_EVENT_KICKED          = 0x05,
    SCE_NP_CPPWEBAPI_SESSION_EVENT_HOST_CHANGED    = 0x06,
    SCE_NP_CPPWEBAPI_SESSION_EVENT_MESSAGE         = 0x07
} SceNpCppWebApiSessionEventType;

/* --- Session event callback --- */
typedef void (*SceNpCppWebApiSessionCallback)(
    const char                        *session_id,
    SceNpCppWebApiSessionEventType     event_type,
    const void                        *event_data,
    size_t                             event_data_len,
    void                              *user_arg
);

/* --- Completion callback (async request result) --- */
typedef void (*SceNpCppWebApiCompletionCallback)(
    SceNpCppWebApiRequestId  req_id,
    int                      error_code,
    const void              *result,
    size_t                   result_len,
    void                    *user_arg
);

/* --- Public API --- */

/* Initialize CppWebApi hooks. Returns 0 on success, -1 if library not found. */
int  jbn_np_cppwebapi_init(void);

/* Remove all CppWebApi hooks and free resources. */
void jbn_np_cppwebapi_cleanup(void);

/* Check if CppWebApi library is present in the process (non-hooking probe).
 * Returns 1 if libSceNpCppWebApi.sprx is loaded, 0 otherwise. */
int  jbn_np_cppwebapi_available(void);

#endif
