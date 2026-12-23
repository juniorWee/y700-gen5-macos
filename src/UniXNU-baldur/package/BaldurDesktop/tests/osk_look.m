// SPDX-License-Identifier: BSD-2-Clause-Patent
// The keyboard itself with fingers played to it: what it would send is written down instead, no window is shown, no input source, setting or
// dictionary of this Mac is touched. Then its pictures, as they are on the tablet's 3040 x 1904 pixels.
//   xcrun clang -fobjc-arc -Wall -Wextra -I package/BaldurDesktop/osk package/BaldurDesktop/tests/osk_look.m package/BaldurDesktop/osk/BaldurPinyin.m
//       package/BaldurDesktop/osk/BaldurLock.m -framework AppKit -framework Carbon -framework QuartzCore -framework IOKit -o /tmp/osk_look && /tmp/osk_look $(mktemp -d) PICTURES
#import "BaldurKeys.m"

static NSMutableString *sent;
static bool secretNow, lockedNow, visible;
static int failures;
static NSRect screenAll;

static void record(CGEventRef e) {
    const CGEventType type = CGEventGetType(e);
    const CGEventFlags f = CGEventGetFlags(e);
    NSMutableString *mods = [NSMutableString string];
    if (f & kCGEventFlagMaskControl) [mods appendString:@"^"];
    if (f & kCGEventFlagMaskAlternate) [mods appendString:@"~"];
    if (f & kCGEventFlagMaskCommand) [mods appendString:@"@"];
    unichar text[20];
    UniCharCount n = 0;
    CGEventKeyboardGetUnicodeString(e, 20, &n, text);
    const int code = (int)CGEventGetIntegerValueField(e, kCGKeyboardEventKeycode);
    @synchronized(sent) {
        if (type == kCGEventFlagsChanged) [sent appendFormat:@"[%@]", mods];
        if (type != kCGEventKeyDown) return;
        NSDictionary *named = @{@0x33: @"<del>", @0x24: @"<ret>", @0x35: @"<esc>", @0x30: @"<tab>", @0x7b: @"<left>", @0x7c: @"<right>", @0x7d: @"<down>", @0x7e: @"<up>", @0x31: @" "};
        NSString *name = named[@(code)];
        if (name) [sent appendFormat:@"%@%@%@", f & kCGEventFlagMaskShift ? @"+" : @"", mods, name];
        else if (mods.length) [sent appendFormat:@"%@%@#%02x", f & kCGEventFlagMaskShift ? @"+" : @"", mods, code];
        else [sent appendString:[NSString stringWithCharacters:text length:n]];
    }
}
static void recordOrder(bool in) { visible = in; }
static void noLayout(bool on) { (void)on; }
static bool secret(void) { return secretNow || lockedNow; }
static bool isLocked(void) { return lockedNow; }
static bool lockKey(uint16_t code, unsigned mods) {     // as the lock screen gets it: usages of a keyboard
    const uint32_t usage = baldur_lock_usage(code);
    @synchronized(sent) { [sent appendFormat:@"%s%s%02x ", mods & 1u << OskShift ? "+" : "", mods & 1u << OskCommand ? "@" : "", usage]; }
    return usage != 0;
}
static int clicks;
static void countClick(int kind) { (void)kind; ++clicks; }
static void nothing(const char *format, ...) { (void)format; }
static void putAt(int f, double x, double y);
static void up(int f);
static CGPoint at[OskSlots];
static OskContact fingers[OskSlots];
static void drag(double fromX, double fromY, double right, double lower) {      // from a place on the keyboard, by desktop points, in steps
    putAt(0, fromX, fromY);
    const CGPoint start = at[0];
    for (int i = 1; i <= 10; ++i) { at[0] = CGPointMake(start.x + right * i / 10, start.y + lower * i / 10); baldurKeysTouches(at, fingers); }
    up(0);
}
static NSRect screen(bool all) { NSRect r = screenAll; if (!all) r.size.height -= 25; return r; }

