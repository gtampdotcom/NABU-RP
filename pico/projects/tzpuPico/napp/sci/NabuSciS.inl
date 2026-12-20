/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuSciS.inl
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - DoSound, SCI1's (late scheme) and SCI0's: songs keep time and give their
//                  cues and their end to the scripts, as the scripts wait on them (part of NabuSci).
//
//                  The notes are the AY's: the channels the songs have for the PCjr (SCI0's play mask 0x10,
//                  SCI1's track 0x13, else the PC speaker's 0x12) share its three tones, the oldest note
//                  giving way. A song with a digital sample plays it instead of its notes, on channel C as
//                  a 4-bit DAC (sciHostPcm), the notes keeping A and B.
//
//                  Follows ScummVM's SCI engine (GPLv2 or later): sound/soundcmd.cpp,
//                  sound/midiparser_sci.cpp, sound/drivers/pcjr.cpp and resource/resource_audio.cpp.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

// DoSound's scheme: 2 SCI0's, 1 early SCI1's numbers, 0 late SCI1's (-1 not yet known).
static int8_t sciSndEarly = -1;
static SCI_HOT int sciSndScheme(void);
#define SCI_SND0 (sciSndScheme() == 2)

#define SCI_SONGS       16
#define SCI_SONG_EVS    96
#define SCI_SIG_END     0xFFFF
#define SCI_STREAMS     8
#define SCI_VOICES      3
#define SCI_PCM_CH      2

typedef struct { uint32_t at, beg, pos, end; uint8_t cmd; bool done; } t_SciStr;

enum { SE_SIGNAL, SE_LOOPMARK, SE_CUE, SE_HOLD };
typedef struct { uint32_t tick; uint8_t kind, value; } t_SciSongEv;
typedef struct
{
    uint16_t    obj;
    int16_t     num;
    bool        used, playing, paused, ok;
    uint16_t    loop, signal, dataInc;
    int16_t     hold, volume;
    uint32_t    start, pausedAt, length, loopTick;
    int         nev, next;
    bool        fadeDone, stopAfterFade;
    uint8_t     nstr, chVol[16];                    // Its notes: streams, and its channels' volume and bend.
    int16_t     bend[16];
    uint16_t    chMask;
    bool        drums;                              // Channel 9 (the MT-32's drums) as the AY's noise.
    t_SciStr    str[SCI_STREAMS];
    bool        pcm;                                // Its sample, if it has one: where, how long, its rate.
    uint32_t    pcmAt, pcmLen, pcmRate;
    t_SciSongEv ev[SCI_SONG_EVS];
} t_SciSong;
static SCI_BIG t_SciSong sciSongs[SCI_SONGS];          // In PSRAM: looked at a few times a frame.

static SCI_HOT t_SciSong *sciSongOf(uint16_t o)
{
    for (int i = 0; i < SCI_SONGS; i++)
        if (sciSongs[i].used && sciSongs[i].obj == o)
            return &sciSongs[i];
    return NULL;
}

static SCI_HOT void sciSongStream(t_SciSong *s, const uint8_t *p, const uint8_t *e);
static SCI_HOT void sciSongSort(t_SciSong *s);

// SCI0: how many notes each channel has, to pick those a song without PCjr channels keeps.
static SCI_HOT void sciSong0Count(const uint8_t *d, const uint8_t *e, uint16_t *cnt)
{
    uint8_t cmd = 0;
    while (d < e)
    {
        while (d < e && *d == 0xF8)                 // The time before it.
            d++;
        if (++d >= e)
            break;
        if (*d & 0x80)
            cmd = *d++;
        if (cmd == 0xFC || cmd == 0)
            break;
        if (cmd == 0xF0)
        {
            while (d < e && *d++ != 0xF7) ;
            continue;
        }
        int n = (cmd & 0xF0) == 0xC0 || (cmd & 0xF0) == 0xD0 ? 1 : 2;
        if ((cmd & 0xF0) == 0x90 && d + 1 < e && d[1])
            cnt[cmd & 0x0F]++;
        d += n;
    }
}

// Of the channels of a device (flag), the busiest three; with drums, channel 9 besides.
static SCI_HOT uint16_t sciSong0Pick(const uint8_t *d, const uint16_t *cnt, uint8_t flag, bool drums)
{
    uint16_t m = 0;
    for (int k = 0; k < 3; k++)
    {
        int best = -1;
        for (int c = 0; c < 15; c++)
            if ((d[2 + c * 2] & flag) && c != 9 && !(m >> c & 1) && cnt[c] && (best < 0 || cnt[c] > cnt[best]))
                best = c;
        if (best >= 0)
            m |= (uint16_t)(1 << best);
    }
    if (drums && (d[2 + 9 * 2] & 0x01) && cnt[9])
        m |= 1 << 9;
    return m;
}

