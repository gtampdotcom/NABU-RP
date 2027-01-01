/*
 * nabu_none.cpp - NABU: what only the other releases need (Amiga, Macintosh, PC-98, .SEQ films): not here. The game is
 * started as the DOS release, so none of it is called.
 * Copyright (c) 2027 NABU persona contributors. GNU General Public License v3.0.
 */
#include "decode_mac.h"
#include "fs.h"
#include "resource.h"
#include "resource_aba.h"
#include "resource_mac.h"
#include "resource_paq.h"
#include "seq_player.h"
#include "util.h"

uint8_t *decodeLzss(File &f, uint32_t &decodedSize) { return 0; }
void decodeC103(const uint8_t *a3, int w, int h, DecodeBuffer *buf) {}
void decodeC211(const uint8_t *a3, int w, int h, DecodeBuffer *buf) {}

ResourceAba::ResourceAba(FileSystem *fs) {}
ResourceAba::~ResourceAba() {}
void ResourceAba::readEntries(const char *aba) {}
const ResourceAbaEntry *ResourceAba::findEntry(const char *name) const { return 0; }
uint8_t *ResourceAba::loadEntry(const char *name, uint32_t *size) { return 0; }

const char *ResourceMac::FILENAME1 = "";
const char *ResourceMac::FILENAME2 = "";
ResourceMac::ResourceMac(const char *filePath, FileSystem *) { _entries = 0; }
ResourceMac::~ResourceMac() {}
void ResourceMac::load() {}
const ResourceMacEntry *ResourceMac::findEntry(const char *name, int type) const { return 0; }
const ResourceMacEntry *ResourceMac::getEntry(int type, int num) const { return 0; }

ResourcePaq::ResourcePaq(FileSystem *fs) {}
ResourcePaq::~ResourcePaq() {}
bool ResourcePaq::open() { return false; }
uint8_t *ResourcePaq::loadEntry(const char *name, uint32_t *size) { return 0; }

SeqPlayer::SeqPlayer(SystemStub *stub, Mixer *mixer) {}
SeqPlayer::~SeqPlayer() {}
void SeqPlayer::play(File *f) {}
