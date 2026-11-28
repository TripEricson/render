/*
 * mpd_timing.h - wall-clock time of the media in a capture, from DASH segment
 * numbering / decode times and the MPD availabilityStartTime.
 *
 *   start of segment = MPD@availabilityStartTime + Period@start
 *                      + (t - presentationTimeOffset) / timescale
 *
 * where t is the segment's tfdt (baseMediaDecodeTime) when its first packet was
 * captured, otherwise derived from its number ($Number$ = LCT TOI in ROUTE).
 *
 * Part of RENDER. GPLv3.
 */
#ifndef MPD_TIMING_H
#define MPD_TIMING_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint64_t first_number, last_number;   // lowest / highest segment number (TOI) seen
    uint32_t segments;                    // distinct segments seen
    uint32_t gaps;                        // missing numbers between first and last ($Number$ only)
    uint32_t strays;                      // segments set aside: numbers far from the rest (bit errors)
    double   start_utc;                   // media start of the earliest segment, Unix seconds
    double   end_utc;                     // media end of the latest segment, Unix seconds
    int      start_from_tfdt, end_from_tfdt;
    uint32_t tfdt_checked, tfdt_agree;    // tfdt vs numbering, agreeing within half a segment
    double   tfdt_max_diff_s;
    uint32_t tsi;
    char     kind[8];                     // "video", "audio" or ""
} SegTimeResult;

/* Feed one ROUTE/LCT UDP payload. Cheap; call for every LCT packet. */
void segtime_feed(const char* dst_ip, const char* dst_port, const uint8_t* lct, int len);

/* Scan an in-memory Ethernet virtual pcap (as built from debug files) and feed
 * every LCT packet, then ignore later segtime_feed() calls. */
void segtime_prescan_ethernet_pcap(const uint8_t* pcap, size_t size);

/* Timing for one MPD Representation of the service whose SLS is on sls_ip:sls_port.
 * Returns 1 and fills *out if the representation's segments were found. */
int segtime_lookup(const char* sls_ip, const char* sls_port, const char* rep_id, SegTimeResult* out);

/* Best whole-capture span: the representation with the most segments.
 * Returns 1 if found. which/which_len receives e.g. "239.255.1.1:49152 Video1_1". */
int segtime_capture_span(SegTimeResult* out, char* which, size_t which_len);

/* "2026-11-18 14:19:39.300 EST" in local time */
void segtime_format_local(double unix_s, char* buf, size_t n);

void segtime_free(void);

#endif