// Its notes for the AY: the streams of the PCjr's channels; or its digital sample.
static SCI_HOT void sciSongSetup(t_SciSong *s, const uint8_t *d, uint32_t len)
{
    s->nstr = 0;
    s->chMask = 0;
    s->pcm = false;
    if (SCI_SND0)
    {
        if (len <= 33)
            return;
        if (d[0] == 2)                              // A sample after the stream's end.
        {
            uint32_t p = 33;
            while (p < len && d[p] != 0xFC)
                p++;
            while (p < len && d[p] == 0xFC)
                p++;
            if (p + 44 < len)
            {
                s->pcm = true;
                s->pcmRate = sciLe16(d + p + 14);
                s->pcmLen = sciLe16(d + p + 32);
                s->pcmAt = p + 44;
            }
        }
        for (int c = 0; c < 15; c++)
            if (d[2 + c * 2] & 0x10)
                s->chMask |= (uint16_t)(1 << c);
        s->drums = false;
        if (s->chMask == 0)                         // No PCjr part: the AdLib's (or the MT-32's, or the speaker's)
        {                                           // busiest channels, and the MT-32's drums as noise.
            uint16_t cnt[16] = { 0 };
            sciSong0Count(d + 33, d + len, cnt);
            s->chMask = sciSong0Pick(d, cnt, 0x04, true);
            if (!(s->chMask & ~(1u << 9)))
                s->chMask = sciSong0Pick(d, cnt, 0x01, true);
            if (!(s->chMask & ~(1u << 9)))
                s->chMask |= sciSong0Pick(d, cnt, 0x20, false);
            s->drums = (s->chMask >> 9 & 1) != 0;
        }
        s->str[0].beg = 33;
        s->str[0].end = len;
        s->nstr = 1;
    }
    else
    {
        uint32_t at = 0, pick = 0xFFFFFFFF, speaker = 0xFFFFFFFF, other = 0xFFFFFFFF;
        bool     rhythm = true;
        while (at < len && d[at] != 0xFF)
        {
            uint8_t type = d[at++];
            if (type == 0x13 && pick == 0xFFFFFFFF) pick = at;
            if (type == 0x12 && speaker == 0xFFFFFFFF) speaker = at;
            if ((type == 0x0C || (type == 0x00 && other == 0xFFFFFFFF)) && (other == 0xFFFFFFFF || type == 0x0C))
                other = at;                         // Else the MT-32's, or the AdLib's, without the rhythm.
            while (at + 6 <= len && d[at] != 0xFF)
            {
                uint32_t off = sciLe16(d + at + 2), sz = sciLe16(d + at + 4);
                if (type != 0xF0 && !s->pcm && off + 10 < len && d[off] == 0xFE)
                {
                    s->pcm = true;
                    s->pcmRate = sciLe16(d + off + 2);
                    s->pcmLen = sciLe16(d + off + 4);
                    s->pcmAt = off + 10;
                    (void)sz;
                }
                at += 6;
            }
            at++;
        }
        if (pick == 0xFFFFFFFF)
            pick = speaker;
        if (pick == 0xFFFFFFFF)
        {
            pick = other;
            rhythm = false;
        }
        for (at = pick; pick != 0xFFFFFFFF && at + 6 <= len && d[at] != 0xFF && s->nstr < SCI_STREAMS; at += 6)
        {
            uint32_t off = sciLe16(d + at + 2), sz = sciLe16(d + at + 4);
            if (off + 2 >= len || sz < 3 || d[off] == 0xFE || (d[off] & 0x0F) == 15 || (!rhythm && (d[off] & 0x0F) == 9))
                continue;
            if (off + sz > len)
                sz = len - off;
            s->chMask |= (uint16_t)(1 << (d[off] & 0x0F));
            s->str[s->nstr].beg = off + 2;
            s->str[s->nstr].end = off + sz;
            s->nstr++;
        }
    }
    if (s->pcm)
    {
        if (s->pcmRate < 2000 || s->pcmRate > 30000)
            s->pcmRate = 11025;
        if (s->pcmAt + s->pcmLen > len)
            s->pcmLen = len - s->pcmAt;
        s->nstr = 0;
        s->length = s->pcmLen * 60 / s->pcmRate + 1;
    }
}

