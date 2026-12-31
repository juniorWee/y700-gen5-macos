// SPDX-License-Identifier: BSD-2-Clause-Patent
// See BaldurKeys.h. Colours and proportions were measured from the keyboards of iPadOS 27 and iOS 27; everything is drawn here, in the text
// system's fonts and SF Symbols, at the display's own resolution. Keys, places and fingers: BaldurKeyBoard.h. Pinyin: BaldurPinyin.h.
#import "BaldurKeys.h"
#import "BaldurLock.h"
#import "BaldurPinyin.h"
#import <Carbon/Carbon.h>
#import <QuartzCore/QuartzCore.h>
#include <IOKit/IOKitLib.h>
#include "BaldurKeyBoard.h"
#include "BaldurLift.h"

enum { kMouse = OskSlots, kMostCells = 400 };           // the contact after the ten fingers; candidates shown at most
static const double kLongSide = 189.4 / 25.4 * 163;     // the display's long side in iPad points: 189.4 mm
static const double kRowHeight = 46, kCellHeight = 45;  // of the candidate grid, and of the nine-key list

typedef enum { RoleNone, RoleKey, RoleCursor, RoleScroll, RoleGrip, RoleMenu, RoleIgnored } Role;
typedef struct { double at, most, speed; bool across; OskRect area; } Scroll;
enum { Strip, Grid, List, Scrolls };

@interface KeysView : NSView
@end
static NSPanel *gPanel;
static NSView *gShade[OskSlots + 2];    // over each pressed key; index: the key it is on
static int gShadeKey[OskSlots + 2];
static KeysView *gView;
static NSUserDefaults *gStore;          // nil in the tests
static BaldurPinyin *gPinyin;
static BaldurReading *gReading;         // nil: nothing is being composed
static void (*gLog)(const char *, ...);
static void (^gClosed)(void), (^gChanged)(void);
static bool gShown, gSecret, gCursor, gExpanded, gMenu;
static bool gChinese = true, gNine, gFloating;     // what the user wants; refresh() finds what is possible
enum { Docked, Floating, Nine, Sizes };
static const struct { double least, most, usual; NSString *kept, *place; } kSize[Sizes] = {{0.6, 1.15, 1, @"Scale", nil}, {0.5, 1.1, 0.8, @"FloatScale", @"FloatPlace"}, {0.65, 1.3, 1, @"NineScale", @"NinePlace"}};
static double gScale[Sizes] = {1, 0.8, 1};
static int gMenuRow = -1;
static OskMode gMode;
static OskBoard gBoard;
static double gUnit = 1;                // desktop points per iPad point
static OskSticky gMods[OskMods];
static unsigned gPressed[64];           // fingers on each key
static CFAbsoluteTime gReleased[64];
static bool gFlicked[64];
static CFAbsoluteTime gFingerSeen;
static CGPoint gField;                  // what must stay visible
static bool gHasField, gTop;
static Scroll gScroll[Scrolls];
static NSTimer *gCoast;
// How the keyboard is on the screen: in its window, or as a layer that the display driver puts below macOS's picture.
typedef enum { NotShown, InWindow, InLayer } Way;
static Way gWay;
static bool gWaits;                     // the other way has still to go before this one comes
static int gWish = -1;                  // the user's choice: 1 the layer, 0 the window, -1 none yet
static struct BaldurLiftReady gGlass;   // width 0: no layer is possible
static struct { CGContextRef context; uint8_t *pixels; uint32_t width, rows; double scale; CGColorSpaceRef space; bool blank; } gCanvas;
static uint32_t gGiven, gShift, gShifted;       // rows of the keyboard that the driver has; how far up the picture has to be, and is
static NSRect gSoiled[8];               // what has to be drawn again, in the view's points
static int gSoils;
static bool gFlushes, gDragged, gFollowSoon;
static unsigned gPlaces;                // counts each time that the keyboard may have come to another place
static void (^gTyped)(void);
static OskRect gCell[kMostCells];
static double gStripX[kMostCells + 1];
static struct { Role role; int scroll; double x, y, lastX, lastY; CFAbsoluteTime last; bool moved; unsigned version; OskHandle handle; NSRect frame; double scale; NSTimer *timer; } gContact[OskFingers];

static void typed(void *context, int finger, int key, OskEvent event);
static void contact(int f, CGPoint p, bool down, bool taken);
static void soil(NSRect r);
static OskHand gHand = {.handler = typed};

// What reaches outside this file; the tests put their own in.
static void postEvent(CGEventRef event) { CGEventPost(kCGHIDEventTap, event); }
static void order(bool in) {
    static bool raised;
    if (in) [gPanel orderFrontRegardless]; else [gPanel orderOut:nil];
    if (in ? baldurLocked() : raised) {
        const bool done = baldurLockRaise(gPanel, in);
        if (!done) gLog("lock screen: the keyboard cannot be shown above it");
        raised = done && in;
    }
}
static void asciiLayout(bool on);
static bool secureInput(void) { return baldurLocked() || IsSecureEventInputEnabled(); }
static NSRect screenArea(bool all) { NSScreen *s = NSScreen.screens.firstObject; return all ? s.frame : s.visibleFrame; }
// A click of the tablet's motors (package/BaldurHaptics), 1 for a key, 2 for a long press: one call into the kernel that only leaves a note.
static void click(int kind) {
    static io_service_t service;
    static CFAbsoluteTime looked;
    const CFAbsoluteTime now = CFAbsoluteTimeGetCurrent();
    if (!service && now - looked > 5) {     // it comes a minute after the desktop, or never
        looked = now;
        service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("BaldurHaptics"));
    }
    if (service) IORegistryEntrySetCFProperties(service, (__bridge CFDictionaryRef)@{@"BaldurClick": @(kind)});
}
static struct {
    void (*post)(CGEventRef);
    void (*order)(bool in);
    void (*ascii)(bool on);
    bool (*secret)(void);
    NSRect (*screen)(bool all);     // else without the menu bar and the Dock
    void (*click)(int kind);        // NULL in the tests
    bool (*locked)(void);           // on the lock screen: English, floating between the clock and the password, and typed by another way
    bool (*key)(uint16_t code, unsigned mods);
    bool (*glass)(struct BaldurLiftReady *);                            // NULL: no layer
    bool (*give)(struct BaldurLiftMessage, const void *rows);
    void (*down)(void);
} gSystem = {postEvent, order, asciiLayout, secureInput, screenArea, click, baldurLocked, baldurLockKey, NULL, baldurLiftGive, baldurLiftDown};
static void feel(int kind) { if (gSystem.click) gSystem.click(kind); }
static bool dockedAtTop(void) { return NSMinY(gPanel.frame) > NSMidY(gSystem.screen(true)); }
static double fromTop(double y) { return NSMaxY(gSystem.screen(true)) - y; }
static double layerScale(void) { return gGlass.width / gSystem.screen(true).size.width; }     // rows of the display per point

// ---------------------------------------------------------------- sending

static CGEventSourceRef eventSource(void) {
    static CGEventSourceRef source;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        source = CGEventSourceCreate(kCGEventSourceStatePrivate);
        if (!source) return;
        CGEventSourceSetKeyboardType(source, 40);       // ANSI
        CGEventSourceSetLocalEventsSuppressionInterval(source, 0);
    });
    return source;
}
static CGEventFlags flags(unsigned mods) {
    static const CGEventFlags flag[OskMods] = {kCGEventFlagMaskShift | NX_DEVICELSHIFTKEYMASK, kCGEventFlagMaskControl | NX_DEVICELCTLKEYMASK,
                                               kCGEventFlagMaskAlternate | NX_DEVICELALTKEYMASK, kCGEventFlagMaskCommand | NX_DEVICELCMDKEYMASK};
    CGEventFlags all = kCGEventFlagMaskNonCoalesced;
    for (int m = 0; m < OskMods; ++m) all |= mods & 1u << m ? flag[m] : 0;
    return all;
}
// A modifier by itself; mods: those that are down after it. macOS keeps the flags of the last keyboard event for the clicks that follow, so whatever went out
// with a key has to be taken back, or the next click in the Dock is a Shift-Command-click.
static void modifierEvent(OskMod m, bool on, unsigned mods) {
    static const uint16_t code[OskMods] = {0x38, 0x3b, 0x3a, 0x37};
    CGEventRef event = CGEventCreateKeyboardEvent(eventSource(), code[m], on);
    if (!event) return;
    CGEventSetType(event, kCGEventFlagsChanged);
    CGEventSetFlags(event, flags(mods));
    gSystem.post(event);
    CFRelease(event);
}
static unsigned gSent;      // the modifiers other programs were told are down: by modifierChanged() only
static void stroke(uint16_t code, unsigned mods, const unichar *text, NSUInteger length) {      // any thread
    if (gSystem.locked() && gSystem.key(code, mods)) return;
    const unsigned before = __atomic_load_n(&gSent, __ATOMIC_RELAXED);
    unsigned now = before;
    for (int m = 0; m < OskMods; ++m) if (mods & ~now & 1u << m) modifierEvent(m, true, now |= 1u << m);
    for (int down = 1; down >= 0; --down) {
        CGEventRef event = CGEventCreateKeyboardEvent(eventSource(), code, down);
        if (!event) break;
        const bool arrow = code >= 0x7b && code <= 0x7e;
        CGEventSetFlags(event, flags(mods) | (arrow ? kCGEventFlagMaskNumericPad | kCGEventFlagMaskSecondaryFn : 0));
        if (length) CGEventKeyboardSetUnicodeString(event, length, text);
        gSystem.post(event);
        CFRelease(event);
    }
    for (int m = OskMods - 1; m >= 0; --m) if (now & ~before & 1u << m) modifierEvent(m, false, now &= ~(1u << m));
}
void baldurKeysPicture(void) { if (!gSystem.locked()) stroke(0x14, 1u << OskShift | 1u << OskCommand, NULL, 0); }
static void sendText(NSString *text) {      // any thread
    for (NSUInteger at = 0; at < text.length;) {
        unichar piece[20];
        const unichar first = [text characterAtIndex:at];
        uint16_t code = 0;
        bool shift = false;
        NSUInteger n = 1;
        if (!osk_ascii(first, &code, &shift)) {         // not on a key: up to 20 units in one event, whole characters only
            if (gSystem.locked()) { ++at; continue; }       // there are only real keys
            n = MIN(20u, text.length - at);
            if (at + n < text.length) {
                const NSRange last = [text rangeOfComposedCharacterSequenceAtIndex:at + n];
                if (last.location > at) n = last.location - at;
            }
        }
        [text getCharacters:piece range:NSMakeRange(at, n)];
        stroke(code, shift ? 1u << OskShift : 0, piece, n);
        at += n;
    }
}
// Everything goes out in the order of the keys: behind the Pinyin that is still being worked on, and after what is being composed.
static void emit(dispatch_block_t send) {
    if (gPinyin.usable && (gMode.chinese || gPinyin.busy)) [gPinyin edit:BaldurFinish otherwise:send];
    else send();
}
static void show(int key);
static void modifierChanged(void *context, OskMod m, bool on) {
    (void)context;
    if (m == OskShift) {                // changes the labels; other programs see it with the character
        gView.needsDisplay = YES;
        return;
    }
    for (int i = gBoard.keys; i < gBoard.count; ++i) if (gBoard.key[i].kind == OskModifier) show(i);
    if (gSystem.locked()) return;       // it goes in with the key
    const unsigned now = osk_mods(gMods) & ~(1u << OskShift);
    emit(^{
        __atomic_store_n(&gSent, now, __ATOMIC_RELAXED);
        modifierEvent(m, on, now);
    });
}

