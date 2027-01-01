/*
 * nabu_sys.cpp - what REminiscence needs of a system, for the NABU picoZ80: files, memory, the mixer, a music driver
 * for the PSG, the screen and the keys. Its own file.cpp, fs.cpp, mixer.cpp, util.cpp, systemstub_sdl.cpp and main.cpp
 * are not here: this is in their place.
 * REminiscence - Flashback interpreter, Copyright (C) 2005-2019 Gregory Montoir (cyx@users.sourceforge.net)
 * This file: Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
 */
#include <new>
#include <stdarg.h>
#include "file.h"
#include "fs.h"
#include "game.h"
#include "midi_driver.h"
#include "systemstub.h"
#include "util.h"

// ---------------------------------------------------------------------------
// C++ itself
// ---------------------------------------------------------------------------
#if !defined(NAPP_PARROT) || (defined(PICO_ON_DEVICE) && PICO_ON_DEVICE) // (the Parrot Cart's simulator has its own C++)
void *operator new(size_t n) { return fbMalloc(n); }
void operator delete(void *p) noexcept { fbFree(p); }
void operator delete(void *p, size_t) noexcept { fbFree(p); }
extern "C" void __cxa_pure_virtual() { fbFail("pure virtual"); }
#endif
#if !defined(NABU_HOST) && !defined(NAPP_PARROT)
extern "C" int __aeabi_atexit(void *, void (*)(void *), void *) { return 0; }
void *__dso_handle;
extern "C" int atexit(void (*)(void)) { return 0; }
extern "C" void __assert_func(const char *file, int line, const char *, const char *expr) {
	char buf[120];
	const char *p = strrchr(file, '/');
	snprintf(buf, sizeof(buf), "%s %d: %s", p ? p + 1 : file, line, expr);
	fbFail(buf);
}
#endif

// ---------------------------------------------------------------------------
// Messages
// ---------------------------------------------------------------------------
uint32_t g_debugMask;

static void say(const char *msg, va_list va, bool fatal) {
	char buf[160];
	vsnprintf(buf, sizeof(buf), msg, va);
	if (fatal) {
		fbFail(buf);
	}
	fbLog(buf);
}
#define SAY(fatal) va_list va; va_start(va, msg); say(msg, va, fatal); va_end(va)
void error(const char *msg, ...)   { SAY(true); }
void warning(const char *msg, ...) { SAY(false); }
void info(const char *msg, ...)    { SAY(false); }

// ---------------------------------------------------------------------------
// Files: the game's, by the names in its folder (read at the start), and the saved games, there too.
// ---------------------------------------------------------------------------
struct File_impl {
	enum { kBuf = 1024 };
	bool _ioErr, _write;
	char _name[104];
	uint32_t _pos, _size;
	uint32_t _bufAt, _bufLen;	// read: what _buf has of the file
	uint8_t *_out;			// written: all of it, saved when it is closed
	uint32_t _cap;
	uint8_t _buf[kBuf];
};

File::File() : _impl(0) {}
File::~File() { close(); }

static File_impl *newFile(bool write) {
	File_impl *f = (File_impl *)fbMalloc(sizeof(File_impl));
	if (!f) {
		error("No memory for a file");
	}
	memset(f, 0, offsetof(File_impl, _buf));
	f->_write = write;
	return f;
}

bool File::open(const char *filename, const char *mode, FileSystem *fs) {
	close();
	char name[104];
	uint32_t size;
	if (mode[0] != 'r' || !fbFind(filename, name, sizeof(name), &size)) {
		return false;
	}
	_impl = newFile(false);
	snprintf(_impl->_name, sizeof(_impl->_name), "%s", name);
	_impl->_size = size;
	return true;
}