// The song's length and its channel 15 events: from the first track that has channel 15
// (the control channel every device's track carries), else the first track. SCI0: one stream
// after a byte and 16 channels' two.
static SCI_HOT void sciSongParse(t_SciSong *s)
{
    uint32_t len;
    const uint8_t *d = sciLoad(SR_SOUND, s->num, &len);
    s->ok = false;
    s->nev = 0;
    s->length = 0;
    s->loopTick = 0;
    if (d == NULL || len < 8)
        return;
    if (SCI_SND0)
    {
        if (len <= 33)
            return;
        sciSongStream(s, d + 33, d + len);
        sciSongSort(s);
        sciSongSetup(s, d, len);
        return;
    }
    uint32_t at = 0, track = 0xFFFFFFFF, first = 0xFFFFFFFF;
    while (at < len && d[at] != 0xFF)
    {
        uint8_t type = d[at++];
        uint32_t ch = at;
        bool has15 = false;
        while (at + 6 <= len && d[at] != 0xFF)
        {
            uint16_t off = sciLe16(d + at + 2), sz = sciLe16(d + at + 4);
            if (off + 2u <= len && sz >= 2 && (d[off] & 0x0F) == 15 && d[off] != 0xFE)
                has15 = true;
            at += 6;
        }
        at++;
        if (type == 0xF0)
            continue;
        if (first == 0xFFFFFFFF)
            first = ch;
        if (has15 && track == 0xFFFFFFFF)
            track = ch;
    }
    if (track == 0xFFFFFFFF)
        track = first;
    if (track == 0xFFFFFFFF)
        return;
    for (at = track; at + 6 <= len && d[at] != 0xFF; at += 6)
    {
        uint32_t off = sciLe16(d + at + 2), sz = sciLe16(d + at + 4);
        if (off >= len || sz < 2 || d[off] == 0xFE)
            continue;
        if (off + sz > len)
            sz = len - off;
        sciSongStream(s, d + off + 2, d + off + sz);
    }
    sciSongSort(s);
    sciSongSetup(s, d, len);
}

// ---------------------------------------------------------------------------
// The AY's voices
// ---------------------------------------------------------------------------
typedef struct { int8_t song; uint8_t ch, note, vel, rel; bool on, noise; uint32_t age; } t_SciVoice;
static t_SciVoice sciVoice[SCI_VOICES];
static uint32_t   sciVoiceAge, sciDrumN;          // sciDrumN: drums played, for the log.
static int        sciPcmSong = -1;                  // The song whose sample is playing.
static uint16_t   sciMasterVol = 15;
static bool       sciSoundOn = true;

static SCI_HOT int sciVoices(void)
{
    return sciPcmSong >= 0 ? SCI_VOICES - 1 : SCI_VOICES;
}

static SCI_HOT void sciNoteOn(int song, int ch, int note, int vel)
{
    int n = sciVoices(), v = -1;
    for (int i = 0; i < n && v < 0; i++)            // That note again.
        if (sciVoice[i].song == song && sciVoice[i].ch == ch && sciVoice[i].note == note && (sciVoice[i].on || sciVoice[i].rel))
            v = i;
    for (int i = 0; i < n && v < 0; i++)            // A free voice.
        if (!sciVoice[i].on && !sciVoice[i].rel)
            v = i;
    for (int i = 0; i < n && v < 0; i++)            // One that is dying away.
        if (!sciVoice[i].on)
            v = i;
    if (v < 0)                                      // The oldest.
    {
        v = 0;
        for (int i = 1; i < n; i++)
            if (sciVoice[i].age < sciVoice[v].age)
                v = i;
    }
    t_SciVoice *p = &sciVoice[v];
    p->song = (int8_t)song;
    p->ch = (uint8_t)ch;
    p->note = (uint8_t)note;
    p->vel = (uint8_t)vel;
    p->rel = 0;
    p->on = true;
    p->noise = false;
    p->age = ++sciVoiceAge;
}

// A drum: noise on a voice that is free or dying away (never a note's), dying away at once.
static SCI_HOT void sciDrumOn(int song, int note, int vel)
{
    int n = sciVoices(), v = -1;
    for (int i = 0; i < n && v < 0; i++)
        if (!sciVoice[i].on && !sciVoice[i].rel)
            v = i;
    for (int i = 0; i < n && v < 0; i++)
        if (!sciVoice[i].on && (sciVoice[i].noise || sciVoice[i].rel > 3))
            v = i;
    if (v < 0)
        return;
    t_SciVoice *p = &sciVoice[v];
    p->song = (int8_t)song;
    p->ch = 9;
    p->note = (uint8_t)note;
    p->vel = (uint8_t)vel;
    p->on = false;
    p->rel = 1;
    p->noise = true;
    sciDrumN++;
    p->age = ++sciVoiceAge;
}

static SCI_HOT int sciDrumNoise(int note)           // General MIDI drums to a noise period.
{
    switch (note)
    {
    case 35: case 36:                     return 28;   // bass drum
    case 38: case 40: case 37: case 39:   return 10;   // snare, clap
    case 42: case 44: case 46:            return 1;    // hi-hat
    case 49: case 51: case 52: case 55: case 57: case 59: return 3;    // cymbals
    case 41: case 43: case 45: case 47: case 48: case 50: return 18;   // toms
    default:                              return 6;
    }
}

static SCI_HOT void sciNoteOff(int song, int ch, int note)     // note -1: all of the channel's; ch -1: the song's
{
    for (int i = 0; i < SCI_VOICES; i++)
    {
        t_SciVoice *p = &sciVoice[i];
        if (p->song != song || (ch >= 0 && p->ch != ch) || (note >= 0 && p->note != note) || !p->on)
            continue;
        p->on = false;
        p->rel = 1;
    }
}