// ---------------------------------------------------------------- macOS's own input sources

static NSString *sourceProperty(TISInputSourceRef source, CFStringRef name) { return source ? (__bridge NSString *)TISGetInputSourceProperty(source, name) : nil; }
static id currentSource(void) { return CFBridgingRelease(TISCopyCurrentKeyboardInputSource()); }
// While this keyboard is up, macOS uses a plain layout: an input method would take the letters for its own composition.
static void asciiLayout(bool on) {
    static id before, ours;
    if (on) {
        id now = currentSource();
        NSString *type = sourceProperty((__bridge TISInputSourceRef)now, kTISPropertyInputSourceType);
        if (before || !type || [type isEqualToString:(id)kTISTypeKeyboardLayout]) return;
        ours = CFBridgingRelease(TISCopyCurrentASCIICapableKeyboardLayoutInputSource());
        if (ours && TISSelectInputSource((__bridge TISInputSourceRef)ours) == noErr) before = now;
    } else if (before) {
        if (CFEqual((__bridge CFTypeRef)currentSource(), (__bridge CFTypeRef)ours)) TISSelectInputSource((__bridge TISInputSourceRef)before);
        before = nil;
    }
}
// Only when the conversion library cannot be used: the 中/英 key switches Apple's own Pinyin on and off.
static void applePinyin(void) {
    NSString *type = sourceProperty((__bridge TISInputSourceRef)currentSource(), kTISPropertyInputSourceType);
    if (![type isEqualToString:(id)kTISTypeKeyboardLayout]) {
        id plain = CFBridgingRelease(TISCopyCurrentASCIICapableKeyboardLayoutInputSource());
        if (plain) TISSelectInputSource((__bridge TISInputSourceRef)plain);
        return;
    }
    NSDictionary *want = @{(id)kTISPropertyInputSourceID: @"com.apple.inputmethod.SCIM.ITABC"};
    id pinyin = [CFBridgingRelease(TISCreateInputSourceList((__bridge CFDictionaryRef)want, true)) firstObject];
    if (!pinyin) return;
    TISEnableInputSource((__bridge TISInputSourceRef)pinyin);
    gLog("no conversion library; Apple's Pinyin selected: %d", (int)TISSelectInputSource((__bridge TISInputSourceRef)pinyin));
}

// ---------------------------------------------------------------- drawing

static bool gNight;
static NSColor *shade(uint32_t light, uint32_t dark) {
    const uint32_t c = gNight ? dark : light;
    return [NSColor colorWithSRGBRed:(c >> 16 & 255) / 255.0 green:(c >> 8 & 255) / 255.0 blue:(c & 255) / 255.0 alpha:1];
}
static NSColor *ink(void) { return shade(0x000000, 0xffffff); }
static NSColor *faint(void) { return shade(0xb4b4b8, 0x98989d); }
static NSColor *board(void) { return shade(0xe2e3e8, 0x202020); }
static NSRect rect(OskRect r) { return NSMakeRect(r.x, r.y, r.w, r.h); }
static void fill(NSRect r, double radius, NSColor *color) {
    [color setFill];
    [[NSBezierPath bezierPathWithRoundedRect:r xRadius:radius yRadius:radius] fill];
}
static NSDictionary *look(double size, NSColor *color, double spacing) {
    return @{NSFontAttributeName: [NSFont systemFontOfSize:size], NSForegroundColorAttributeName: color, NSKernAttributeName: @(spacing)};
}
static void text(NSString *s, double size, NSColor *color, double x, double y, double spacing) {       // around x, y
    NSDictionary *how = look(size, color, spacing);
    const NSSize room = [s sizeWithAttributes:how];
    [s drawAtPoint:NSMakePoint(x - (room.width - spacing) / 2, y - room.height / 2) withAttributes:how];
}
static void symbol(NSString *name, double size, NSColor *color, double x, double y) {
    NSImageSymbolConfiguration *how = [[NSImageSymbolConfiguration configurationWithPointSize:size weight:NSFontWeightRegular]
        configurationByApplyingConfiguration:[NSImageSymbolConfiguration configurationWithPaletteColors:@[color]]];
    NSImage *image = [[NSImage imageWithSystemSymbolName:name accessibilityDescription:nil] imageWithSymbolConfiguration:how];
    const NSSize room = image.size;
    [image drawInRect:NSMakeRect(x - room.width / 2, y - room.height / 2, room.width, room.height) fromRect:NSZeroRect operation:NSCompositingOperationSourceOver
             fraction:1 respectFlipped:YES hints:nil];
}

static NSString *symbolOf(const OskKey *k) {
    switch (k->kind) {
        case OskDelete: return @"delete.left";
        case OskReturn: return @"return";
        case OskGlobe: return @"globe";
        case OskDismiss: return @"keyboard.chevron.compact.down";
        case OskTab: return @"arrow.right.to.line";
        case OskCopy: return @"doc.on.doc";
        case OskPaste: return @"doc.on.clipboard";
        case OskFloat: return gMode.floating ? @"pip.exit" : @"pip.enter";
        case OskLift: return @"dock.arrow.up.rectangle";
        case OskLayout: return gMode.nine ? @"keyboard" : @"square.grid.3x3";
        case OskMore: return gExpanded ? @"chevron.up" : @"chevron.down";
        case OskArrow: return @[@"arrow.left", @"arrow.right", @"arrow.down", @"arrow.up"][k->code - 0x7b];
        case OskModifier: {
            const OskSticky *s = &gMods[k->code];
            if (k->code == OskShift) return s->locked ? @"capslock.fill" : s->on ? @"shift.fill" : @"shift";
            return @[@"", @"control", @"option", @"command"][k->code];
        }
        default: return nil;
    }
}
static void drawKey(int i) {
    const OskKey *k = &gBoard.key[i];
    if (k->kind == OskCandidates || k->kind == OskList) return;
    const NSRect r = rect(k->r);
    const double x = NSMidX(r), y = NSMidY(r), h = NSHeight(r);
    const OskSticky *s = k->kind == OskModifier ? &gMods[k->code] : NULL;
    const bool lit = k->bar && (s ? s->on : k->kind == OskLift && gWay == InLayer);
    const bool idle = !gMode.composing && (k->kind == OskSplit || k->kind == OskChoose || k->kind == OskRetype);
    if (lit) fill(r, 10, shade(0x007aff, 0x0a84ff));
    else if (!k->bar) fill(r, 11, shade(0xffffff, 0x444444));
    if (gCursor) return;            // the space bar moves the cursor: the letters step back, as on iOS
    NSColor *color = lit ? NSColor.whiteColor : idle || (k->kind == OskGlobe && gSecret) || (k->kind == OskFloat && gSystem.locked()) ? faint() : ink();
    if (s && s->locked && k->bar) fill(NSMakeRect(x - 7, NSMaxY(r) - 6, 14, 2.5), 1.2, color);

    if (k->kind == OskSpace) {
        if (gMode.nine) text(gMode.composing ? @"选定" : @"空格", 18, color, x, y, 3);
        else if (gMode.composing) text(@"选定", 18, color, x, y, 3);
        else text(gMode.chinese ? @"拼" : @"A", 13, faint(), NSMaxX(r) - 16, NSMaxY(r) - 14, 0);
        return;
    }
    if (k->kind == OskReturn && (gMode.nine || gMode.composing)) {
        text(gMode.composing ? @"确认" : @"换行", 18, color, x, y, 3);
        return;
    }
    NSString *name = k->kind == OskGlobe && k->label ? nil : symbolOf(k);
    if (name) {
        symbol(name, k->bar ? 17 : k->kind == OskReturn || k->kind == OskDelete ? 21 : 22, color, x, y);
        return;
    }
    NSString *label = @(k->label ?: "");
    if (k->kind == OskText && gMode.page == OskLetters && gMods[OskShift].on) label = label.uppercaseString;
    if (gFlicked[i]) {
        text(@(k->flick), 26, ink(), x, y, 0);
        return;
    }
    const bool nine = k->kind == OskNine || k->kind == OskSplit, punctuation = k->flick && [@",.，。" containsString:label];
    if (punctuation) {              // ! over a comma: both are as important
        text(@(k->flick), 19, color, x, NSMinY(r) + h * 0.32, 0);
        text(label, 19, color, x, NSMinY(r) + h * 0.70, 0);
    } else if (k->flick) {
        text(@(k->flick), 12.5, faint(), x, NSMinY(r) + h * (nine ? 0.24 : 0.265), 0);
        text(label, nine ? 18 : 23, color, x, NSMinY(r) + h * (nine ? 0.60 : 0.66), nine ? 2 : 0);
    } else text(label, k->bar ? 16 : k->kind == OskText ? (gMode.nine ? 25 : 22) : 18, color, x, y, k->kind == OskText || k->bar || label.length != 2 ? 0 : 3);
}

