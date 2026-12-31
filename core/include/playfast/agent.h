/* Optional MiniSkydive tunnel over Playfast's authenticated QUIC control stream.
 * Core structs and ABI remain unchanged. */
#ifndef PLAYFAST_AGENT_H
#define PLAYFAST_AGENT_H

#include "playfast/core.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Tunnel message kinds carried over the encrypted Playfast QUIC control stream:
 *   PF_AGENT_MSG_WS_JSON      (1): UTF-8 JSON for upstream MiniSkydive /v1/session
 *   PF_AGENT_MSG_WS_AUDIO     (2): Raw 24 kHz mono signed PCM16 LE microphone frames
 *   PF_AGENT_MSG_RPC_REQUEST  (3): UTF-8 JSON {"id":N,"method":"GET|POST|DELETE","path":"/v1/...","body":...}
 *   PF_AGENT_MSG_RPC_RESPONSE (4): UTF-8 JSON {"id":N,"status":200,"body":...}
 *   PF_AGENT_MSG_HOST_STATUS  (5): UTF-8 JSON {"available":true|false,"display_target":"..."}
 */
#define PF_AGENT_MSG_WS_JSON      1u
#define PF_AGENT_MSG_WS_AUDIO     2u
#define PF_AGENT_MSG_RPC_REQUEST  3u
#define PF_AGENT_MSG_RPC_RESPONSE 4u
#define PF_AGENT_MSG_HOST_STATUS  5u

#define PF_AGENT_MAX_MESSAGE_BYTES 262144u

PF_API pf_result pf_session_agent_send(pf_session *session, uint32_t kind, const uint8_t *data, size_t size);
PF_API pf_result pf_session_agent_recv(pf_session *session, uint32_t *out_kind, uint8_t *out_buf, size_t capacity,
                                       size_t *out_size);

#ifdef __cplusplus
}
#endif
#endif