static SCI_HOT void sciVoicesOff(int song)
{
    for (int i = 0; i < SCI_VOICES; i++)
        if (sciVoice[i].song == song)
        {
            sciVoice[i].on = false;
            sciVoice[i].rel = 0;
            sciVoice[i].song = -1;
        }
}

// A stream's next time.
static SCI_HOT void sciStrDelta(const uint8_t *d, t_SciStr *st)
{
    while (st->pos < st->end)
    {
        uint8_t b = d[st->pos++];
        if (b == 0xF8)
        {
            st->at += 240;
            continue;
        }
        st->at += b;
        return;
    }
    st->done = true;
}

// The song's notes to tick t: played, or (seeking) only its channels' settings.
static SCI_HOT void sciSongNotes(t_SciSong *s, const uint8_t *d, uint32_t t, bool play)
{
    int song = (int)(s - sciSongs);
    for (int i = 0; i < s->nstr; i++)
    {
        t_SciStr *st = &s->str[i];
        while (!st->done && st->at <= t)
        {
            if (st->pos >= st->end)
            {
                st->done = true;
                break;
            }
            uint8_t b = d[st->pos];
            if (b & 0x80)
            {
                st->cmd = b;
                st->pos++;
            }
            uint8_t cmd = st->cmd;
            if (cmd == 0xFC || cmd == 0)
            {
                st->done = true;
                break;
            }
            if (cmd == 0xF0)
                while (st->pos < st->end && d[st->pos++] != 0xF7) ;
            else
            {
                int n = (cmd & 0xF0) == 0xC0 || (cmd & 0xF0) == 0xD0 ? 1 : 2;
                if (st->pos + n > st->end)
                {
                    st->done = true;
                    break;
                }
                uint8_t a = d[st->pos], v = n > 1 ? d[st->pos + 1] : 0;
                int c = cmd & 0x0F;
                st->pos += n;
                if (s->chMask >> c & 1)
                    switch (cmd & 0xF0)
                    {
                    case 0x90:
                        if (c == 9 && s->drums)
                        {
                            if (v && play)
                                sciDrumOn(song, a, v);
                        }
                        else if (v == 0)
                            sciNoteOff(song, c, a);
                        else if (play)
                            sciNoteOn(song, c, a, v);
                        break;
                    case 0x80: sciNoteOff(song, c, a); break;
                    case 0xB0:
                        if (a == 7)
                            s->chVol[c] = v;
                        else if (a == 0x7B || a == 0x78)
                            sciNoteOff(song, c, -1);
                        break;
                    case 0xE0: s->bend[c] = (int16_t)((a | v << 7) - 8192); break;
                    default: break;
                    }
            }
            sciStrDelta(d, st);
        }
    }
}

// Its notes from the start, on to just before tick t, silently.
static SCI_HOT void sciSongSeek(t_SciSong *s, const uint8_t *d, uint32_t t)
{
    sciVoicesOff((int)(s - sciSongs));
    for (int c = 0; c < 16; c++)
    {
        s->chVol[c] = 127;
        s->bend[c] = 0;
    }
    for (int i = 0; i < s->nstr; i++)
    {
        t_SciStr *st = &s->str[i];
        st->at = 0;
        st->pos = st->beg;
        st->cmd = 0;
        st->done = false;
        sciStrDelta(d, st);
    }
    if (t > 0)
        sciSongNotes(s, d, t - 1, false);
}

static SCI_HOT const uint8_t *sciSongData(t_SciSong *s)
{
    uint32_t len;
    return s->nstr || s->pcm ? sciLoad(SR_SOUND, s->num, &len) : NULL;
}

static SCI_HOT void sciPcmStop(int song)
{
    if (sciPcmSong >= 0 && (song < 0 || song == sciPcmSong))
    {
        sciHostPcm(NULL, 0, 0);
        sciPcmSong = -1;
    }
}

// A stream's events: its length, and those of channel 15.
static SCI_HOT void sciSongStream(t_SciSong *s, const uint8_t *p, const uint8_t *e)
{
    {
        uint32_t t = 0;
        uint8_t cmd = 0;
        while (p < e)
        {
            uint8_t delta = *p++;
            if (delta == 0xF8)
            {
                t += 240;
                continue;
            }
            t += delta;
            if (p >= e)
                break;
            uint8_t b = *p;
            if (b & 0x80)
            {
                cmd = b;
                p++;
            }
            if (cmd == 0xFC)
                break;
            if (cmd == 0xF0)
            {
                while (p < e && *p++ != 0xF7) ;
                continue;
            }
            int n = (cmd & 0xF0) == 0xC0 || (cmd & 0xF0) == 0xD0 ? 1 : 2;
            if (p + n > e)
                break;
            if (cmd == 0xCF && s->nev < SCI_SONG_EVS)
            {
                t_SciSongEv *v = &s->ev[s->nev++];
                v->tick = t;
                v->kind = p[0] == 127 ? SE_LOOPMARK : SE_SIGNAL;
                v->value = p[0];
            }
            else if (cmd == 0xBF && (p[0] == 0x60 || p[0] == 0x52) && s->nev < SCI_SONG_EVS)
            {
                t_SciSongEv *v = &s->ev[s->nev++];
                v->tick = t;
                v->kind = p[0] == 0x60 ? SE_CUE : SE_HOLD;
                v->value = p[1];
            }
            p += n;
        }
        if (t > s->length)
            s->length = t;
    }
}

