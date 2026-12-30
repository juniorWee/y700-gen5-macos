// SPDX-License-Identifier: MIT
// The first 262144 bytes of a kernel image that holds two kernels: macOS (BootShim + UEFI + payload, unchanged) and Android's own.
// The loader starts it as it starts any arm64 kernel: caches and MMU off, x0 = device tree. It picks one of the two and jumps to it with x0..x3
// as they came. It writes no flash and no PMIC register. This file is the header, the charger check and the jump; the menu is menu.c.
//
//   Android is started when   the start mode in the settings says so (test image), or
//                             the loader starts the tablet only to charge it ("androidboot.mode = charger" in the boot configuration), or
//                             macOS asked for it before its restart (the word "UNXDROID" 16 bytes behind the counter; used once), or
//                             two bytes in the power chip ask for it (they outlive a lost supply): then it is the row that is chosen first, or
//                             it is the chosen row of the menu: moved there with Volume Up, or because the last `limit` starts of macOS all
//                             ended before macOS wiped the counter (a loop of crashes).
//   macOS is started          in every other case, also when a setting makes no sense.
//
// The menu ends after `window` ms without a press, or when Volume Up is held for `hold` ms, and in any case `total` ms after stage0 began: the
// loader leaves a 30 s watchdog running that only the kernel feeds. It is drawn on the screen the loader left, if the device tree confirms the
// place; without a picture the key works the same.
//
// The counter is one line of RAM that nobody else uses. It lives through a restart but not through power off, which is what a crash loop needs;
// if the RAM does not keep it, the counter is simply always new and the key remains. macOS wipes it once it has run for some minutes.
//
// Settings (offset 64, 128 bytes, filled in by bootimage.py; MACOS and ANDROID are offsets from the start of this image, the others addresses)
    .equ MODE, 8        // u32  0 choose, 1 always Android, 2 always macOS
    .equ WINDOW, 12     // u32  ms
    .equ MACOS, 16      // u64
    .equ ANDROID, 24    // u64
    .equ ASIZE, 32      // u64  bytes of Android's kernel, a multiple of 64
    .equ COUNTER, 40    // u64  address of a line of RAM: counter at +0, macOS's request for the next start at +16; 0 = neither
    .equ LIMIT, 48      // u32
    .equ ROOM, 52       // u32  free bytes behind ANDROID for moving the kernel up to a 2 MiB border
    .equ KEY, 56        // u64  address of the key's pin (TLMM: +0 settings, +4 level), 0 = no key
    .equ FB, 64         // u64  address of the splash screen's memory, 0 = draw nothing
    .equ STACK, 72      // u64  end of the menu's stack
    .equ HOLD, 80       // u32  ms
    .equ TOTAL, 84      // u32  ms from the first instruction to the end of the menu, whatever is pressed (used in menu.c)
    .equ PMIC, 88       // u64  address of the PMIC arbiter, 0 = do not look for the lasting request (used in menu.c)
    .equ MARK, 96       // u32  its place in the PMIC (used in menu.c)
    .equ STACK_SIZE, 16384

    .text
    .globl  _head
_head:
    nop
    b       start
    .quad   0           // text offset, taken over from the macOS image
    .quad   0           // image size: everything, with Android's memory behind it
    .quad   0           // flags, taken over
    .quad   0, 0, 0
    .ascii  "ARM\x64"
    .long   0
settings:
    .ascii  "UNXSTG02"
    .space  120

