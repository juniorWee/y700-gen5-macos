/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* What the kernel's camera service and the camera extension (extension/BaldurCameraExtension.m) say to each other. */
#ifndef BALDUR_CAMERA_ABI_H
#define BALDUR_CAMERA_ABI_H
#include <stdint.h>

#define kBaldurCameraService "BaldurCamera"                         /* IOService class */
#define kBaldurCameraEntitlement "org.baldur.camera.client"         /* only a program with this entitlement may open it */

enum {
    kBaldurCameraAbi = 1,
    kBaldurCameraFront = 0,
    kBaldurCameraRear = 1,
    kBaldurCameraCount = 2,
    kBaldurCameraSlots = 4,                                         /* frame buffers, one after the other in memory type 0 */

    /* Methods. All fields are little endian, as both sides are. */
    kBaldurCameraStart = 0,                                         /* in: scalar camera. Returns once the sensor streams */
    kBaldurCameraStop = 1,                                          /* returns once the sensor has no power */
    kBaldurCameraWait = 2,                                          /* in: scalars last sequence, ms. out: BaldurCameraFrame. Gives back the frame before */
    kBaldurCameraInfo = 3,                                          /* out: BaldurCameraInfoReply */
    kBaldurCameraMethods = 4,

    kBaldurCameraPattern = 1u << 0,                                 /* flags: the sensor's own colour bars, not a picture */
};

/* bayer: which colour stands at the frame's first pixel: 0 RGGB, 1 GRBG, 2 GBRG, 3 BGGR. RAW10 in groups of 5 bytes for 4 pixels. */
typedef struct {
    uint32_t abi, camera, slot, sequence;
    uint32_t width, height, stride, bytes;                          /* the frame is at slot * slotBytes and stays until the next call */
    uint32_t bayer, black, gain, exposure;                          /* gain: 256 is 1x; exposure in microseconds */
    uint32_t turn, flags, lost, reserved;                           /* turn: quarter turns clockwise that make the picture upright */
    uint64_t start;                                                 /* mach_absolute_time() at the frame's first line, to about a ms */
} BaldurCameraFrame;

typedef struct {
    uint32_t abi, cameras, slotBytes, slots;                        /* cameras: bit per camera that answered or was not asked yet */
    uint32_t state, camera, frames, lost;                           /* state: 0 off, 1 starting, 2 streams, 3 stopping */
    uint32_t mains, reserved;                                       /* 50 or 60 Hz lights, 0 no care */
} BaldurCameraInfoReply;

#endif
