// SPDX-License-Identifier: BSD-2-Clause-Patent
// The clips the tablet will be asked to decode (userland/build.py makes them), through the driver's own reading of them: the format as
// CoreMedia hands it over, then every access unit as the worker prepares it for the firmware. clip_host clip.mov ...
#import <AVFoundation/AVFoundation.h>
#include <cstdio>
#include <vector>
#include "Sm8750VideoVTContract.h"
#include "VideoZeroCopy.h"
#include "VideoLoad.h"
#include "VideoBuffers.h"
using namespace sm8750video;

static int failures;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL line %d: %s: ", __LINE__, #c); std::printf(__VA_ARGS__); std::printf("\n"); ++failures; } } while (0)

// The pictures of a .mov, or of a .clip (userland/make-clips: VP9 and AV1, which macOS cannot write).
static NSArray *samplesOf(const char *path)
{
  NSMutableArray *samples = [NSMutableArray array];
  if ([@(path).pathExtension isEqual:@"clip"]) {
    NSDictionary *clip = [NSPropertyListSerialization propertyListWithData:[NSData dataWithContentsOfFile:@(path)] options:0 format:nullptr error:nil];
    const char *kind = [clip[@"codec"] UTF8String];
    CMVideoFormatDescriptionRef about = nullptr;
    NSDictionary *more = @{(__bridge NSString *)kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms: @{clip[@"atom"]: clip[@"config"]}};
    CHECK(!CMVideoFormatDescriptionCreate(nullptr, CMVideoCodecType(kind[0] << 24 | kind[1] << 16 | kind[2] << 8 | kind[3]), [clip[@"width"] intValue],
              [clip[@"height"] intValue], (__bridge CFDictionaryRef)more, &about), "%s", path);
    for (NSData *picture in clip[@"pictures"]) {
      CMBlockBufferRef block = nullptr;
      CMSampleBufferRef sample = nullptr;
      const size_t bytes = picture.length;
      CMBlockBufferCreateWithMemoryBlock(nullptr, nullptr, bytes, nullptr, nullptr, 0, bytes, kCMBlockBufferAssureMemoryNowFlag, &block);
      CMBlockBufferReplaceDataBytes(picture.bytes, block, 0, bytes);
      CHECK(!CMSampleBufferCreateReady(nullptr, block, about, 1, 0, nullptr, 1, &bytes, &sample), "%s", path);
      [samples addObject:CFBridgingRelease(sample)];
      CFRelease(block);
    }
    CFRelease(about);
    return samples;
  }
  AVURLAsset *asset = [AVURLAsset URLAssetWithURL:[NSURL fileURLWithPath:@(path)] options:nil];
  dispatch_semaphore_t done = dispatch_semaphore_create(0);
  __block AVAssetTrack *track = nil;
  [asset loadTracksWithMediaType:AVMediaTypeVideo completionHandler:^(NSArray<AVAssetTrack *> *tracks, NSError *) {
    track = tracks.firstObject;
    dispatch_semaphore_signal(done);
  }];
  dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
  AVAssetReader *reader = [AVAssetReader assetReaderWithAsset:asset error:nil];
  AVAssetReaderTrackOutput *output = [AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:track outputSettings:nil];
  [reader addOutput:output];
  CHECK([reader startReading], "%s", path);
  for (CMSampleBufferRef sample; (sample = [output copyNextSampleBuffer]);) [samples addObject:CFBridgingRelease(sample)];
  return samples;
}

static void clip(const char *path)
{
  static codec::Config config;
  unsigned pictures = 0, keys = 0, bytes = 0, largest = 0;
  vtcontract::FormatReport report;
  config = codec::Config{};
  for (id one in samplesOf(path)) {
    CMSampleBufferRef sample = (__bridge CMSampleBufferRef)one;
    CMBlockBufferRef data = CMSampleBufferGetDataBuffer(sample);
    if (CMSampleBufferGetNumSamples(sample) != 1 || !data) continue;
    if (!pictures) {
      CMBlockBufferRef block = nullptr;
      CHECK(!CMVideoFormatDescriptionCopyAsBigEndianImageDescriptionBlockBuffer(nullptr, CMSampleBufferGetFormatDescription(sample),
                kCFStringEncodingMacRoman, nullptr, &block), "%s", path);
      std::vector<uint8_t> fds(CMBlockBufferGetDataLength(block));
      CMBlockBufferCopyDataBytes(block, 0, fds.size(), fds.data());
      CFRelease(block);
      std::vector<uint8_t> message(fds.size() + 256);
      const uint8_t uuid[16] = {1};
      vtwire::Writer w(message.data(), uint32_t(message.size()));
      w.header(vtwire::cc("dsta"), vtwire::FlagRequest, uuid, 1);
      w.raw(vtwire::cc(",fds"), vtwire::cc("=fds"), fds.data(), uint32_t(fds.size()));
      CHECK(w.ok() && vtcontract::formatRequest(message.data(), w.size(), report, &config), "%s: %s", path, report.decision);
    }
    std::vector<uint8_t> in(CMBlockBufferGetDataLength(data));
    CMBlockBufferCopyDataBytes(data, 0, in.size(), in.data());
    const bool first = !pictures;
    std::vector<uint8_t> out(in.size() + (first ? config.parameterBytes() : 0));
    codec::Picture picture;
    const uint32_t n = vtcontract::normalize(in.data(), uint32_t(in.size()), out.data(), uint32_t(out.size()), config, first);
    CHECK(codec::accessUnit(in.data(), uint32_t(in.size()), config, &picture), "%s picture %u", path, pictures);
    CHECK(n && codec::normalized(out.data(), n, config, &picture), "%s picture %u: %u bytes", path, pictures, n);
    keys += picture.idr;
    bytes += unsigned(in.size());
    largest = unsigned(in.size()) > largest ? unsigned(in.size()) : largest;
    ++pictures;
  }
  session::Layout layout;
  const uint32_t align = config.codecAlign();
  const uint32_t width = caps::codedAlignUp(config.s.codedWidth, align), height = caps::codedAlignUp(config.s.codedHeight, align);
  CHECK(layout.initCodec(config.codec(), width, height, config.depth, config.dpbFrames(), true), "%s", path);
  CHECK(largest <= layout.inputBytes(), "%s: %u > %u", path, largest, layout.inputBytes());
  vload::Demand demand;
  demand.mbpf = vload::mbpf(width, height); demand.pipes = 2; demand.fps = 60;
  std::printf("%s: %ux%u (coded %ux%u) depth %u profile %u level %u dpb %u: %u pictures, %u IDR, %u bytes, largest %u; arena %u KiB, 60/s needs OPP %u\n",
              path, config.s.width, config.s.height, width, height, config.depth, config.s.profile, config.s.level, config.dpbFrames(), pictures, keys,
              bytes, largest, layout.arenaBytes() / 1024, unsigned(vload::oppFor(demand.cycles(), SocProfile::Sm8850)));
  CHECK(pictures == 60 && keys, "%s", path);
}

int main(int argc, char **argv)
{
  @autoreleasepool {
    for (int i = 1; i < argc; ++i) clip(argv[i]);
  }
  std::printf("clips: %s\n", failures ? "FAILED" : argc > 1 ? "all accepted" : "none given");
  return failures != 0;
}