static void idle(double seconds) { [NSRunLoop.mainRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:seconds]]; }
static void settle(void) {
    for (int i = 0; i < 2; ++i) {
        __block bool through = false;
        dispatch_async((dispatch_queue_t)[gPinyin valueForKey:@"_queue"], ^{ dispatch_async(dispatch_get_main_queue(), ^{ through = true; }); });
        while (!through) idle(0.002);
    }
}
static CGPoint at[OskSlots];
static OskContact fingers[OskSlots];
static CGPoint pointOf(double x, double y) { return CGPointMake(NSMinX(gPanel.frame) + x * gUnit, fromTop(NSMaxY(gPanel.frame)) + y * gUnit); }
static void putAt(int f, double x, double y) { at[f] = pointOf(x, y); fingers[f] = (OskContact){0, 0, true, false}; baldurKeysTouches(at, fingers); }
static void up(int f) { fingers[f].down = false; baldurKeysTouches(at, fingers); }
static void palm(int f) { fingers[f] = (OskContact){0, 0, false, true}; baldurKeysTouches(at, fingers); fingers[f].taken = false; baldurKeysTouches(at, fingers); }
static OskRect find(int kind, const char *label, int code) {
    for (int i = 0; i < gBoard.count; ++i) {
        const OskKey *k = &gBoard.key[i];
        if (k->kind == kind && (label ? k->label && !strcmp(k->label, label) : code < 0 || k->code == code)) return k->r;
    }
    printf("no key %d %s %d\n", kind, label ?: "", code);
    exit(1);
}
static void down(int f, OskRect r) { putAt(f, r.x + r.w / 2, r.y + r.h / 2); }
static void tap(OskRect r) { down(0, r); up(0); }
static void type(const char *letters) {
    for (; *letters; ++letters) {
        const char one[] = {*letters, 0};
        if (*letters == ' ') tap(find(OskSpace, NULL, -1));
        else if (gMode.nine && gMode.page == OskLetters && isdigit((unsigned char)*letters)) tap(find(OskNine, NULL, *letters - '0'));
        else tap(find(OskText, one, 0));
    }
}
static void expect(const char *what, NSString *text) {
    settle();
    NSString *got;
    @synchronized(sent) { got = [sent copy]; [sent setString:@""]; }
    const bool ok = [got isEqualToString:text];
    failures += !ok;
    printf("%s %-46s %s\n", ok ? "ok  " : "FAIL", what, got.UTF8String);
    if (!ok) printf("     expected %s\n", text.UTF8String);
}
static void check(const char *what, bool ok) { failures += !ok; printf("%s %s\n", ok ? "ok  " : "FAIL", what); }
static bool quiet(void) {       // nothing held, nothing on
    for (int i = 0; i < 64; ++i) if (gPressed[i] || gFlicked[i]) return false;
    for (int f = 0; f < OskFingers; ++f) if (gContact[f].role == RoleKey || gContact[f].timer || gHand.finger[f].down) return false;
    for (int m = 0; m < OskMods; ++m) if (gMods[m].on || gMods[m].fingers) return false;
    return !gCursor && !gMenu && !gExpanded;
}