static NSArray<NSString *> *listItems(void) {
    if (gMode.composing && gReading.syllables.count) return gReading.syllables;
    if (gMode.page != OskLetters) return @[@"+", @"-", @"×", @"÷", @"=", @"%", @"/", @":", @"(", @")", @"¥", @"@", @"#", @","];
    return @[@"，", @"。", @"？", @"！", @"：", @"、", @"…", @"～", @"；", @"“", @"”", @"（", @"）", @"@"];
}
static const OskKey *keyOf(OskKind kind) {
    for (int i = 0; i < gBoard.count; ++i) if (gBoard.key[i].kind == kind) return &gBoard.key[i];
    return NULL;
}
static void clip(OskRect r, double radius, void (^draw)(void)) {
    [NSGraphicsContext saveGraphicsState];
    [[NSBezierPath bezierPathWithRoundedRect:rect(r) xRadius:radius yRadius:radius] addClip];
    draw();
    [NSGraphicsContext restoreGraphicsState];
}
static void drawList(void) {
    const OskKey *k = keyOf(OskList);
    if (!k) return;
    fill(rect(k->r), 11, shade(0xffffff, 0x444444));
    if (gCursor) return;
    NSArray<NSString *> *items = listItems();
    clip(k->r, 11, ^{
        for (NSUInteger i = 0; i < items.count; ++i) {
            const double y = k->r.y + i * kCellHeight - gScroll[List].at;
            if (y > k->r.y + k->r.h || y + kCellHeight < k->r.y) continue;
            if (gMode.composing && gReading.syllable == (NSInteger)i) fill(NSMakeRect(k->r.x, y, k->r.w, kCellHeight), 0, shade(0xe2e3e8, 0x6e6e70));
            text(items[i], 19, ink(), k->r.x + k->r.w / 2, y + kCellHeight / 2, 0);
            [shade(0xe2e3e8, 0x5a5a5c) setFill];
            NSRectFill(NSMakeRect(k->r.x + 12, y + kCellHeight - 0.5, k->r.w - 24, 0.75));
        }
    });
}
static void drawStrip(void) {
    const OskKey *k = keyOf(OskCandidates);
    if (!k) return;
    clip(k->r, 0, ^{
        [gReading.text drawAtPoint:NSMakePoint(k->r.x + 15, 2) withAttributes:look(13, shade(0x6c6c70, 0xaeaeb2), 0)];
        if (gExpanded) return;
        for (NSUInteger i = 0; i < gReading.candidates.count; ++i) {
            const double x = k->r.x + gStripX[i] - gScroll[Strip].at, w = gStripX[i + 1] - gStripX[i];
            if (x > k->r.x + k->r.w) break;
            if (x + w < k->r.x) continue;
            if (i == 0) fill(NSMakeRect(x, 19, w, 32), 9, shade(0xf7f8fa, 0x3c3c3e));
            text(gReading.candidates[i], 21, ink(), x + w / 2, 35, 0);
        }
    });
    [shade(0xc9cacf, 0x4a4a4c) setFill];
    NSRectFill(NSMakeRect(k->r.x + k->r.w + 1, 12, 0.75, 32));
}
static void drawGrid(void) {
    const OskRect area = gScroll[Grid].area;
    clip(area, 0, ^{
        for (NSUInteger i = 0; i < gReading.candidates.count; ++i) {
            OskRect c = gCell[i];
            c.y += area.y - gScroll[Grid].at;
            if (c.y > area.y + area.h) break;
            if (c.y + c.h < area.y) continue;
            if (i == 0) fill(NSMakeRect(c.x + 3, c.y + 4, c.w - 6, c.h - 8), 9, shade(0xf7f8fa, 0x3c3c3e));
            text(gReading.candidates[i], 21, ink(), c.x + c.w / 2, c.y + c.h / 2, 0);
            if (c.x > OskMargin + 1) continue;
            [shade(0xd2d3d9, 0x363638) setFill];
            NSRectFill(NSMakeRect(OskMargin + 6, c.y + c.h - 0.5, gBoard.width - 2 * OskMargin - 12, 0.75));
        }
    });
}

static NSString *say(NSString *english, NSString *chinese) { return [NSLocale.preferredLanguages.firstObject hasPrefix:@"zh"] ? chinese : english; }
static OskRect menuRect(void) {
    const OskKey *k = keyOf(OskGlobe);
    const OskRect g = k ? k->r : (OskRect){0};
    const double w = 236, h = 3 * 50;
    return (OskRect){fmin(fmax(g.x, OskMargin), gBoard.width - OskMargin - w), g.y - h - 10, w, h};
}
static int menuRowAt(double x, double y) {
    const OskRect m = menuRect();
    return osk_outside(m, x, y) > 0 ? -1 : (int)fmin((y - m.y) / 50, 2);
}
static void drawMenu(void) {
    const OskRect m = menuRect();
    [NSGraphicsContext saveGraphicsState];
    NSShadow *shadow = [NSShadow new];
    shadow.shadowColor = [NSColor colorWithWhite:0 alpha:gNight ? 0.6 : 0.25];
    const double pixels = gWay == InLayer ? layerScale() : 1;       // a shadow does not follow the scale of a picture in memory
    shadow.shadowBlurRadius = 24 * gUnit * pixels;
    shadow.shadowOffset = NSMakeSize(0, -4 * gUnit * pixels);
    [shadow set];
    fill(rect(m), 16, shade(0xfafafc, 0x333335));
    [NSGraphicsContext restoreGraphicsState];
    NSString *const names[] = {say(@"Pinyin, 26 keys", @"拼音 26键"), say(@"Pinyin, 9 keys", @"拼音 九宫格"), @"English"};
    const int now = !gChinese ? 2 : gNine ? 1 : 0;
    for (int i = 0; i < 3; ++i) {
        const NSRect row = NSMakeRect(m.x, m.y + i * 50, m.w, 50);
        if (i == gMenuRow) fill(NSInsetRect(row, 5, 5), 11, shade(0xdcdde2, 0x555557));
        [names[i] drawAtPoint:NSMakePoint(m.x + 44, NSMidY(row) - 12) withAttributes:look(18, ink(), 0)];
        if (i == now) symbol(@"checkmark", 15, ink(), m.x + 24, NSMidY(row));
    }
}

static void drawHandles(void) {
    if (gBoard.grip.w <= 0) return;
    NSColor *color = shade(0xb0b2b9, 0x5c5c5e);
    fill(NSMakeRect(gBoard.grip.x + gBoard.grip.w / 2 - 22, gBoard.block ? gBoard.height - 13 : 5, 44, 4), 2, color);
    if (!gBoard.block) return;
    [color setStroke];
    for (int right = 0; right < 2; ++right) {       // a bent line in each lower corner, parallel to the edge
        NSBezierPath *bent = [NSBezierPath bezierPath];
        [bent appendBezierPathWithArcWithCenter:NSMakePoint(right ? gBoard.width - 21 : 21, gBoard.height - 21) radius:13 startAngle:right ? 5 : 95 endAngle:right ? 85 : 175];
        bent.lineWidth = 4;
        bent.lineCapStyle = NSLineCapStyleRound;
        [bent stroke];
    }
}

@implementation KeysView
- (BOOL)isFlipped { return YES; }
- (BOOL)isOpaque { return NO; }
- (BOOL)acceptsFirstMouse:(NSEvent *)event { (void)event; return YES; }
- (void)viewDidChangeEffectiveAppearance { self.needsDisplay = YES; }
- (void)setNeedsDisplay:(BOOL)needs { if (gWay != InLayer) [super setNeedsDisplay:needs]; else if (needs) soil(self.bounds); }
- (void)setNeedsDisplayInRect:(NSRect)r { if (gWay != InLayer) [super setNeedsDisplayInRect:r]; else soil(r); }
- (void)drawRect:(NSRect)dirty {
    gNight = [[self.effectiveAppearance bestMatchFromAppearancesWithNames:@[NSAppearanceNameAqua, NSAppearanceNameDarkAqua]] isEqualToString:NSAppearanceNameDarkAqua];
    [NSGraphicsContext saveGraphicsState];
    [NSBezierPath clipRect:dirty];
    [NSColor.clearColor setFill];
    NSRectFillUsingOperation(dirty, NSCompositingOperationCopy);
    NSAffineTransform *scale = [NSAffineTransform transform];
    [scale scaleBy:gUnit];
    [scale concat];
    const NSRect part = NSMakeRect(NSMinX(dirty) / gUnit, NSMinY(dirty) / gUnit, NSWidth(dirty) / gUnit, NSHeight(dirty) / gUnit);
    // Docked, only the corners at the inner edge are round.
    NSRect all = NSMakeRect(0, 0, gBoard.width, gBoard.height);
    if (!gBoard.block) all = NSMakeRect(0, dockedAtTop() ? -40 : 0, gBoard.width, gBoard.height + 40);
    if (gWay == InLayer) all = NSInsetRect(all, 0, -40);        // there is nothing behind its corners
    fill(all, 20, board());
    drawHandles();
    for (int i = 0; i < gBoard.count; ++i)
        if (NSIntersectsRect(rect(gBoard.key[i].r), part) && (!gExpanded || gBoard.key[i].bar)) drawKey(i);
    drawStrip();
    if (gExpanded) drawGrid();
    else drawList();
    if (gMenu) drawMenu();
    [NSGraphicsContext restoreGraphicsState];
}

