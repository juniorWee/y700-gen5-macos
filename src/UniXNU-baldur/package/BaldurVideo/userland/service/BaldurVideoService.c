// SPDX-License-Identifier: BSD-2-Clause-Patent
// Hardware video decoding for programs in a sandbox (App Store programs, the media processes of Chrome and Firefox).
//
// Such a program may not open the decoder. On a Mac it asks VTDecoderXPCService instead. That service may open ours, but it leaves out every
// "paravirtualized" decoder, which is what the kernel offers (vt/Sm8750VideoVTHost.cpp), unless one is asked for by its name. This plug-in is
// listed as an ordinary hardware decoder; when it is chosen it asks for the kernel's decoder by name and hands that over.
//
// The way was found by yzddmr6 (onepluspad-2pro-macos, userland/video-service, BSD-2-Clause-Patent); olivezane's UniXNU-caihong 0953c30 has it for
// a kernel like this one, which shows the plug-in's directory in /System/Library/Video/Plug-Ins (patches/xnu-12377/0134).
#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CMFormatDescription.h>
#include <VideoToolbox/VTErrors.h>

extern const CFStringRef kVTVideoDecoderSpecification_DecoderID;
extern OSStatus VTSelectAndCreateVideoDecoderInstance(CMVideoCodecType codec, CFAllocatorRef allocator, CFDictionaryRef specification, CFTypeRef *decoder);

// The factory named in Info.plist (build-service.py). "paravirtualized:" is what VideoToolbox puts before the names the kernel gives; they are
// those of vt/Sm8750VideoCaps.h (build-service.py compares them).
__attribute__((visibility("default")))
OSStatus BaldurVideoServiceCreateInstance(CMVideoCodecType codec, CFAllocatorRef allocator, CFTypeRef *decoder)
{
    CFStringRef name;
    switch (codec) {
    case 'avc1': name = CFSTR("paravirtualized:org.baldur.sm8750video.decoder.avc"); break;
    case 'hvc1': name = CFSTR("paravirtualized:org.baldur.sm8750video.decoder.hevc"); break;
    case 'vp09': name = CFSTR("paravirtualized:org.baldur.sm8750video.decoder.vp9"); break;
    case 'av01': name = CFSTR("paravirtualized:org.baldur.sm8750video.decoder.av1"); break;
    default: return kVTCouldNotFindVideoDecoderErr;
    }
    const void *key = kVTVideoDecoderSpecification_DecoderID, *value = name;
    CFDictionaryRef specification = CFDictionaryCreate(allocator, &key, &value, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (!specification) return kVTAllocationFailedErr;
    const OSStatus status = VTSelectAndCreateVideoDecoderInstance(codec, allocator, specification, decoder);
    CFRelease(specification);
    return status;
}