static bool near(double a, double b, double by) { return fabs(a - b) <= by; }
static void sizes(void) {           // dragged higher and lower, floating, moved, by the corners, and back
    baldurKeysShow(CGPointZero, false);
    language(false, false);
    const NSRect plain = gPanel.frame;
    const double middle = gBoard.grip.x + gBoard.grip.w / 2;
    drag(middle, 20, 0, 90);
    check("docked: lower by 90 points", near(NSHeight(gPanel.frame), NSHeight(plain) - 90, 2) && NSMinY(gPanel.frame) == NSMinY(plain) && NSWidth(gPanel.frame) >= NSWidth(plain) && NSWidth(gPanel.frame) <= NSWidth(plain) + 2);
    type("hello"); expect("and it types", @"hello");
    drag(gBoard.grip.x + gBoard.grip.w / 2, 20, 0, 400); check("not smaller than it can be", near(NSHeight(gPanel.frame), NSHeight(plain) * 0.6, 3) && gScale[Docked] == kSize[Docked].least);
    drag(gBoard.grip.x + gBoard.grip.w / 2, 20, 0, -600); check("nor higher", near(NSHeight(gPanel.frame), NSHeight(plain) * 1.15, 3));
    for (int i = 0; i < 2; ++i) { putAt(0, gBoard.grip.x + gBoard.grip.w / 2, 20); up(0); } check("two taps: the usual size", NSEqualRects(gPanel.frame, plain));
    expect("a handle types nothing", @"");
    const bool upright = screenAll.size.height > screenAll.size.width;         // less room at the sides
    const double aside = upright ? -80 : 150, more = upright ? 90 : 100;
    tap(find(OskFloat, NULL, -1)); check("floating", gMode.floating && gBoard.block && NSWidth(gPanel.frame) < NSWidth(plain) * (upright ? 0.8 : 0.6) && NSContainsRect(screen(false), gPanel.frame) && !baldurKeysWide());
    NSRect was = gPanel.frame;
    drag(gBoard.width / 2, gBoard.height - 8, aside, -200); check("it follows the strip", near(NSMinX(gPanel.frame), NSMinX(was) + aside, 1) && near(NSMinY(gPanel.frame), NSMinY(was) + 200, 1) && NSEqualSizes(gPanel.frame.size, was.size));
    was = gPanel.frame; drag(gBoard.width - 10, gBoard.height - 10, more, 40); check("right corner: larger, the upper left stays", near(NSWidth(gPanel.frame), NSWidth(was) + more, 2) && near(NSMinX(gPanel.frame), NSMinX(was), 1) && near(NSMaxY(gPanel.frame), NSMaxY(was), 1));
    was = gPanel.frame; drag(10, gBoard.height - 10, 120, -90); check("left corner: smaller, the upper right stays", NSWidth(gPanel.frame) < NSWidth(was) - 100 && near(NSMaxX(gPanel.frame), NSMaxX(was), 1.5) && near(NSMaxY(gPanel.frame), NSMaxY(was), 1));
    drag(gBoard.width / 2, gBoard.height - 8, -3000, 3000); check("stays on the screen", NSContainsRect(screenAll, gPanel.frame));
    type("ok"); down(1, find(OskModifier, NULL, OskShift)); type("a"); idle(0.55); up(1); expect("and it types", @"okA");
    language(true, false); type("nihao"); settle(); check("floating, composing", gMode.composing && gMode.floating && gBoard.width == OskFloatWidth); type(" "); expect("Pinyin", @"你好");
    tap(find(OskLayout, NULL, -1)); check("nine keys, not floating 26", gMode.nine && !gMode.floating); was = gPanel.frame;
    drag(gBoard.width - 10, gBoard.height - 10, -60, -60); check("nine keys: smaller", NSWidth(gPanel.frame) < NSWidth(was) - 40 && near(NSMinX(gPanel.frame), NSMinX(was), 1));
    for (int i = 0; i < 2; ++i) { putAt(0, gBoard.width / 2, gBoard.height - 8); up(0); } check("two taps: the usual size", near(NSWidth(gPanel.frame), NSWidth(was), 1));
    tap(find(OskLayout, NULL, -1)); check("back to the floating one", gMode.floating); tap(find(OskFloat, NULL, -1)); check("docked again", !gBoard.block && NSEqualRects(gPanel.frame, plain));
    baldurKeysDigits(); check("for a code: digits", gMode.page == OskNumbers); type("123456"); expect("a code", @"123456"); page(OskLetters);
    language(false, false); baldurKeysHide(); expect("nothing else sent", @""); check("quiet after all that", quiet());
}