bool File::open(const char *filename, const char *mode, const char *directory) { // a saved game
	close();
	if (mode[0] == 'z') {
		++mode;
	}
	uint32_t size = 0;
	if (mode[0] == 'r' && !fbSaveSize(filename, &size)) {
		return false;
	}
	_impl = newFile(mode[0] == 'w');
	snprintf(_impl->_name, sizeof(_impl->_name), "%s", filename);
	_impl->_size = size;
	return true;
}

void File::openMemoryBuffer(int initialCapacity) {
	close();
	_impl = newFile(true);
}

void File::close() {
	if (_impl) {
		if (_impl->_write && _impl->_out && _impl->_name[0]) {
			if (!fbWrite(_impl->_name, _impl->_out, _impl->_size)) {
				warning("Could not write %s", _impl->_name);
			}
		}
		fbFree(_impl->_out);
		fbFree(_impl);
		_impl = 0;
	}
}

bool File::ioErr() const { return _impl->_ioErr; }
uint32_t File::size() { return _impl->_size; }
void File::seek(int32_t off) { _impl->_pos = off; }
uint32_t File::tell() { return _impl->_pos; }

uint32_t File::read(void *ptr, uint32_t len) {
	File_impl *f = _impl;
	uint8_t *dst = (uint8_t *)ptr;
	uint32_t done = 0;
	if (f->_write) { // what was written
		done = (f->_pos < f->_size) ? MIN(len, f->_size - f->_pos) : 0;
		memcpy(dst, f->_out + f->_pos, done);
		f->_pos += done;
	}
	while (!f->_write && done < len && f->_pos < f->_size) {
		if (f->_pos >= f->_bufAt && f->_pos < f->_bufAt + f->_bufLen) {
			const uint32_t n = MIN(len - done, f->_bufAt + f->_bufLen - f->_pos);
			memcpy(dst + done, f->_buf + (f->_pos - f->_bufAt), n);
			done += n;
			f->_pos += n;
			continue;
		}
		const bool direct = (len - done >= (uint32_t)File_impl::kBuf);
		const uint32_t want = MIN(direct ? MIN(len - done, (uint32_t)0x8000) : (uint32_t)File_impl::kBuf, f->_size - f->_pos);
		const int got = fbRead(f->_name, f->_pos, direct ? dst + done : f->_buf, want);
		if (got <= 0) {
			break;
		}
		if (direct) {
			done += got;
			f->_pos += got;
		} else {
			f->_bufAt = f->_pos;
			f->_bufLen = got;
		}
	}
	if (done != len) {
		f->_ioErr = true;
		memset(dst + done, 0, len - done);
	}
	return done;
}

uint32_t File::write(const void *ptr, uint32_t len) {
	File_impl *f = _impl;
	if (f->_pos + len > f->_cap) {
		const uint32_t cap = MAX(f->_cap * 2, f->_pos + len + 0x8000);
		uint8_t *p = (uint8_t *)fbRealloc(f->_out, cap);
		if (!p) {
			f->_ioErr = true;
			return 0;
		}
		f->_out = p;
		f->_cap = cap;
	}
	memcpy(f->_out + f->_pos, ptr, len);
	f->_pos += len;
	if (f->_pos > f->_size) {
		f->_size = f->_pos;
	}
	return len;
}

uint8_t File::readByte() {
	File_impl *f = _impl;
	if (!f->_write && f->_pos >= f->_bufAt && f->_pos < f->_bufAt + f->_bufLen) {
		return f->_buf[f->_pos++ - f->_bufAt];
	}
	uint8_t b;
	read(&b, 1);
	return b;
}
uint16_t File::readUint16LE() { const uint8_t lo = readByte(); return (readByte() << 8) | lo; }
uint32_t File::readUint32LE() { const uint16_t lo = readUint16LE(); return (readUint16LE() << 16) | lo; }
uint16_t File::readUint16BE() { const uint8_t hi = readByte(); return (hi << 8) | readByte(); }
uint32_t File::readUint32BE() { const uint16_t hi = readUint16BE(); return (hi << 16) | readUint16BE(); }
void File::writeByte(uint8_t b) { write(&b, 1); }
void File::writeUint16LE(uint16_t n) { writeByte(n & 0xFF); writeByte(n >> 8); }
void File::writeUint32LE(uint32_t n) { writeUint16LE(n & 0xFFFF); writeUint16LE(n >> 16); }
void File::writeUint16BE(uint16_t n) { writeByte(n >> 8); writeByte(n & 0xFF); }
void File::writeUint32BE(uint32_t n) { writeUint16BE(n >> 16); writeUint16BE(n & 0xFFFF); }