static SCI_HOT void sciSongSort(t_SciSong *s)
{
    for (int i = 1; i < s->nev; i++)                // In time order.
    {
        t_SciSongEv v = s->ev[i];
        int j = i;
        while (j > 0 && s->ev[j - 1].tick > v.tick)
        {
            s->ev[j] = s->ev[j - 1];
            j--;
        }
        s->ev[j] = v;
    }
    s->ok = true;
}

static SCI_HOT void sciSongStop(uint16_t o)
{
    t_SciSong *s = sciSongOf(o);
    if (s == NULL)
        return;
    if (SCI_SND0)                                // Its signal only when it came to its end.
    {
        sciSet(o, sel_state, 0);
        if (s->signal == SCI_SIG_END)
            sciSet(o, sel_signal, SCI_SIG_END);
    }
    else
    {
        sciSet(o, sel_handle, 0);
        sciSet(o, sel_signal, SCI_SIG_END);
    }
    s->dataInc = 0;
    s->signal = SCI_SIG_END;
    s->playing = false;
    sciVoicesOff((int)(s - sciSongs));
    sciPcmStop((int)(s - sciSongs));
}

static SCI_HOT void sciSongDispose(uint16_t o)
{
    t_SciSong *s = sciSongOf(o);
    if (s == NULL)
        return;
    sciSongStop(o);
    s->used = false;
    if (SCI_SND0)
        sciSet(o, sel_state, 0);
    else
    {
        sciSet(o, sel_handle, 0);
        sciSet(o, sel_nodePtr, 0);
    }
}

static SCI_HOT void sciSongInit(uint16_t o)
{
    if (sciSongOf(o))
        sciSongDispose(o);
    t_SciSong *s = NULL;
    for (int i = 0; i < SCI_SONGS && !s; i++)
        if (!sciSongs[i].used)
            s = &sciSongs[i];
    if (s == NULL)
        return;
    memset(s, 0, sizeof(*s) - sizeof(s->ev));
    s->used = true;
    s->obj = o;
    s->num = (int16_t)sciGet(o, sel_number);
    s->loop = sciGet(o, sel_loop2);
    s->volume = (int16_t)sciGet(o, sel_vol);
    s->hold = -1;
    sciSongParse(s);
    if (s->ok)
        sciSet(o, SCI_SND0 ? sel_state : sel_nodePtr, SCI_SND0 ? 1 : o);
}

static SCI_HOT void sciSongPlay(uint16_t o)
{
    t_SciSong *s = sciSongOf(o);
    if (s == NULL)
    {
        sciSongInit(o);
        if ((s = sciSongOf(o)) == NULL)
            return;
    }
    if (s->num != (int16_t)sciGet(o, sel_number))
    {
        sciSongDispose(o);
        sciSongInit(o);
        if ((s = sciSongOf(o)) == NULL)
            return;
    }
    sciSet(o, sel_handle, o);
    if (SCI_SND0)
        sciSet(o, sel_state, 3);
    else
    {
        sciSet(o, sel_nodePtr, o);
        sciSet(o, sel_min, 0);
        sciSet(o, sel_sec, 0);
        sciSet(o, sel_frame, 0);
        sciSet(o, sel_signal, 0);
    }
    s->loop = sciGet(o, sel_loop2);
    s->volume = (int16_t)sciGet(o, sel_vol);
    s->hold = -1;
    s->start = sciHostTicks();
    s->loopTick = 0;
    s->next = 0;
    s->dataInc = 0;
    s->signal = 0;
    s->playing = s->ok;
    s->paused = false;
    s->fadeDone = false;
    const uint8_t *d = s->playing ? sciSongData(s) : NULL;
    if (d != NULL)
    {
        sciSongSeek(s, d, 0);
        if (s->pcm && sciSoundOn && s->pcmLen > 0)
        {
            sciPcmStop(-1);
            sciVoice[SCI_PCM_CH].on = false;
            sciVoice[SCI_PCM_CH].rel = 0;
            sciVoice[SCI_PCM_CH].song = -1;
            sciPcmSong = (int)(s - sciSongs);
            sciHostPcm(d + s->pcmAt, s->pcmLen, s->pcmRate);
        }
    }
}

