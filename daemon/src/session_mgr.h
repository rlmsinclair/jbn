#ifndef JBN_SESSION_MGR_H
#define JBN_SESSION_MGR_H

#include "jbn/transport.h"
#include "jbn/protocol.h"
#include "jbn/matchmaking.h"

/*
 * Session manager: handles the control-channel protocol for active rooms.
 * Sends heartbeats, processes join/leave/migration, tracks RTT per peer.
 */

typedef struct jbn_session_mgr jbn_session_mgr_t;

jbn_session_mgr_t *jbn_session_create(jbn_transport_t *transport,
                                       jbn_matchmaking_t *mm);
void               jbn_session_destroy(jbn_session_mgr_t *sm);

/* Call from event loop. Processes transport events and sends heartbeats. */
void jbn_session_tick(jbn_session_mgr_t *sm);

/* Handle a received control message */
void jbn_session_handle_msg(jbn_session_mgr_t *sm, jbn_peer_t *peer,
                            const uint8_t *data, size_t len);

#endif