FileSystem::FileSystem(const char *dataPath) : _impl(0) {}
FileSystem::~FileSystem() {}
bool FileSystem::exists(const char *filename) const {
	char name[104];
	uint32_t size;
	return fbFind(filename, name, sizeof(name), &size);
}

// ---------------------------------------------------------------------------
// The mixer: one channel out, at a low rate. mix() is called by the sound's interrupt.
// ---------------------------------------------------------------------------
Mixer::Mixer(FileSystem *fs, SystemStub *stub, const PrfMidiDriver *midiDriver, const char *midiSoundFont)
	: _fs(fs), _stub(stub), _premixHook(0), _premixHookData(0), _musicType(MT_NONE), _prf(this, fs, midiDriver, midiSoundFont), _sfx(this) {
	_musicTrack = -1;
	_backgroundMusicType = MT_NONE;
	memset(_channels, 0, sizeof(_channels));
}

static Mixer *volatile _mixing;

void Mixer::init() {
	memset(_channels, 0, sizeof(_channels));
	_premixHook = 0;
	_mixing = this;
}

void Mixer::free() {
	setPremixHook(0, 0);
	stopAll();
	_mixing = 0;
}

void Mixer::setPremixHook(PremixHook premixHook, void *userData) {
	LockAudioStack las(_stub);
	_premixHook = premixHook;
	_premixHookData = userData;
	if (!premixHook) {
		fbNotesOff();
	}
}

void Mixer::play(const uint8_t *data, uint32_t len, uint16_t freq, uint8_t volume) {
	LockAudioStack las(_stub);
	MixerChannel *to = 0;
	for (int i = 0; i < NUM_CHANNELS; ++i) {
		MixerChannel *ch = &_channels[i];
		if (ch->active && ch->soundData == data) { // repeat sound
			ch->soundPos = 0;
			ch->volume = volume;
			return;
		}
		if (!ch->active && !to) {
			to = ch;
		}
	}
	if (to) {
		to->active = true;
		to->volume = volume;
		to->soundData = data;
		to->soundSize = len;
		to->soundPos = 0;
		to->soundInc = (freq << FRAC_BITS) / fbRate();
	}
}

bool Mixer::isPlaying(const uint8_t *data) const {
	for (int i = 0; i < NUM_CHANNELS; ++i) {
		const volatile MixerChannel *ch = &_channels[i];
		if (ch->active && ch->soundData == data) {
			return true;
		}
	}
	return false;
}

uint32_t Mixer::getSampleRate() const { return fbRate(); }

void Mixer::stopAll() {
	LockAudioStack las(_stub);
	memset(_channels, 0, sizeof(_channels));
}

void Mixer::playMusic(int num, int tempo) {
	if (num >= 68 && num <= 75) { // level action sequence
		_sfx.play(num);
		if (_sfx._playing) {
			_musicType = MT_SFX;
		}
	} else { // cutscene
		_prf.play(num);
		if (_prf._playing) {
			_musicType = MT_PRF;
		}
	}
}

void Mixer::stopMusic() {
	if (_musicType == MT_PRF) {
		_prf.stop();
	} else if (_musicType == MT_SFX) {
		_sfx.stop();
	}
	_musicType = MT_NONE;
}