// A mouse. macOS makes a click out of every finger as well; the finger's own report may come a moment later, so the click waits for it.
- (void)mouse:(int)phase {
    CGPoint p = NSEvent.mouseLocation;
    p.y = fromTop(p.y);
    static unsigned clicks;
    static bool down;
    if (phase == 1 && down && gContact[kMouse].role != RoleNone) contact(kMouse, p, true, false);
    if (phase == 2) {
        if (down) contact(kMouse, p, false, false);
        down = false;
        return;
    }
    if (phase) return;
    const unsigned click = ++clicks;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 50 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
        if (click != clicks || CFAbsoluteTimeGetCurrent() - gFingerSeen < 0.7) return;
        contact(kMouse, p, true, false);
        down = NSEvent.pressedMouseButtons & 1;
        if (!down) contact(kMouse, p, false, false);
    });
}
- (void)mouseDown:(NSEvent *)event { (void)event; [self mouse:0]; }
- (void)mouseDragged:(NSEvent *)event { (void)event; [self mouse:1]; }
- (void)mouseUp:(NSEvent *)event { (void)event; [self mouse:2]; }
- (void)rightMouseDown:(NSEvent *)event { (void)event; }
- (void)scrollWheel:(NSEvent *)event { (void)event; }
@end

static void showRect(OskRect r) { [gView setNeedsDisplayInRect:NSInsetRect(NSMakeRect(r.x * gUnit, r.y * gUnit, r.w * gUnit, r.h * gUnit), -1, -1)]; }
// A pressed key gets a thin grey or white sheet over it, a layer of its own: nothing is drawn again for it, so it is on its way to the screen
// within the same millisecond.
@interface ShadeView : NSView
@end
@implementation ShadeView
- (NSView *)hitTest:(NSPoint)point { (void)point; return nil; }
@end
static void makeShades(void) {
    for (int i = 0; i < (int)(sizeof gShade / sizeof *gShade); ++i) {
        gShade[i] = [[ShadeView alloc] initWithFrame:NSZeroRect];
        gShade[i].wantsLayer = YES;
        gShade[i].hidden = YES;
        gShadeKey[i] = -1;
        [gView addSubview:gShade[i]];
    }
}
static void darken(int key, bool on) {
    if (key >= gBoard.count) return;
    int slot = -1;
    for (int i = 0; i < (int)(sizeof gShade / sizeof *gShade); ++i) {
        if (gShadeKey[i] == key) { slot = i; break; }
        if (on && slot < 0 && gShadeKey[i] < 0) slot = i;
    }
    if (slot < 0) return;
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    NSView *v = gShade[slot];
    if (on) {
        const OskKey *k = &gBoard.key[key];
        gShadeKey[slot] = key;
        v.frame = NSMakeRect(k->r.x * gUnit, k->r.y * gUnit, k->r.w * gUnit, k->r.h * gUnit);
        v.layer.cornerRadius = (k->bar ? 10 : 11) * gUnit;
        v.layer.backgroundColor = [NSColor colorWithWhite:gNight ? 1 : 0.1 alpha:k->bar ? 0.12 : 0.22].CGColor;
    } else gShadeKey[slot] = -1;
    v.hidden = !on;
    [CATransaction commit];
    if (gWay == InLayer) soil(v.frame);
}
static void lighten(void) { for (int i = 0; i < (int)(sizeof gShade / sizeof *gShade); ++i) if (gShadeKey[i] >= 0) darken(gShadeKey[i], false); }
static void show(int key) { if (key < gBoard.count) showRect(gBoard.key[key].r); }
static void showBar(void) { showRect((OskRect){0, 0, gBoard.width, OskBar}); }

// ---------------------------------------------------------------- the layer (BaldurLift.h)

