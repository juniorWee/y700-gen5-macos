// SPDX-License-Identifier: BSD-2-Clause-Patent
// See BaldurPinyin.h. How iOS uses the library was read from TextInputCJK's calls (TIWordSearchChinesePhonetic) on macOS 27.2.
#import "BaldurPinyin.h"
#include <dlfcn.h>
#include <stdatomic.h>

typedef const void *Engine, *Context, *Candidate;       // a Candidate is a CF object
enum { kPinyinSimplified = 2, kLongest = 60, kMostCandidates = 400 };
enum { kAutocorrect = 0x40, kLearnNothing = 0x80, kNineKeys = 0x2000, kFirstSyllableFixed = 0x8000 };       // options of an analysis

static struct {
    Engine (*create)(int method, CFURLRef learned, unsigned long options);
    Context (*context)(CFAllocatorRef, Engine);
    void (*option)(Context, CFStringRef, CFTypeRef);
    bool (*analyze)(Engine, CFStringRef, unsigned long options, Context);
    Candidate (*next)(Engine);
    CFStringRef (*surface)(Candidate), (*covers)(Candidate), (*letters)(Candidate);
    CFArrayRef (*lengths)(Candidate), (*sequences)(Engine, long most);
    bool (*add)(Context, Candidate), (*accept)(Engine, Context);
    void (*removeInline)(Context, CFIndex at, CFIndex count), (*resetHistory)(Context), (*flush)(Engine);
    CFStringRef *privateMode;
} lib;

static BOOL load(void) {
    static BOOL loaded;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        void *image = dlopen("/usr/lib/libmecabra.dylib", RTLD_NOW | RTLD_LOCAL);
        const struct { void *into; const char *name; } want[] = {
            {&lib.create, "MecabraCreateWithOptions"}, {&lib.context, "MecabraContextCreateMutable"}, {&lib.option, "MecabraContextSetOption"},
            {&lib.analyze, "MecabraAnalyzeStringWithContext"}, {&lib.next, "MecabraGetNextCandidate"}, {&lib.surface, "MecabraCandidateGetSurface"},
            {&lib.covers, "MecabraCandidateGetAnalysisString"}, {&lib.letters, "MecabraCandidateGetConvertedAnalysisString"},
            {&lib.lengths, "MecabraCandidateCopySyllableLengthArrayInConvertedAnalysisString"}, {&lib.sequences, "MecabraCreateSyllableSequences"},
            {&lib.add, "MecabraContextAddInlineCandidate"}, {&lib.accept, "MecabraAcceptInlineCandidates"},
            {&lib.removeInline, "MecabraContextRemoveInlineCandidatesInRange"}, {&lib.resetHistory, "MecabraContextResetCandidateHistory"},
            {&lib.flush, "MecabraFlushDynamicData"}, {&lib.privateMode, "kMecabraContextOptionPrivateMode"}};
        loaded = image != NULL;
        for (size_t i = 0; loaded && i < sizeof want / sizeof want[0]; ++i)
            loaded = (*(void **)want[i].into = dlsym(image, want[i].name)) != NULL;
    });
    return loaded;
}

@interface BaldurReading ()
@property NSString *text;
@property NSArray<NSString *> *candidates, *syllables;
@property NSInteger syllable;
@property unsigned version;
@end
@implementation BaldurReading
@end

@interface BaldurSyllable : NSObject            // one the user has fixed (nine keys)
@property NSString *keys, *letters;             // ➏➍ and ni
@end
@implementation BaldurSyllable
@end
@interface BaldurChoice : NSObject              // a candidate taken for the first part of what was typed
@property id candidate;
@property NSString *text, *open;                // open, fixed: as they were before
@property NSArray<BaldurSyllable *> *fixed;
@end
@implementation BaldurChoice
@end

@implementation BaldurPinyin {
    NSURL *_folder;
    BOOL _learning, _heldComposing;
    void (^_send)(NSString *);
    void (^_changed)(BaldurReading *);
    dispatch_queue_t _queue;
    atomic_int _waiting;
    atomic_bool _composing, _usable;
    // Only on the queue:
    Engine _engine;
    Context _context;
    NSMutableArray<BaldurChoice *> *_chosen;
    NSMutableArray<BaldurSyllable *> *_fixed;
    NSString *_open;                            // typed and not fixed or chosen yet
    NSMutableArray *_candidates;                // of the last analysis
    NSArray<NSString *> *_syllables;
    NSInteger _cycle;
    NSString *_letters;                         // the open part as letters, for BaldurRaw
    unsigned _version, _saves;
}

