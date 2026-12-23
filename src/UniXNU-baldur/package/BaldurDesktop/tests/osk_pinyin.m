// SPDX-License-Identifier: BSD-2-Clause-Patent
// The real conversion library of this Mac with a private, empty folder for learned words; no window, no input method, no user data.
//   xcrun clang -fobjc-arc -Wall -Wextra -I package/BaldurDesktop/osk package/BaldurDesktop/tests/osk_pinyin.m package/BaldurDesktop/osk/BaldurPinyin.m
//       -framework Foundation -o /tmp/osk_pinyin && /tmp/osk_pinyin $(mktemp -d)
#import "BaldurPinyin.h"

static NSMutableString *sent;
static BaldurReading *shown;
static BaldurPinyin *p;

static void settle(void) {
    do [NSRunLoop.mainRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.005]]; while (p.busy && shown == nil);
    __block BOOL through = NO;
    dispatch_queue_t queue = [p valueForKey:@"_queue"];
    dispatch_async(queue, ^{ dispatch_async(dispatch_get_main_queue(), ^{ through = YES; }); });
    while (!through) [NSRunLoop.mainRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.002]];
}
static void type(NSString *keys) {
    for (NSUInteger i = 0; i < keys.length; ++i) {
        const unichar c = [keys characterAtIndex:i];
        [p type:c >= '2' && c <= '9' ? baldurNine(c - '0') : [keys substringWithRange:NSMakeRange(i, 1)]];
    }
}
static void edit(BaldurEdit e) { [p edit:e otherwise:^{ [sent appendString:@"|"]; }]; }        // "|": the key itself went through
static int failures;
static void expect(const char *what, NSString *text, NSString *reading) {
    settle();
    const BOOL ok = [sent isEqualToString:text] && (reading ? [shown.text isEqualToString:reading] : !shown);
    if (!ok) ++failures;
    printf("%s %-34s sent \"%s\" row \"%s\" first %s\n", ok ? "ok  " : "FAIL", what, sent.UTF8String, shown.text.UTF8String ?: "-",
           [[shown.candidates subarrayWithRange:NSMakeRange(0, MIN(6u, shown.candidates.count))] componentsJoinedByString:@" "].UTF8String ?: "-");
    if (!ok) printf("     expected \"%s\" row \"%s\"\n", text.UTF8String, reading.UTF8String ?: "-");
    [sent setString:@""];
}
static NSUInteger find(NSString *word) { settle(); return [shown.candidates indexOfObject:word]; }
static void take(NSString *word) { [p take:find(word) version:shown.version]; }

