// SPDX-License-Identifier: BSD-2-Clause-Patent
// The keyboard itself with fingers played to it: what it would send is written down instead, no window is shown, no input source, setting or
// dictionary of this Mac is touched. Then its pictures, as they are on the tablet's 3040 x 1904 pixels.
//   xcrun clang -fobjc-arc -Wall -Wextra -I package/BaldurDesktop/osk -I package/BaldurGopDisplay package/BaldurDesktop/tests/osk_look.m package/BaldurDesktop/osk/BaldurPinyin.m
//       package/BaldurDesktop/osk/BaldurLock.m package/BaldurDesktop/osk/BaldurLift.m -framework AppKit -framework Carbon -framework QuartzCore -framework IOKit -o /tmp/osk_look && /tmp/osk_look $(mktemp -d) PICTURES
#import "BaldurKeys.m"

static NSMutableString *sent;
static bool secretNow, lockedNow, visible;
static int failures;
static CGEventFlags lastFlags;      // what the next click would have
static int shifts;                 // Shift goes out around its key: counted, not written down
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
        lastFlags = f;
        if (code == 0x38) { shifts += type == kCGEventFlagsChanged ? f & kCGEventFlagMaskShift ? 1 : -1 : 1000; return; }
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

// The display driver, as PanelLiftNode.cpp behaves (tests/panel_lift_node.cpp has the real one): it keeps the rows it gets.
static bool canLift, refuses;
static struct { uint32_t keys, shift, changes, rows, jumps; uint8_t *layer; } driver;
static bool fakeGlass(struct BaldurLiftReady *r) { *r = (struct BaldurLiftReady){3040, 1904, 944, 1}; return canLift; }
static bool fakeGive(struct BaldurLiftMessage m, const void *rows) {
    if (refuses) return false;
    if (!driver.layer) driver.layer = calloc(944, 3040 * 4);
    const bool good = m.width == 3040 && m.height == 1904 && m.keys && m.keys <= 944 && !((m.keys | m.first | m.rows | m.shift) % 16) && m.shift <= m.keys &&
        m.first + m.rows <= m.keys && (m.keys == driver.keys || (!m.first && m.rows == m.keys));
    if (!good) { ++failures; printf("FAIL the driver would refuse: %u rows, %u from %u, up %u\n", m.keys, m.rows, m.first, m.shift); return false; }
    memcpy(driver.layer + m.first * 12160ul, rows, m.rows * 12160ul);
    driver.keys = m.keys, driver.shift = m.shift, ++driver.changes, driver.rows += m.rows, driver.jumps += m.flags & kBaldurLiftJump;
    return true;
}
static void fakeDown(void) { driver.keys = driver.shift = 0; }
static bool elsewhere;          // the finger is macOS's: it came down when there was no keyboard under it
static bool there(void) { return gWay == InLayer ? driver.keys && !visible : visible && !driver.keys; }
static void tell(void) {        // the fingers, by the way they really come; not while one keyboard goes and the other comes
    while (gWaits) [NSRunLoop.mainRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.005]];
    static Way way = InWindow, cameBy[OskSlots];             // whoever had a finger when it came down has it until it is lifted, whatever the keyboard does
    static bool was[OskSlots];
    if (gWay != NotShown) way = gWay;
    for (int s = 0; s < OskSlots; ++s) if ((fingers[s].down || fingers[s].taken) && !was[s]) cameBy[s] = elsewhere ? InWindow : way;
    for (Way w = InWindow; w <= InLayer; ++w) {
        OskContact its[OskSlots];
        bool any = false;
        for (int s = 0; s < OskSlots; ++s) {
            its[s] = cameBy[s] == w ? fingers[s] : (OskContact){0};
            any = any || (cameBy[s] == w && (its[s].down || its[s].taken || was[s]));
        }
        if (any) (w == InLayer ? baldurKeysGlass : baldurKeysTouches)(at, its);
    }
    for (int s = 0; s < OskSlots; ++s) was[s] = fingers[s].down || fingers[s].taken;
}
static void drag(double fromX, double fromY, double right, double lower) {      // from a place on the keyboard, by desktop points, in steps
    putAt(0, fromX, fromY);
    const CGPoint start = at[0];
    for (int i = 1; i <= 10; ++i) { at[0] = CGPointMake(start.x + right * i / 10, start.y + lower * i / 10); tell(); }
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
static void putAt(int f, double x, double y) { at[f] = pointOf(x, y); fingers[f] = (OskContact){0, 0, true, false}; tell(); }
static void up(int f) { fingers[f].down = false; tell(); }
static void palm(int f) { fingers[f] = (OskContact){0, 0, false, true}; tell(); fingers[f].taken = false; tell(); }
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
    const CGEventFlags down = lastFlags & (kCGEventFlagMaskShift | kCGEventFlagMaskControl | kCGEventFlagMaskAlternate | kCGEventFlagMaskCommand);
    if (shifts || (down && !osk_mods(gMods))) { ++failures; printf("FAIL %s: a modifier stays down for the next click, %#llx, Shift %d\n", what, down, shifts); shifts = 0; }
}
static void check(const char *what, bool ok);
static void twoButtons(void) {     // the tablet's two buttons
    baldurKeysPicture();
    expect("both buttons", @"[@]+@#14[]");
}
static void check(const char *what, bool ok) { failures += !ok; printf("%s %s\n", ok ? "ok  " : "FAIL", what); }
static bool quiet(void) {       // nothing held, nothing on
    for (int i = 0; i < 64; ++i) if (gPressed[i] || gFlicked[i]) return false;
    for (int f = 0; f < OskFingers; ++f) if (gContact[f].role == RoleKey || gContact[f].timer || gHand.finger[f].down) return false;
    for (int m = 0; m < OskMods; ++m) if (gMods[m].on || gMods[m].fingers) return false;
    return !gCursor && !gMenu && !gExpanded;
}