- (instancetype)initWithFolder:(NSURL *)folder learning:(BOOL)learning send:(void (^)(NSString *))send changed:(void (^)(BaldurReading *))changed {
    if (!(self = [super init])) return nil;
    _folder = folder;
    _learning = learning;
    _send = [send copy];
    _changed = [changed copy];
    _queue = dispatch_queue_create("org.baldur.osk.pinyin", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0));
    _chosen = [NSMutableArray array];
    _fixed = [NSMutableArray array];
    _candidates = [NSMutableArray array];
    _open = _letters = @"";
    _cycle = -1;
    return self;
}
- (BOOL)usable { return atomic_load(&_usable); }
- (BOOL)busy { return atomic_load(&_waiting) > 0 || atomic_load(&_composing); }

- (void)run:(dispatch_block_t)work {
    atomic_fetch_add(&self->_waiting, 1);
    dispatch_async(_queue, ^{
        @autoreleasepool {
            @try { work(); } @catch (id error) { [self clear]; [self show]; }
        }
        atomic_fetch_sub(&self->_waiting, 1);
    });
}

- (void)start:(void (^)(BOOL, double))done {
    [self run:^{
        const uint64_t before = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        if (load()) {
            [NSFileManager.defaultManager createDirectoryAtURL:self->_folder withIntermediateDirectories:YES
                                                    attributes:@{NSFilePosixPermissions: @0700} error:NULL];
            self->_engine = lib.create(kPinyinSimplified, (__bridge CFURLRef)self->_folder, 0);
            self->_context = self->_engine ? lib.context(NULL, self->_engine) : NULL;
        }
        if (self->_context) {
            if (!self->_learning) lib.option(self->_context, *lib.privateMode, kCFBooleanTrue);
            // The first analysis of each kind reads the dictionaries: do it now, not at the first key.
            for (NSString *sample in @[@"nihao", @"➏➍➍➋➏"]) {
                self->_open = sample;
                [self analyze];
            }
            atomic_store(&self->_usable, self->_candidates.count > 0);
            [self clear];
        }
        const double took = (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - before) / 1e6;
        dispatch_async(dispatch_get_main_queue(), ^{ done(self.usable, took); });
    }];
}

// ---------------------------------------------------------------- on the queue

- (NSString *)input {
    NSMutableString *all = [NSMutableString string];
    for (BaldurSyllable *s in _fixed) [all appendFormat:@"%@'", s.letters];
    [all appendString:_open];
    return all;
}
- (BOOL)empty { return !_open.length && !_fixed.count && !_chosen.count; }
- (void)clear {
    if (_learning && _context && _chosen.count) lib.removeInline(_context, 0, (CFIndex)_chosen.count);
    [_chosen removeAllObjects];
    [_fixed removeAllObjects];
    [_candidates removeAllObjects];
    _open = _letters = @"";
    _syllables = nil;
    _cycle = -1;
}

static BOOL nineKeys(NSString *s) {
    for (NSUInteger i = 0; i < s.length; ++i)
        if ([s characterAtIndex:i] >= 0x278b && [s characterAtIndex:i] <= 0x2792) return YES;
    return NO;
}
static NSString *plain(NSString *s) { return [s stringByReplacingOccurrencesOfString:@"'" withString:@""]; }

- (void)analyze {
    [_candidates removeAllObjects];
    _syllables = nil;
    _letters = @"";
    NSString *input = self.input;
    if (!input.length || !_context) return;
    const BOOL nine = nineKeys(input);
    const unsigned long options = kAutocorrect | (_learning ? 0 : kLearnNothing) | (nine ? kNineKeys | (_fixed.count ? kFirstSyllableFixed : 0) : 0);
    if (lib.analyze(_engine, (__bridge CFStringRef)input, options, _context)) {
        Candidate c;
        while (_candidates.count < kMostCandidates && (c = lib.next(_engine))) if (lib.surface(c)) [_candidates addObject:(__bridge id)c];
    }
    if (!nine) return;
    NSMutableSet<NSString *> *first = [NSMutableSet set];
    NSArray *sequences = CFBridgingRelease(lib.sequences(_engine, 200));
    for (NSString *one in sequences) {
        NSArray<NSString *> *parts = [one componentsSeparatedByString:@" "];
        NSString *part = parts.count > _fixed.count ? plain(parts[_fixed.count]) : @"";
        if (part.length && islower([part characterAtIndex:0])) [first addObject:part];      // not "Mixed" or "(i)"
    }
    _syllables = [first.allObjects sortedArrayUsingComparator:^NSComparisonResult(NSString *a, NSString *b) {      // iOS's order
        return a.length != b.length ? (a.length > b.length ? NSOrderedAscending : NSOrderedDescending) : [a compare:b];
    }];
}