static void lockScreen(void) {
    language(true, true);
    lockedNow = true;
    baldurKeysShow(CGPointZero, false);
    const NSRect r = gPanel.frame;
    check("lock screen: floating, English", gMode.floating && !gMode.chinese && !gMode.nine);
    check("above the password, below the clock", NSMinY(r) >= 225 && NSMaxY(r) <= screenAll.size.height - 25 && near(NSMidX(r), NSMidX(screenAll), 1));
    printf("     its place: %.0f to %.0f of %.0f points from below\n", NSMinY(r), NSMaxY(r), screenAll.size.height);
    type("az"); tap(find(OskModifier, NULL, OskShift)); type("q"); page(OskNumbers); type("10"); tap(find(OskText, "@", 0)); page(OskLetters);
    tap(find(OskSpace, NULL, -1)); tap(find(OskDelete, NULL, -1)); tap(find(OskReturn, NULL, -1));
    expect("lock screen: a z Q 1 0 @ space delete return", @"04 1d +14 1e 27 +1f 2c 2a 28 ");
    tap(find(OskModifier, NULL, OskCommand)); type("a"); expect("with Command", @"@04 ");
    sendText(@"é中😀b"); expect("what is on no key is left out", @"05 ");
    tap(find(OskFloat, NULL, -1)); tap(find(OskGlobe, NULL, -1)); check("stays as it is", gMode.floating && !gMode.chinese);
    baldurKeysHide();
    lockedNow = false;
    language(true, false);
    baldurKeysShow(CGPointZero, false);
    check("unlocked: as before", !gMode.floating && gMode.chinese && !gBoard.block);
    baldurKeysHide();
    for (unichar c = 0x20; c < 0x7f; ++c) {     // every character of a password can be typed there
        uint16_t code = 0;
        bool shift = false;
        if (!osk_ascii(c, &code, &shift) || !baldur_lock_usage(code)) { ++failures; printf("FAIL no usage for %c\n", c); }
    }
    settle();
    @synchronized(sent) { [sent setString:@""]; }
}

