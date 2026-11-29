/* Exercise the AstraPod Voice Memos filter with a synthetic recording.
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * From the repository root:
 *   gcc -std=gnu11 -O2 -Wall -Wextra -Werror -I apps-ipod \
 *       tools/tests/voice_memo_filter_test.c \
 *       apps-ipod/audio/voice_memo_filter.c -lm -o /tmp/voice_memo_filter_test
 *   /tmp/voice_memo_filter_test
 */
#include <assert.h>
#include <complex.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "audio/voice_memo_filter.h"

static const unsigned int tones[] = { 997, 8666, 8733, 17399 };

struct projection
{
    double in_cos, in_sin, out_cos, out_sin;
};

static void check_tones(unsigned int rate)
{
    double radians[4];
    struct projection levels[4] = { 0 };
    const unsigned int tone_count = rate == 44100 ? 4 : 3;
    struct voice_memo_filter filter;
    int16_t input[257], output[257];

    voice_memo_filter_init(&filter, rate);
    for (unsigned int t = 0; t < tone_count; t++)
        radians[t] = 2 * M_PI * tones[t] / rate;

    /* Discard one second for settling. Measure a full second to isolate
     * the integer-Hz tones, including those in adjacent teeth of the comb. */
    for (unsigned int start = 0; start < 2 * rate;)
    {
        unsigned int count = 2 * rate - start;
        if (count > sizeof(input) / sizeof(*input))
            count = sizeof(input) / sizeof(*input);

        for (unsigned int i = 0; i < count; i++)
        {
            double sample = 0;
            for (unsigned int t = 0; t < tone_count; t++)
                sample += 6000 * sin(radians[t] * (start + i));
            input[i] = lround(sample);
        }
        memcpy(output, input, count * sizeof(*input));
        voice_memo_filter_apply(&filter, output, count);

        for (unsigned int i = 0; i < count; i++)
        {
            unsigned int n = start + i;
            if (n < rate)
                continue;
            for (unsigned int t = 0; t < tone_count; t++)
            {
                double c = cos(radians[t] * n), s = sin(radians[t] * n);
                levels[t].in_cos += input[i] * c;
                levels[t].in_sin += input[i] * s;
                levels[t].out_cos += output[i] * c;
                levels[t].out_sin += output[i] * s;
            }
        }
        start += count;
    }

    for (unsigned int t = 0; t < tone_count; t++)
    {
        const struct projection *p = &levels[t];
        double before = hypot(p->in_cos, p->in_sin);
        double after = hypot(p->out_cos, p->out_sin);
        double gain = 20 * log10(after / before);
        printf("%u Hz sampling, %u Hz tone: %+.3f dB\n", rate, tones[t], gain);
        if (t == 0)
            assert(fabs(gain) < 0.5);
        else
            assert(gain <= -20);
    }

    /* Opening another memo resets the delays. Other recordings bypass. */
    int16_t sample = 0;
    voice_memo_filter_init(&filter, rate);
    voice_memo_filter_apply(&filter, &sample, 1);
    assert(sample == 0);
    voice_memo_filter_init(&filter, 0);
    assert(filter.sections == 0);
}

#define FFT_SIZE 32768

static void fft(double complex *bins)
{
    for (unsigned int i = 1, j = 0; i < FFT_SIZE; i++)
    {
        unsigned int bit = FFT_SIZE >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j)
        {
            double complex tmp = bins[i];
            bins[i] = bins[j];
            bins[j] = tmp;
        }
    }

    for (unsigned int width = 2; width <= FFT_SIZE; width <<= 1)
    {
        unsigned int half = width >> 1;
        for (unsigned int k = 0; k < half; k++)
        {
            double angle = -2 * M_PI * k / width;
            double complex rotation = cos(angle) + I * sin(angle);
            for (unsigned int i = k; i < FFT_SIZE; i += width)
            {
                double complex even = bins[i];
                double complex odd = bins[i + half] * rotation;
                bins[i] = even + odd;
                bins[i + half] = even - odd;
            }
        }
    }
}

static void print_band_levels(unsigned int rate, const char *label,
                              const int16_t *samples)
{
    static double complex bins[FFT_SIZE];
    double window_power = 0, hf = 0, comb = 0, tone = 0;

    for (unsigned int i = 0; i < FFT_SIZE; i++)
    {
        double window = 0.5 * (1 - cos(2 * M_PI * i / FFT_SIZE));
        bins[i] = window * samples[i] / 32768;
        window_power += window * window;
    }
    fft(bins);

    for (unsigned int i = 1; i <= FFT_SIZE / 2; i++)
    {
        double hz = (double)i * rate / FFT_SIZE;
        double re = creal(bins[i]), im = cimag(bins[i]);
        double power = (re * re + im * im) * (i == FFT_SIZE / 2 ? 1 : 2);
        if (hz >= 2500)
            hf += power;
        if (hz >= 8300 && hz <= 9100)
            comb += power;
        if (fabs(hz - 997) < 8)
            tone += power;
    }

    double scale = FFT_SIZE * window_power;
    printf("%s,%s,%.2f,%.2f,%.2f\n", rate == 44100 ? "high" : "low",
           label, 10 * log10(hf / scale), 10 * log10(comb / scale),
           10 * log10(tone / scale));
}

static void report_noisy_signal(unsigned int rate)
{
    static int16_t samples[44100 + FFT_SIZE];
    static const int amplitude[] = { 80, 420, 380, 65 };
    struct voice_memo_filter filter;
    uint32_t seed = 1;
    const unsigned int tone_count = rate == 44100 ? 4 : 3;

    for (unsigned int i = 0; i < rate + FFT_SIZE; i++)
    {
        seed = seed * UINT32_C(1664525) + UINT32_C(1013904223);
        double sample = ((seed >> 16) / 32768.0 - 1) * 150;
        for (unsigned int t = 0; t < tone_count; t++)
            sample += amplitude[t] * sin(2 * M_PI * tones[t] * i / rate);
        samples[i] = lround(sample);
    }

    /* The first second settles the filter before the spectral measurement. */
    print_band_levels(rate, "unfiltered", samples + rate);
    voice_memo_filter_init(&filter, rate);
    voice_memo_filter_apply(&filter, samples, rate + FFT_SIZE);
    print_band_levels(rate, "fixed-point-bandstop", samples + rate);
}

int main(void)
{
    check_tones(22050);
    check_tones(44100);
    puts("quality,filter,hf_2500_hz_and_up_dbfs,comb_8300_to_9100_dbfs,"
         "test_tone_dbfs");
    report_noisy_signal(44100);
    report_noisy_signal(22050);
    puts("Voice Memos filter: PASS");
    return 0;
}
