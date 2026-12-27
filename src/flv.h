/* SPDX-License-Identifier: GPL-3.0-or-later
 * Adapted from ps5-web-stream, Copyright (C) 2026 heydemoura */
#ifndef GOLIVE_FLV_H
#define GOLIVE_FLV_H

#include <stddef.h>
#include <stdint.h>

/* Convert an Annex-B byte stream (00 00 01 / 00 00 00 01 start codes) into
 * AVCC length-prefixed form in `out`, bounded by `outcap`. Also reports
 * SPS/PPS pointers if present. Returns AVCC payload length, or 0 on invalid
 * input / insufficient space. */
size_t annexb_to_avcc(const uint8_t *in, size_t inlen, uint8_t *out, size_t outcap,
                      const uint8_t **sps, size_t *sps_len,
                      const uint8_t **pps, size_t *pps_len);

/* Build an AVCDecoderConfigurationRecord from one SPS and one PPS.
 * Returns 0 on invalid parameter sets or insufficient output space. */
size_t avc_decoder_config(uint8_t *out, size_t outcap, const uint8_t *sps, size_t sps_len,
                          const uint8_t *pps, size_t pps_len);

#endif