// The open part as the first candidate reads it, a space between syllables; what no candidate covers, as typed.
- (NSString *)reading {
    NSString *input = self.input;
    NSMutableString *text = [NSMutableString string];
    NSUInteger covered = 0;
    if (_candidates.count) {
        const Candidate c = (__bridge Candidate)_candidates[0];
        NSString *letters = (__bridge NSString *)lib.letters(c), *covers = (__bridge NSString *)lib.covers(c);
        NSArray<NSNumber *> *lengths = CFBridgingRelease(lib.lengths(c));
        NSUInteger at = 0;
        for (NSNumber *length in lengths) {
            const NSUInteger n = MIN(length.unsignedIntegerValue, letters.length - at);
            NSString *part = plain([letters substringWithRange:NSMakeRange(at, n)]);
            if (part.length) [text appendFormat:@"%@%@", text.length ? @" " : @"", part];
            at += n;
        }
        covered = MIN(covers.length, input.length);
        if (!text.length) covered = 0;
    }
    static const char first[] = "adgjmptw";
    for (NSUInteger i = covered; i < input.length; ++i) {
        const unichar c = [input characterAtIndex:i];
        if (i == covered && text.length) [text appendString:@" "];
        if (c != '\'') [text appendFormat:@"%C", (unichar)(c >= 0x278b && c <= 0x2792 ? first[c - 0x278b] : c)];
    }
    if ([input hasSuffix:@"'"] && _open.length) [text appendString:@"'"];
    return text;
}

- (void)show {
    const BOOL composing = !self.empty;
    atomic_store(&_composing, composing);
    ++_version;
    BaldurReading *r = nil;
    if (composing) {
        r = [BaldurReading new];
        NSString *reading = self.reading;
        _letters = plain([reading stringByReplacingOccurrencesOfString:@" " withString:@""]);
        NSMutableString *text = [NSMutableString string];
        for (BaldurChoice *c in _chosen) [text appendString:c.text];
        if (text.length && reading.length) [text appendString:@" "];
        [text appendString:reading];
        NSMutableArray *names = [NSMutableArray arrayWithCapacity:_candidates.count];
        for (id c in _candidates) [names addObject:[(__bridge NSString *)lib.surface((__bridge Candidate)c) copy]];
        r.text = text;
        r.candidates = names;
        r.syllables = _syllables ?: @[];
        r.syllable = _cycle;
        r.version = _version;
    }
    dispatch_async(dispatch_get_main_queue(), ^{ self->_changed(r); });
}
- (void)again {
    [self analyze];
    [self show];
}

- (void)finished {
    NSMutableString *text = [NSMutableString string];
    for (BaldurChoice *c in _chosen) [text appendString:c.text];
    if (_learning && _context && _chosen.count) lib.accept(_engine, _context);       // they become what was said before, and are learned
    [_chosen removeAllObjects];
    [self clear];
    if (text.length) _send(text);
    if (!_learning) return;
    const unsigned saves = ++_saves;                // learned words reach the disk only with this
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 15 * NSEC_PER_SEC), _queue, ^{ if (saves == self->_saves) lib.flush(self->_engine); });
}

