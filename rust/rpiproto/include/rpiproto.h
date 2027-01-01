/* C ABI of the rpiproto Rust static library (rust/rpiproto/src/ffi.rs). */
#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

struct rp_frame { uint16_t len; uint8_t seq, channel, data_offset, credit; };
struct rp_event { uint32_t kind, status, reason; uint16_t flags; size_t data_off, data_len; };
struct rp_bss { uint8_t bssid[6]; uint8_t ssid_len; uint8_t ssid[32]; uint16_t chanspec; int16_t rssi; };

struct rp_core { uint32_t id, base, wrap, rev; };

size_t rp_erom_scan(const uint32_t *words, size_t n, rp_core *out, size_t cap);
bool   rp_parse_header(const uint8_t *p, size_t n, rp_frame *out);
size_t rp_build_control(uint8_t *out, size_t cap, uint8_t tx_seq, uint16_t req_id, uint32_t cmd,
                        bool set, const uint8_t *payload, size_t plen, size_t resp_len);
bool   rp_parse_reply(const uint8_t *p, size_t n, uint16_t *req_id, uint32_t *status,
                      size_t *data_off, size_t *data_len);
bool   rp_parse_event(const uint8_t *p, size_t n, rp_event *out);
bool   rp_escan_bss(const uint8_t *data, size_t n, size_t index, rp_bss *out);
size_t rp_build_nvram(const uint8_t *text, size_t n, uint8_t *out, size_t cap);

#ifdef __cplusplus
}
#endif