// Moves the song on to now: its events since the last look, then its end or its loop.
static SCI_HOT void sciSongRun(t_SciSong *s)
{
    if (!s->playing || s->paused)
        return;
    uint32_t now = sciHostTicks();
    const uint8_t *d = s->nstr ? sciSongData(s) : NULL;
    for (int guard = 0; guard < 8; guard++)
    {
        uint32_t t = now - s->start;
        while (s->next < s->nev && s->ev[s->next].tick <= t)
        {
            t_SciSongEv *v = &s->ev[s->next++];
            if (d != NULL)
                sciSongNotes(s, d, v->tick, true);
            switch (v->kind)
            {
            case SE_LOOPMARK:
                s->loopTick = v->tick;
                break;
            case SE_SIGNAL:
                if (v->tick)                        // SCI1 ignores signals on tick 0.
                    s->signal = v->value;
                break;
            case SE_CUE:
                s->dataInc++;
                break;
            case SE_HOLD:
                if ((int16_t)v->value == s->hold)
                {
                    s->start = now - s->loopTick;
                    s->next = 0;
                    while (s->next < s->nev && s->ev[s->next].tick <= s->loopTick)
                        s->next++;
                    t = s->loopTick;
                    if (d != NULL)
                        sciSongSeek(s, d, s->loopTick);
                }
                break;
            default:
                break;
            }
        }
        if (d != NULL)
            sciSongNotes(s, d, t < s->length ? t : s->length, true);
        if (t < s->length)
            return;
        if (s->loop)
            s->loop--;
        if (!(s->loop || s->hold > 0) || s->length == 0)
        {
            s->signal = SCI_SIG_END;
            sciVoicesOff((int)(s - sciSongs));
            return;
        }
        // Loop: on from the loop mark, its events skipped over.
        s->start += s->length - s->loopTick;
        s->next = 0;
        while (s->next < s->nev && s->ev[s->next].tick <= s->loopTick)
            s->next++;
        if (d != NULL)
            sciSongSeek(s, d, s->loopTick);
        if (s->pcm && sciPcmSong == (int)(s - sciSongs))      // The sample again.
        {
            const uint8_t *p = sciSongData(s);
            if (p != NULL)
                sciHostPcm(p + s->pcmAt, s->pcmLen, s->pcmRate);
        }
    }
}

static SCI_HOT void sciSongUpdateCues(uint16_t o)
{
    t_SciSong *s = sciSongOf(o);
    if (s == NULL)
        return;
    if (!s->ok)
        sciSongStop(o);
    else
    {
        sciSongRun(s);
        if (s->signal == 0)
        {
            if (s->dataInc != sciGet(o, sel_dataInc))
            {
                sciSet(o, sel_dataInc, s->dataInc);
                sciSet(o, sel_signal, (uint16_t)(s->dataInc + 127));
            }
        }
        else
        {
            sciSet(o, sel_signal, s->signal);
            if (s->signal == SCI_SIG_END)
                sciSongStop(o);
        }
    }
    if (s->fadeDone)
    {
        s->fadeDone = false;
        sciSet(o, sel_signal, SCI_SND0 ? SCI_SIG_END : 0x00FE);
        if (s->stopAfterFade || SCI_SND0)
            sciSongStop(o);
    }
    s->signal = 0;
    if (SCI_SND0)
    {
        sciSet(o, sel_loop2, s->loop);
        return;
    }
    uint32_t t = s->playing ? sciHostTicks() - s->start : 0;
    sciSet(o, sel_min, (uint16_t)(t / 3600));
    sciSet(o, sel_sec, (uint16_t)(t % 3600 / 60));
    sciSet(o, sel_frame, (uint16_t)(t % 60 / 2));
    sciSet(o, sel_flags, sciGet(o, sel_flags) & ~2);
}

// Each frame: the songs on to now, and the voices to the AY. A voice's loudness as the PCjr's: the
// channel's volume and the note's velocity, less the master volume; a note let go dies away.
static SCI_HOT void sciSndFrame(void)
{
    static uint16_t period[128];
    if (period[69] == 0)
        for (int n = 0; n < 128; n++)
        {
            int   m = n;
            while (m < 45)                                      // As low as the PCjr goes (110 Hz).
                m += 12;
            float f = 440.0f * powf(2.0f, (float)(m - 69) / 12.0f);
            int   p = (int)(111861.0f / f + 0.5f);              // The AY's clock, 1.79 MHz, over 16.
            period[n] = (uint16_t)(p < 1 ? 1 : p > 4095 ? 4095 : p);
        }
    for (int i = 0; i < SCI_SONGS; i++)
        if (sciSongs[i].used && sciSongs[i].playing && !sciSongs[i].paused)
            sciSongRun(&sciSongs[i]);
    uint8_t mixer = 0x40 | 0x3F;                    // Port A out, B in; no noise; tones as they sound.
    int     n = sciVoices();
    for (int i = 0; i < n; i++)
    {
        t_SciVoice *p = &sciVoice[i];
        int level = 0;
        if ((p->on || p->rel) && p->song >= 0)
        {
            t_SciSong *s = &sciSongs[p->song];
            int attn = (15 - (s->chVol[p->ch] >> 3)) + (3 - (p->vel >> 5)) + (15 - sciMasterVol) + p->rel * 2;
            if (!SCI_SND0 && s->volume >= 0 && s->volume < 127)
                attn += (127 - s->volume) >> 3;
            if (s->paused || !s->playing)
                attn = 15;
            level = attn >= 15 ? 0 : 15 - (attn < 0 ? 0 : attn);
            if (p->rel)
            {
                if (level == 0)
                {
                    p->rel = 0;
                    p->song = -1;
                }
                else
                    p->rel++;
            }
            if (level && sciSoundOn && p->noise)
            {
                level = level > 2 ? level - 2 : level;
                sciHostPsg(6, sciDrumNoise(p->note));
                mixer &= (uint8_t)~(8 << i);
            }
            else if (level && sciSoundOn)
            {
                int per = period[p->note & 127];
                if (s->bend[p->ch])
                    per = (int)((float)per * powf(2.0f, -(float)s->bend[p->ch] / (8192.0f / 12.0f * 1.0f) / 12.0f));
                per = per < 1 ? 1 : per > 4095 ? 4095 : per;
                sciHostPsg(i * 2, per & 0xFF);
                sciHostPsg(i * 2 + 1, per >> 8);
                mixer &= (uint8_t)~(1 << i);
            }
            else
                level = 0;
        }
        sciHostPsg(8 + i, level);
    }
    sciHostPsg(7, mixer);
}