static bool near(double a, double b, double by) { return fabs(a - b) <= by + (gWay == InLayer ? 8 : 0); }      // a layer's height goes in steps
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
    check("shown at the bottom", there() && baldurKeysShown() && !dockedAtTop());
    language(false, false);
    type("hello"); type(" "); expect("English", @"hello ");
    twoButtons();
    tap(find(OskModifier, NULL, OskShift)); type("ab"); expect("Shift for one letter", @"Ab");
    down(1, find(OskModifier, NULL, OskShift)); type("ab"); idle(0.55); up(1); type("c"); expect("Shift held", @"ABc");
    down(0, find(OskText, "h", 0)); down(1, find(OskText, "i", 0)); up(0); up(1); expect("two fingers overlapping", @"hi");
    const OskRect q = find(OskText, "q", 0);
    down(0, q); putAt(0, q.x + q.w / 2, q.y + q.h / 2 + 30); up(0); expect("swiped down", @"1");
    down(0, q); palm(0); expect("a palm", @"");
    tap(find(OskModifier, NULL, OskCommand)); type("a"); type("b"); expect("Command, then a", @"[@]@#00[]b");
    down(1, find(OskModifier, NULL, OskControl)); type("cc"); idle(0.55); up(1); expect("Control held", @"[^]^#08^#08[]");
    tap(find(OskCopy, NULL, -1)); tap(find(OskPaste, NULL, -1)); tap(find(OskEscape, NULL, -1)); tap(find(OskTab, NULL, -1)); expect("helpers", @"[@]@#08[][@]@#09[]<esc><tab>");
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
    { const NSRect before = gPanel.frame; putAt(0, gBoard.width / 2, gBoard.height - 4); at[0].x -= 200; at[0].y -= 100; tell(); up(0); check("the block follows its grip", fabs(NSMinX(before) - NSMinX(gPanel.frame) - 200) < 1 && fabs(NSMinY(gPanel.frame) - NSMinY(before) - 100) < 1); }
    tap(find(OskLayout, NULL, -1)); check("layout key: 26 keys", !gMode.nine && gMode.chinese && NSWidth(gPanel.frame) >= screenAll.size.width);

    secretNow = true; tap(find(OskText, "a", 0)); check("password field: English", !gMode.chinese); type("b"); expect("password field", @"ab"); tap(find(OskGlobe, NULL, -1)); check("stays English", !gMode.chinese);
    secretNow = false; tap(find(OskText, ",", 0)); settle(); [sent setString:@""]; check("Chinese again", gMode.chinese);

    down(3, find(OskModifier, NULL, OskCommand)); down(4, find(OskText, "k", 0)); settle(); baldurKeysHide(); expect("hidden with fingers on it: nothing held", @"[@][]"); check("hidden, all released", !visible && quiet());
    up(4); up(3); expect("and nothing afterwards", @"");
    elsewhere = true; putAt(5, 300, 300); elsewhere = false; { const uint64_t from = clock_gettime_nsec_np(CLOCK_UPTIME_RAW); baldurKeysShow(CGPointZero, false); NSBitmapImageRep *b = [gView bitmapImageRepForCachingDisplayInRect:gView.bounds];
      [gView cacheDisplayInRect:gView.bounds toBitmapImageRep:b]; printf("     shown and drawn in %.1f ms\n", (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - from) / 1e6); }
    language(false, false); elsewhere = true; putAt(5, 320, 300); up(5); elsewhere = false; expect("a finger that was down before", @""); down(4, find(OskText, "k", 0)); up(4); expect("the fingers that were down when it hid", @"k"); language(true, false); baldurKeysHide();
    baldurKeysShow(CGPointMake(700, 800), true); check("a field at the bottom: still at the bottom", !dockedAtTop()); { double top; const CGRect f = baldurKeysFrame(&top); check("its frame from the top", fabs(CGRectGetMaxY(f) - NSHeight(screen(true))) < 2 && top >= 0 && top < 60); } baldurKeysToTop(); check("moved to the top edge, but not as a layer", dockedAtTop() == (gWay == InWindow) && NSContainsRect(screen(dockedAtTop() ? false : true), gPanel.frame)); type("nihao"); settle(); baldurKeysHide(); expect("hidden while composing", @"");
    settle();
    sizes();
    lockScreen();
    baldurKeysShow(CGPointZero, false); settle(); check("starts empty", !gReading && !gMode.composing); baldurKeysHide(); check("quiet", quiet());
}

