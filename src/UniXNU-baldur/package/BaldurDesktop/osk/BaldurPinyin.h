// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Pinyin with the conversion library that macOS 27 brings along (/usr/lib/libmecabra.dylib): the one under iOS's keyboard
// (TextInputCore, TextInputCJK) and under Apple's own Mac input method (CoreChineseEngine). It is found at run time; nothing of it is copied.
// All work is done on one serial queue, in the order of the keys; so is everything typed while it is busy. Nothing here is ever logged.
#import <Foundation/Foundation.h>

@interface BaldurReading : NSObject                                 // what the row above the keys shows
@property(readonly) NSString *text;                                 // chosen so far, and the syllables that are still open: "你 hao"
@property(readonly) NSArray<NSString *> *candidates, *syllables;    // syllables: nine keys, what the next open one can be
@property(readonly) NSInteger syllable;                             // the one 选拼音 stands on, or -1
@property(readonly) unsigned version;
@end

typedef NS_ENUM(int, BaldurEdit) {
    BaldurTake,             // the first candidate (space)
    BaldurRaw,              // the letters as they are (return)
    BaldurErase,            // one letter, or the last choice
    BaldurEraseAgain,       // the same by a key that is held: stops when nothing is left
    BaldurDrop,             // everything
    BaldurCycle,            // 选拼音: the next possible syllable
    BaldurFinish,           // the first candidates until nothing is left; always followed by the other thing
};

@interface BaldurPinyin : NSObject
// send: text to type, on the queue. changed: on the main thread, nil when nothing is being composed.
- (instancetype)initWithFolder:(NSURL *)folder learning:(BOOL)learning send:(void (^)(NSString *text))send changed:(void (^)(BaldurReading *))changed;
- (void)start:(void (^)(BOOL usable, double milliseconds))done;     // done: on the main thread
@property(readonly) BOOL usable;
@property(readonly) BOOL busy;                                      // composing, or something is still in the queue
- (void)type:(NSString *)letter;                                    // a-z, ' or, with nine keys, ➋ to ➒ (baldurNine)
- (void)edit:(BaldurEdit)edit otherwise:(dispatch_block_t)other;    // other: when nothing is being composed, on the queue
- (void)take:(NSUInteger)candidate version:(unsigned)version;
- (void)takeSyllable:(NSUInteger)syllable version:(unsigned)version;
- (void)forget;                                                     // another text field: what was typed before does not matter any more
@end

static inline NSString *baldurNine(int digit) { return [NSString stringWithFormat:@"%C", (unichar)(0x278b + digit - 2)]; }