bool Mixer::mix(int16_t *out, int len) {
	int16_t stereo[64];
	bool any = false;
	memset(out, 0, len * sizeof(int16_t));
	if (_premixHook) {
		if (_musicType == MT_SFX) { // samples: the same left and right
			any = true;
			if (!_premixHook(_premixHookData, stereo, len)) {
				_premixHook = 0;
			}
			for (int i = 0; i < len; ++i) {
				out[i] = stereo[2 * i];
			}
		} else if (!_premixHook(_premixHookData, stereo, len)) { // notes: nothing in the buffer
			_premixHook = 0;
		}
	}
	for (int i = 0; i < NUM_CHANNELS; ++i) {
		MixerChannel *ch = &_channels[i];
		if (!ch->active) {
			continue;
		}
		any = true;
		const int volume = ch->volume;
		const int8_t *data = (const int8_t *)ch->soundData;
		uint32_t pos = ch->soundPos;
		for (int j = 0; j < len; ++j) {
			const uint32_t at = pos >> FRAC_BITS;
			if (at >= ch->soundSize) {
				ch->active = false;
				break;
			}
			out[j] = ADDC_S16(out[j], data[at] * 256 * volume / MAX_VOLUME);
			pos += ch->soundInc;
		}
		ch->soundPos = pos;
	}
	return any;
}

bool fbMix(int16_t *out, int n) {
	Mixer *m = _mixing;
	return m && m->mix(out, n);
}

// ---------------------------------------------------------------------------
// The DOS music was for an AdLib: its notes as they are, its instruments as far as the PSG goes: how loud, whether a
// note is held or dies away, and the drums.
// ---------------------------------------------------------------------------
struct MidiDriver_psg : MidiDriver {
	const uint8_t *_ins;
	int init() { return 0; }
	void fini() {}
	void reset(int rate) { fbNotesOff(); }
	void setInstrumentData(int channel, int num, const void *data) { _ins = (const uint8_t *)data; }
	void noteOff(int channel, int note, int velocity) { fbNoteOff(channel, note); }
	void noteOn(int channel, int note, int velocity) {
		const uint8_t *carrier = _ins + 0x20;
		const int level = 63 - (READ_LE_UINT16(carrier + 0x10) & 63); // 0.75 dB a step
		const bool held = READ_LE_UINT16(carrier + 0x0A) != 0;
		static const int8_t mult[16] = { -12, 0, 12, 19, 24, 28, 31, 34, 36, 38, 40, 40, 43, 43, 47, 47 }; // semitones
		const int pitch = note + 12 + mult[READ_LE_UINT16(carrier + 2) & 15]; // its note 48 is middle C
		fbNoteOn(channel, note, pitch, velocity * level / 63, READ_LE_UINT16(carrier + 12) & 15, READ_LE_UINT16(carrier + 8) & 15,
			held ? 0 : READ_LE_UINT16(carrier + 14) & 15, _ins[0] ? _ins[1] : 0);
	}
	void controlChange(int channel, int type, int value) {}
	void programChange(int channel, int num) {}
	void pitchBend(int channel, int lsb, int msb) {}
	void readSamples(short *samples, int len) {}
};
static MidiDriver *createPsg() { return new MidiDriver_psg; }
static const MidiDriverInfo midi_driver_psg = { "PSG", createPsg };
static const PrfMidiDriver _psgDriver = { MODE_ADLIB, TIMER_ADLIB_HZ, &midi_driver_psg };

// ---------------------------------------------------------------------------
// The screen, the keys, the time
// ---------------------------------------------------------------------------
static uint32_t _keysAt;
void nabuWaitsForKeys() { _keysAt = fbMs() | 1; }

struct SystemStub_nabu : SystemStub {
	Color _pal[256];
	uint32_t _yieldAt, _was;
	int _locks;
	bool _shown;
	bool *_pressed[FK_COUNT];	// what each key pressed: that is let go, wherever the game is then
	int _again;			// an event for the next look