static bool canvas(uint32_t rows) {         // memory for the keyboard's picture, in the display's own colours: nobody converts them afterwards
    CGColorSpaceRef space = CGDisplayCopyColorSpace(CGMainDisplayID());
    if (!space) space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    if (gCanvas.context && gCanvas.width == gGlass.width && gCanvas.rows == rows && gCanvas.scale == layerScale() && CFEqual(space, gCanvas.space)) return CGColorSpaceRelease(space), true;
    if (gCanvas.context) CGContextRelease(gCanvas.context);
    if (gCanvas.space) CGColorSpaceRelease(gCanvas.space);
    free(gCanvas.pixels);
    gCanvas = (__typeof__(gCanvas)){.pixels = calloc(rows, gGlass.width * 4ul), .width = gGlass.width, .rows = rows, .scale = layerScale(), .space = space, .blank = true};
    if (gCanvas.pixels) gCanvas.context = CGBitmapContextCreate(gCanvas.pixels, gGlass.width, rows, 8, gGlass.width * 4ul, space, kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
    if (!gCanvas.context) return false;
    CGContextTranslateCTM(gCanvas.context, 0, rows);
    CGContextScaleCTM(gCanvas.context, layerScale(), -layerScale());
    return true;
}
static void paint(NSRect r) {               // what AppKit does for a window: the view, then the sheets over the pressed keys
    NSGraphicsContext *before = NSGraphicsContext.currentContext;
    NSGraphicsContext.currentContext = [NSGraphicsContext graphicsContextWithCGContext:gCanvas.context flipped:YES];
    [gView drawRect:r];
    for (int i = 0; i < (int)(sizeof gShade / sizeof *gShade); ++i) {
        NSView *v = gShade[i];
        if (v.hidden || !NSIntersectsRect(v.frame, r)) continue;
        [NSGraphicsContext saveGraphicsState];
        [NSBezierPath clipRect:r];
        fill(v.frame, v.layer.cornerRadius, [NSColor colorWithCGColor:v.layer.backgroundColor]);
        [NSGraphicsContext restoreGraphicsState];
    }
    NSGraphicsContext.currentContext = before;
}
static bool give(uint32_t first, uint32_t rows) {
    const struct BaldurLiftMessage m = {.width = gGlass.width, .height = gGlass.height, .keys = gCanvas.rows, .first = first, .rows = rows, .shift = gShift,
                                        .flags = gDragged ? kBaldurLiftJump : 0};
    return gSystem.give(m, gCanvas.pixels + first * (size_t)gGlass.width * 4);
}
static bool layerNow(void) {                // everything that has changed, to the display driver
    gFlushes = false;
    if (gWay != InLayer || gWaits) return true;
    const NSRect all = gView.bounds;
    const uint32_t rows = (uint32_t)lround(all.size.height * layerScale());
    if (!rows || rows % kBaldurLiftStep || !canvas(rows)) return false;
    uint64_t bands = 0;
    if (gGiven && gGiven != rows) gShift = gShift >= gGiven || gShift > rows ? rows : gShift;       // the picture stays on the keyboard's edge if it is there
    if (gGiven != rows || gCanvas.blank) gSoiled[0] = all, gSoils = 1;
    gCanvas.blank = false;
    for (int i = 0; i < gSoils; ++i) {
        const NSRect r = NSIntersectionRect(gSoiled[i], all);
        if (NSIsEmptyRect(r)) continue;
        paint(r);
        bands |= osk_lift_bands(NSMinY(r), NSMaxY(r), layerScale(), rows);
    }
    gSoils = 0;
    if (!bands && gShift != gShifted && !give(0, 0)) return false;
    for (uint32_t first, count; osk_lift_run(&bands, &first, &count);) if (!give(first, count)) return false;
    gGiven = rows, gShifted = gShift;
    return true;
}
static void windowInstead(void);
static void flushLayer(void) { if (!layerNow()) windowInstead(); }
static void soil(NSRect r) {
    r = NSIntegralRect(r);                  // whole pixels, or the edges of what is drawn again would show
    for (int i = 0; i < gSoils; ++i) if (NSContainsRect(gSoiled[i], r)) return;
    if (gSoils < (int)(sizeof gSoiled / sizeof *gSoiled)) gSoiled[gSoils++] = r;
    else gSoiled[0] = NSUnionRect(gSoiled[0], r);
    if (gFlushes) return;
    gFlushes = true;                        // once for all that this turn of the run loop changes
    dispatch_async(dispatch_get_main_queue(), ^{ if (gFlushes) flushLayer(); });
}
static bool possible(void) {                // whether there is a choice at all: the key is there
    struct BaldurLiftReady now = {0};
    if (!gSystem.glass || !gSystem.glass(&now)) now.width = 0;
    const NSSize all = gSystem.screen(true).size;
    if (now.width && fabs(all.height * now.width - all.width * now.height) > all.width) now.width = 0;      // another shape than the display's
    gGlass = now;
    return now.width != 0;
}
static bool wishes(void) { return gWish < 0 ? gGlass.standard : gWish; }

// ---------------------------------------------------------------- mode and place

static void stopTimer(int f) { [gContact[f].timer invalidate]; gContact[f].timer = nil; }
static void after(int f, double seconds, void (^then)(void)) {
    stopTimer(f);
    gContact[f].timer = [NSTimer timerWithTimeInterval:seconds repeats:NO block:^(NSTimer *t) { (void)t; then(); }];
    [NSRunLoop.mainRunLoop addTimer:gContact[f].timer forMode:NSRunLoopCommonModes];
}
static void letGo(int from, bool modifiers) {       // the fingers on the keys from this number on type nothing any more
    for (int f = 0; f < OskFingers; ++f) {
        if (gContact[f].role != RoleKey && gContact[f].role != RoleCursor) continue;
        if (gHand.finger[f].key < from) continue;
        if (!modifiers && gBoard.key[gHand.finger[f].key].kind == OskModifier) continue;
        osk_lift(&gHand, f, true);
        stopTimer(f);
        gContact[f].role = RoleIgnored;
    }
}
static void handsOff(void) {        // the fingers that are down now do nothing until they land again
    letGo(0, true);
    for (int f = 0; f < OskFingers; ++f) {
        stopTimer(f);
        gContact[f].role = RoleNone;
    }
    gCursor = gDragged = false;
}
static int sizeNow(void) { return gMode.nine ? Nine : gMode.floating ? Floating : Docked; }
static NSSize measure(void) {        // the keys at the size the user gave them, and what that makes the panel
    const NSRect all = gSystem.screen(true);
    const int n = sizeNow();
    double scale = fmin(fmax(gScale[n], kSize[n].least), kSize[n].most);
    const double plain = fmax(all.size.width, all.size.height) / kLongSide;
    if (n != Docked) scale = fmin(scale, (all.size.width - 16) / ((n == Nine ? OskNineWidth : OskFloatWidth) * plain));
    gUnit = plain * scale;
    osk_layout(&gBoard, gMode, all.size.width / gUnit);
    lighten();
    if (gWay == InLayer) return NSMakeSize(all.size.width, osk_lift_rows(gBoard.height * gUnit, layerScale(), gGlass.most) / layerScale());
    return NSMakeSize(ceil(gBoard.width * gUnit), ceil(gBoard.height * gUnit));
}
static NSRect roomFor(NSSize size) {        // where the lower left corner of a block of this size may be
    const NSRect all = gSystem.screen(true), room = gSystem.screen(false);
    const double edge = 8 * fmax(all.size.width, all.size.height) / kLongSide;
    const NSPoint low = {NSMinX(room) + edge, NSMinY(all) + edge};
    return NSMakeRect(low.x, low.y, fmax(NSMaxX(room) - size.width - edge - low.x, 0), fmax(NSMaxY(room) - size.height - edge - low.y, 0));
}
static void keep(void) {
    const int n = sizeNow();
    [gStore setDouble:gScale[n] forKey:kSize[n].kept];
    if (!gBoard.block || gSystem.locked()) return;
    const NSRect r = gPanel.frame, where = roomFor(r.size);
    if (where.size.width <= 0 || where.size.height <= 0) return;
    [gStore setObject:@[@(fmin(fmax((NSMinX(r) - NSMinX(where)) / where.size.width, 0), 1)), @(fmin(fmax((NSMinY(r) - NSMinY(where)) / where.size.height, 0), 1))]
               forKey:kSize[n].place];
}
static void place(void) {
    const NSRect all = gSystem.screen(true), room = gSystem.screen(false);
    if (NSIsEmptyRect(all)) return;
    const NSSize size = measure();
    const NSPoint field = {gField.x, fromTop(gField.y)};
    NSRect r = {{NSMinX(all), NSMinY(all)}, size};
    if (gBoard.block) {
        const NSRect where = roomFor(size);
        const double left = NSMinX(where), right = NSMaxX(where), low = NSMinY(where), high = NSMaxY(where), middle = NSMidX(where);
        NSArray<NSNumber *> *kept = [gStore arrayForKey:kSize[sizeNow()].place];
        NSPoint spots[] = {{gMode.nine ? right : middle, low}, {right, low}, {left, low}, {right, high}, {left, high}};
        if (kept.count == 2) spots[0] = NSMakePoint(left + kept[0].doubleValue * (right - left), low + kept[1].doubleValue * (high - low));
        for (int i = 0; i < 5; ++i) {
            r.origin = spots[i];
            if (!gHasField || !NSPointInRect(field, NSInsetRect(r, -24 * gUnit, -24 * gUnit))) break;
        }
        // The lock screen has the password in the middle, near the lower edge, and the clock near the upper one.
        if (gSystem.locked()) r.origin = NSMakePoint(middle, fmin(NSMinY(all) + fmax(225, 0.26 * all.size.height), high));
    } else if (gTop) r.origin.y = NSMaxY(room) - size.height;
    gPanel.hasShadow = gBoard.block;
    [gPanel setFrame:gWay == InLayer ? r : NSIntegralRect(r) display:NO];
    gView.needsDisplay = YES;
}
static double candidateWidth(NSString *s) {         // Chinese characters are all as wide as the font is tall: no need to measure hundreds
    for (NSUInteger i = 0; i < s.length; ++i)
        if ([s characterAtIndex:i] < 0x4e00 || [s characterAtIndex:i] > 0x9fff) return ceil([s sizeWithAttributes:look(21, NSColor.blackColor, 0)].width) + 30;
    return s.length * 21 + 30;
}
static void arrange(void) {                         // where the candidates are
    const NSUInteger count = MIN(gReading.candidates.count, (NSUInteger)kMostCells);
    const int columns = (int)fmax(gBoard.width / 86, 6);
    const double column = (gBoard.width - 2 * OskMargin) / columns;
    double x = 0, y = 0;
    int at = 0;
    for (NSUInteger i = 0; i < count; ++i) {
        const double w = fmax(candidateWidth(gReading.candidates[i]), 52);
        gStripX[i] = x;
        x += w;
        const int n = (int)fmin(ceil(w / column), columns);
        if (at + n > columns) at = 0, y += kRowHeight;
        gCell[i] = (OskRect){OskMargin + at * column, y, n * column, kRowHeight};
        at += n;
    }
    gStripX[count] = x;
    const OskKey *strip = keyOf(OskCandidates), *list = keyOf(OskList);
    gScroll[Strip] = (Scroll){.across = true};
    if (strip) gScroll[Strip].area = strip->r, gScroll[Strip].most = fmax(x - strip->r.w, 0);
    const OskRect grid = {0, OskBar, gBoard.width, gBoard.height - OskBar - (gBoard.block ? OskGripRoom : 2)};
    gScroll[Grid] = (Scroll){.area = grid, .most = fmax(y + kRowHeight - grid.h, 0)};
    gScroll[List] = (Scroll){0};
    if (list) gScroll[List].area = list->r, gScroll[List].most = fmax(listItems().count * kCellHeight - list->r.h, 0);
}
static void slideIn(void) {        // the keys already work where they will be
    CABasicAnimation *slide = [CABasicAnimation animationWithKeyPath:@"transform.translation.y"];
    slide.fromValue = @((dockedAtTop() ? 1 : -1) * gPanel.frame.size.height);
    slide.toValue = @0;
    slide.duration = 0.2;
    slide.timingFunction = [CAMediaTimingFunction functionWithControlPoints:0.2 :0.9 :0.3 :1];
    [gView.layer addAnimation:slide forKey:@"slide"];
}
static void arrive(void) {
    gWaits = false;
    if (gWay == InLayer) { flushLayer(); return; }
    gSystem.order(true);
    slideIn();
}
static void windowInstead(void) {           // the display driver does not take it: a keyboard has to be there all the same
    gSystem.down();
    handsOff();
    gWay = InWindow;
    gGlass.width = 0;
    gMode.lifts = false;
    place();
    arrange();
    ++gPlaces;
    gLog("keyboard: in a window after all");
    arrive();
    if (gChanged) gChanged();               // the window with the text has to make room now
}
static void upBy(double top, double bottom) {       // how far the picture has to be up for this; from the top of the desktop
    const double scale = layerScale(), keys = gPanel.frame.size.height;
    gShift = osk_lift_shift(osk_lift_points(top, bottom, gSystem.screen(true).size.height, keys, gGiven ? gShift / scale : -1), scale, (uint32_t)lround(keys * scale));
}
// Window or layer, after anything this depends on. The one that was there goes first: a layer with the driver's animation, a window with macOS's next picture.
static void carry(void) {
    static unsigned turns;
    const bool lift = gShown && !gMode.nine && !gMode.floating && gGlass.width && !gSystem.locked() && wishes() &&
        osk_height(false) * fmin(fmax(gScale[Docked], kSize[Docked].least), kSize[Docked].most) * gSystem.screen(true).size.width / kLongSide * layerScale() <= gGlass.most;
    const Way was = gWay, to = !gShown ? NotShown : lift ? InLayer : InWindow;
    const bool waited = gWaits;
    ++gPlaces;
    if (to != was && !waited && was == InWindow) gSystem.order(false);
    if (to != was && !waited && was == InLayer) gSystem.down();
    gWay = to;
    if (to != was) handsOff(), gGiven = 0, gSoils = 0;     // they come another way now
    if (to == InLayer) gTop = false;
    place();
    arrange();
    if (to == InLayer && to != was) {
        gShift = osk_lift_shift(gPanel.frame.size.height, layerScale(), gGlass.most);
        if (gHasField) upBy(gField.y - 10, gField.y + 10);
    }
    const unsigned turn = ++turns;
    if (to == NotShown) gWaits = false;
    if (to == NotShown || (to == was && !waited)) return;
    gWaits = true;
    if (was == NotShown) arrive();
    else dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (was == InLayer || waited ? 220 : 60) * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{ if (turn == turns) arrive(); });
}
static void refresh(void) {         // after anything the mode depends on
    OskMode m = {.chinese = gChinese && gPinyin.usable && !gSecret, .page = gMode.page, .composing = gReading != nil};
    m.nine = m.chinese && gNine;
    m.floating = (gFloating || gSystem.locked()) && !m.nine;
    m.lifts = gGlass.width && !m.nine && !m.floating;
    if (!m.chinese) m.composing = false;
    if (!m.composing) gExpanded = false;
    const bool resize = m.nine != gMode.nine || m.floating != gMode.floating;
    const bool other = m.chinese != gMode.chinese || resize || m.page != gMode.page;
    if (other) letGo(0, resize || m.page != gMode.page);
    else if (m.composing != gMode.composing) letGo(gBoard.keys, true);
    if (resize) gMenu = false;
    gMode = m;
    if (resize) carry();
    else osk_layout(&gBoard, gMode, gBoard.width);
    arrange();
    gView.needsDisplay = YES;
}
static void reading(BaldurReading *r) {
    const bool before = gReading != nil, wasList = gMode.nine;
    gReading = r;
    if (before != (r != nil) || !r) {
        refresh();
        return;
    }
    arrange();
    if (gExpanded) gView.needsDisplay = YES;
    else showBar();
    if (wasList && keyOf(OskList)) showRect(keyOf(OskList)->r);
}
static void language(bool chinese, bool nine) {
    if ((chinese != gChinese || nine != gNine) && gPinyin.busy) [gPinyin edit:BaldurRaw otherwise:nil];
    gChinese = chinese;
    gNine = nine;
    [gStore setBool:chinese forKey:@"Chinese"];
    [gStore setBool:nine forKey:@"NineKeys"];
    gMode.page = OskLetters;
    refresh();
}
static void checkSecret(void) {     // a password: English, no candidates, nothing learned
    const bool secret = gSystem.secret();
    if (secret == gSecret) return;
    gSecret = secret;
    [gPinyin forget];
    gReading = nil;
    gMode.page = OskLetters;
    refresh();
}