- (void)choose:(NSUInteger)index {
    if (index >= _candidates.count) return;
    BaldurChoice *choice = [BaldurChoice new];
    choice.candidate = _candidates[index];
    const Candidate c = (__bridge Candidate)choice.candidate;
    choice.text = [(__bridge NSString *)lib.surface(c) copy];
    choice.open = _open;
    choice.fixed = [_fixed copy];
    [_chosen addObject:choice];
    if (_learning) lib.add(_context, c);        // else the library hears nothing of what is chosen
    NSUInteger used = CFStringGetLength(lib.covers(c));
    while (used && _fixed.count) {
        const NSUInteger length = _fixed[0].letters.length;
        if (used < length) break;
        used -= MIN(used, length + 1);
        [_fixed removeObjectAtIndex:0];
    }
    _open = [_open substringFromIndex:MIN(used, _open.length)];
    while ([_open hasPrefix:@"'"]) _open = [_open substringFromIndex:1];
    _cycle = -1;
    if (_open.length || _fixed.count) [self analyze];
    else [self finished];
}
- (void)finishAll {
    for (int i = 0; !self.empty && i < kLongest; ++i) {
        if (!_candidates.count) {               // cannot happen; but nothing may be left behind
            [self raw];
            break;
        }
        [self choose:0];
    }
}
- (void)raw {
    NSMutableString *text = [NSMutableString string];
    for (BaldurChoice *c in _chosen) [text appendString:c.text];
    [text appendString:_letters];
    [self clear];
    if (text.length) _send(text);
}

- (void)fix:(NSString *)letters {
    while ([_open hasPrefix:@"'"]) _open = [_open substringFromIndex:1];
    if (letters.length > _open.length) return;
    BaldurSyllable *s = [BaldurSyllable new];
    s.letters = letters;
    s.keys = [_open substringToIndex:letters.length];
    [_fixed addObject:s];
    _open = [_open substringFromIndex:letters.length];
    while ([_open hasPrefix:@"'"]) _open = [_open substringFromIndex:1];
}
- (void)unfix {
    _open = [_fixed.lastObject.keys stringByAppendingString:_open];
    [_fixed removeLastObject];
}

- (void)erase {
    _cycle = -1;
    if (_open.length) _open = [_open substringToIndex:_open.length - 1];
    else if (_fixed.count) [self unfix];
    if (!_open.length && !_fixed.count && _chosen.count) {      // back to before the last choice
        BaldurChoice *last = _chosen.lastObject;
        if (_learning) lib.removeInline(_context, (CFIndex)_chosen.count - 1, 1);
        [_chosen removeLastObject];
        _open = last.open;
        [_fixed setArray:last.fixed];
    }
}

- (void)cycle {
    NSArray<NSString *> *choices = _syllables;
    NSInteger next = _cycle + 1;
    if (_cycle >= 0 && _fixed.count) {          // the one before was only tried
        [self unfix];
        [self analyze];
        choices = _syllables;
    }
    if (!choices.count) return;
    if (next >= (NSInteger)choices.count) next = 0;
    [self fix:choices[(NSUInteger)next]];
    [self analyze];
    _syllables = choices;                       // still those of this syllable
    _cycle = next;
}

// ---------------------------------------------------------------- from any thread

- (void)type:(NSString *)letter {
    [self run:^{
        if (self.empty && [letter isEqualToString:@"'"]) return;
        if (self.input.length >= kLongest) return;
        self->_cycle = -1;
        self->_open = [self->_open stringByAppendingString:letter];
        [self again];
    }];
}
- (void)edit:(BaldurEdit)edit otherwise:(dispatch_block_t)other {
    [self run:^{
        const BOOL composing = !self.empty;
        if (edit == BaldurErase) self->_heldComposing = composing;
        if (!composing) {
            if (other && !(edit == BaldurEraseAgain && self->_heldComposing)) other();
            return;
        }
        switch (edit) {
            case BaldurTake: [self choose:0]; break;
            case BaldurRaw: [self raw]; break;
            case BaldurDrop: [self clear]; break;
            case BaldurCycle: [self cycle]; break;
            case BaldurFinish: [self finishAll]; break;
            case BaldurErase: case BaldurEraseAgain:
                [self erase];
                [self analyze];
                break;
        }
        [self show];
        if (edit == BaldurFinish && other) other();
    }];
}
- (void)take:(NSUInteger)candidate version:(unsigned)version {
    [self run:^{
        if (version != self->_version) return;      // the row had already changed under the finger
        [self choose:candidate];
        [self show];
    }];
}
- (void)takeSyllable:(NSUInteger)syllable version:(unsigned)version {
    [self run:^{
        if (version != self->_version || syllable >= self->_syllables.count) return;
        NSString *letters = self->_syllables[syllable];
        if (self->_cycle >= 0 && self->_fixed.count) [self unfix];
        [self fix:letters];
        self->_cycle = -1;
        [self again];
    }];
}
- (void)forget {
    [self run:^{
        const BOOL composing = !self.empty;
        [self clear];
        if (self->_context) lib.resetHistory(self->_context);
        if (composing) [self show];
    }];
}
@end
