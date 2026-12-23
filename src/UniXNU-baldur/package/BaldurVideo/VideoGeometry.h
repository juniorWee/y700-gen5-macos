// SPDX-License-Identifier: GPL-2.0-only
// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro commit 3365412ecd7bfe63fd7a7c83e309a25c8bec6119
// Copyright (c) 2022-2024 Qualcomm Innovation Center, Inc. All rights reserved.
// Copyright (c) 2026 Leo Zhang.
// VPU 3.5 decoder buffer size and geometry calculations for SM8750 (AVC, HEVC, VP9, AV1),
// ported directly from Linux drivers/media/platform/qcom/iris/:
//   iris_vpu_buffer.c (hfi_buffer_{bin,comv,non_comv,line,ibc,persist}_{h264d,h265d,vp9d,av1d})
//   iris_vpu_buffer.h (alignment and line/persist macros)
//   iris_buffer.c     (iris_yuv_buffer_size_{nv12,p010,qc08c,qc10c}, iris_dec_bitstream_buffer_size)
#pragma once
#include <stdint.h>
#include "vt/Sm8750VideoCaps.h"

namespace sm8750video { namespace session {

struct CodecGeometry {
  static constexpr unsigned ScratchSlots = 5;
  static constexpr unsigned kNumVppPipes = caps::kNumVppPipes; // sm8750_data.num_vpp_pipe = 4
  static constexpr unsigned kVpu4NumVppPipes = 2;              // kaanapali_data.num_vpp_pipe = 2

  caps::CodecId codec = caps::CodecId::Avc;
  uint32_t width = 0, height = 0, bitDepth = 8;
  unsigned numPipes = kNumVppPipes;
  bool vpu4x = false;
  uint32_t stride = 0, scanlines = 0;
  uint32_t uvOffset = 0, raw = 0, dpb = 0, input = 0, persist = 0;
  uint32_t bin = 0, comvPerPicture = 0, comvFixed = 0, nonComv = 0, line = 0, partial = 0;

  static constexpr uint64_t align(uint64_t x, uint64_t n) { return ((x + n - 1u) / n) * n; }
  static constexpr uint64_t ceilDiv(uint64_t x, uint64_t n) { return (x + n - 1u) / n; }
  static constexpr uint64_t numLcu(uint64_t w, uint64_t h, uint64_t lcu) { return ceilDiv(w, lcu) * ceilDiv(h, lcu); }
  static constexpr uint64_t max64(uint64_t a, uint64_t b) { return a > b ? a : b; }
  static constexpr uint64_t min64(uint64_t a, uint64_t b) { return a < b ? a : b; }

  static constexpr uint64_t sizeVpssLb(uint64_t w, uint64_t h) {
    uint64_t top = align(align(w, 32u) / 32u * 256u, 256u) + 31u * 256u;
    if (top < 32u * align(h, 8u)) top = 32u * align(h, 8u);
    const uint64_t llb = align((align(h, 8u) / 2u) * 64u, 32u);
    return 2u * top + 2u * llb;
  }

  // size_dpb_opb() in iris_vpu_buffer.c + TB-323FU 10-bit OPB sizing fix (patch 0111).
  static constexpr uint64_t sizeDpbOpb(uint64_t h, uint64_t lcuSize, bool tenBit) {
    const uint64_t maxTileHeight = ceilDiv(h, lcuSize) * lcuSize + 8u;
    uint64_t dpbOpb = 3u * ((maxTileHeight >> 3) * 256u);
    if (tenBit) dpbOpb *= 2u;
    return align(dpbOpb, 256u) * 2u;
  }

  // iris_dec_bitstream_buffer_size() in iris_buffer.c:393-416, floored to >= 8 MiB so any
  // admitted AU up to MaxAu fits hardware Bitstream slots.
  static uint64_t calcInputBytes(caps::CodecId id, uint64_t w, uint64_t h) {
    const uint64_t mbs4k = ceilDiv(4096u, 16u) * ceilDiv(2304u, 16u); // NUM_MBS_4K = 36864
    const uint64_t mbpf = ceilDiv(w, 16u) * ceilDiv(h, 16u);
    uint64_t baseMbs = mbs4k;
    uint64_t divFactor = 2u;
    if (mbpf > mbs4k) {
      divFactor = 4u;
      baseMbs = caps::kMaxMbpf;
    } else if (id == caps::CodecId::Vp9) {
      divFactor = 1u;
    }
    const uint64_t linuxSize = align((baseMbs * 256u * 3u / 2u) / divFactor, 4096u);
    constexpr uint64_t kFloorAu = 8u << 20;
    return linuxSize < kFloorAu ? kFloorAu : linuxSize;
  }