// ---------------------------------------------------------------- keys

static void followText(bool anywhere) {     // what is typed may leave the part of the picture that can be seen; anywhere: not only by growing downwards
    if (gWay != InLayer || gFollowSoon || !gTyped || (gShift >= gGiven && !anywhere)) return;
    gFollowSoon = true;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 350 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
        gFollowSoon = false;
        if (gWay == InLayer) gTyped();
    });
}
static void strike(int f, int key, bool again) {       // the ones that act at once and repeat
    const OskKey k = gBoard.key[key];
    const unsigned mods = osk_mods(gMods);
    dispatch_block_t send = ^{ stroke(k.code, mods, NULL, 0); };
    if (k.kind == OskDelete && gMode.chinese && !(mods & ~(1u << OskShift))) [gPinyin edit:again ? BaldurEraseAgain : BaldurErase otherwise:send];
    else emit(send);
    osk_mods_spent(gMods, modifierChanged, NULL);
    followText(k.kind == OskArrow);
    static int repeats[OskFingers];
    repeats[f] = again ? repeats[f] + 1 : 0;
    after(f, !again ? 0.4 : repeats[f] < 12 ? 0.09 : 0.045, ^{ strike(f, key, true); });
}
static void sendKey(uint16_t code, unsigned mods) {
    emit(^{ stroke(code, mods, NULL, 0); });
    osk_mods_spent(gMods, modifierChanged, NULL);
}
static void character(NSString *s, bool letter) {
    const unsigned mods = osk_mods(gMods);
    uint16_t code;
    bool shift;
    if (mods & ~(1u << OskShift) && s.length == 1 && osk_ascii([s characterAtIndex:0], &code, &shift)) {    // a shortcut
        sendKey(code, mods | (shift ? 1u << OskShift : 0));
        return;
    }
    if (letter && gMode.chinese && !(mods & 1u << OskShift)) [gPinyin type:s];
    else {
        NSString *out = letter && mods & 1u << OskShift ? s.uppercaseString : s;
        emit(^{ sendText(out); });
    }
    osk_mods_spent(gMods, modifierChanged, NULL);
}
static void page(int name) {
    gMode.page = (OskPageName)name;
    refresh();
}

static void typed(void *context, int f, int key, OskEvent event) {
    (void)context;
    const OskKey k = gBoard.key[key];
    if (event == OskPressed) {
        ++gPressed[key];
        darken(key, true);
        if (k.kind == OskModifier) osk_mod_down(gMods, k.code, CFAbsoluteTimeGetCurrent(), modifierChanged, NULL);
        if (k.kind == OskDelete || k.kind == OskArrow) strike(f, key, false);
        if (k.kind == OskSpace && !gReading) after(f, 0.45, ^{
            if (gReading || gPinyin.busy) return;
            osk_lift(&gHand, f, true);
            gContact[f].role = RoleCursor;
            gCursor = true;
            feel(2);
            gView.needsDisplay = YES;
        });
        if (k.kind == OskGlobe && gPinyin.usable && !gSecret) after(f, 0.4, ^{
            osk_lift(&gHand, f, true);
            gContact[f].role = RoleMenu;
            gContact[f].moved = false;
            gMenu = true;
            feel(2);
            gMenuRow = -1;
            gView.needsDisplay = YES;
        });
        return;
    }
    if (event == OskReleased) {
        if (gPressed[key]) --gPressed[key];
        gFlicked[key] = false;
        stopTimer(f);
        gReleased[key] = CFAbsoluteTimeGetCurrent();        // a quick tap is over before a frame has shown it: it stays for a moment
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 70 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
            if (!gPressed[key] && CFAbsoluteTimeGetCurrent() - gReleased[key] > 0.06) darken(key, false);
        });
        if (k.kind == OskModifier) osk_mod_up(gMods, k.code, CFAbsoluteTimeGetCurrent(), modifierChanged, NULL);
        return;
    }
    if (event == OskFlickChanged) {
        gFlicked[key] = !gFlicked[key];
        show(key);
        return;
    }
    followText(false);
    if (event == OskTypedFlick) {
        character(@(k.flick), false);
        return;
    }
    const unsigned mods = osk_mods(gMods);
    switch ((OskKind)k.kind) {
        case OskText: character(@(k.label), islower((unsigned char)k.label[0]) && gMode.page == OskLetters); break;
        case OskNine: [gPinyin type:baldurNine(k.code)]; break;
        case OskSplit: [gPinyin type:@"'"]; break;
        case OskSpace: case OskReturn: {
            dispatch_block_t send = ^{ stroke(k.code, mods, NULL, 0); };
            if (gMode.chinese) [gPinyin edit:k.kind == OskSpace ? BaldurTake : BaldurRaw otherwise:send];
            else emit(send);
            osk_mods_spent(gMods, modifierChanged, NULL);
            if (gMode.page != OskLetters && !gMode.nine) page(OskLetters);
            break;
        }
        case OskEscape: case OskTab: sendKey(k.code, mods); break;
        case OskCopy: case OskPaste: sendKey(k.code, 1u << OskCommand); break;
        case OskPage: page(k.code); break;
        case OskGlobe:
            if (gSecret) break;
            if (gPinyin.usable) language(!gChinese, gNine);
            else applePinyin();
            break;
        case OskFloat:
            if (gSystem.locked()) break;
            gFloating = !gMode.floating;
            [gStore setBool:gFloating forKey:@"Floating"];
            gTop = false;
            refresh();
            gLog("keyboard: %s, %.0f x %.0f", gFloating ? "floating" : "docked", gPanel.frame.size.width, gPanel.frame.size.height);
            if (gChanged) gChanged();
            break;
        case OskLift: baldurKeysLift(gWay != InLayer); break;
        case OskLayout: if (gPinyin.usable && !gSecret) language(true, !gMode.nine); break;
        case OskDismiss: baldurKeysHide(); if (gClosed) gClosed(); break;
        case OskChoose: [gPinyin edit:BaldurCycle otherwise:nil]; break;
        case OskRetype: [gPinyin edit:BaldurDrop otherwise:nil]; break;
        case OskMore:
            letGo(0, true);
            gExpanded = !gExpanded && gReading;
            gScroll[Grid].at = gScroll[Strip].at = 0;
            gView.needsDisplay = YES;
            break;
        case OskDelete: case OskArrow: case OskModifier: case OskCandidates: case OskList: break;
    }
}

// ---------------------------------------------------------------- fingers

static void scrollBy(int s, double by) {
    Scroll *c = &gScroll[s];
    c->at = fmin(fmax(c->at + by, 0), c->most);
    if (c->at <= 0 || c->at >= c->most) c->speed = 0;
    showRect(c->area);
}
static void coast(void) {           // a flung list runs out slowly
    if (gCoast) return;
    gCoast = [NSTimer timerWithTimeInterval:1.0 / 60 repeats:YES block:^(NSTimer *timer) {
        bool moving = false;
        for (int s = 0; s < Scrolls; ++s) {
            if (fabs(gScroll[s].speed) < 12) { gScroll[s].speed = 0; continue; }
            moving = true;
            scrollBy(s, gScroll[s].speed / 60);
            gScroll[s].speed *= 0.955;
        }
        if (moving) return;
        [timer invalidate];
        gCoast = nil;
    }];
    [NSRunLoop.mainRunLoop addTimer:gCoast forMode:NSRunLoopCommonModes];
}
static void tapScroll(int s, double x, double y, unsigned version) {
    const Scroll *c = &gScroll[s];
    if (s == List) {
        const NSUInteger i = (NSUInteger)((y - c->area.y + c->at) / kCellHeight);
        NSArray<NSString *> *items = listItems();
        if (i >= items.count) return;
        if (gReading.syllables.count) [gPinyin takeSyllable:i version:version];
        else character(items[i], false);
        return;
    }
    for (NSUInteger i = 0; i < MIN(gReading.candidates.count, (NSUInteger)kMostCells); ++i) {
        const double at = x - c->area.x + c->at;
        const OskRect cell = gCell[i];
        if (s == Strip ? at < gStripX[i] || at >= gStripX[i + 1] : osk_outside(cell, x, y - c->area.y + c->at) > 0) continue;
        [gPinyin take:i version:version];
        return;
    }
}
static int scrollAt(double x, double y) {
    if (gExpanded && y >= OskBar) return Grid;
    const OskKey *strip = keyOf(OskCandidates), *list = keyOf(OskList);
    if (strip && !gExpanded && y < OskBar && x < strip->r.x + strip->r.w) return Strip;
    return list && y >= OskBar && y < list->r.y + list->r.h + 4 && x < list->r.x + list->r.w + 4 ? List : -1;
}