	void init(const char *, int, int, bool, int, bool, const ScalerParameters *, int) {
		memset(&_pi, 0, sizeof(_pi));
		memset(_pal, 0, sizeof(_pal));
		memset(_pressed, 0, sizeof(_pressed));
		_yieldAt = fbMs();
		_locks = 0;
		_shown = false;
		_again = 0;
	}
	void destroy() {}
	bool hasWidescreen() const { return false; }
	void setScreenSize(int w, int h) {}
	void setPalette(const uint8_t *pal, int n) {
		for (int i = 0; i < n; ++i, pal += 3) {
			const Color c = { pal[0], pal[1], pal[2] };
			setPaletteEntry(i, &c);
		}
	}
	void getPalette(uint8_t *pal, int n) {
		for (int i = 0; i < n; ++i) {
			*pal++ = _pal[i].r;
			*pal++ = _pal[i].g;
			*pal++ = _pal[i].b;
		}
	}
	void setPaletteEntry(int i, const Color *c) {
		_pal[i] = *c;
		fbColour(i, c->r, c->g, c->b);
	}
	void getPaletteEntry(int i, Color *c) { *c = _pal[i]; }
	void setOverscanColor(int i) {}
	void copyRect(int x, int y, int w, int h, const uint8_t *buf, int pitch) {
		if (_shown) { // the last picture has not been seen yet
			yield();
		}
		fbCopy(x, y, w, h, buf, pitch);
	}
	void copyRectRgb24(int x, int y, int w, int h, const uint8_t *rgb) {}
	void zoomRect(int x, int y, int h, int w) {}
	void copyWidescreenLeft(int w, int h, const uint8_t *buf) {}
	void copyWidescreenRight(int w, int h, const uint8_t *buf) {}
	void copyWidescreenMirror(int w, int h, const uint8_t *buf) {}
	void copyWidescreenBlur(int w, int h, const uint8_t *buf) {}
	void copyWidescreenCDi(int w, int h, const uint8_t *buf, const uint8_t *pal) {}
	void clearWidescreen() {}
	void enableWidescreen(bool enable) {}
	void fadeScreen() {}
	void updateScreen(int shakeOffset) {
		fbShow(shakeOffset);
		_shown = true;
	}

	void yield() {
		fbYield();
		_yieldAt = fbMs();
		_shown = false;
	}

	bool *flag(int key) { // what a key is where the game is now
		const int ctx = fbContext;
		if (key == FK_ESC) {
			return (ctx == NCTX_GAME || ctx == NCTX_MENU) ? &_pi.escape : &_pi.backspace;
		}
		if (key == FK_INV) {
			return &_pi.backspace;
		}
		switch (ctx) {
		case NCTX_GAME:
			return (key == FK_GUN) ? &_pi.space : (key == FK_USE) ? &_pi.enter : &_pi.shift;
		case NCTX_MENU:
			return &_pi.enter;
		case NCTX_CUTSCENE: // a scene that looks at the keys gets the button; any other is skipped
			if (_keysAt != 0 && fbMs() - _keysAt < 1000) {
				return &_pi.shift;
			}
			return &_pi.backspace;
		case NCTX_INVENTORY: // it is closed, with the item chosen; GO: the score
			return (key == FK_USE) ? &_pi.enter : &_pi.backspace;
		default:
			return &_pi.backspace;
		}
	}

#if defined(NABU_HOST) || defined(NABU_SIM) // a test's: FBTEXT=n,n,...: these conversations, one after the other
	void testText() {
		static const char *p = getenv("FBTEXT");
		if (p && *p && fbContext == NCTX_GAME && _game->_textToDisplay == 0xFFFF) {
			_game->_textToDisplay = strtol(p, (char **)&p, 10);
			if (*p == ',') {
				++p;
			}
		}
	}
#endif
	Game *_game;