  // iris_vpu_dec_persist_size() / iris_vpu4x_dec_persist_size() in iris_vpu_buffer.c (+ patch 0085 AV1 VPU4x).
  static constexpr uint64_t calcPersistBytes(caps::CodecId id, bool vpu4 = false) {
    switch (id) {
    case caps::CodecId::Avc:
      // hfi_buffer_persist_h264d(): VPU 3.5 = 498176 (0x79a00); Iris 4.0 adds NUM_HW_PIC_BUF (32) * SIZE_ARP (9728) = 809472 (0xc5a00).
      return vpu4 ? align(498176u + 32u * 9728u, 256u) : 498176u;
    case caps::CodecId::Hevc:
      if (vpu4) {
        // hfi_vpu4x_buffer_persist_h265d(0): adds NUM_HW_PIC_BUF (32) * SIZE_H265D_ARP (9728).
        return align(100u * 1024u + 48u * 3072u + (128u * 32u + 1u) * 4u +
                     32u * (4096u + 9728u + 768u), 256u);
      }
      // hfi_buffer_persist_h265d(): includes SLIST + 48 DISPLAY_BUF + TILE + 32 SEI + 3D userdata.
      return 422144u;
    case caps::CodecId::Vp9: {
      const uint64_t vp9Comv = ((8192u + 63u) >> 6) * ((4320u + 63u) >> 6) * 8u * 8u * 2u * 8u;
      if (vpu4) {
        // hfi_vpu4x_buffer_persist_vp9d(): 2x aligned COMV + VP9_FRAME_INFO_BUF_SIZE_VPU4X (6400).
        return align(36u * 3840u, 256u) + align(vp9Comv, 256u) * 2u + align(34u, 256u) +
               align(3u * 128u, 256u) + align(32u * align(32u * 4u * 4u, 32u), 256u) +
               align(32u * 6400u, 256u) + 4096u;
      }
      // hfi_buffer_persist_vp9d() in iris_vpu_buffer.c:285-294.
      return align(36u * 3840u, 256u) + align(vp9Comv, 256u) + align(34u, 256u) +
             align(3u * 128u, 256u) + align(32u * align(32u * 4u * 4u, 32u), 256u) +
             align(32u * 6144u, 256u) + 4096u;
    }
    case caps::CodecId::Av1:
      if (vpu4) {
        // hfi_vpu4x_buffer_persist_av1d(0, 0, 0, 0) (TB-323FU patch 0085): adds 16 * SIZE_AV1D_ARP (9728).
        return align(768u * 2u + 512u + 16u * (65536u + 3328u + 9728u + 512u) +
                     16u * (1280u + 2u * 22784u) + 4096u, 256u);
      }
      // hfi_buffer_persist_av1d(0, 0, 0) in iris_vpu_buffer.c:336-348, 1023 (DRAP=0).
      return align(768u * 2u + 512u + 16u * (65536u + 3328u) +
                   16u * (1280u + 2u * 22784u) + 4096u + 512u * 16u, 256u);
    default:
      return 0u;
    }
  }

  static uint64_t calcAv1Ibc(uint64_t w, uint64_t h) {
    // size_av1d_ibc_nv12_ubwc & size_av1d_ibc_tp10_ubwc -> hfi_buffer_ibc_av1d (iris_vpu_buffer.c:818-931)
    const uint64_t halfH = (h + 1u) >> 1;
    const uint64_t ibc8 =
      align(align(w, 128u) * align(h, 32u), 4096u) +
      align(align(w, 128u) * align(halfH, 32u), 4096u) +
      align(align(ceilDiv(w, 32u), 64u) * align(ceilDiv(h, 8u), 16u), 4096u) +
      align(align(ceilDiv((w + 1u) >> 1, 16u), 64u) * align(ceilDiv(halfH, 8u), 16u), 4096u);

    const uint64_t yStride10 = align(align(w, 192u) * 4u / 3u, 256u);
    const uint64_t ibc10 =
      align(yStride10 * align(h, 16u), 4096u) +
      align(yStride10 * align(halfH, 16u), 4096u) +
      align(align(ceilDiv(w, 48u), 64u) * align(ceilDiv(h, 4u), 16u), 4096u) +
      align(align(ceilDiv((w + 1u) >> 1, 24u), 64u) * align(ceilDiv(halfH, 4u), 16u), 4096u);

    return align(max64(ibc8, ibc10), 256u);
  }