static void landed(int f, double x, double y, CGPoint p) {
    __typeof__(&gContact[0]) c = &gContact[f];
    *c = (__typeof__(gContact[0])){.role = RoleKey, .x = x, .y = y, .lastX = x, .lastY = y, .last = CFAbsoluteTimeGetCurrent(), .timer = nil};
    if (gMenu) {
        c->role = RoleMenu;
        c->moved = true;            // this one closes it, wherever it ends
        gMenuRow = menuRowAt(x, y);
        gView.needsDisplay = YES;
        return;
    }
    if (gCursor) { c->role = RoleIgnored; return; }
    const OskHandle handle = osk_handle(&gBoard, x, y);
    if (handle && (!gBoard.block || !gExpanded || y > gBoard.height - OskGripRoom)) {
        for (int o = 0; o < OskFingers; ++o) if (o != f && gContact[o].role == RoleGrip) { c->role = RoleIgnored; return; }
        osk_flush(&gHand);
        c->role = handle == OskHeight && gTop ? RoleIgnored : RoleGrip;
        c->handle = handle;
        c->x = p.x;
        c->y = p.y;
        c->frame = gPanel.frame;
        c->scale = gScale[sizeNow()] = fmin(fmax(gScale[sizeNow()], kSize[sizeNow()].least), kSize[sizeNow()].most);
        return;
    }
    const int s = scrollAt(x, y);
    if (s >= 0) {
        osk_flush(&gHand);
        c->role = RoleScroll;
        c->scroll = s;
        c->moved = fabs(gScroll[s].speed) > 60;     // stops a running list, takes nothing
        c->version = gReading.version;
        gScroll[s].speed = 0;
        return;
    }
    if (gExpanded && y < OskBar && x < gBoard.width - 70) { c->role = RoleIgnored; return; }
    if (osk_key_at(&gBoard, x, y) >= 0) feel(1);        // before the work that the key makes; sliding to the next key is not felt, as on iOS
    if (osk_press(&gHand, &gBoard, f, x, y) < 0) c->role = RoleIgnored;
}
static void moved(int f, double x, double y, CGPoint p) {
    __typeof__(&gContact[0]) c = &gContact[f];
    const CFAbsoluteTime time = CFAbsoluteTimeGetCurrent();
    switch (c->role) {
        case RoleKey: {
            osk_move(&gHand, &gBoard, f, x, y);
            const int kind = gBoard.key[gHand.finger[f].key].kind;
            if ((kind == OskSpace || kind == OskGlobe) && hypot(x - c->x, y - c->y) > 14 && c->timer) stopTimer(f);
            break;
        }
        case RoleCursor:        // with Shift held, it selects
            for (; x - c->lastX >= 11; c->lastX += 11) sendKey(0x7c, osk_mods(gMods));
            for (; c->lastX - x >= 11; c->lastX -= 11) sendKey(0x7b, osk_mods(gMods));
            for (; y - c->lastY >= 26; c->lastY += 26) sendKey(0x7d, osk_mods(gMods));
            for (; c->lastY - y >= 26; c->lastY -= 26) sendKey(0x7e, osk_mods(gMods));
            followText(true);
            break;
        case RoleScroll: {
            Scroll *s = &gScroll[c->scroll];
            const double by = s->across ? c->lastX - x : c->lastY - y, apart = time - c->last;
            if (!c->moved && fabs(s->across ? x - c->x : y - c->y) < 8) break;
            c->moved = true;
            scrollBy(c->scroll, by);
            if (apart > 0.001) s->speed = 0.6 * by / apart + 0.4 * s->speed;
            c->lastX = x;
            c->lastY = y;
            c->last = time;
            break;
        }
        case RoleGrip: {
            const double dx = p.x - c->x, down = p.y - c->y;
            if (!c->moved && hypot(dx, down) < 5) break;
            if (!c->moved && c->handle != OskMoves) letGo(0, true);
            c->moved = true;
            const NSRect room = gSystem.screen(true), from = c->frame;
            NSRect to = from;
            if (c->handle == OskMoves) to.origin = NSMakePoint(from.origin.x + dx, from.origin.y - down);
            else {
                const double tall = from.size.height, wide = from.size.width, outward = c->handle == OskLeftCorner ? -dx : dx;
                gScale[sizeNow()] = c->scale * (c->handle == OskHeight ? (tall - down) / tall : fmax((wide + outward) / wide, (tall + down) / tall));
                to.size = measure();
                arrange();
                gView.needsDisplay = YES;
                if (c->handle != OskHeight) to.origin.y = NSMaxY(from) - to.size.height;         // the opposite corner stays where it is
                if (c->handle == OskLeftCorner) to.origin.x = NSMaxX(from) - to.size.width;
            }
            to.origin.x = fmax(fmin(to.origin.x, NSMaxX(room) - to.size.width), NSMinX(room));
            to.origin.y = fmax(fmin(to.origin.y, NSMaxY(room) - to.size.height), NSMinY(room));
            [gPanel setFrame:gWay == InLayer ? to : NSIntegralRect(to) display:NO];
            gDragged = gWay == InLayer;
            break;
        }
        case RoleMenu: {
            const int row = menuRowAt(x, y);
            if (hypot(x - c->x, y - c->y) > 12) c->moved = true;
            if (row == gMenuRow) break;
            gMenuRow = row;
            gView.needsDisplay = YES;
            break;
        }
        case RoleNone: case RoleIgnored: break;
    }
}
static void lifted(int f, double x, double y, bool taken) {
    __typeof__(&gContact[0]) c = &gContact[f];
    const Role role = c->role;
    c->role = RoleNone;
    switch (role) {
        case RoleKey: osk_lift(&gHand, f, taken); break;
        case RoleCursor:
            gCursor = false;
            gView.needsDisplay = YES;
            break;
        case RoleScroll:
            if (!c->moved && !taken) tapScroll(c->scroll, x, y, c->version);
            else if (CFAbsoluteTimeGetCurrent() - c->last > 0.08) gScroll[c->scroll].speed = 0;     // it had come to rest
            else coast();
            break;
        case RoleGrip: {
            if (gDragged) flushLayer(), gDragged = false;
            static CFAbsoluteTime tapped;
            const CFAbsoluteTime time = CFAbsoluteTimeGetCurrent();
            const int n = sizeNow();
            if (!c->moved) {                    // twice: back to the usual size
                const bool twice = !taken && time - tapped < 0.45;
                tapped = twice ? 0 : time;
                if (!twice) break;
                gScale[n] = kSize[n].usual;
                place();
                arrange();
            } else gScale[n] = fmin(fmax(gScale[n], kSize[n].least), kSize[n].most);
            keep();
            gLog("keyboard: %.0f x %.0f, size %.2f of the usual, %s", gPanel.frame.size.width, gPanel.frame.size.height, gScale[n] / kSize[n].usual, c->moved ? "dragged" : "reset");
            if (gChanged) gChanged();
            break;
        }
        case RoleMenu: {
            if (!c->moved && !taken) break;         // opened it and let go: it stays
            const int row = taken ? -1 : gMenuRow;
            gMenu = false;
            gMenuRow = -1;
            gView.needsDisplay = YES;
            if (row >= 0) language(row < 2, row < 2 ? row == 1 : gNine);
            break;
        }
        case RoleNone: case RoleIgnored: break;
    }
}

static void contact(int f, CGPoint p, bool down, bool taken) {
    const bool was = gContact[f].role != RoleNone;
    if (!gShown) return;
    if (down && !was && NSPointInRect(NSMakePoint(p.x, fromTop(p.y)), NSInsetRect(gPanel.frame, -1, -1))) {      // what comes first may change the keyboard under this finger
        const unsigned places = gPlaces;
        checkSecret();
        osk_flush(&gHand);
        if (places != gPlaces || !gShown) return;       // it does nothing until it lands again
    }
    const NSRect frame = gPanel.frame;
    const double x = (p.x - NSMinX(frame)) / gUnit, y = (p.y - fromTop(NSMaxY(frame))) / gUnit;
    if (down && !was) {
        if (x >= 0 && y >= 0 && x < gBoard.width && y < gBoard.height) landed(f, x, y, p);
    } else if (down) moved(f, x, y, p);
    else if (was) lifted(f, x, y, taken);
}
// The fingers come from macOS's touch screen, or, those on the layer, from the display driver. Only one of the two moves keys, but which fingers are
// down is kept for both: the keyboard may change over at any time.
static void touches(Way from, const CGPoint at[OskSlots], const OskContact now[OskSlots]) {
    static struct { bool was; CGPoint last; } seen[2][OskSlots];
    __typeof__(&seen[0][0]) old = seen[from == InLayer];
    bool landed = false;
    for (int s = 0; s < OskSlots; ++s) {
        const bool down = now[s].down, counts = gShown && !gWaits && gWay == from;
        if (down) gFingerSeen = CFAbsoluteTimeGetCurrent();
        // A finger that came down elsewhere and slides over the keyboard types nothing. A lifted slot has no place any more: the last one counts.
        if (down) old[s].last = at[s];
        if (counts && (down ? !old[s].was || gContact[s].role != RoleNone : gContact[s].role != RoleNone)) contact(s, old[s].last, down, now[s].taken);
        landed = landed || (down && !old[s].was);
        old[s].was = down;
    }
    if (!landed || !gShown || gWay != from) return;
    if (gWay == InLayer) flushLayer();
    else [CATransaction flush];     // the pressed key first, whatever else has to be drawn after it
}
void baldurKeysTouches(const CGPoint at[OskSlots], const OskContact now[OskSlots]) { touches(InWindow, at, now); }
void baldurKeysGlass(const CGPoint at[OskSlots], const OskContact now[OskSlots]) { touches(InLayer, at, now); }

// ---------------------------------------------------------------- the panel

bool baldurKeysShown(void) { return __atomic_load_n(&gShown, __ATOMIC_RELAXED); }
bool baldurKeysLifted(void) { return gWay == InLayer; }
bool baldurKeysAt(CGPoint p) { return gShown && gWay != InLayer && NSPointInRect(NSMakePoint(p.x, fromTop(p.y)), gPanel.frame); }

