/* AstraPod Voice Memos filter for LCD drive noise in mono recordings.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "audio/voice_memo_filter.h"

struct voice_memo_biquad
{
    int32_t b0, b1, b2, neg_a1, neg_a2;
};

/* Q2.30 rows from scipy.signal.butter(3, (8300, 9100), fs=rate,
 * btype="bandstop", output="sos"). At 44100 Hz append order 2 for
 * (17260, 17540). Omit a0, negate a1 and a2 for multiply-accumulate,
 * and round each entry times 2^30. */
static const struct voice_memo_biquad bandstop_22050[] = {
    {  854438386, 1356162242,  854438386, -1529183880,  -853156546 },
    { 1073741824, 1704240051, 1073741824, -1463402812,  -944682733 },
    { 1073741824, 1704240051, 1073741824, -1732441704,  -972625586 },
};

static const struct voice_memo_biquad bandstop_44100[] = {
    {  958013901, -624165648,  958013901,   661807248,  -957835997 },
    { 1073741824, -699564756, 1073741824,   580796925, -1013340550 },
    { 1073741824, -699564756, 1073741824,   776395922, -1015305879 },
    { 1043876014, 1646413804, 1043876014, -1650844398, -1043343439 },
    { 1073741824, 1693518518, 1073741824, -1688432695, -1044409026 },
};

void voice_memo_filter_init(struct voice_memo_filter *filter,
                            unsigned long sample_rate)
{
    *filter = (struct voice_memo_filter){ 0 };
    if (sample_rate == 22050)
    {
        filter->coeffs = bandstop_22050;
        filter->sections = sizeof(bandstop_22050) / sizeof(*bandstop_22050);
    }
    else if (sample_rate == 44100)
    {
        filter->coeffs = bandstop_44100;
        filter->sections = sizeof(bandstop_44100) / sizeof(*bandstop_44100);
    }
}

void voice_memo_filter_apply(struct voice_memo_filter *filter, int16_t *samples,
                             size_t count)
{
    if (!filter->sections)
        return;

    const struct voice_memo_biquad *end = filter->coeffs + filter->sections;
    for (size_t i = 0; i < count; i++)
    {
        /* Keep 12 fraction bits between sections and clip only at PCM out.
         * Each prefix of the cascade has peak gain below 4 for bounded PCM. */
        int32_t x = (int32_t)samples[i] * (1 << 12);
        struct voice_memo_delay *delay = filter->delay;
        for (const struct voice_memo_biquad *c = filter->coeffs;
             c != end; c++, delay++)
        {
            int32_t y = ((int64_t)c->b0 * x + delay->z1 + (1 << 29)) >> 30;

            delay->z1 = delay->z2 + (int64_t)c->b1 * x +
                        (int64_t)c->neg_a1 * y;
            delay->z2 = (int64_t)c->b2 * x + (int64_t)c->neg_a2 * y;
            x = y;
        }

        x = (x + (1 << 11)) >> 12;
        if (x > INT16_MAX)
            x = INT16_MAX;
        if (x < INT16_MIN)
            x = INT16_MIN;
        samples[i] = x;
    }
}
