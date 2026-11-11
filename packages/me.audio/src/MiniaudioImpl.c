/* miniaudio's implementation, compiled once for package me.audio, with stb_vorbis so .ogg files
   decode (miniaudio itself reads wav, flac and mp3). Nothing else includes miniaudio.h: the
   package's API (me/audio/AudioEngine.h) hides it. */
#define STB_VORBIS_HEADER_ONLY
#include "stb_vorbis.c"

#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"

#undef STB_VORBIS_HEADER_ONLY
#include "stb_vorbis.c"
