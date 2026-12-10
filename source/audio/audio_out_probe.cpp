#include "audio_out.h"

// These are control-plane observations. A sink advertising a format and
// the system reporting a mode are independent of the bytes on the link.
AudioOutObservation audio_out_observe_primary(void)
{
    AudioOutObservation result={};
    result.device_count=audioOutGetNumberOfDevice(AUDIO_OUT_PRIMARY);
    result.port_type=-1;
    if(result.device_count==1) {
        audioOutDeviceInfo device={};
        if(audioOutGetDeviceInfo(AUDIO_OUT_PRIMARY,0,&device)==0 &&
           device.state==AUDIO_OUT_DEVICE_AVAILABLE) {
            result.port_type=device.portType;
            if(device.portType==AUDIO_OUT_PORT_HDMI && device.availableModeCount<=16) {
                for(unsigned i=0;i<device.availableModeCount;++i) {
                    const auto &m=device.availableModes[i];
                    if(m.type==AUDIO_OUT_CODING_DDPLUS && (m.fs&AUDIO_OUT_FS_48KHZ) &&
                       (m.channel==2 || m.channel==6 || m.channel==8) && m.channel>result.advertised_eac3)
                        result.advertised_eac3=m.channel;
                }
            }
        }
    }
    result.configuration_valid=audioOutGetConfiguration(AUDIO_OUT_PRIMARY,&result.configuration,nullptr)==0;
    result.state_valid=result.device_count==1 &&
        audioOutGetState(AUDIO_OUT_PRIMARY,0,&result.state)==0;
    result.lpcm=audioOutGetSoundAvailability(AUDIO_OUT_PRIMARY,AUDIO_OUT_CODING_LPCM,AUDIO_OUT_FS_48KHZ,0);
    result.ac3=audioOutGetSoundAvailability(AUDIO_OUT_PRIMARY,AUDIO_OUT_CODING_AC3,AUDIO_OUT_FS_48KHZ,0);
    result.dts=audioOutGetSoundAvailability(AUDIO_OUT_PRIMARY,AUDIO_OUT_CODING_DTS,AUDIO_OUT_FS_48KHZ,0);
    result.eac3=audioOutGetSoundAvailability(AUDIO_OUT_PRIMARY,AUDIO_OUT_CODING_DDPLUS,AUDIO_OUT_FS_48KHZ,0);
    return result;
}

int audio_out_eac3_pcm_channels(const AudioOutObservation *output,int mixer_slots)
{
    if(mixer_slots!=8 || output->lpcm<6 ||
       output->port_type==AUDIO_OUT_PORT_SPDIF || output->port_type==AUDIO_OUT_PORT_ANALOG) return 2;
    const auto &cfg=output->configuration;
    const auto &state=output->state;
    if(output->device_count==1 && output->port_type==AUDIO_OUT_PORT_HDMI && output->lpcm==8 &&
       output->configuration_valid && cfg.channel==8 && cfg.encoder==AUDIO_OUT_CODING_LPCM &&
       cfg.downMixer==AUDIO_OUT_DOWNMIXER_NONE && output->state_valid &&
       state.state==AUDIO_OUT_STATE_ENABLED && state.soundMode.type==AUDIO_OUT_CODING_LPCM &&
       state.soundMode.channel==8 && (state.soundMode.fs&AUDIO_OUT_FS_48KHZ) &&
       state.downMixer==AUDIO_OUT_DOWNMIXER_NONE) return 8;
    if((output->configuration_valid && cfg.encoder==AUDIO_OUT_CODING_LPCM && cfg.channel<6) ||
       (output->state_valid && state.soundMode.type==AUDIO_OUT_CODING_LPCM &&
        state.soundMode.channel<6)) return 2;
    return 6;
}

const char *audio_out_port_name(s32 port_type)
{
    switch(port_type) {
    case AUDIO_OUT_PORT_HDMI: return "HDMI";
    case AUDIO_OUT_PORT_SPDIF: return "Optical";
    case AUDIO_OUT_PORT_ANALOG: return "Analog";
    default: return "Unknown";
    }
}

const char *audio_out_coding_name(s32 coding)
{
    switch(coding) {
    case AUDIO_OUT_CODING_LPCM: return "LPCM";
    case AUDIO_OUT_CODING_AC3: return "AC-3";
    case AUDIO_OUT_CODING_DTS: return "DTS";
    case AUDIO_OUT_CODING_DDPLUS: return "E-AC-3";
    case AUDIO_OUT_CODING_BITSTREAM: return "Raw";
    default: return "Unknown";
    }
}

int audio_out_lpcm_max_channels(void)
{
    static int s_cached=-1;
    if(s_cached>=0) return s_cached;
    const s32 channels=audioOutGetSoundAvailability(AUDIO_OUT_PRIMARY,
        AUDIO_OUT_CODING_LPCM,AUDIO_OUT_FS_48KHZ,0);
    s_cached=channels>0?channels:0;
    return s_cached;
}
