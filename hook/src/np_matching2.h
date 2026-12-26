#ifndef JBN_NP_MATCHING2_H
#define JBN_NP_MATCHING2_H

#include <stdint.h>

/*
 * PS4/PS5 NpMatching2 type definitions.
 * These mirror Sony's SCE types used by libSceNpMatching2.sprx.
 * Sizes and layouts are based on RPCN, AnyPS5, and ShadNet sources.
 */

typedef uint16_t SceNpMatching2ContextId;
typedef uint32_t SceNpMatching2RequestId;
typedef uint64_t SceNpMatching2RoomId;
typedef uint16_t SceNpMatching2ServerId;
typedef uint16_t SceNpMatching2WorldId;
typedef uint16_t SceNpMatching2LobbyId;
typedef uint16_t SceNpMatching2RoomMemberId;
typedef uint32_t SceNpMatching2FlagAttr;
typedef uint32_t SceNpMatching2SignalingRequestId;

typedef struct SceNpMatching2RoomDataInternal {
    uint64_t room_id;
    uint16_t max_slot;
    uint16_t cur_members;
    uint32_t flag_attr;
    /* Additional fields vary by game */
} SceNpMatching2RoomDataInternal;

typedef struct SceNpMatching2CreateJoinRoomRequest {
    SceNpMatching2ServerId  server_id;
    SceNpMatching2WorldId   world_id;
    uint16_t                max_slot;
    uint32_t                flag_attr;
    void                   *room_bin_attr;
    uint32_t                room_bin_attr_num;
    void                   *room_search_bin_attr;
    uint32_t                room_search_bin_attr_num;
    void                   *room_password;
    /* ... additional fields */
} SceNpMatching2CreateJoinRoomRequest;

typedef struct SceNpMatching2SearchRoomRequest {
    SceNpMatching2ServerId  server_id;
    SceNpMatching2WorldId   world_id;
    int32_t                 range_start;
    int32_t                 range_size;
    uint32_t                flag_attr;
    void                   *room_search_filter;
    /* ... additional fields */
} SceNpMatching2SearchRoomRequest;

typedef struct SceNpMatching2JoinRoomRequest {
    SceNpMatching2RoomId    room_id;
    void                   *room_password;
    /* ... additional fields */
} SceNpMatching2JoinRoomRequest;

/* Callback types */
typedef void (*SceNpMatching2RequestCallback)(
    SceNpMatching2ContextId ctx_id,
    SceNpMatching2RequestId req_id,
    uint16_t event,
    int error_code,
    const void *data,
    void *arg
);

typedef void (*SceNpMatching2RoomEventCallback)(
    SceNpMatching2ContextId ctx_id,
    SceNpMatching2RoomId room_id,
    uint16_t event,
    const void *data,
    void *arg
);

typedef void (*SceNpMatching2SignalingCallback)(
    SceNpMatching2ContextId ctx_id,
    SceNpMatching2RoomId room_id,
    SceNpMatching2RoomMemberId peer_id,
    uint16_t event,
    int error_code,
    const void *data,
    void *arg
);

/* Initialize hooks for NpMatching2 */
int jbn_np_matching2_init(void);
void jbn_np_matching2_cleanup(void);

#endif