	void processEvents() {
#if defined(NABU_HOST) || defined(NABU_SIM)
		testText();
#endif
		if (_shown || fbMs() - _yieldAt > 20 || ++_was > 500) { // a loop that does not sleep
			_was = 0;
			yield();
		}
		static const uint8_t dirs[] = { 0, PlayerInput::DIR_UP, PlayerInput::DIR_DOWN, PlayerInput::DIR_LEFT, PlayerInput::DIR_RIGHT };
		uint32_t now = 0; // pressed in this look
		for (;;) {
			const int ev = _again ? _again : fbEvent();
			_again = 0;
			if (ev == 0) {
				return;
			}
			const bool down = (ev & FB_DOWN) != 0;
			const int key = ev & 0xFF;
			if (key >= FK_CHAR) {
				if (down) {
					_pi.lastChar = key & 0x7F;
				}
				continue;
			}
			if (key >= FK_COUNT) {
				continue;
			}
			if (!down && (now & (1 << key))) { // a short press: the game is to see it first
				_again = ev;
				return;
			}
			if (key <= FK_RIGHT) {
				_pi.dirMask = down ? (_pi.dirMask | dirs[key]) : (_pi.dirMask & ~dirs[key]);
			} else if (down) {
				_pressed[key] = flag(key);
				*_pressed[key] = true;
			} else if (_pressed[key]) {
				*_pressed[key] = false;
				_pressed[key] = 0;
			}
			if (down) {
				now |= 1 << key;
			}
		}
	}
	void sleep(int duration) {
		const uint32_t from = fbMs();
		do {
			yield();
		} while ((int)(fbMs() - from) < duration - 1);
	}
	uint32_t getTimeStamp() { return fbMs(); }
	void startAudio(AudioCallback callback, void *param) {}
	void stopAudio() {}
	uint32_t getOutputSampleRate() { return fbRate(); }
	void lockAudio() {
		const uint32_t irq = fbLock();
		if (_locks++ == 0) {
			_was2 = irq;
		}
	}
	void unlockAudio() {
		if (--_locks == 0) {
			fbUnlock(_was2);
		}
	}
	uint32_t _was2;
};

// ---------------------------------------------------------------------------
// The game
// ---------------------------------------------------------------------------
static const Features kFeaturesDOS = { true /* extended_intro */, false /* bigendian */, 1, true /* copy_protection */ };
const Features *g_features;
Options g_options;
const char *g_caption = "REminiscence";

void fbMain() {
	memset(&g_options, 0, sizeof(g_options)); // as its rs.cfg
	g_options.bypass_protection = true;
	g_options.enable_language_selection = true;
	g_options.fade_out_palette = true;
	g_options.use_seq_cutscenes = true;
	g_options.use_prf_music = true;
	g_options.play_caillou_cutscene = true;
	g_options.play_carte_cutscene = true;
	g_options.play_serrure_cutscene = true;
	g_options.play_gamesaved_sound = true;
	g_options.restore_memo_cutscene = true;
	g_features = &kFeaturesDOS;

	FileSystem fs("");
	Language lang = LANG_EN;
	static const struct { const char *name; Language lang; } cines[] = {
		{ "ENGCINE.TXT", LANG_EN }, { "FR_CINE.TXT", LANG_FR }, { "GERCINE.TXT", LANG_DE }, { "SPACINE.TXT", LANG_SP }, { "ITACINE.TXT", LANG_IT }
	};
	for (int i = 0; i < ARRAYSIZE(cines); ++i) {
		if (fs.exists(cines[i].name)) {
			lang = cines[i].lang;
			break;
		}
	}
	static SystemStub_nabu stub;
	stub.init(g_caption, 0, 0, false, 0, false, 0, 0);
	void *mem = fbCalloc(1, sizeof(Game));
	if (!mem) {
		error("Not enough memory");
	}
	Game *g = new (mem) Game(&stub, &fs, "", 0, kResourceTypeDOS, lang, kWidescreenNone, false, &_psgDriver, 0, 0);
	stub._game = g;
	g->run();
}
