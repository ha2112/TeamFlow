// Optional WebRTC SFU adapter (Janus VideoRoom HTTP API, design slides 9, 28, 42).
// When no SFU URL is configured, runs in built-in signaling-relay mode.
#ifndef TF_SFU_H
#define TF_SFU_H

// Configures the SFU endpoint (e.g. "http://127.0.0.1:8088/janus"), or NULL for relay mode.
// Returns 0 on valid config, -1 on malformed URL.
int sfu_init(const char *janus_url);

// Returns 1 when an external Janus SFU endpoint is configured, 0 in built-in relay mode.
int sfu_is_enabled(void);

// Creates a VideoRoom on the SFU (or generates a local room id in relay mode).
// Returns 0 on success, -1 on SFU error (caller must return SFU_UNAVAILABLE).
int sfu_create_room(long long seed, char room_out[64]);

// Best-effort room destruction on END_CALL when external SFU is configured.
void sfu_destroy_room(const char *room_id);

#endif