// SCI0: the songs' cues, each time the scripts look for an event.
static SCI_HOT void sciSnd0Cues(void)
{
    for (int i = 0; i < SCI_SONGS; i++)
        if (sciSongs[i].used && (sciSongs[i].playing || sciSongs[i].signal))
            sciSongUpdateCues(sciSongs[i].obj);
}

static SCI_HOT uint16_t kDoSound0(int argc, uint16_t argp)
{
    int op = K(0);
    uint16_t o = argc > 1 ? K(1) : 0;
    t_SciSong *s = o ? sciSongOf(o) : NULL;
    switch (op)
    {
    case 0:  sciSongInit(o); break;
    case 1:  sciSongPlay(o); break;
    case 3:  sciSongDispose(o); break;
    case 4:
    {
        uint16_t old = sciSoundOn;
        if (argc > 1)
            sciSoundOn = K(1) != 0;
        if (!sciSoundOn)
            sciPcmStop(-1);
        return old;
    }
    case 5:  sciSongStop(o); break;
    case 6:                                         // pause (1) or go on (0): the one playing
    {
        bool pause = argc > 1 && K(1) != 0;
        uint32_t now = sciHostTicks();
        for (int i = 0; i < SCI_SONGS; i++)
        {
            t_SciSong *p = &sciSongs[i];
            if (!p->used || !p->playing || p->paused == pause)
                continue;
            if (pause) p->pausedAt = now;
            else       p->start += now - p->pausedAt;
            p->paused = pause;
            if (pause)
                sciPcmStop(i);
            sciSet(p->obj, sel_state, pause ? 2 : 3);
        }
        break;
    }
    case 8:
    {
        uint16_t old = sciMasterVol;
        if (argc > 1)
            sciMasterVol = (uint16_t)(KS(1) < 0 ? 0 : KS(1) > 15 ? 15 : KS(1));
        return old;
    }
    case 9:  if (s) s->loop = sciGet(o, sel_loop2); break;
    case 10: if (s) s->fadeDone = true; break;      // fade: done at once
    case 11: return 9;                              // polyphony: as an AdLib
    case 12:
        for (int i = 0; i < SCI_SONGS; i++)
            if (sciSongs[i].used)
                sciSongStop(sciSongs[i].obj);
        break;
    default:
        break;
    }
    return sciAcc;
}

// Which DoSound numbers an SCI1 game uses: 1 early (Init 5, Play 7), 0 late (Init 6, Play 8), -1 not known yet
// (its Sound class not loaded).