static void play(void) {
    baldurKeysShow(CGPointMake(700, 200), true);
    check("shown at the bottom", visible && baldurKeysShown() && !dockedAtTop());
    language(false, false);
    type("hello"); type(" "); expect("English", @"hello ");
    tap(find(OskModifier, NULL, OskShift)); type("ab"); expect("Shift for one letter", @"Ab");
    down(1, find(OskModifier, NULL, OskShift)); type("ab"); idle(0.55); up(1); type("c"); expect("Shift held", @"ABc");
    down(0, find(OskText, "h", 0)); down(1, find(OskText, "i", 0)); up(0); up(1); expect("two fingers overlapping", @"hi");
    const OskRect q = find(OskText, "q", 0);
    down(0, q); putAt(0, q.x + q.w / 2, q.y + q.h / 2 + 30); up(0); expect("swiped down", @"1");
    down(0, q); palm(0); expect("a palm", @"");
    tap(find(OskModifier, NULL, OskCommand)); type("a"); type("b"); expect("Command, then a", @"[@]@#00[]b");
    down(1, find(OskModifier, NULL, OskControl)); type("cc"); idle(0.55); up(1); expect("Control held", @"[^]^#08^#08[]");
    tap(find(OskCopy, NULL, -1)); tap(find(OskPaste, NULL, -1)); tap(find(OskEscape, NULL, -1)); tap(find(OskTab, NULL, -1)); expect("helpers", @"@#08@#09<esc><tab>");
    down(0, find(OskDelete, NULL, -1)); idle(0.75); up(0); idle(0.2); settle();
    @synchronized(sent) { printf("     delete held 0.75 s: %lu times\n", sent.length / 5); check("delete repeats and stops", sent.length >= 20 && sent.length <= 30); [sent setString:@""]; }
    tap(find(OskPage, NULL, OskNumbers)); type("1"); tap(find(OskText, "@", 0)); type(" "); check("space leads back to the letters", gMode.page == OskLetters); expect("numbers", @"1@ ");
    down(0, find(OskPage, NULL, OskNumbers)); down(1, find(OskText, "q", 0)); expect("123 and the next key overlapping", @""); up(1); up(0); expect("the new page's key", @"1"); page(OskLetters);
    const OskRect space = find(OskSpace, NULL, -1);
    down(0, space); idle(0.5); check("space held: cursor", gCursor); putAt(0, space.x + space.w / 2 + 35, space.y + 20); putAt(0, space.x + space.w / 2 + 10, space.y + 20); up(0); expect("space moves the cursor", @"<right><right><right><left><left>");
    check("nothing left pressed", quiet());

    tap(find(OskGlobe, NULL, -1)); check("globe: Chinese", gMode.chinese);
    type("nihao"); expect("composing sends nothing", @""); check("composing", gMode.composing && [gReading.text isEqualToString:@"ni hao"]);
    type(" "); expect("space takes the first", @"你好");
    type("women"); tap(find(OskText, "，", 0)); type("nihao"); tap(find(OskReturn, NULL, -1)); expect("comma, letters", @"我们，nihao");
    type("women "); type("hao "); type("q"); tap(find(OskDelete, NULL, -1)); tap(find(OskDelete, NULL, -1)); expect("fast, in the order of the keys", @"我们好<del>");
    tap(find(OskModifier, NULL, OskShift)); type("ok"); settle(); tap(find(OskReturn, NULL, -1)); expect("capital in Chinese", @"Ok");
    type("nihao"); settle();
    { const OskRect strip = gScroll[Strip].area; const double x = strip.x + (gStripX[3] + gStripX[4]) / 2; NSString *third = gReading.candidates[3];
      putAt(0, x, 38); up(0); settle(); NSString *got; @synchronized(sent) { got = [sent copy]; } check("candidate tapped", [got hasPrefix:third] || gReading.text.length); [gPinyin edit:BaldurDrop otherwise:nil]; settle(); [sent setString:@""]; }
    type("shi"); settle(); putAt(0, 600, 38); putAt(0, 500, 38); putAt(0, 300, 38); check("candidates scroll", gScroll[Strip].at > 250); up(0); expect("scrolling takes nothing", @"");
    tap(find(OskMore, NULL, -1)); check("all candidates", gExpanded); { NSString *want = gReading.candidates[20]; const OskRect c = gCell[20]; putAt(0, c.x + c.w / 2, OskBar + c.y + c.h / 2); up(0); expect("one of them", want); } check("and closed again", !gExpanded);
    type("nihao"); tap(find(OskGlobe, NULL, -1)); type("x"); expect("language changed while composing", @"nihaox"); tap(find(OskGlobe, NULL, -1));
    down(0, find(OskGlobe, NULL, -1)); idle(0.45); check("globe held: menu", gMenu); { const OskRect m = menuRect(); putAt(0, m.x + 90, m.y + 75); check("on 9 keys", gMenuRow == 1); up(0); }
    check("nine keys", gMode.nine && !gMenu); check("the block is inside the screen", NSContainsRect(screenAll, gPanel.frame));
    type("64426"); settle(); check("nine keys compose", [gReading.text isEqualToString:@"ni hao"]);
    { const OskRect list = find(OskList, NULL, -1); const NSUInteger i = [gReading.syllables indexOfObject:@"mi"]; putAt(0, list.x + 30, list.y + (i + 0.5) * kCellHeight); up(0); settle(); check("a syllable from the list", [gReading.text hasPrefix:@"mi "]); }
    tap(find(OskRetype, NULL, -1)); settle(); check("retype", !gReading); type("64426 "); expect("nine keys", @"你好");
    { const OskRect list = find(OskList, NULL, -1); putAt(0, list.x + 30, list.y + 1.5 * kCellHeight); up(0); expect("punctuation from the list", @"。"); }
    { const OskRect k = find(OskNine, NULL, 5); down(0, k); putAt(0, k.x + k.w / 2, k.y + k.h / 2 + 30); up(0); expect("digit by a swipe", @"5"); }
    tap(find(OskPage, NULL, OskNumbers)); type("7"); tap(find(OskText, "0", 0)); expect("number block", @"70"); page(OskLetters);
    { const NSRect before = gPanel.frame; putAt(0, gBoard.width / 2, gBoard.height - 4); at[0].x -= 200; at[0].y -= 100; baldurKeysTouches(at, fingers); up(0); check("the block follows its grip", fabs(NSMinX(before) - NSMinX(gPanel.frame) - 200) < 1 && fabs(NSMinY(gPanel.frame) - NSMinY(before) - 100) < 1); }
    tap(find(OskLayout, NULL, -1)); check("layout key: 26 keys", !gMode.nine && gMode.chinese && NSWidth(gPanel.frame) >= screenAll.size.width);

    secretNow = true; tap(find(OskText, "a", 0)); check("password field: English", !gMode.chinese); type("b"); expect("password field", @"ab"); tap(find(OskGlobe, NULL, -1)); check("stays English", !gMode.chinese);
    secretNow = false; tap(find(OskText, ",", 0)); settle(); [sent setString:@""]; check("Chinese again", gMode.chinese);

    down(3, find(OskModifier, NULL, OskCommand)); down(4, find(OskText, "k", 0)); settle(); baldurKeysHide(); expect("hidden with fingers on it: nothing held", @"[@][]"); check("hidden, all released", !visible && quiet());
    up(4); up(3); expect("and nothing afterwards", @"");
    putAt(5, 300, 300); { const uint64_t from = clock_gettime_nsec_np(CLOCK_UPTIME_RAW); baldurKeysShow(CGPointZero, false); NSBitmapImageRep *b = [gView bitmapImageRepForCachingDisplayInRect:gView.bounds];
      [gView cacheDisplayInRect:gView.bounds toBitmapImageRep:b]; printf("     shown and drawn in %.1f ms\n", (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - from) / 1e6); }
    language(false, false); putAt(5, 320, 300); up(5); expect("a finger that was down before", @""); down(4, find(OskText, "k", 0)); up(4); expect("the fingers that were down when it hid", @"k"); language(true, false); baldurKeysHide();
    baldurKeysShow(CGPointMake(700, 800), true); check("a field at the bottom: still at the bottom", !dockedAtTop()); { double top; const CGRect f = baldurKeysFrame(&top); check("its frame from the top", fabs(CGRectGetMaxY(f) - NSHeight(screen(true))) < 2 && top >= 0 && top < 60); } baldurKeysToTop(); check("moved to the top edge", dockedAtTop() && NSContainsRect(screen(false), gPanel.frame)); type("nihao"); settle(); baldurKeysHide(); expect("hidden while composing", @"");
    settle();
    sizes();
    lockScreen();
    baldurKeysShow(CGPointZero, false); settle(); check("starts empty", !gReading && !gMode.composing); baldurKeysHide(); check("quiet", quiet());
}

