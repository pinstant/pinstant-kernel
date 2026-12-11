// sntp_proto.h - SNTP v4 client packets (RFC 4330), header-only, portable.
//
// Copyright (C) 2026 The Pinstant authors.
// SPDX-License-Identifier: MIT
//
// The request carries a random transmit timestamp; the reply must echo it as
// its originate timestamp (so stray or spoofed packets are dropped), be a
// server reply (mode 4) with a usable stratum (1-15) and no "alarm" leap
// indicator. Times are Unix seconds + fraction.
#ifndef LIB_SNTP_PROTO_H
#define LIB_SNTP_PROTO_H

#include <stdint.h>
#include <string.h>

#define SNTP_PORT        123
#define SNTP_PACKET_LEN  48
#define SNTP_UNIX_OFFSET 2208988800u     // 1900-01-01 -> 1970-01-01, seconds

static inline void sntp_put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}
static inline uint32_t sntp_get32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

// Build a client request; `nonce` (random) goes in the transmit timestamp.
static inline void sntp_build_request(uint8_t pkt[SNTP_PACKET_LEN], uint64_t nonce)
{
    memset(pkt, 0, SNTP_PACKET_LEN);
    pkt[0] = (0 << 6) | (4 << 3) | 3;               // LI 0, VN 4, mode 3 (client)
    sntp_put32(pkt + 40, (uint32_t)(nonce >> 32));
    sntp_put32(pkt + 44, (uint32_t)nonce);
}

// Parse a reply to the request carrying `nonce`. On success returns 0 and
// the server's transmit time as Unix seconds (*unix_s) + milliseconds
// (*ms). Errors: -1 short/not a reply, -2 not our request, -3 server
// unsynchronised / kiss-o'-death / unusable, -4 time before 2020.
static inline int sntp_parse_reply(const uint8_t *pkt, int len, uint64_t nonce, int64_t *unix_s, int *ms)
{
    if (len < SNTP_PACKET_LEN) return -1;
    int li = pkt[0] >> 6, vn = (pkt[0] >> 3) & 7, mode = pkt[0] & 7, stratum = pkt[1];
    if (mode != 4 || vn < 3) return -1;
    if (sntp_get32(pkt + 24) != (uint32_t)(nonce >> 32) || sntp_get32(pkt + 28) != (uint32_t)nonce) return -2;
    if (li == 3 || stratum == 0 || stratum > 15) return -3;
    uint32_t sec = sntp_get32(pkt + 40), frac = sntp_get32(pkt + 44);
    if (!sec && !frac) return -3;
    // NTP era 0 ends in 2036: seconds below 2^31 are taken as era 1.
    int64_t s = (int64_t)sec - SNTP_UNIX_OFFSET + (sec < 0x80000000u ? 4294967296LL : 0);
    if (s < 1577836800) return -4;                  // 2020-01-01
    *unix_s = s;
    if (ms) *ms = (int)(((uint64_t)frac * 1000) >> 32);
    return 0;
}

#endif
