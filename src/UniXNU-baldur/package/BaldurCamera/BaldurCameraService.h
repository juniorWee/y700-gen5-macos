// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Between BaldurCamera.cpp, which owns the cameras, and BaldurCameraService.cpp, which lets programs ask for them.
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOReturn.h>
#include "BaldurCameraAbi.h"

// who: one connection. Only one at a time has a camera, others get kIOReturnBusy.
IOReturn baldur_camera_begin(const void *who, uint32_t camera);     // returns once the sensor sends, or why it does not
IOReturn baldur_camera_end(const void *who);                        // returns once the sensor has no power; harmless for everybody else
IOReturn baldur_camera_next(const void *who, uint32_t last, uint32_t ms, BaldurCameraFrame *frame);
void baldur_camera_info(BaldurCameraInfoReply *info);
IOMemoryDescriptor *baldur_camera_frames(void);                     // retained; null before the first picture

extern "C" bool baldur_camera_service_start(void);                  // after this file's classes are registered
