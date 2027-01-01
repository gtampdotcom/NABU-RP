// nabu_ctx.h - NABU: where the engine is, for what the joystick's one button does there.
#ifndef NABU_CTX_H__
#define NABU_CTX_H__
#include "../fb_port.h"

struct NabuContext {
	uint8_t _was;
	NabuContext(int ctx) : _was(fbContext) { fbContext = ctx; }
	~NabuContext() { fbContext = _was; }
};
extern void nabuWaitsForKeys(); // the cutscene looks at the keys: the button is not to skip it
#endif