start:
    isb
    mrs     x23, cntvct_el0             // `total` counts from here
    adr     x4, _head
    adr     x5, settings
    ldr     w6, [x5, #MODE]
    cmp     w6, #1
    b.eq    android
    cbnz    w6, macos

    // 0. Charging while off. The loader appends the boot configuration to the ramdisk; the device tree says where that ends. Everything is read in
    // bytes or aligned words (no MMU, so no unaligned access), and whatever does not look right means: not charging.
    tst     x0, #7
    b.ne    key
    cbz     x0, key
    ldp     w8, w11, [x0]
    ldr     w9, =0xedfe0dd0             // the tree is big-endian: d00dfeed
    cmp     w8, w9
    b.ne    key
    ldp     w7, w8, [x0, #8]            // nodes and properties, names
    ldp     w9, w10, [x0, #32]          // bytes of the names, of the nodes
    rev     w11, w11
    rev     w7, w7
    rev     w8, w8
    rev     w9, w9
    rev     w10, w10
    lsr     w12, w11, #24
    cbnz    w12, key                    // 16 MiB and more: no device tree
    add     x11, x0, x11
    add     x7, x0, x7
    add     x10, x7, x10
    add     x8, x0, x8
    add     x9, x8, x9
    cmp     x10, x11
    b.hi    key
    cmp     x9, x11
    b.hi    key
    tst     x7, #3
    b.ne    key
    mov     x12, x8                     // where is the name "linux,initrd-end"?
name:
    add     x13, x12, #17
    cmp     x13, x9
    b.hi    key
    adr     x14, initrd_end
    mov     x15, x12
1:  ldrb    w16, [x14], #1
    ldrb    w17, [x15], #1
    cmp     w16, w17
    b.ne    2f
    cbnz    w16, 1b
    b       3f
2:  add     x12, x12, #1
    b       name
3:  sub     x12, x12, x8
walk:                                   // the property with that name
    add     x13, x7, #12
    cmp     x13, x10
    b.hi    key
    ldr     w13, [x7], #4
    rev     w13, w13
    cmp     w13, #2                     // end of a node
    b.eq    walk
    cmp     w13, #4                     // nothing
    b.eq    walk
    cmp     w13, #1
    b.ne    2f
1:  cmp     x7, x10                     // a node: over its name
    b.hs    key
    ldrb    w14, [x7], #1
    cbnz    w14, 1b
    b       3f
2:  cmp     w13, #3
    b.ne    key
    ldp     w14, w15, [x7], #8          // a property: length, name
    rev     w14, w14
    rev     w15, w15
    cmp     w15, w12
    b.eq    4f
    add     x7, x7, x14
3:  add     x7, x7, #3
    and     x7, x7, #~3
    b       walk
4:  cmp     w14, #4
    b.lo    key
    add     x13, x7, #4
    cmp     x13, x10
    b.hi    key
    ldr     w9, [x7]
    rev     w9, w9
    cmp     w14, #4
    b.eq    5f
    cmp     w14, #8
    b.ne    key
    add     x13, x7, #8
    cmp     x13, x10
    b.hi    key
    ldr     w13, [x7, #4]
    rev     w13, w13
    orr     x9, x13, x9, lsl #32
5:  mov     x13, #0x80100000            // it must be RAM, also the 33 KiB in front of it that are read
    cmp     x9, x13
    b.lo    key
    lsr     x13, x9, #40
    cbnz    x13, key
    mov     w8, #4                      // the end mark, "#BOOTCONFIG\n"; the ramdisk may have been rounded up by up to 3 bytes
1:  sub     x12, x9, #12
    adr     x14, mark
    mov     x15, x12
    mov     w11, #12
2:  ldrb    w16, [x14], #1
    ldrb    w17, [x15], #1
    cmp     w16, w17
    b.ne    3f
    subs    w11, w11, #1
    b.ne    2b
    b       4f
3:  sub     x9, x9, #1
    subs    w8, w8, #1
    b.ne    1b
    b       key
4:  sub     x9, x12, #8                 // before it: checksum, and before that the length. Little-endian; the end of the text is here
    ldrb    w10, [x9]
    ldrb    w11, [x9, #1]
    ldrb    w13, [x9, #2]
    ldrb    w14, [x9, #3]
    orr     w13, w13, w14
    cbnz    w13, key
    orr     w10, w10, w11, lsl #8
    tbnz    w10, #15, key               // Linux takes 32767 bytes at most
    sub     x8, x9, x10
text:                                   // "androidboot.mode", then blanks, "=" and quotes, then "charger"
    cmp     x8, x9
    b.hs    key
    adr     x14, mode_is
    mov     x15, x8
1:  ldrb    w16, [x14], #1
    cbz     w16, 2f
    cmp     x15, x9
    b.hs    key
    ldrb    w17, [x15], #1
    cmp     w16, w17
    b.eq    1b
    b       5f
2:  cmp     x15, x9
    b.hs    key
    ldrb    w17, [x15], #1
    cmp     w17, #' '
    b.eq    2b
    cmp     w17, #'\t'
    b.eq    2b
    cmp     w17, #'='
    b.eq    2b
    cmp     w17, #'"'
    b.eq    2b
    sub     x15, x15, #1
    adr     x14, charger
3:  ldrb    w16, [x14], #1
    cbz     w16, 4f
    cmp     x15, x9
    b.hs    key
    ldrb    w17, [x15], #1
    cmp     w16, w17
    b.eq    3b
    b       5f
4:  cmp     x15, x9                     // the value ends here: end of the text, a zero, blank, new line or quote
    b.hs    android
    ldrb    w17, [x15]
    cmp     w17, #'"'
    b.ls    android
5:  add     x8, x8, #1
    b       text

    // 1. The menu, the key and the counter: menu.c. It needs a stack: lines the loader may have left in a cache must not fall onto it later.
key:
    ldr     x6, [x5, #STACK]
    cbz     x6, macos
    sub     x7, x6, #STACK_SIZE
1:  dc      civac, x7
    add     x7, x7, #64
    cmp     x7, x6
    b.lo    1b
    dsb     sy
    mov     sp, x6
    mov     x19, x0
    mov     x20, x1
    mov     x21, x2
    mov     x22, x3
    mov     x1, x5
    mov     x2, x23
    bl      menu                        // (device tree, settings, time of the start): 0 = macOS, 1 = Android
    mov     w6, w0
    mov     x0, x19
    mov     x1, x20
    mov     x2, x21
    mov     x3, x22
    adr     x4, _head
    adr     x5, settings
    cbz     w6, macos

    // 2. Android's kernel must start at a 2 MiB border. If the loader put us somewhere else, move it up (backwards: the places may overlap).
android:
    ldr     x7, [x5, #ANDROID]
    ldr     x8, [x5, #ASIZE]
    ldr     w9, [x5, #ROOM]
    add     x7, x4, x7                  // from
    mov     x10, #0x1fffff
    add     x11, x7, x10
    bic     x11, x11, x10               // to
    subs    x12, x11, x7
    b.eq    go_android
    cmp     x12, x9
    b.hi    macos                       // no room: cannot happen with an image from bootimage.py
    add     x13, x7, x8
    add     x14, x11, x8
    mov     x15, x14
3:  dc      civac, x15                  // no old line may cover the new bytes later
    sub     x15, x15, #64
    cmp     x15, x11
    b.hs    3b
    dsb     sy
4:  ldp     x9, x10, [x13, #-16]!
    ldp     x16, x17, [x13, #-16]!
    stp     x9, x10, [x14, #-16]!
    stp     x16, x17, [x14, #-16]!
    cmp     x13, x7
    b.hi    4b
    dsb     sy
    mov     x15, x11
    add     x14, x11, x8
5:  dc      civac, x15
    ic      ivau, x15
    add     x15, x15, #64
    cmp     x15, x14
    b.lo    5b
    dsb     sy
    isb
go_android:
    br      x11

macos:
    ldr     x7, [x5, #MACOS]
    add     x7, x4, x7
    br      x7

    .ltorg
initrd_end: .asciz "linux,initrd-end"
mark:       .ascii "#BOOTCONFIG\n"
mode_is:    .asciz "androidboot.mode"
charger:    .asciz "charger"
    .balign 8                           // stage0.ld fills up to 262144
