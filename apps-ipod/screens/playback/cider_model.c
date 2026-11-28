/* Bounded Cider state, LRU and chunk assembly; no UI, disk or allocation. */
#include "cider_model.h"
#include "lang.h"
#include "podlink.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

static uint32_t u32(const unsigned char *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
           (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void copy(char *to, const char *from, unsigned int size)
{
    unsigned int n = strlen(from);
    if (n >= size)
    {
        n = size - 1;
        while (n && ((unsigned char)from[n] & 0xc0) == 0x80) n--;
    }
    memcpy(to, from, n);
    to[n] = 0;
}

static bool number(const char *text, uint32_t *out)
{
    uint64_t v = 0;
    if (!*text) return false;
    for (; *text; text++)
    {
        if (*text < '0' || *text > '9') return false;
        v = v * 10 + *text - '0';
        if (v > UINT32_MAX) return false;
    }
    *out = v;
    return true;
}

bool cider_live_parse(const void *data, unsigned int length, uint32_t generation,
                      char nonce[17])
{
    char text[48], *tab;
    uint32_t gen;
    if (!generation || length < 21 || length >= sizeof text) return false;
    memcpy(text, data, length); text[length] = 0;
    if (memchr(text, 0, length) || memcmp(text, "CH\t", 3)) return false;
    tab = strchr(text + 3, '\t');
    if (!tab || strlen(tab + 1) != 16) return false;
    *tab++ = 0;
    if (!number(text + 3, &gen) || gen != generation) return false;
    for (unsigned int i = 0; i < 16; i++)
        if (!((tab[i] >= '0' && tab[i] <= '9') ||
              (tab[i] >= 'a' && tab[i] <= 'f'))) return false;
    memcpy(nonce, tab, 17);
    return true;
}

const char *cider_list_notice(bool connected, bool available, int total, bool stale)
{
    if (!connected) return str(LANG_REMOTE_DISCONNECTED);
    if (!available) return str(LANG_REMOTE_UNAVAILABLE);
    if (total < 0) return str(LANG_WAIT);
    if (!total && stale) return str(LANG_REMOTE_LIST_UNAVAILABLE);
    if (!total) return "";
    return NULL;
}

/* FU56 "CF gen remote Name": the host's active music backend. 3 = Rufin,
 * 2 = any other name (shown as Cider), 0 = not this record/generation. */
unsigned char cider_remote_parse(const char *d, unsigned int n, uint32_t generation)
{
    char want[32];
    int len = snprintf(want, sizeof want, "CF\t%lu\tremote\t", (unsigned long)generation);
    if (len <= 0 || n <= (unsigned int)len || memcmp(d, want, len)) return 0;
    return 2 | (n == (unsigned int)len + 5 && !memcmp(d + len, "Rufin", 5));
}
/* Compare only song routes; decode one byte at a time on the tight UI stack. */
bool cider_route_matches(const char *route, const char *id)
{
    const char *key;
    if (!strncmp(route, "play/library-songs/", 19)) key = route + 19;
    else if (!strncmp(route, "play/songs/", 11)) key = route + 11;
    else return false;
    if (!*id) return false;
    while (*key && *id)
    {
        unsigned char ch = *key++;
        if (ch == '%')
        {
            unsigned value = 0;
            for (int n = 0; n < 2; n++)
            {
                unsigned char c = *key++;
                if (c >= '0' && c <= '9') value = value * 16 + c - '0';
                else if (c >= 'a' && c <= 'f') value = value * 16 + c - 'a' + 10;
                else if (c >= 'A' && c <= 'F') value = value * 16 + c - 'A' + 10;
                else return false;
            }
            ch = value;
        }
        if (ch != (unsigned char)*id++) return false;
    }
    return !*key && !*id;
}

int cider_state_apply(struct cider_state *s, const void *data,
                      unsigned int length, uint32_t tick, int hz)
{
    char buf[1024], *f[20];
    if (length >= sizeof buf || memchr(data, 0, length)) return 0;
    memcpy(buf, data, length); buf[length] = 0;
    int n = 1; f[0] = buf;
    for (unsigned int i = 0; i < length; i++)
        if (buf[i] == '\t')
        {
            if (n == 20) return 0;
            buf[i] = 0; f[n++] = &buf[i + 1];
        }
    uint32_t gen;
    if (n < 2 || !number(f[1], &gen) || !gen) return 0;
    if (n == 4 && !strcmp(f[0], "CA"))
    {
        if (strcmp(f[2], "0") && strcmp(f[2], "1")) return 0;
        if (gen != s->generation)
        {
            s->seq = 0; s->have = false; s->remote = 0;
            s->generation = gen;
            s->library_generation = 0;
        }
        if (!strcmp(f[2], "0")) s->clock_correction = 0;
        s->available = f[2][0] == '1';
        if (!s->available || !s->have) s->loading = false;
        copy(s->reason, f[3], sizeof s->reason);
        s->received = tick;
        return 1;
    }
    if (n == 3 && !strcmp(f[0], "CG") && gen == s->generation)
    {
        uint32_t library;
        if (!number(f[2], &library)) return 0;
        s->library_generation = library;
        return 1;
    }
    if (n == 5 && !strcmp(f[0], "CP") && gen == s->generation &&
        s->have && !strcmp(f[2], s->id))
    {
        for (int i = 3; i < 5; i++)
        {
            if (!strcmp(f[i], "-")) continue;
            if (strlen(f[i]) != 64) return 0;
            for (int j = 0; j < 64; j++)
                if (!((f[i][j] >= '0' && f[i][j] <= '9') ||
                      (f[i][j] >= 'a' && f[i][j] <= 'f'))) return 0;
        }
        /* "-" means no neighbour: keep the slot empty, never the dash. */
        copy(s->previous_art, strcmp(f[3], "-") ? f[3] : "", sizeof s->previous_art);
        copy(s->next_art, strcmp(f[4], "-") ? f[4] : "", sizeof s->next_art);
        return 1;
    }
    if ((n != 16 && n != 18 && n != 19 && n != 20) || strcmp(f[0], "CN") ||
        gen != s->generation)
        return 0;
    uint32_t values[8];
    for (int i = 0; i < 8; i++)
        if (!number(f[i + 2], &values[i])) return 0;
    if ((s->have && (int32_t)(values[0] - s->seq) <= 0) ||
        values[2] > 7 * 24 * 3600 * 1000u || values[3] > values[2] ||
        (values[4] != 0 && values[4] != 1000) || values[5] > 100 ||
        values[6] > 1 || values[7] > 2)
        return 0;
    /* A host that knows Rockbox's repeat modes adds them as field 19; an older
     * one sends Cider's own 0 none, 1 one, 2 all. */
    uint32_t repeat = values[7] == 1 ? 2 : values[7] == 2 ? 1 : 0;
    if (n >= 19 && (!number(f[18], &repeat) || repeat > 4)) return 0;
    if (n == 20 && strcmp(f[19], "0") && strcmp(f[19], "1")) return 0;

    int correction = 0;
    if (s->have && s->available && !strcmp(s->id, f[10]))
    {
        /* A changed position while paused is a seek. A small pause/resume
         * error keeps the displayed position continuous. */
        if (s->rate || values[4] || values[3] == s->position)
        {
            int error = (int)cider_playback_position(s, tick, hz) - (int)values[3];
            if (error >= -500 && error <= 500) correction = error;
        }
    }
    s->clock_correction = correction;
    s->loading = n == 20 && f[19][0] == '1';
    s->seq = values[0]; s->host_ms = values[1];
    s->duration = values[2]; s->position = values[3];
    s->rate = values[4]; s->volume = values[5];
    s->shuffle = values[6]; s->repeat = repeat;
    if (strcmp(s->id, f[10]))
        s->previous_art[0] = s->next_art[0] = 0;
    copy(s->id, f[10], sizeof s->id);
    copy(s->art, f[11], sizeof s->art);
    s->bg = strtoul(f[12], NULL, 16) & 0xffffff;
    copy(s->title, f[13], sizeof s->title);
    copy(s->artist, f[14], sizeof s->artist);
    copy(s->album, f[15], sizeof s->album);
    s->muted = n >= 18 && !strcmp(f[16], "1");
    if (n >= 18) copy(s->composer, f[17], sizeof s->composer);
    s->received = s->position_tick = tick;
    s->have = true;
    return 1;
}

/* Firmware scanf has no %u/%lu conversion. Parse unsigned wire fields directly. */
int cider_reply_status(const void *data, unsigned int length,
                       uint32_t generation, uint32_t request)
{
    const char *p = data, *end = p + length;
    if (!request || length < 10 || memchr(data, 0, length) ||
        memcmp(p, "CK\t", 3)) return 0;
    p += 3;
    uint32_t fields[3];
    for (int i = 0; i < 3; i++)
    {
        char text[11]; unsigned int n = 0;
        while (p < end && *p != '\t')
        {
            if (n + 1 >= sizeof text) return 0;
            text[n++] = *p++;
        }
        text[n] = 0;
        if (p == end || !number(text, &fields[i])) return 0;
        p++;
    }
    if (fields[0] != generation || fields[1] != request || fields[2] > 1)
        return 0;
    return fields[2] ? 1 : -1;
}

/* Next (or previous) value of a mode, wrapping: shuffle off/on, repeat
 * none/one/all. Out-of-range input counts as the first value. */
int cider_mode_step(int mode, int value, bool previous)
{
    int count = mode == CIDER_MODE_REPEAT ? 5 : 2;
    if (value < 0 || value >= count) value = 0;
    return (value + (previous ? count - 1 : 1)) % count;
}

/* The value to show: the requested one until Cider's own state reaches it,
 * or CIDER_MODE_HOLD seconds pass, then Cider's. */
int cider_mode_show(struct cider_modes *m, int mode, int live,
                    uint32_t tick, int hz)
{
    if (mode < 0 || mode >= CIDER_MODE_COUNT || !m->pending[mode]) return live;
    if (live == m->want[mode] ||
        (int32_t)(tick - m->at[mode]) >= CIDER_MODE_HOLD * hz)
        m->pending[mode] = false;
    return m->pending[mode] ? m->want[mode] : live;
}

void cider_mode_ask(struct cider_modes *m, int mode, int value,
                    uint32_t tick, uint32_t request)
{
    if (mode < 0 || mode >= CIDER_MODE_COUNT) return;
    m->pending[mode] = true; m->want[mode] = value;
    m->at[mode] = tick; m->request[mode] = request;
}

/* The host refused request: show Cider's own value again. */
bool cider_mode_failed(struct cider_modes *m, uint32_t request)
{
    bool hit = false;
    for (int i = 0; i < CIDER_MODE_COUNT; i++)
        if (m->pending[i] && m->request[i] == request)
            m->pending[i] = false, hit = true;
    return hit;
}

uint32_t cider_position(const struct cider_state *s, uint32_t tick, int hz)
{
    uint64_t p = s->position;
    if (s->available && hz > 0)
        p += (uint64_t)(uint32_t)(tick - s->position_tick) * s->rate / hz;
    return p > s->duration ? s->duration : p;
}

uint32_t cider_playback_position(const struct cider_state *s, uint32_t tick, int hz)
{
    int64_t position = s->position;
    if (s->available && hz > 0)
    {
        uint32_t age = tick - s->position_tick;
        position += (uint64_t)age * s->rate / hz;
        /* Remove up to 500 ms of error over one second of playback.
         * Leave the displayed position frozen while paused. */
        if (!s->rate)
            position += s->clock_correction;
        else if (age < (uint32_t)hz)
            position += s->clock_correction * (hz - (int)age) / hz;
    }
    if (position < 0) return 0;
    return position > s->duration ? s->duration : position;
}

int cider_cache_find(struct cider_cache *c, const char *key, const char *tier)
{
    for (int i = 0; i < CIDER_SLOTS; i++)
        if (c->slot[i].length && !strcmp(c->slot[i].key, key) &&
            !strcmp(c->slot[i].tier, tier))
        {
            c->slot[i].used = ++c->clock;
            c->slot[i].bg = false;
            return i;
        }
    return -1;
}

static int peek(struct cider_cache *c, const char *key, const char *tier)
{
    for (int i = 0; i < CIDER_SLOTS; i++)
        if (c->slot[i].length && !strcmp(c->slot[i].key, key) &&
            !strcmp(c->slot[i].tier, tier)) return i;
    return -1;
}

void cider_cache_demote(struct cider_cache *c, const char *key, const char *tier)
{
    int i = peek(c, key, tier);
    if (i >= 0) { c->slot[i].bg = true; c->slot[i].used = 0; }
}

static void remove_slot(struct cider_cache *c, int index);
void cider_cache_drop_bg(struct cider_cache *c, const char *key, const char *tier)
{
    int i = peek(c, key, tier);
    if (i >= 0 && c->slot[i].bg && !c->slot[i].pinned) remove_slot(c, i);
}

bool cider_cache_pin(struct cider_cache *c, const char *key, const char *tier)
{
    bool found = false;
    for (int i = 0; i < CIDER_SLOTS; i++)
    {
        bool match = key && c->slot[i].length && !strcmp(c->slot[i].key, key) &&
                     !strcmp(c->slot[i].tier, tier);
        c->slot[i].pinned = match;
        found |= match;
    }
    return found;
}

bool cider_cache_backoff(struct cider_cache *c, const char *key, const char *tier,
                         uint32_t tick)
{
    for (unsigned int i = 0; i < CIDER_FAILED_COVERS; i++)
        if (c->failed[i].until && (int32_t)(tick - c->failed[i].until) < 0 &&
            !strcmp(c->failed[i].key, key) && !strcmp(c->failed[i].tier, tier))
            return true;
    return false;
}

void cider_cache_fail(struct cider_cache *c, const char *key, const char *tier,
                      uint32_t tick, unsigned int hz)
{
    unsigned int i = c->failed_next++ % CIDER_FAILED_COVERS;
    copy(c->failed[i].key, key, sizeof c->failed[i].key);
    copy(c->failed[i].tier, tier, sizeof c->failed[i].tier);
    c->failed[i].until = tick + 5 * hz;
    if (!c->failed[i].until) c->failed[i].until = 1;
}

static void remove_slot(struct cider_cache *c, int index)
{
    unsigned int offset = c->slot[index].offset;
    unsigned int length = c->slot[index].length;
    memmove(c->data + offset, c->data + offset + length,
            c->bytes - offset - length);
    for (int i = 0; i < CIDER_SLOTS; i++)
        if (c->slot[i].length && c->slot[i].offset > offset)
            c->slot[i].offset -= length;
    c->bytes -= length;
    memset(&c->slot[index], 0, sizeof c->slot[index]);
}

bool cider_art_valid(const void *data, unsigned int length, const char *tier)
{
    const unsigned char *p = data;
    unsigned int dim = !strcmp(tier, "L") ? 240 :
                       (!strcmp(tier, "M") || !strcmp(tier, "P")) ?
                       128 : !strcmp(tier, "S") ? 56 :
                       !strcmp(tier, "XS") ? 32 : 0;
    return dim && length == 12 + dim * dim * 2 &&
           u32(p) == (8u << 16 | 0x5441) &&
           u32(p + 4) == (dim << 16 | dim) &&
           u32(p + 8) == (!strcmp(tier, "M") ? 1u : 0u);
}

bool cider_cache_put(struct cider_cache *c, const char *key, const char *tier,
                     const void *data, unsigned int length, bool dirty)
{
    if (!cider_art_valid(data, length, tier) || strlen(key) != 64)
        return false;
    int slot = cider_cache_find(c, key, tier);
    bool was_pinned = slot >= 0 && c->slot[slot].pinned;
    if (slot >= 0) remove_slot(c, slot);
    if (!strcmp(tier, "M"))
    {
        int preview = peek(c, key, "XS");
        if (preview >= 0 && !c->slot[preview].dirty && !c->slot[preview].pinned)
            remove_slot(c, preview);
    }
    for (;;)
    {
        slot = -1;
        for (int i = 0; i < CIDER_SLOTS; i++)
            if (!c->slot[i].length) { slot = i; break; }
        if (slot >= 0 && c->bytes + length <= sizeof c->data) break;
        int oldest = -1;
        for (int i = 0; i < CIDER_SLOTS; i++)
            if (c->slot[i].length && !c->slot[i].pinned && (oldest < 0 ||
                c->slot[i].used < c->slot[oldest].used)) oldest = i;
        if (oldest < 0) return false;
        remove_slot(c, oldest);
    }
    struct cider_slot *s = &c->slot[slot];
    copy(s->key, key, sizeof s->key); copy(s->tier, tier, sizeof s->tier);
    s->offset = c->bytes; s->length = length;
    s->used = ++c->clock; s->dirty = dirty; s->pinned = was_pinned;
    memcpy(c->data + c->bytes, data, length); c->bytes += length;
    return true;
}

int cider_chunk(struct cider_transfer *t, const void *data, unsigned int length)
{
    const unsigned char *p = data;
    if (length < 29 || length > 12 * 1024 || memcmp(p, "CAR1", 4))
        return -1;
    unsigned int gen = u32(p + 4), req = u32(p + 8);
    unsigned int offset = u32(p + 12), total = u32(p + 16);
    unsigned int crc = u32(p + 20), part_crc = u32(p + 24);
    unsigned int bytes = length - 28;
    if (!t->active || gen != t->generation || req != t->request)
        return 0;
    if (total > sizeof t->data || !total || offset > total ||
        bytes > total - offset || offset != t->received ||
        podlink_crc32(p + 28, bytes) != part_crc ||
        (t->received && (t->total != total || t->crc != crc)))
        return -1;
    t->total = total; t->crc = crc;
    memcpy(t->data + offset, p + 28, bytes); t->received += bytes;
    if (t->received < total) return 0;
    if (podlink_crc32(t->data, total) != crc ||
        !cider_art_valid(t->data, total, t->tier)) return -1;
    t->active = false;
    return 1;
}

int cider_window(int center, int velocity, int out[9])
{
    int n = 0;
    if (center < 0) return 0;
    out[n++] = center;
    for (int d = 1; d <= 4; d++)
    {
        int first = velocity > 0 ? center + d : center - d;
        int second = velocity > 0 ? center - d : center + d;
        if (first >= 0) out[n++] = first;
        if (second >= 0) out[n++] = second;
    }
    return n;
}

int cider_slide_slot(const int loaded[9], int center, int wanted)
{
    int distance = abs(wanted - center), farthest = -1;
    if (wanted < 0 || distance > 4) return -1;
    for (int i = 0; i < 9; i++)
        if (loaded[i] == wanted) return i;
    for (int i = 0; i < 9; i++)
        if (loaded[i] < 0) return i;
    for (int i = 0; i < 9; i++)
        if (abs(loaded[i] - center) > distance &&
            (farthest < 0 || abs(loaded[i] - center) >
                            abs(loaded[farthest] - center))) farthest = i;
    return farthest;
}
