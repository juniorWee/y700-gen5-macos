// SPDX-License-Identifier: BSD-2-Clause-Patent
// A film of the main screen for the lab, without sound: baldur-record SECONDS FILE [SCALE]  (H.264 in a .mov, 60 pictures a second at most,
// SCALE 1 = the panel's pixels, 0.5 = half). Runs in the user's session; needs the screen-capture permission or the entitlement the build gives it.
#import <AVFoundation/AVFoundation.h>
#import <AppKit/AppKit.h>

@interface Done : NSObject <AVCaptureFileOutputRecordingDelegate>
@property dispatch_semaphore_t finished;
@property NSError *error;
@end
@implementation Done
- (void)captureOutput:(AVCaptureFileOutput *)output didStartRecordingToOutputFileAtURL:(NSURL *)url fromConnections:(NSArray *)connections
{
    (void)output; (void)url; (void)connections;
    puts("recording");
    fflush(stdout);
}
- (void)captureOutput:(AVCaptureFileOutput *)output didFinishRecordingToOutputFileAtURL:(NSURL *)url fromConnections:(NSArray *)connections error:(NSError *)error
{
    (void)output; (void)url; (void)connections;
    self.error = error;
    dispatch_semaphore_signal(self.finished);
}
@end

int main(int argc, char **argv)
{
    @autoreleasepool {
        if (argc < 3) return fputs("usage: baldur-record SECONDS FILE [SCALE]\n", stderr), 2;
        const double seconds = atof(argv[1]), scale = argc > 3 ? atof(argv[3]) : 1.0;
        NSString *path = @(argv[2]);
        if (seconds <= 0 || seconds > 600 || scale <= 0 || scale > 1) return fputs("seconds 1 to 600, scale up to 1\n", stderr), 2;
        AVCaptureSession *session = [AVCaptureSession new];
        session.sessionPreset = AVCaptureSessionPresetHigh;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        AVCaptureScreenInput *input = [[AVCaptureScreenInput alloc] initWithDisplayID:CGMainDisplayID()];
        input.minFrameDuration = CMTimeMake(1, 60);
        input.scaleFactor = scale;
        input.capturesCursor = NO;
        input.capturesMouseClicks = NO;
#pragma clang diagnostic pop
        if (![session canAddInput:input]) return puts("the screen cannot be captured"), 1;
        [session addInput:input];
        AVCaptureMovieFileOutput *output = [AVCaptureMovieFileOutput new];
        if (![session canAddOutput:output]) return puts("no film output"), 1;
        [session addOutput:output];
        [NSFileManager.defaultManager removeItemAtPath:path error:nil];
        Done *done = [Done new];
        done.finished = dispatch_semaphore_create(0);
        [session startRunning];
        [output startRecordingToOutputFileURL:[NSURL fileURLWithPath:path] recordingDelegate:done];
        [NSRunLoop.mainRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:seconds]];
        [output stopRecording];
        const long late = dispatch_semaphore_wait(done.finished, dispatch_time(DISPATCH_TIME_NOW, 15 * NSEC_PER_SEC));
        [session stopRunning];
        NSDictionary *info = [NSFileManager.defaultManager attributesOfItemAtPath:path error:nil];
        AVURLAsset *asset = [AVURLAsset URLAssetWithURL:[NSURL fileURLWithPath:path] options:nil];
        printf("%s: %llu bytes, %.1f s%s%s\n", path.UTF8String, [info[NSFileSize] unsignedLongLongValue], CMTimeGetSeconds(asset.duration),
               late ? ", the writer did not finish" : "", done.error ? [NSString stringWithFormat:@", error: %@", done.error.localizedDescription].UTF8String : "");
        return late || done.error || ![info[NSFileSize] unsignedLongLongValue] ? 1 : 0;
    }
}