// ---------------------------------------------------------------- pictures

static void picture(NSString *folder, NSString *name, bool dark) {
    const double scale = 3040 / fmax(screenAll.size.width, screenAll.size.height);
    gPanel.appearance = [NSAppearance appearanceNamed:dark ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua];
    NSBitmapImageRep *(^bitmap)(NSSize) = ^(NSSize points) {
        NSBitmapImageRep *b = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:lround(points.width * scale) pixelsHigh:lround(points.height * scale) bitsPerSample:8
            samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSCalibratedRGBColorSpace bytesPerRow:0 bitsPerPixel:0];
        b = [b bitmapImageRepByRetaggingWithColorSpace:NSColorSpace.sRGBColorSpace];
        b.size = points;
        return b;
    };
    NSBitmapImageRep *keys = bitmap(gPanel.frame.size), *all = bitmap(screenAll.size);
    const uint64_t from = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    [gView cacheDisplayInRect:gView.bounds toBitmapImageRep:keys];
    const double ms = (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - from) / 1e6;
    NSGraphicsContext.currentContext = [NSGraphicsContext graphicsContextWithBitmapImageRep:all];
    [[[NSGradient alloc] initWithStartingColor:dark ? [NSColor colorWithSRGBRed:0.10 green:0.12 blue:0.22 alpha:1] : [NSColor colorWithSRGBRed:0.62 green:0.76 blue:0.92 alpha:1]
        endingColor:dark ? [NSColor colorWithSRGBRed:0.24 green:0.17 blue:0.30 alpha:1] : [NSColor colorWithSRGBRed:0.93 green:0.88 blue:0.90 alpha:1]] drawInRect:screenAll angle:-60];
    [keys drawInRect:gPanel.frame fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1 respectFlipped:NO hints:nil];
    [NSGraphicsContext.currentContext flushGraphics];
    [[all representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:[folder stringByAppendingPathComponent:[name stringByAppendingString:@".png"]] atomically:YES];
    printf("%-22s %.0f x %.0f pt at %.0fx, %.1f %% of the height, drawn whole in %.1f ms\n", name.UTF8String, gPanel.frame.size.width, gPanel.frame.size.height, scale,
           gPanel.frame.size.height / screenAll.size.height * 100, ms);
}
static void pictures(NSString *folder) {
    const NSSize sizes[] = {{1520, 952}, {3040 / 3.0, 1904 / 3.0}, {952, 1520}};
    [NSFileManager.defaultManager createDirectoryAtPath:folder withIntermediateDirectories:YES attributes:nil error:NULL];
    for (int s = 0; s < 3; ++s) {
        screenAll = (NSRect){NSZeroPoint, sizes[s]};
        for (int dark = 0; dark < 2; ++dark) {
            void (^take)(NSString *) = ^(NSString *what) { settle(); idle(0.08); picture(folder, [NSString stringWithFormat:@"%@-%@%@", what, dark ? @"dark" : @"light", (NSString *[]){@"", @"-1013", @"-upright"}[s]], dark); };
            baldurKeysShow(CGPointZero, false);
            language(true, false); take(@"26-pinyin");
            type("nihao"); down(1, find(OskText, "o", 0)); take(@"26-composing"); up(1); [gPinyin edit:BaldurDrop otherwise:nil];
            settle(); language(true, true); take(@"9-pinyin");
            type("64426"); take(@"9-composing");
            [gPinyin edit:BaldurDrop otherwise:nil]; settle();
            language(true, false); tap(find(OskFloat, NULL, -1)); take(@"float-pinyin"); type("nihao"); take(@"float-composing"); [gPinyin edit:BaldurDrop otherwise:nil]; settle(); tap(find(OskFloat, NULL, -1));
            if (s != 1) {
                gScale[Docked] = 0.65; place(); take(@"26-small"); gScale[Docked] = 1; place();
                language(false, false); take(@"26-english");
                lockedNow = true; checkSecret(); refresh(); place(); take(@"lock"); lockedNow = false; checkSecret(); refresh(); place();
                page(OskNumbers); take(@"26-english-123"); page(OskSymbols); take(@"26-english-symbols"); page(OskLetters);
                tap(find(OskModifier, NULL, OskShift)); tap(find(OskModifier, NULL, OskCommand)); take(@"26-english-shift"); tap(find(OskModifier, NULL, OskCommand)); tap(find(OskModifier, NULL, OskShift)); release();
                language(true, false); page(OskNumbers); take(@"26-pinyin-123"); page(OskSymbols); take(@"26-pinyin-symbols"); page(OskLetters);
                type("shi"); settle(); tap(find(OskMore, NULL, -1)); take(@"26-candidates"); tap(find(OskMore, NULL, -1)); [gPinyin edit:BaldurDrop otherwise:nil]; settle();
                gMenu = true; gMenuRow = 1; gView.needsDisplay = YES; take(@"26-menu"); gMenu = false;
                language(true, true); page(OskNumbers); take(@"9-123"); page(OskLetters);
                type("744"); settle(); tap(find(OskMore, NULL, -1)); take(@"9-candidates"); tap(find(OskMore, NULL, -1)); [gPinyin edit:BaldurDrop otherwise:nil]; settle();
            }
            baldurKeysHide();
            settle();
            [sent setString:@""];
        }
    }
}

int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc < 2) return 2;
        [NSApplication sharedApplication];
        NSApp.activationPolicy = NSApplicationActivationPolicyProhibited;
        setvbuf(stdout, NULL, _IOLBF, 0);
        sent = [NSMutableString string];
        gSystem = (__typeof__(gSystem)){record, recordOrder, noLayout, secret, screen, countClick, isLocked, lockKey};
        screenAll = NSMakeRect(0, 0, 1520, 952);
        gPinyin = [[BaldurPinyin alloc] initWithFolder:[NSURL fileURLWithPath:@(argv[1]) isDirectory:YES] learning:NO send:^(NSString *s) { sendText(s); } changed:^(BaldurReading *r) { reading(r); }];
        makePanel();
        __block int state = -1;
        [gPinyin start:^(BOOL usable, double ms) { (void)ms; state = usable; }];
        while (state < 0) idle(0.01);
        if (!state) return puts("no conversion library"), 1;
        gStore = nil;
        gLog = nothing;
        play();
        screenAll = NSMakeRect(0, 0, 952, 1520);             // the same with the tablet held upright
        play();
        if (argc > 2) pictures(@(argv[2]));
        puts(failures ? "FAILED" : "all passed");
        return failures != 0;
    }
}