static void release(void) {         // no key, no modifier and no list stays as it was
    handsOff();
    for (int m = 0; m < OskMods; ++m) {
        gMods[m].fingers = 0;
        osk_mod_off(gMods, m, modifierChanged, NULL);
    }
    memset(gPressed, 0, sizeof gPressed);
    lighten();
    memset(gFlicked, 0, sizeof gFlicked);
    [gCoast invalidate];
    gCoast = nil;
    gCursor = gMenu = gExpanded = false;
    gMenuRow = -1;
}

@interface KeysPanel : NSPanel
@end
@implementation KeysPanel               // never takes the focus away from the text
- (BOOL)canBecomeKeyWindow { return NO; }
- (BOOL)canBecomeMainWindow { return NO; }
- (NSRect)constrainFrameRect:(NSRect)frame toScreen:(NSScreen *)screen { (void)screen; return frame; }
@end
static void makePanel(void) {
    gPanel = [[KeysPanel alloc] initWithContentRect:NSMakeRect(0, 0, 400, 200) styleMask:NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel
                                            backing:NSBackingStoreBuffered defer:NO];
    gPanel.level = CGWindowLevelForKey(kCGAssistiveTechHighWindowLevelKey) - 1;     // above every dialog, below the round button
    gPanel.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorStationary |
        NSWindowCollectionBehaviorFullScreenAuxiliary | NSWindowCollectionBehaviorIgnoresCycle;
    gPanel.opaque = NO;
    gPanel.backgroundColor = NSColor.clearColor;
    gPanel.hidesOnDeactivate = NO;
    gPanel.releasedWhenClosed = NO;
    gPanel.ignoresMouseEvents = NO;     // said explicitly, the clear corners keep clicks as well
    gPanel.animationBehavior = NSWindowAnimationBehaviorNone;
    gView = [[KeysView alloc] initWithFrame:NSMakeRect(0, 0, 400, 200)];
    gView.wantsLayer = YES;
    gView.layerContentsRedrawPolicy = NSViewLayerContentsRedrawOnSetNeedsDisplay;
    gPanel.contentView = gView;
    makeShades();
    refresh();
    place();
    arrange();
}

static void startPinyin(void) {
    gPinyin = [[BaldurPinyin alloc] initWithFolder:[NSURL fileURLWithPath:[@"~/Library/Application Support/Baldur Keyboard" stringByExpandingTildeInPath] isDirectory:YES]
                                          learning:YES send:^(NSString *s) { sendText(s); } changed:^(BaldurReading *r) { reading(r); }];
    // A library that is not meant for others may one day not like being called: after two starts that did not come back, go on without it once.
    const NSInteger tries = [gStore integerForKey:@"PinyinTries"];
    [gStore setInteger:tries < 2 ? tries + 1 : 0 forKey:@"PinyinTries"];
    if (tries >= 2) {
        gLog("Pinyin: the library did not come back twice, left out this time");
        return;
    }
    [gStore synchronize];
    [gPinyin start:^(BOOL usable, double ms) {
        [gStore setInteger:0 forKey:@"PinyinTries"];
        gLog("Pinyin: %s after %.0f ms", usable ? "ready" : "the library cannot be used", ms);
        refresh();
    }];
}

static void (*gFingers)(const uint8_t *, long);
void baldurKeysPrepareLift(void (*fingers)(const uint8_t *, long), void (^typed)(void)) {
    gFingers = fingers;
    gTyped = [typed copy];
}
void baldurKeysPrepare(void (*log)(const char *, ...), void (^closed)(void), void (^changed)(void)) {
    gLog = log;
    if (gFingers) {
        baldurLiftPrepare(log, gFingers);
        gSystem.glass = baldurLiftReady;
    }
    gClosed = [closed copy];
    gChanged = [changed copy];
    gStore = [[NSUserDefaults alloc] initWithSuiteName:@"org.baldur.osk"];
    [gStore registerDefaults:@{@"Chinese": @([NSLocale.preferredLanguages.firstObject hasPrefix:@"zh"])}];
    gChinese = [gStore boolForKey:@"Chinese"];
    gNine = [gStore boolForKey:@"NineKeys"];
    gFloating = [gStore boolForKey:@"Floating"];
    for (int n = 0; n < Sizes; ++n) {
        const double kept = [gStore doubleForKey:kSize[n].kept];
        gScale[n] = kept > 0 ? kept : kSize[n].usual;
    }
    if ([gStore objectForKey:@"Lift"]) gWish = [gStore boolForKey:@"Lift"];
    if (possible() && wishes()) (void)baldurLiftOpen();
    gLog("keyboard: %s", !gGlass.width ? "the picture cannot be lifted" : wishes() ? "lifts the picture" : "the window makes room");
    makePanel();
    startPinyin();
    [NSNotificationCenter.defaultCenter addObserverForName:NSApplicationDidChangeScreenParametersNotification object:nil queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification *n) {
        (void)n;
        release();
        gHasField = gTop = false;
        possible();
        refresh();
        carry();
    }];
    // Another user's desktop comes to the screen, and that one's keyboard to the display driver.
    [NSWorkspace.sharedWorkspace.notificationCenter addObserverForName:NSWorkspaceSessionDidResignActiveNotification object:nil queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification *n) {
        (void)n;
        if (gShown) { baldurKeysHide(); if (gClosed) gClosed(); }
        baldurLiftClose();
    }];
}
void baldurKeysShow(CGPoint finger, bool hasFinger) {
    if (gShown) return;
    gField = finger;
    gHasField = hasFinger;
    gTop = false;
    gSecret = gSystem.secret();
    gMode.page = OskLetters;
    possible();
    refresh();
    if (gPinyin.usable) gSystem.ascii(true);
    __atomic_store_n(&gShown, true, __ATOMIC_RELAXED);
    carry();
}
void baldurKeysFloat(bool floating) {       // from the command line, for a test that needs the docked keyboard (round 145); the key on the keyboard does the same
    if (gFloating == floating || gSystem.locked()) return;
    gFloating = floating;
    [gStore setBool:gFloating forKey:@"Floating"];
    if (!__atomic_load_n(&gShown, __ATOMIC_RELAXED)) return;       // the next show takes it
    gTop = false;
    refresh();
    gLog("keyboard: %s, %.0f x %.0f", gFloating ? "floating" : "docked", gPanel.frame.size.width, gPanel.frame.size.height);
    if (gChanged) gChanged();
}
void baldurKeysLayout(bool chinese, bool nine) {   // from the command line, for a test that needs the 26 keys in English (round 148): what the globe and the nine-key keys do
    if (gSystem.locked() || (chinese == gChinese && nine == gNine)) return;
    if (!__atomic_load_n(&gShown, __ATOMIC_RELAXED)) {          // the next show takes it
        gChinese = chinese;
        gNine = nine;
        [gStore setBool:chinese forKey:@"Chinese"];
        [gStore setBool:nine forKey:@"NineKeys"];
        return;
    }
    language(chinese, nine);
    gLog("keyboard: %s, %s keys", chinese ? "Chinese" : "English", nine ? "nine" : "26");
}
void baldurKeysLift(bool lift) {
    if (gWish == lift) return;
    const bool before = wishes();
    gWish = lift;
    [gStore setBool:lift forKey:@"Lift"];
    if (lift == before) return;
    release();
    gHasField = gTop = false;
    possible();
    refresh();
    carry();
    gLog("keyboard: %s", !gGlass.width ? "the picture cannot be lifted" : lift ? "lifts the picture" : "the window makes room");
    if (gChanged) gChanged();
}
void baldurKeysKeep(CGRect mark) {
    if (gWay != InLayer) return;
    upBy(CGRectGetMinY(mark), CGRectGetMaxY(mark));
    flushLayer();
}
bool baldurKeysWhere(const char *key, CGPoint *middle) {       // in a program of its own: the letters are at the same place whatever is chosen
    static const struct { const char *name; uint8_t kind; } other[] = {{"space", OskSpace}, {"return", OskReturn}, {"delete", OskDelete}, {"lift", OskLift}, {"hide", OskDismiss}};
    const double kept = [[[NSUserDefaults alloc] initWithSuiteName:@"org.baldur.osk"] doubleForKey:kSize[Docked].kept];
    if (kept > 0) gScale[Docked] = kept;
    if (!gSystem.glass) gSystem.glass = baldurLiftReady;
    if (!possible()) return false;
    gMode = (OskMode){.lifts = true};
    gWay = InLayer;
    const NSSize size = measure();
    for (int i = 0; i < gBoard.count; ++i) {
        const OskKey *k = &gBoard.key[i];
        bool this = k->kind == OskText && !strcmp(k->label, key);
        for (int n = 0; n < (int)(sizeof other / sizeof *other); ++n) this = this || (k->kind == other[n].kind && !strcmp(other[n].name, key));
        if (!this) continue;
        *middle = CGPointMake((k->r.x + k->r.w / 2) * gUnit * layerScale(), gGlass.height + ((k->r.y + k->r.h / 2) * gUnit - size.height) * layerScale());
        return true;
    }
    return false;
}
bool baldurKeysWide(void) { return !gBoard.block; }
CGRect baldurKeysFrame(double *top) {
    const NSRect r = gPanel.frame;
    *top = fromTop(NSMaxY(gSystem.screen(false)));
    return CGRectMake(NSMinX(r), fromTop(NSMaxY(r)), r.size.width, r.size.height);
}
void baldurKeysToTop(void) {
    if (!gShown || gBoard.block || gTop || gWay == InLayer) return;
    release();
    gTop = true;
    place();
    arrange();
    slideIn();
}
void baldurKeysDigits(void) { if (gShown && gMode.page == OskLetters && !gReading) page(OskNumbers); }
void baldurKeysHide(void) {
    if (!gShown) return;
    release();
    [gPinyin forget];
    gReading = nil;
    __atomic_store_n(&gShown, false, __ATOMIC_RELAXED);
    carry();
    gSystem.ascii(false);
}
