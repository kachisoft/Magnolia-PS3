#pragma once
#include <ppu-types.h>
#include <stdbool.h>

// cellAudioOut controls and queries the system output. The separate
// cellAudio port in PSL1GHT accepts float PCM. Requested coding and sound
// mode readback cannot establish the physical link's payload.
#ifdef __cplusplus
extern "C" {
#endif

#define AUDIO_OUT_PRIMARY        0
#define AUDIO_OUT_SECONDARY      1

#define AUDIO_OUT_PORT_HDMI       0
#define AUDIO_OUT_PORT_SPDIF      1
#define AUDIO_OUT_PORT_ANALOG     2
#define AUDIO_OUT_DEVICE_AVAILABLE 1
#define AUDIO_OUT_STATE_ENABLED    0

// Coding identifiers as described by RPCS3's cellAudioOut ABI.
#define AUDIO_OUT_CODING_LPCM            0
#define AUDIO_OUT_CODING_AC3             1
#define AUDIO_OUT_CODING_MPEG1           2
#define AUDIO_OUT_CODING_MP3             3
#define AUDIO_OUT_CODING_MPEG2           4
#define AUDIO_OUT_CODING_AAC             5
#define AUDIO_OUT_CODING_DTS             6
#define AUDIO_OUT_CODING_ATRAC           7
#define AUDIO_OUT_CODING_TRUEHD          8   // name unconfirmed
#define AUDIO_OUT_CODING_DDPLUS          9
#define AUDIO_OUT_CODING_DTS_HD_HIGHRES  10  // name unconfirmed
#define AUDIO_OUT_CODING_DTS_HD_MASTER   11  // name unconfirmed
#define AUDIO_OUT_CODING_BITSTREAM       0xff

#define AUDIO_OUT_FS_48KHZ       0x04
#define AUDIO_OUT_FS_192KHZ      0x40

#define AUDIO_OUT_DOWNMIXER_NONE 0
#define AUDIO_OUT_DOWNMIXER_A    1
#define AUDIO_OUT_DOWNMIXER_B    2

typedef struct {
	u8  type;          // AUDIO_OUT_CODING_*
	u8  channel;
	u8  fs;
	u8  reserved;
	u32 layout;
} audioOutSoundMode;

typedef struct {
	u8  portType;
	u8  availableModeCount;
	u8  state;
	u8  reserved[3];
	u16 latency;
	audioOutSoundMode availableModes[16];
} audioOutDeviceInfo;

typedef struct {
	u8  state;
	u8  encoder;       // AUDIO_OUT_CODING_*
	u8  reserved[6];
	u32 downMixer;
	audioOutSoundMode soundMode;
} audioOutState;

typedef struct {
	u8  channel;
	u8  encoder;       // AUDIO_OUT_CODING_*
	u8  reserved[10];
	u32 downMixer;
} audioOutConfiguration;

// Bound in audio_out_stub.S / audio_out_fnid.c.
s32 audioOutGetNumberOfDevice(u32 audioOut);
s32 audioOutGetDeviceInfo(u32 audioOut, u32 deviceIndex, audioOutDeviceInfo *info);
s32 audioOutGetState(u32 audioOut, u32 deviceIndex, audioOutState *state);
s32 audioOutGetConfiguration(u32 audioOut, audioOutConfiguration *config, void *option);

// Returns the maximum channel count available for that coding type and sample
// rate, or 0 if the chain does not offer it.  A pure query -- it changes
// nothing, which is what makes it safe to call before anything else.
s32 audioOutGetSoundAvailability(u32 audioOut, u32 type, u32 fs, u32 option);
s32 audioOutGetSoundAvailability2(u32 audioOut, u32 type, u32 fs, u32 ch, u32 option);

s32 audioOutConfigure(u32 audioOut, audioOutConfiguration *config,
                      void *option, u32 waitForEvent);

typedef struct {
    s32 device_count, port_type;
    s32 lpcm, ac3, dts, eac3;  // 48 kHz availability, or a raw negative query error
    int advertised_eac3;       // HDMI device modes explicitly listing DD+ at 48 kHz
    bool configuration_valid, state_valid;
    audioOutConfiguration configuration;
    audioOutState state;
} AudioOutObservation;

AudioOutObservation audio_out_observe_primary(void);
int audio_out_eac3_pcm_channels(const AudioOutObservation *output,int mixer_slots);
const char *audio_out_port_name(s32 port_type);
const char *audio_out_coding_name(s32 coding);

// Widest LPCM the chain will take, in channels (2, 6, 8 ... ), or 0 if the
// query fails.  This is what decides whether a 7.1 output is offered at all:
// a soundbar that caps at 6 should not be shown a setting it cannot honour.
// Cached after the first call -- it is a property of the connected display,
// and the probe runs once at startup anyway.
int audio_out_lpcm_max_channels(void);

#ifdef __cplusplus
}
#endif
