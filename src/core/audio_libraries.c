/* Libraries that are one header each. Nothing records: only the devices for playback are ever opened. */
#define DR_WAV_IMPLEMENTATION
#include <dr_wav.h>
#define DR_MP3_IMPLEMENTATION
#include <dr_mp3.h>
#define DR_FLAC_IMPLEMENTATION
#include <dr_flac.h>

#define MINIAUDIO_IMPLEMENTATION
#include "audio_device.h"
