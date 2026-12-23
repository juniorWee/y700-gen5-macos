/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The audio DSP's packet router (GPR) and graph manager (APM/PRM) packets. This is WujiAudioReach.h of UniXNU-wuji (ixame, sister tablet
 * Y700 "Wuji", device-verified), itself UniXNU-sheng's ShengGpr.h and ShengAudioReach.h with the I2S interface, the data line and the
 * sample width as parameters; only the function prefix changed. "sheng", "wuji", "pandora" in the comments are the tablets a value was
 * proven on. Pure encoding: no I/O, no waits. */
#ifndef BALDUR_AUDIO_REACH_H
#define BALDUR_AUDIO_REACH_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define WGPR_HEADER_BYTES 24u
#define WGPR_DOMAIN_ADSP 2u
#define WGPR_DOMAIN_APPS 3u
#define WGPR_MAX_PACKET 512u
#define WGPR_MAX_LONG_PACKET 576u               /* for the one packet that is longer: WarDpOpen, 552 bytes */
#define WGPR_OP_BASIC_RESULT 0x02001005u        /* payload {opcode, status} */
#define WGPR_OP_APM_GET_SPF_STATE 0x01001021u
#define WGPR_OP_APM_SPF_STATE 0x02001007u       /* payload {status}: 1 ready */

#define WAR_APM_IID 1u
#define WAR_PRM_IID 2u
#define WAR_OP_GRAPH_OPEN 0x01001000u
#define WAR_OP_GRAPH_PREPARE 0x01001001u
#define WAR_OP_GRAPH_START 0x01001002u
#define WAR_OP_GRAPH_STOP 0x01001003u
#define WAR_OP_GRAPH_CLOSE 0x01001004u
#define WAR_OP_SET_CFG 0x01001006u
#define WAR_OP_MEM_MAP 0x0100100Cu
#define WAR_OP_MEM_UNMAP 0x0100100Du
#define WAR_OP_MEM_MAP_DONE 0x02001001u
#define WAR_OP_WRITE 0x0400100Au                /* DATA_CMD_WR_SH_MEM_EP_DATA_BUFFER_V2 (pandora spk14: V1 is refused) */
#define WAR_OP_WRITE_DONE 0x05001004u
#define WAR_OP_READ 0x0400100Bu                 /* DATA_CMD_RD_SH_MEM_EP_DATA_BUFFER_V2: an empty buffer for the capture stream */
#define WAR_OP_READ_DONE 0x05001005u
#define WAR_OP_PRM_REQUEST 0x0100100Fu
#define WAR_OP_PRM_RELEASE 0x01001010u
#define WAR_OP_PRM_REQUEST_DONE 0x02001002u
#define WAR_OP_PRM_RELEASE_DONE 0x02001003u

#define WAR_SG_PLAY 0x4001u
#define WAR_SG_SPEAKER 0x4005u
#define WAR_SG_CAPTURE 0x4003u                  /* iceland's numbers for the microphones (sheng has 0x4e03, 0x4e07) */
#define WAR_SG_MIC 0x4007u
#define WAR_SG_DP 0x400Bu                       /* the DisplayPort stream and its device, iceland's numbers (audioreach-topology's) */
#define WAR_SG_DP_DEVICE 0x4010u

/* LPASS clock ids of the PRM (AudioReach lpass_clk_id / Linux q6prm.h) and hardware votes. */
#define WAR_CLK_PRI_MI2S_IBIT 0x100u
#define WAR_CLK_TX_CORE_MCLK 0x30cu              /* 19.2 MHz: the LPASS TX and VA macros */
#define WAR_CLK_ATTR_COUPLE_NO 1u                /* DT canoe_snd qcom,mi2s-clk-attribute <1 ...> */
#define WAR_HW_MACRO 1u
#define WAR_HW_DCODEC 2u

/* I2S hardware endpoint (PARAM_ID_I2S_INTF_CFG): LPAIF type 0, interface 0 primary / 1 secondary, data line SD0 = 1 .. SD3 = 4. */
#define WAR_I2S_PRIMARY 0u
#define WAR_I2S_SECONDARY 1u
#define WAR_I2S_SD0 1u
#define WAR_I2S_SD1 2u
#define WAR_WS_INTERNAL 1u

typedef struct {
    uint32_t rate;           /* Hz */
    uint16_t bits;           /* 16 or 32 */
    uint16_t channels;       /* 1 or 2 */
} WarFormat;

typedef struct {
    uint32_t intf, sd_line, ws_src;
} WarI2s;

uint32_t baldur_audio_gpr_spf_query(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token);
uint32_t baldur_audio_ar_open_speaker_device(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token);
uint32_t baldur_audio_ar_config_speaker_device(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const WarFormat *f, const WarI2s *i2s);
uint32_t baldur_audio_ar_open_playback_stream(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token);
/* in: the stream's format (shared memory, decoder); out: what the converter hands the device (the I2S sample width). */
uint32_t baldur_audio_ar_config_playback_stream(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const WarFormat *in, const WarFormat *dev);
uint32_t baldur_audio_ar_config_playback_shmem(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const WarFormat *f);
uint32_t baldur_audio_ar_graph_command(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t opcode, uint32_t sg);
uint32_t baldur_audio_ar_map(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint64_t address, uint32_t bytes);
uint32_t baldur_audio_ar_write(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint64_t address, uint32_t handle, uint32_t bytes);
/* The capture direction: the codec DMA end point (LPAIF RXTX, TX3) and the stream behind it. */
uint32_t baldur_audio_ar_open_mic_device(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token);
uint32_t baldur_audio_ar_config_mic_device(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const WarFormat *f, uint32_t channel_mask);
uint32_t baldur_audio_ar_open_capture_stream(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token);
uint32_t baldur_audio_ar_config_capture_stream(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, const WarFormat *f);
uint32_t baldur_audio_ar_read(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint64_t address, uint32_t handle, uint32_t bytes);
/* The DisplayPort path, one command after the other in this order; 48 kHz, 16-bit stereo. The device comes first and is closed last. */
enum {WarDpDeviceOpen = 0, WarDpDeviceLog, WarDpDeviceLogCode, WarDpDeviceFormat, WarDpDevicePrepare, WarDpDeviceStart, WarDpOpen, WarDpDecoder,
      WarDpConverter, WarDpChannels, WarDpLog, WarDpLogCode, WarDpMemory, WarDpVolume, WarDpPrepare, WarDpStart, WarDpSteps};
uint32_t baldur_audio_ar_dp_step(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t step, uint32_t *opcode);
uint32_t baldur_audio_ar_dp_write(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint64_t address, uint32_t handle, uint32_t bytes);
uint32_t baldur_audio_ar_prm_clock(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t clock_id, uint32_t hz, uint32_t attribute);
uint32_t baldur_audio_ar_prm_vote(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint32_t block, int enable);

typedef struct {
    uint32_t opcode, token, src_port, dst_port;
    uint32_t result_opcode, status;  /* basic result: the command and its status (0 success); framework state: 1 ready; PRM: status */
    uint32_t handle;                 /* WAR_OP_MEM_MAP_DONE */
    uint64_t address;                /* write or read done: the buffer */
    uint32_t bytes;                  /* read done: how much of it is filled, from its beginning */
} WarAnswer;
enum {WarUnknown = 0, WarBasicResult = 1, WarMapped = 2, WarWriteDone = 3, WarReadDone = 4, WarFrameworkState = 5, WarPrmDone = 6, WarBad = -1};
int baldur_audio_ar_parse(const uint8_t *in, uint32_t length, WarAnswer *a);

#ifdef __cplusplus
}
#endif
#endif