  bool configure(caps::CodecId id, uint32_t w, uint32_t h, uint32_t depth = 8, bool vpu4 = false) {
    *this = CodecGeometry{};
    if (!w || !h || (w & 1u) || (h & 1u) || !caps::codedDimensionsSupported(w, h) ||
        !caps::is10BitPixelFormatSupported(id, depth))
      return false;

    const uint64_t pipes = vpu4 ? kVpu4NumVppPipes : kNumVppPipes;
    const bool tenBit = (depth == 10u);
    const uint64_t sw = align(uint64_t(w) * (tenBit ? 2u : 1u), tenBit ? 256u : 128u);
    const uint64_t sh = align(h, 32u);
    const uint64_t halfH = ceilDiv(h, 2u);
    const uint64_t ySize = sw * sh;
    const uint64_t rawSize = align(ySize + sw * align(halfH, 16u), 4096u);

    uint64_t dpbSize = 0;
    if (depth == 8) {
      dpbSize =
        align(align(ceilDiv(w, 32u), 64u) * align(ceilDiv(h, 8u), 16u), 4096u) +
        align(align(w, 128u) * align(h, 32u), 4096u) +
        align(align(ceilDiv((w + 1u) >> 1, 16u), 64u) * align(ceilDiv(halfH, 8u), 16u), 4096u) +
        align(align(w, 128u) * align(halfH, 32u), 4096u);
    } else {
      const uint64_t dpbH = vpu4 ? sh : h; // Linux iris_yuv_buffer_size_qc10c uses fmt_dst.height = align(h, 32)
      const uint64_t dpbHalfH = ceilDiv(dpbH, 2u);
      const uint64_t packedStride = align(uint64_t(w) * 4u / 3u, 256u);
      dpbSize =
        align(align(ceilDiv(w, 48u), 64u) * align(ceilDiv(dpbH, 4u), 16u), 4096u) +
        align(packedStride * align(dpbH, 16u), 4096u) +
        align(align(ceilDiv(ceilDiv(w, 2u), 24u), 64u) * align(ceilDiv(dpbHalfH, 4u), 16u), 4096u) +
        align(packedStride * align(dpbHalfH, 16u), 4096u);
    }

    const uint64_t inSize = calcInputBytes(id, w, h);
    const uint64_t persistSize = calcPersistBytes(id, vpu4);
    const uint64_t nw = align(w, 16u), nh = align(h, 16u);
    const uint64_t thresholdYuv = (1280ull * 736ull * 3ull) >> 1;
    const uint64_t yuv16 = (nw * nh * 3ull) >> 1;
    const uint64_t binYuv = yuv16 <= thresholdYuv ? thresholdYuv : yuv16;

    uint64_t binSize = 0, comvUnit = 0, comvAdd = 0, nonComvSize = 0, lineSize = 0, partialSize = 0;
    if (id == caps::CodecId::Avc) {
      // hfi_buffer_bin_h264d, comv_h264d, non_comv_h264d, line_h264d
      binSize = (align(binYuv / pipes, 256u) + align((binYuv * 3u) / pipes, 256u)) * pipes;
      const uint64_t mbw = ceilDiv(w, 16u), mbh = ceilDiv(h, 16u), halfRows = (mbh + 1u) >> 1;
      comvUnit = align(align(align(mbw << 7, 16u) * halfRows, 64u) << 1, 512u) +
                 align(align(align(mbw << 2, 16u) * halfRows, 64u) << 1, 512u) + 512u;
      comvAdd = 512u;
      const uint64_t slices = ceilDiv(sh, 16u) * 48u;
      const uint64_t cmds = min64(slices, 1800u);
      nonComvSize = align(cmds * 128u, 256u) + align(min64(cmds * 512u, 1u << 20), 256u) + 65536u;
      const uint64_t fe =
        align(640u * nw * 3u, 256u) + align(64u * mbw, 256u) +
        pipes * align(64u * mbh, 256u) + align(16u * mbw, 256u) +
        pipes * align(16u * mbh, 256u) + align(384u * mbw, 256u) +
        align(mbw << 7, 256u) + 2u * align(nh * 32u, 256u) +
        align(ceilDiv(w, 64u) * ceilDiv(h, 64u) * 128u, 256u);
      lineSize = align(align(fe, 256u) + sizeVpssLb(w, h), 256u);
    } else if (id == caps::CodecId::Hevc) {
      // hfi_buffer_bin_h265d, comv_h265d, non_comv_h265d, line_h265d / vpu4x_buffer_line_h265d
      binSize = (align((binYuv * 2u) / pipes, 256u) * 2u) * pipes;
      const uint64_t comvW = vpu4 ? align(w, 32u) : w;
      const uint64_t comvH = vpu4 ? align(h, 32u) : h;
      comvUnit = align(ceilDiv(comvW, 16u) * ceilDiv(comvH, 16u) * 256u, 512u);
      comvAdd = 512u;
      const uint64_t cells = (align(w, 64u) / 16u) * (align(h, 64u) / 16u);
      const uint64_t cmds = min64(align(cells * 32u, 256u), 3601u);
      nonComvSize = align(cmds * 128u, 256u) + align(min64(align(cmds, 4u) * 512u, 1u << 20), 256u) +
                    align(32u * 20u * 22u * 4u, 256u) + align(4u * cells, 256u) +
                    align(32u * 2048u, 256u) + 4096u;
      if (vpu4) {
        // hfi_vpu4x_buffer_line_h265d() (TB-323FU patches 0087 + 0111, is_opb = true).
        constexpr uint64_t lcuSize = 16u;
        const uint64_t lcuH = ceilDiv(h, lcuSize);
        const uint64_t numLcuPerPipe = (lcuH / pipes) + (lcuH % pipes);
        const uint64_t feLeftLb =
          align(256u * numLcuPerPipe, 256u) * 4u +
          align(256u * 2u * numLcuPerPipe, 256u) * 2u +
          align(256u * numLcuPerPipe, 256u) +
          align(256u * 2u * numLcuPerPipe, 256u) +
          align(256u * 8u * numLcuPerPipe, 256u) * 4u;
        const uint64_t dpbOpb = sizeDpbOpb(h, lcuSize, tenBit) * pipes;
        const uint64_t seLeftLb = max64(
          (align(h, 16u) >> 3) * 16u,
          max64((align(h, 32u) >> 3) * 16u, (align(h, 64u) >> 3) * 16u));
        const uint64_t vspLeftLb = align(ceilDiv(h, 64u) * 128u, 256u);
        const uint64_t lcuW = ceilDiv(w, lcuSize);
        const uint64_t topLb =
          align(256u * lcuW, 256u) * 3u +
          align(256u * 2u * lcuW, 256u) * 2u +
          align(256u * 2u * (lcuW + 1u), 256u) * 3u +
          align(align(w, 64u) * 2u, 256u) +
          align(align(w, 64u) * 6u, 256u) +
          ceilDiv(w, 64u) * 128u;
        const uint64_t qpSize = ceilDiv(w, 64u) * ceilDiv(h, 64u) * 128u;
        lineSize =
          ((align(dpbOpb, 256u) + align(seLeftLb, 256u) + align(vspLeftLb, 256u)) * pipes) +
          align(feLeftLb, 256u) + align(topLb, 256u) + align(qpSize, 256u);
      } else {
        const uint64_t left = (uint64_t(h) + 63u) / 8u * 16u;
        lineSize =
          align(640u * (align(w, 64u) + 8u) * 2u, 256u) +
          align(64u * align(w, 64u) / 16u, 256u) +
          pipes * align(64u * align(h, 64u) / 16u, 256u) +
          pipes * align(left, 256u) +
          align(128u * ceilDiv(w, 16u), 256u) +
          align(384u * nw / 16u, 256u) +
          align(ceilDiv(w, 64u) * 128u, 256u) +
          pipes * align(ceilDiv(h, 64u) * 128u, 256u) +
          pipes * align(nh * 32u, 256u) +
          align(ceilDiv(w, 64u) * ceilDiv(h, 64u) * 128u, 256u) +
          sizeVpssLb(w, h);
      }
    } else if (id == caps::CodecId::Vp9) {
      // hfi_buffer_bin_vp9d & hfi_buffer_line_vp9d / hfi_vpu4x_buffer_line_vp9d (no COMV / NON_COMV)
      binSize = (align((binYuv * 1u / 2u * 2u) / pipes, 256u) +
                 align((binYuv * 3u / 2u * 2u) / pipes, 256u)) * pipes;
      const uint64_t seLeftCtrl = max64(((uint64_t(h) + 15u) >> 4) * 16u,
                                        max64(((uint64_t(h) + 31u) >> 5) * 16u, ((uint64_t(h) + 63u) >> 6) * 16u));
      const uint64_t w64 = align(align(w, 8u), 64u);
      const uint64_t seTopCtrl = ((uint64_t(w) + 15u) >> 4) * 64u;
      const uint64_t vspTop = ((w64 >> 6) * 64u * 8u) + 256u;
      const uint64_t qp = ceilDiv(w, 64u) * ceilDiv(h, 64u) * 128u;
      if (vpu4) {
        // hfi_vpu4x_buffer_line_vp9d() (iris_vpu_buffer.c + TB-323FU patch 0111, is_opb = true).
        constexpr uint64_t lcuSize = 64u;
        const uint64_t peTop = max64(ceilDiv(w, 16u) * 96u,
                                     max64(ceilDiv(w, 32u) * 192u, ceilDiv(w, 64u) * 384u));
        uint64_t vp9TopLb = align(align(vspTop, 256u) + align(seTopCtrl, 256u) + peTop, 256u);
        const uint64_t lcuW = ceilDiv(w, lcuSize);
        vp9TopLb += align(256u * lcuW, 256u) * 3u;
        vp9TopLb += align(256u * 8u * lcuW, 256u) * (2u + 3u);
        const uint64_t lcuH = ceilDiv(h, lcuSize);
        const uint64_t numLcuPerPipe = (lcuH / pipes) + (lcuH % pipes);
        uint64_t vp9FeLeftLb = align(256u * numLcuPerPipe, 256u) * 4u;
        vp9FeLeftLb += (align(256u * 8u * numLcuPerPipe, 256u) * 2u) +
                       align(256u * 3u * numLcuPerPipe, 256u) +
                       align(256u * 4u * numLcuPerPipe, 256u) +
                       (align(256u * 24u * numLcuPerPipe, 256u) * 4u);
        vp9FeLeftLb *= pipes;
        const uint64_t dpbOpb = sizeDpbOpb(h, lcuSize, tenBit);
        const uint64_t lbSize = vp9TopLb + vp9FeLeftLb + align(seLeftCtrl, 256u) * pipes +
                                dpbOpb * pipes + align(qp, 256u);
        lineSize = lbSize + dpbOpb * pipes;
      } else {
        const uint64_t feLeftCtrl = max64(((uint64_t(h) + 15u) >> 4) * 64u,
                                          max64(((uint64_t(h) + 31u) >> 5) * 64u, ((uint64_t(h) + 63u) >> 6) * 64u));
        const uint64_t feTopCtrl = (align(w, 64u) + 8u) * 10u * 2u;
        const uint64_t reconMeta = align((align(h, 8u) / 2u) * 64u, 32u);
        const uint64_t peTop = (w64 >> 6) * 176u;
        const uint64_t feTop = (w64 + 8u) * 10u * 2u;
        lineSize =
          align(feLeftCtrl, 256u) * pipes +
          align(seLeftCtrl, 256u) * pipes +
          align(vspTop, 256u) + align(feTopCtrl, 256u) +
          2u * align(reconMeta, 256u) + align(seTopCtrl, 256u) +
          align(peTop, 256u) + align(feTop, 256u) + align(qp, 256u) +
          sizeVpssLb(w, h) + 4096u;
      }
    } else if (id == caps::CodecId::Av1) {
      // hfi_buffer_bin_av1d, comv_av1d, line_av1d, ibc_av1d (no NON_COMV; TB-323FU patch 0085)
      binSize = (align((binYuv * 2u) / pipes, 256u) * 2u) * pipes;
      comvUnit = 2u * align(max64(numLcu(w, h, 64u) * 512u, numLcu(w, h, 128u) * 2816u), 256u);
      if (vpu4 && align(w, 32u) * align(h, 32u) <= 4096ull * 2176ull)
        comvAdd = 3u * comvUnit; // stock Iris 4.0 <=4K AV1 COMV +3 headroom
      const uint64_t w128 = align(w, 128u), h128 = align(h, 128u);
      const uint64_t feTopData = w128 * 20u + (w128 / 2u) * 12u * 2u;
      const uint64_t feLeftData =
        32u * (h128 + (h128 / 64u) * 16u) + 16u * (h128 / 2u + (h128 / 64u) * 8u) * 2u +
        24u * (h128 + (h128 / 64u) * 16u) + 24u * (h128 / 2u + (h128 / 64u) * 12u) * 2u +
        24u * (h128 + (h128 / 64u) * 16u) + 16u * (h128 + (h128 / 64u) * 16u) +
        16u * (h128 / 2u + (h128 / 64u) * 12u) * 2u;
      const uint64_t feTopCtrl = 10u * ceilDiv(w, 64u) * 16u;
      const uint64_t feLeftCtrl = 16u * (h128 / 16u + h128 / 64u) + 3u * 16u * (h128 / 64u);
      const uint64_t seTopCtrl = ((uint64_t(w) + 7u) / 8u) * 16u;
      const uint64_t seLeftCtrl = max64(ceilDiv(h, 16u) * 16u, max64(ceilDiv(h, 32u) * 16u, ceilDiv(h, 64u) * 16u));
      const uint64_t peTop = max64(ceilDiv(w, 16u) * 96u, max64(ceilDiv(w, 32u) * 192u, ceilDiv(w, 64u) * 384u));
      const uint64_t vspTop = max64(ceilDiv(w, 64u) * 1280u, ceilDiv(w, 128u) * 2304u);
      const uint64_t reconMeta = (align(h, 8u) / 2u) * 64u;
      const uint64_t qp = ceilDiv(w, 64u) * ceilDiv(h, 64u) * 128u;
      const uint64_t opbwr8 = (ceilDiv(align(w, 128u), 32u) + 63u) * 256u;
      const uint64_t opbwr10 = (ceilDiv(align(w, 256u), 48u) + 63u) * 256u;
      uint64_t lineCore =
        align(feTopData, 256u) + align(feTopCtrl, 256u) +
        align(feLeftData, 256u) * pipes + align(feLeftCtrl, 256u) * pipes +
        align(seLeftCtrl, 256u) * pipes + align(seTopCtrl, 256u) +
        align(peTop, 256u) + align(vspTop, 256u) +
        align(reconMeta, 256u) * 2u + align(qp, 256u);
      lineCore = align(lineCore + max64(opbwr8, opbwr10), 256u);
      lineSize = align((lineCore + sizeVpssLb(w, h)) * 2u, 256u);
      partialSize = calcAv1Ibc(w, h);
    }
    // Linux iris SM8550+ queues BUF_PARTIAL sized by hfi_buffer_ibc_av1d for every decoder codec
    // (iris_hfi_gen2.c:2045 sm8550_dec_ip_int_buf_tbl, iris_vpu_buffer.c:1291,2413,2620).
    partialSize = calcAv1Ibc(w, h);

    if (rawSize > UINT32_MAX || dpbSize > UINT32_MAX || inSize > UINT32_MAX ||
        persistSize > UINT32_MAX || binSize > UINT32_MAX ||
        comvUnit * 20u + comvAdd > UINT32_MAX || nonComvSize > UINT32_MAX ||
        lineSize > UINT32_MAX || partialSize > UINT32_MAX)
      return false;

    codec = id; width = w; height = h; bitDepth = depth; numPipes = unsigned(pipes); vpu4x = vpu4;
    stride = uint32_t(sw); scanlines = uint32_t(sh);
    uvOffset = uint32_t(ySize); raw = uint32_t(rawSize); dpb = uint32_t(dpbSize);
    input = uint32_t(inSize); persist = uint32_t(persistSize);
    bin = uint32_t(binSize); comvPerPicture = uint32_t(comvUnit); comvFixed = uint32_t(comvAdd);
    nonComv = uint32_t(nonComvSize); line = uint32_t(lineSize); partial = uint32_t(partialSize);
    return true;
  }

  uint32_t scratchBytes(unsigned slot, unsigned n) const {
    if (!width || !n) return 0;
    switch (slot) {
    case 0: return bin;
    case 1: return comvPerPicture ? (comvPerPicture * n + comvFixed) : 0u;
    case 2: return nonComv;
    case 3: return line;
    case 4: return partial;
    default: return 0u;
    }
  }
};

} }