// ---------------------------------------------------------------- the layer

static uint8_t *drawnAnew(void) {           // the whole keyboard at once, in place of what has been put together from pieces
    uint8_t *was = malloc(driver.keys * 12160ul);
    memcpy(was, driver.layer, driver.keys * 12160ul);
    gView.needsDisplay = YES;
    flushLayer();
    return was;
}
static uint32_t differs(const uint8_t *was) {
    uint32_t n = 0, x0 = 3040, x1 = 0, y0 = 1904, y1 = 0;
    for (size_t i = 0; i < driver.keys * 12160ul; ++i) {
        if (abs(was[i] - driver.layer[i]) <= 1) continue;
        const uint32_t x = i % 12160 / 4, y = (uint32_t)(i / 12160);
        x0 = MIN(x0, x), x1 = MAX(x1, x), y0 = MIN(y0, y), y1 = MAX(y1, y);
        ++n;
    }
    if (n) printf("     %u bytes, %u to %u, rows %u to %u\n", n, x0, x1, y0, y1);
    return n;
}
static void lift(NSString *folder) {
    // How far: all the way, or as far as leaves the field in sight.
    baldurKeysShow(CGPointMake(700, 800), true);
    language(false, false);
    check("lifted all the way", gWay == InLayer && !visible && driver.keys == 800 && driver.shift == 800 && baldurKeysLifted() && !baldurKeysAt(CGPointMake(700, 900)));
    idle(0.05); const uint32_t before = driver.changes, rows = driver.rows;
    baldurKeysKeep(CGRectMake(100, 60, 500, 30)); check("an address bar stays in sight", driver.shift == 64 && driver.changes == before + 1 && driver.rows == rows);
    baldurKeysKeep(CGRectMake(100, 300, 500, 30)); check("nothing moves for a field that is", driver.shift == 64);
    baldurKeysKeep(CGRectMake(100, 900, 500, 30)); check("up again for one below", driver.shift == 800);
    baldurKeysHide(); check("hidden", !driver.keys && !visible);
    baldurKeysShow(CGPointMake(700, 14), true); check("a field at the very top", driver.keys == 800 && driver.shift == 0); baldurKeysHide();
    baldurKeysShow(CGPointZero, false); check("by hand", driver.shift == 800);

    // Fingers: only the driver's move keys now, and macOS's do again in the window.
    const OskRect q = find(OskText, "q", 0);
    at[0] = pointOf(q.x + q.w / 2, q.y + q.h / 2);
    fingers[0].down = true; baldurKeysTouches(at, fingers); fingers[0].down = false; baldurKeysTouches(at, fingers); expect("macOS's fingers type nothing", @"");
    type("hello"); expect("the driver's do", @"hello");

    // What is drawn: only the rows of the key, and in the end the same as all at once.
    idle(0.2);
    driver.changes = driver.rows = 0;
    uint64_t from = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    down(0, q);
    printf("     a pressed key: %u change, %u rows, %.2f ms\n", driver.changes, driver.rows, (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - from) / 1e6);
    check("at once, and only its rows", driver.changes == 1 && driver.rows <= 176);
    const size_t inKey = (size_t)((q.y + 8) * gUnit * 2) * 12160 + (size_t)((q.x + 12) * gUnit * 2) * 4;
    const uint8_t pressed = driver.layer[inKey];
    up(0); idle(0.2);
    check("another shade while it is pressed", abs(driver.layer[inKey] - pressed) > 20);
    expect("typed", @"q");
    down(0, find(OskModifier, NULL, OskShift)); up(0); type("a"); down(0, find(OskText, "t", 0)); putAt(0, find(OskText, "t", 0).x + 40, find(OskText, "t", 0).y + 62); up(0);
    page(OskNumbers); page(OskLetters); idle(0.2);
    uint8_t *was = drawnAnew(); check("the pieces are the whole", !differs(was)); free(was);
    CGColorSpaceRelease(gCanvas.space); gCanvas.space = CGColorSpaceCreateWithName(kCGColorSpaceGenericCMYK); down(0, q); up(0); idle(0.2); was = drawnAnew(); check("another profile: drawn whole", !differs(was)); free(was);
    language(true, false); type("nihao"); settle(); type("de"); settle(); idle(0.2); was = drawnAnew(); check("composing as well", !differs(was)); free(was);
    [gPinyin edit:BaldurDrop otherwise:nil]; settle(); @synchronized(sent) { [sent setString:@""]; }
    from = clock_gettime_nsec_np(CLOCK_UPTIME_RAW); drawnAnew(); printf("     all of it: %.1f ms\n", (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - from) / 1e6);
    language(false, false);

    // Its height by the grip: at once, the picture stays on its edge.
    driver.jumps = 0;
    drag(gBoard.grip.x + gBoard.grip.w / 2, 20, 0, 90); idle(0.05);
    check("lower: without an animation, still on the edge", driver.keys == 624 && driver.shift == 624 && driver.jumps && !gDragged);
    for (int i = 0; i < 2; ++i) { putAt(0, gBoard.grip.x + gBoard.grip.w / 2, 20); up(0); } idle(0.05); check("the usual size", driver.keys == 800 && driver.shift == 800);
    drag(gBoard.grip.x + gBoard.grip.w / 2, 20, 0, -600); idle(0.05); check("the highest", driver.keys <= 944 && driver.keys > 900 && driver.shift == driver.keys);
    for (int i = 0; i < 2; ++i) { putAt(0, gBoard.grip.x + gBoard.grip.w / 2, 20); up(0); } idle(0.05);
    baldurKeysKeep(CGRectMake(100, 60, 500, 30)); drag(gBoard.grip.x + gBoard.grip.w / 2, 20, 0, 40); idle(0.05); check("not on the edge: it stays", driver.shift == 64 && driver.keys == 720);
    for (int i = 0; i < 2; ++i) { putAt(0, gBoard.grip.x + gBoard.grip.w / 2, 20); up(0); } idle(0.05);

    // Where the lab taps (--where): worked out anew, as another process does it.
    { const struct { const char *name; OskRect r; } want[] = {{"n", find(OskText, "n", 0)}, {"space", find(OskSpace, NULL, -1)}, {"lift", find(OskLift, NULL, -1)}, {"hide", find(OskDismiss, NULL, -1)}};
      CGPoint middle[4], p; bool all = true;
      for (int i = 0; i < 4; ++i) { middle[i] = pointOf(want[i].r.x + want[i].r.w / 2, want[i].r.y + want[i].r.h / 2); all = all && baldurKeysWhere(want[i].name, &p) && fabs(p.x - 2 * middle[i].x) < 2 && fabs(p.y - 2 * middle[i].y) < 2; }
      check("where the keys are on the glass", all && !baldurKeysWhere("nothing", &p)); }

    // The key, there and back, and the others that change the way.
    __block int told = 0;
    gChanged = ^{ ++told; };
    tap(find(OskLift, NULL, -1)); check("the key: the layer goes first", gWay == InWindow && gWaits && !driver.keys && !visible && told == 1);
    while (gWaits) idle(0.005);
    check("then the window comes", there() && visible && find(OskLift, NULL, -1).w > 0); type("ok"); expect("and types", @"ok");
    baldurKeysHide(); baldurKeysShow(CGPointZero, false); check("remembered", visible && !driver.keys);
    down(1, q); tap(find(OskLift, NULL, -1)); check("back", gWay == InLayer && !visible && told == 2); while (gWaits) idle(0.005); check("lifted", there()); up(1);
    expect("a finger from before types nothing", @"q");            // it was typed when the other one came down
    type("ok"); expect("and types", @"ok");
    // The other way round: the key is still held when Delete comes down, and is typed first. Delete must not run on in the other keyboard.
    down(1, find(OskLift, NULL, -1)); down(0, find(OskDelete, NULL, -1)); check("the lift key first", gWay == InWindow && told == 3); while (gWaits) idle(0.005); idle(0.6);
    up(0); up(1); expect("the finger after it does nothing", @""); check("no key runs on", quiet());
    tap(find(OskLift, NULL, -1)); while (gWaits) idle(0.005); check("lifted again", there() && gWay == InLayer);
    // Out of a password field, back to nine keys: the finger was meant for the keyboard that was there.
    language(true, true); while (gWaits) idle(0.005); check("nine keys: a window", visible && gMode.nine);
    secretNow = true; checkSecret(); while (gWaits) idle(0.005); check("a password: lifted", there() && gWay == InLayer && !gMode.nine);
    secretNow = false; down(0, find(OskText, "t", 0)); while (gWaits) idle(0.005); idle(0.6); up(0); expect("no key of the nine", @""); check("nine keys again", visible && gMode.nine && quiet());
    language(false, false); while (gWaits) idle(0.005); check("docked again", there() && gWay == InLayer);
    tap(find(OskFloat, NULL, -1)); while (gWaits) idle(0.005); check("floating: a window", visible && !driver.keys); tap(find(OskFloat, NULL, -1)); while (gWaits) idle(0.005); check("docked: lifted", there() && driver.keys == 800);
    tap(find(OskLift, NULL, -1)); baldurKeysHide(); idle(0.3); check("hidden before the window came", !visible && !driver.keys && !gWaits); baldurKeysLift(true); check("chosen while hidden", !visible && !driver.keys);
    lockedNow = true; baldurKeysShow(CGPointZero, false); check("lock screen: a window", visible && !driver.keys); baldurKeysHide(); lockedNow = false;

    // The driver has another opinion, or none.
    refuses = true; baldurKeysShow(CGPointZero, false); check("refused: a window at once", visible && !driver.keys && gWay == InWindow); type("ok"); expect("and it types", @"ok"); baldurKeysHide(); refuses = false;
    baldurKeysShow(CGPointZero, false); check("the next time again", there() && gWay == InLayer);
    refuses = true; down(0, q); check("refused in the middle", visible && gWay == InWindow); up(0); refuses = false; idle(0.05); type("ok"); expect("goes on", @"ok"); baldurKeysHide();
    baldurKeysShow(CGPointZero, false); told = 0; down(0, find(OskSpace, NULL, -1)); refuses = true; idle(0.5); refuses = false; up(0); idle(0.05);
    check("refused while the cursor moves: a whole keyboard", visible && gWay == InWindow && !gCursor); check("the text is looked for again", told == 1); type("ok"); expect("and it types", @"ok"); baldurKeysHide();
    canLift = false; baldurKeysShow(CGPointZero, false); check("another display: a window, no key", visible); for (int i = 0; i < gBoard.count; ++i) check("no key", gBoard.key[i].kind != OskLift); baldurKeysHide(); canLift = true;

    // Text that grows out of sight is looked for again, but not when all of it is in sight anyway.
    __block int looks = 0;
    gTyped = ^{ ++looks; };
    baldurKeysShow(CGPointMake(700, 800), true); type("abc"); idle(0.4); check("all the way up: no need to look", !looks);
    baldurKeysKeep(CGRectMake(100, 60, 500, 30)); type("abc"); idle(0.4); check("else once for a burst", looks == 1);
    baldurKeysKeep(CGRectMake(100, 900, 500, 30)); tap(find(OskArrow, NULL, 0x7e)); idle(0.4); check("and for the arrows", looks == 2); gTyped = nil;
    settle(); @synchronized(sent) { [sent setString:@""]; }

    for (int dark = 0; folder && dark < 2; ++dark) {        // as the driver puts it together, with a desktop above it
        gPanel.appearance = [NSAppearance appearanceNamed:dark ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua];
        gView.needsDisplay = YES; down(0, find(OskText, "g", 0)); flushLayer();
        CGContextRef c = CGBitmapContextCreate(driver.layer, 3040, driver.keys, 8, 12160, gCanvas.space, kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder32Little);
        CGImageRef image = CGBitmapContextCreateImage(c);
        [[[[NSBitmapImageRep alloc] initWithCGImage:image] representationUsingType:NSBitmapImageFileTypePNG properties:@{}]
            writeToFile:[folder stringByAppendingPathComponent:dark ? @"lift-dark.png" : @"lift-light.png"] atomically:YES];
        CGImageRelease(image);
        CGContextRelease(c);
        up(0);
    }
    gPanel.appearance = nil;
    baldurKeysHide();
    settle(); @synchronized(sent) { [sent setString:@""]; }
    check("quiet after the layer", quiet() && !driver.keys && !visible);
    gChanged = nil;
    gWish = -1;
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
        gSystem = (__typeof__(gSystem)){record, recordOrder, noLayout, secret, screen, countClick, isLocked, lockKey, fakeGlass, fakeGive, fakeDown};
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
        canLift = true;                                     // the same again, below a lifted picture
        play();
        lift(argc > 2 ? @(argv[2]) : nil);
        canLift = false;
        screenAll = NSMakeRect(0, 0, 952, 1520);             // the same with the tablet held upright
        play();
        if (argc > 2) pictures(@(argv[2]));
        puts(failures ? "FAILED" : "all passed");
        return failures != 0;
    }
}