int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc < 2) return 2;
        NSURL *folder = [NSURL fileURLWithPath:@(argv[1]) isDirectory:YES];
        const BOOL learning = argc < 3;
        sent = [NSMutableString string];
        p = [[BaldurPinyin alloc] initWithFolder:folder learning:learning send:^(NSString *t) { [sent appendString:t]; } changed:^(BaldurReading *r) { shown = r; }];
        __block double took = -1;
        [p start:^(BOOL usable, double ms) { took = usable ? ms : 1e9; }];
        while (took < 0) [NSRunLoop.mainRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.005]];
        printf("engine ready after %.0f ms\n", took);
        if (!p.usable) return 1;

        type(@"nihao"); expect("26 keys", @"", @"ni hao");
        edit(BaldurTake); expect("space takes the first", @"你好", nil);
        edit(BaldurTake); expect("space alone", @"|", nil);
        type(@"zhongguo"); edit(BaldurRaw); expect("return: the letters", @"zhongguo", nil);
        type(@"gaoxing"); take(@"高"); expect("a part", @"", @"高 xing");
        for (int i = 0; i < 4; ++i) edit(BaldurErase);
        expect("erase back over the choice", @"", @"gao xing");
        take(@"高"); take(@"星"); expect("two parts", @"高星", nil);
        type(@"ni"); edit(BaldurErase); edit(BaldurEraseAgain); edit(BaldurEraseAgain); expect("held erase stops at the start", @"", nil);
        edit(BaldurErase); edit(BaldurEraseAgain); expect("held erase in the text", @"||", nil);
        type(@"women"); edit(BaldurFinish); expect("a comma after pinyin", @"我们|", nil);
        type(@"xi'an"); expect("separator", @"", @"xi an"); edit(BaldurDrop); expect("drop", @"", nil);
        type(@"zhnogguo"); expect("typing error", @"", @"zhnog guo"); edit(BaldurTake); expect("corrected", @"中国", nil);
        type(@"'"); expect("separator alone", @"", nil);
        type(@"v"); expect("no such syllable", @"", @"v"); edit(BaldurTake); expect("no such syllable", @"v", nil);

        type(@"64426"); expect("nine keys", @"", @"ni hao");
        printf("     syllables %s\n", [shown.syllables componentsJoinedByString:@" "].UTF8String);
        [p takeSyllable:[shown.syllables indexOfObject:@"mi"] version:shown.version]; expect("the first syllable is mi", @"", @"mi gao");
        printf("     syllables %s\n", [shown.syllables componentsJoinedByString:@" "].UTF8String);
        edit(BaldurErase); edit(BaldurErase); edit(BaldurErase); settle(); edit(BaldurErase); expect("erase frees the syllable", @"", @"ni");
        edit(BaldurDrop);
        type(@"64426"); edit(BaldurCycle); expect("choose pinyin: first", @"", @"mi gao");
        edit(BaldurCycle); expect("choose pinyin: second", @"", @"ni hao");
        printf("     on %ld of %s\n", (long)shown.syllable, [shown.syllables componentsJoinedByString:@" "].UTF8String);
        edit(BaldurTake); expect("take", @"你好", nil);
        type(@"94'26"); expect("nine keys, separator", @"", @"xi an"); edit(BaldurRaw); expect("nine keys, letters", @"xian", nil);
        type(@"64426"); [p take:0 version:0]; expect("an old row", @"", @"ni hao"); edit(BaldurDrop);

        if (learning) {
            type(@"liyimou"); take(@"李"); take(@"一"); take(@"谋"); expect("a name", @"李一谋", nil);
            type(@"liyimou"); const NSUInteger at = find(@"李一谋");
            if (at > 2) ++failures;
            printf("%s learned: place %ld\n", at > 2 ? "FAIL" : "ok  ", (long)at);
            edit(BaldurDrop);
        } else {
            type(@"shishi"); const NSUInteger before = find(@"逝世");
            take(@"逝世"); settle(); [sent setString:@""]; [p forget];
            type(@"shishi"); const NSUInteger after = find(@"逝世");
            if (before != after) ++failures;
            printf("%s nothing learned: place %ld, then %ld\n", before == after ? "ok  " : "FAIL", (long)before, (long)after);
            edit(BaldurDrop);
        }
        settle();

        // From the key to the finished row, one key after another as a finger would; and all at once.
        for (int nine = 0; nine < 2; ++nine) {
            NSString *text = nine ? @"546842692674649664944228542674264" : @"jintianwanshangwomenyiqiquchifanbamingtianzaishuo";
            double worst = 0, sum = 0;
            for (NSUInteger i = 0; i < text.length; ++i) {
                const uint64_t from = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
                const unsigned old = shown.version;
                type([text substringWithRange:NSMakeRange(i, 1)]);
                while (!shown || shown.version == old) [NSRunLoop.mainRunLoop runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.02]];
                const double ms = (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - from) / 1e6;
                sum += ms;
                if (ms > worst) worst = ms;
            }
            printf("%s keys, %lu of them: mean %.1f ms, worst %.1f ms; row \"%s\"\n", nine ? "9 " : "26", text.length, sum / text.length, worst, shown.text.UTF8String);
            edit(BaldurDrop);
            settle();
        }
        const uint64_t from = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        for (int i = 0; i < 20; ++i) { type(@"nihaoshijie"); edit(BaldurTake); }
        settle();
        printf("220 keys and 20 choices at once: %.0f ms, %lu characters\n", (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - from) / 1e6, sent.length);
        if (sent.length != 80) ++failures;
        puts(failures ? "FAILED" : "all passed");
        return failures != 0;
    }
}
