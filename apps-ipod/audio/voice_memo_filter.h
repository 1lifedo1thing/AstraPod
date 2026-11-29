/* AstraPod Voice Memos filter interface.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef VOICE_MEMO_FILTER_H
#define VOICE_MEMO_FILTER_H

#include <stddef.h>
#include <stdint.h>

struct voice_memo_biquad;

struct voice_memo_delay
{
    int64_t z1, z2;
};

struct voice_memo_filter
{
    const struct voice_memo_biquad *coeffs;
    unsigned int sections;
    struct voice_memo_delay delay[5];
};

/* An unsupported sample rate disables the filter. */
void voice_memo_filter_init(struct voice_memo_filter *filter,
                            unsigned long sample_rate);
void voice_memo_filter_apply(struct voice_memo_filter *filter, int16_t *samples,
                             size_t count);

#endif