static SCI_HOT int sciSndScheme(void)
{
    static const char *const ops[0x40] = {
        [0x17] = "v", [0x18] = "v", [0x19] = "v", [0x1A] = "v", [0x1C] = "v", [0x1F] = "v", [0x20] = "vb", [0x21] = "vb",
        [0x22] = "vb", [0x23] = "vvb", [0x25] = "b", [0x28] = "v", [0x2B] = "vb", [0x2C] = "v", [0x2D] = "bv",
        [0x30] = "v", [0x31] = "v", [0x32] = "v", [0x33] = "v", [0x34] = "v", [0x35] = "v", [0x36] = "v", [0x37] = "v",
        [0x38] = "v", [0x39] = "v", [0x3A] = "v" };
    if (sciSndEarly >= 0)
        return sciSndEarly;
    if (sel_nodePtr < 0)                            // no nodePtr: SCI0's sounds
        return sciSndEarly = 2;
    for (int i = 0; i < sciClassN; i++)
    {
        uint16_t c = sciClassAddr[i];
        if (c == 0 || strcmp(sciObjName(c), "Sound") != 0)
            continue;
        uint16_t m = sciMethod(c, sel_play);
        t_SciScript *sc = m ? sciScriptOf(m) : NULL;
        if (sc == NULL)
            break;
        const uint8_t *d = sciImg + sc->img;
        int pushed = -1, isobj = 0;
        for (uint32_t pc = (uint32_t)(m - sc->base), n = 0; pc < SCI_ILEN(sc) && n < 400; n++)
        {
            int ext = d[pc++], op = ext >> 1, b = ext & 1;
            uint16_t a0 = 0;
            const char *k = op >= 0x40 ? "v" : ops[op] ? ops[op] : "";
            for (int j = 0; k[j]; j++)
            {
                uint16_t v = (k[j] == 'v' && !b) ? sciLe16(d + pc) : d[pc];
                pc += (k[j] == 'v' && !b) ? 2 : 1;
                if (j == 0)
                    a0 = v;
            }
            if (op == 0x1C)
                pushed = a0;
            else if (op == 0x24)                    // ret: not found
                break;
            else if (op == 0x21 && a0 == 6)         // callk IsObject: only late games
                isobj = 1;
            else if (op == 0x21 && a0 == 0x2D)      // callk DoSound: the last pushi is the subfunction
            {
                sciSndEarly = pushed == 1 ? 2 : pushed == 7 ? 1 : pushed == 8 ? 0 : !isobj;
                return sciSndEarly;
            }
        }
        break;
    }
    return sciVer == 0 ? 2 : 0;                     // Sound not loaded yet: a guess, not kept
}

static SCI_HOT uint16_t kDoSound(int argc, uint16_t argp)
{
    if (SCI_SND0)
        return kDoSound0(argc, argp);
    int op = K(0);
    if (sciSndScheme() == 1)                        // early SCI1's numbers as the late ones
    {
        static const uint8_t late[16] = { 0, 1, 2, 3, 20, 6, 7, 8, 9, 10, 11, 17, 18, 19, 12, 13 };
        op = op < 16 ? late[op] : 13;
    }
    uint16_t o = argc > 1 ? K(1) : 0;
    t_SciSong *s = o ? sciSongOf(o) : NULL;
    switch (op)
    {
    case 0:                                         // master volume
    {
        uint16_t old = sciMasterVol;
        if (argc > 1)
            sciMasterVol = (uint16_t)(KS(1) < 0 ? 0 : KS(1) > 15 ? 15 : KS(1));
        return old;
    }
    case 1:                                         // mute
    {
        uint16_t old = sciSoundOn;
        if (argc > 1)
            sciSoundOn = K(1) != 0;
        return old;
    }
    case 3:  return 9;                              // polyphony: as an AdLib
    case 4:  return 1;                              // audio capability
    case 6:  sciSongInit(o); break;
    case 7:  sciSongDispose(o); break;
    case 8:  sciSongPlay(o); break;
    case 9:  sciSongStop(o); break;
    case 10:                                        // pause: one song, or all of them
    {
        bool pause = argc > 2 ? K(2) != 0 : true;
        uint32_t now = sciHostTicks();
        for (int i = 0; i < SCI_SONGS; i++)
        {
            t_SciSong *p = &sciSongs[i];
            if (!p->used || (o && p->obj != o) || p->paused == pause)
                continue;
            if (pause) p->pausedAt = now;
            else       p->start += now - p->pausedAt;
            p->paused = pause;
        }
        break;
    }
    case 11:                                        // fade: done at once
        if (s && argc >= 5)
        {
            int to = KS(2) < 0 ? 0 : KS(2) > 127 ? 127 : KS(2);
            bool stop = argc >= 6 && K(5) != 0;
            if (s->volume == to && !stop)
                break;
            s->volume = (int16_t)to;
            s->fadeDone = true;
            s->stopAfterFade = stop;
        }
        break;
    case 12: if (s && argc > 2) s->hold = KS(2); break;
    case 14:
        if (argc > 2)
        {
            if (s) s->volume = KS(2);
            sciSet(o, sel_vol, K(2));
        }
        break;
    case 15: break;
    case 16:
        if (argc > 2)
        {
            uint16_t lc = KS(2) == -1 ? 0xFFFF : 1;
            sciSet(o, sel_loop2, lc);
            if (s) s->loop = lc;
        }
        break;
    case 17: sciSongUpdateCues(o); break;
    case 19: return 0;
    case 20:
        if (s)
        {
            s->loop = sciGet(o, sel_loop2);
            s->volume = (int16_t)sciGet(o, sel_vol);
        }
        break;
    default:
        break;
    }
    return sciAcc;
}

static SCI_HOT void sciSndInit(void)
{
    sciPcmStop(-1);
    memset(sciSongs, 0, sizeof(sciSongs));
    memset(sciVoice, 0, sizeof(sciVoice));
    for (int i = 0; i < SCI_VOICES; i++)
        sciVoice[i].song = -1;
    sciPcmSong = -1;
}
