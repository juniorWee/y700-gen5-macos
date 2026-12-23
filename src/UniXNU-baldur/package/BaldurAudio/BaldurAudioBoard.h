/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The audio hardware of the Lenovo Legion Y700 Gen 5 (TB323FU "baldur", SM8850P). Every number is from the tablet's own device tree
 * (hwinfo/live.dts) unless a comment says otherwise. */
#ifndef BALDUR_AUDIO_BOARD_H
#define BALDUR_AUDIO_BOARD_H

/* Shared memory and doorbells. */
#define BA_SMEM_PA          0x81d00000ull   /* smem_region@81d00000 */
#define BA_SMEM_BYTES       0x00200000ull
#define BA_SMEM_MUTEX_PA    0x01f43000ull   /* syscon@1f40000, hwlock 3, 0x1000 apart */
#define BA_IPCC_PA          0x01106000ull   /* qcom,ipcc@1106000 */
#define BA_QMP_PA           0x0c300000ull   /* power-controller@c300000 (AOSS QMP), 0x400 bytes */
#define BA_QMP_BYTES        0x400u
#define BA_CMDDB_PA         0x81c60000ull   /* aop_cmd_db_region@81c60000 */
#define BA_CMDDB_BYTES      0x00020000u
#define BA_RSC_PA           0x18920000ull   /* apps_rsc, drv 2 */
#define BA_RSC_TCS          0xd00u          /* qcom,tcs-offset */
#define BA_RSC_SLOT         1u              /* active TCS 0-2: BaldurUsb takes 0, BaldurWcnPower 2 */

/* The audio DSP (remoteproc-adsp@03000000). */
#define BA_ADSP_PA          0xa1400000ull   /* adspslpi_region@a1400000 (iceland: 0x5000000 bytes) */
#define BA_ADSP_BYTES       0x04600000ull
#define BA_ADSP_DTB_PA      0xa1380000ull   /* q6_adsp_dtb_region@a1380000 */
#define BA_ADSP_DTB_BYTES   0x00080000ull
#define BA_PAS_ADSP         1u
#define BA_PAS_ADSP_DTB     36u
#define BA_ADSP_PID         2u              /* qcom,smp2p-adsp: remote-pid 2, items 443 (theirs), 429 (ours) */
#define BA_SMP2P_IN         443u
#define BA_SMP2P_OUT        429u
#define BA_ITEM_CRASH       423u
#define BA_ITEM_GLINK       478u            /* descriptor; 479 our FIFO, 480 theirs */
#define BA_ITEM_GLINK_TX    479u
#define BA_ITEM_GLINK_RX    480u
#define BA_GLINK_FIFO       0x4000u
#define BA_IPCC_LPASS       3u              /* mboxes <&ipcc 3 0> GLINK, <&ipcc 3 2> SMP2P */
#define BA_IPCC_AOP         0u
#define BA_SIGNAL_GLINK     0u              /* also the QMP doorbell of client 0 */
#define BA_SIGNAL_SMP2P     2u
#define BA_RAIL_LEVEL       384u            /* cx-uV-uA, mx-uV-uA <0x180 0>: what Android votes while the DSP starts */

/* Samples: low DRAM that is not in reserved-memory (the DSP refuses addresses above 4 GiB); XNU's memory starts at 0x8c0000000. */
#define BA_DMA_PA           0xac000000ull
#define BA_DP_DMA_OFFSET    0x8000u         /* its upper half: the DisplayPort stream; the speakers use 30 KiB */
#define BA_DMA_BYTES        0x10000u
#define BA_DSP_STREAM       1u              /* msm-audio-ion: iommus 0x1001 with sid-mask 0xf -> bits 63:32 of a DSP address */
#define BA_SMMU_PA          0x15000000ull   /* apps-smmu@15000000 */
#define BA_SMMU_BYTES       0x00100000ull

/* The speakers: primary MI2S (i2s0), data line 1 carries the sound, data line 0 the amplifiers' feedback (never driven here). */
#define BA_TLMM_PA          0x0f100000ull   /* pinctrl@f000000; pins from +0x100000, 0x1000 each */
#define BA_PIN_SCK          122u
#define BA_PIN_SD0          123u
#define BA_PIN_SD1          124u
#define BA_PIN_WS           125u

/* The amplifiers: two Awinic AW88461 (aw882xx driver, chip id 0x2308) on i2c@a90000 = QUP wrapper 1, serial engine 4. */
#define BA_AMPS             2u
#define BA_AMP0_ADDRESS     0x34u           /* aw882xx_smartpa@34: sound-channel 0 (left), reset-gpio 114 */
#define BA_AMP0_RESET       114u
#define BA_AMP1_ADDRESS     0x37u           /* aw882xx_smartpa@37: sound-channel 1 (right), reset-gpio 71 */
#define BA_AMP1_RESET       71u
#define BA_SE4_PA           0x00a90000ull
#define BA_SE4_BYTES        0x4000u
#define BA_PIN_SDA          36u             /* qupv3_se4_i2c: function 1, 2 mA, pull-up */
#define BA_PIN_SCL          37u
#define BA_GCC_PA           0x00100000ull   /* clock-controller@100000; offsets below from Linux gcc-kaanapali.c */
#define BA_GCC_VOTE         0x52008u        /* wrapper 1: 18 core_2x, 19 core, 20 m_axi, 21 s_ahb, 26 s4 (bits 0-6: Wi-Fi's PCIe) */
#define BA_GCC_VOTE_BITS    ((0xfu << 18) | (1u << 26))
#define BA_GCC_SE4_CBCR     0x183ccu
#define BA_GCC_SE4_RCG      0x183dcu

/* The microphones: two analogue ones (AMIC1 with bias 1, AMIC4 with bias 4: soc sound node, audio-routing) on a WCD9395 (wcd939x-codec),
 * whose transmitting half is on SoundWire master 2; hence the LPASS TX macro and TX_CODEC_DMA_TX_3, as in Android. */
#define BA_PIN_CODEC_RESET  161u            /* wcd939x_reset_active: high, 16 mA, no pull; asleep low */
#define BA_LPI_PINS_PA      0x07760000ull   /* LPASS pins, 0x1000 each: 0 clock, 1, 2, 14 data */
#define BA_LPI_PINS_BYTES   0x10000u
#define BA_VA_MACRO_PA      0x07660000ull
#define BA_TX_MACRO_PA      0x06ae0000ull
#define BA_MACRO_BYTES      0x1000u
#define BA_SOUNDWIRE_PA     0x07630000ull   /* swr2 */
#define BA_SOUNDWIRE_BYTES  0x10000u
#define BA_MIC_GAIN         12u             /* the converters' amplification in 1.5 dB steps: Android's "ADC1/ADC3 Volume" */
#define BA_MIC_DMA_PA       0xac010000ull   /* right behind the speakers' buffer, free for the same reason (iceland uses the same place) */
#define BA_MIC_DMA_BYTES    0x10000u
#endif
