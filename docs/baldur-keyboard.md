# The on-screen keyboard and the lifted picture

`package/BaldurDesktop/osk` (the keyboard), `package/BaldurGopDisplay/PanelLift.*` (the picture), `package/BaldurTouch` (the fingers).

A docked keyboard takes 800 of the 1904 rows of the screen. There are two ways to keep the field one types into visible:

| | what moves | since |
|---|---|---|
| **window** | the window with the field goes up to the menu bar, or gets lower; if that is not enough the keyboard goes to the top (`osk/BaldurRoom.h`) | build 88 |
| **lift** (the default) | the whole picture goes up behind the glass, as in UU Remote or on iOS, and its top rows are cut off | this page |

**State 2026-12-27: written, host tests pass, not yet run on the tablet.**

## Switching

- **The key** with the arrow above a bar, in the row above the letters, left of the one for the floating keyboard: blue = lift, plain = window. It changes over at
  once (the one goes, a quarter of a second later the other comes), and the choice is kept (`Lift` in the preferences `org.baldur.osk`).
- The Y700 menu: "Lift the Picture above the Keyboard", 键盘弹出时整个画面上移. The same switch; the entry is hidden when the kernel cannot do it.
- `baldur-osk --lift on|off`: the same for scripts.
- Boot argument `baldur-osk-lift`: what counts until somebody has chosen. Absent or 1: lift. 0: window. A choice made with the key wins over it.

## Why it is not done in WindowServer

No window may go above the menu bar, and the desktop behind the keyboard's window is not in the framebuffer at all. So the keyboard is no window
while the picture is lifted. The driver that turns every picture for the upright panel (`PanelTurn.cpp`) puts the two together.

## The layer

`baldur-osk` draws its keys into memory of its own, as they would be in the window, and writes them to **`/dev/baldurlift`**: a header (how high the
keyboard is, which rows follow, how far the picture goes up) and whole rows of pixels. One `write` is one change: all of it is seen or none.
Only the changed rows are sent, 130 for a pressed key. The kernel keeps two copies, one that is shown and one that is written to, so that a program
that is slow or gone never holds up the display.

The node takes one program at a time, root's or the user's whose desktop is on the screen; another user's keyboard gets it when that one's desktop comes.
Out of it come only the fingers that are on the keyboard (below). **When it is closed, also because `baldur-osk` died, the picture is whole again at once.**

`debug.baldur_lift` says to everybody how large macOS's picture is, how high a keyboard may be and what the boot argument says. It is there only when the kernel
can lift: the key and the menu entry appear by it.

## The offset

Two numbers, in rows of macOS's picture (H high), at rest both multiples of 16 because the GPU's 2D engine wants addresses in steps of 64 bytes:

- `keys`, how many rows of the keyboard are visible: 0 to its height;
- `shift`, how far the picture has gone up: 0 to `keys`.

    glass rows 0 ... H-keys-1    =  picture rows shift ... shift+H-keys-1
    glass rows H-keys ... H-1    =  keyboard rows 0 ... keys-1

A row of the picture is a column of the panel, so the first part is the turn as it always was, of a lower picture into a narrower panel: another start
address on both sides and another height for the GPU's one blit or the processors' bands. The keyboard's columns are written by the processors, and only the bands
(16 rows) that have changed since the same buffer was drawn last: while one reads or scrolls above a resting keyboard, the GPU has *less* to do than without it
and the processors nothing. With `keys` = 0 every word given to the GPU is the same as before.

**How far.** All the way, `shift` = the keyboard's height, unless that would cut off the very field one types into: the address bar of a browser is in the
top 42 % that go. Then only as far as leaves the field (or, in a long text, the insertion point) in sight below the edge, for one at the top not at all: it is above the keyboard
anyway. The place is where the finger was, then what Accessibility says; with neither the picture goes all the way. While the keyboard stays, a tap into another field moves the picture only when that
field would not be visible.

**The animation.** 0.2 s, the time the keyboard has always taken to slide in, fast at first and slow at the end. `keys` and `shift` come from the same clock in
the same place, so the keyboard's upper edge and the picture's lower one are one line all the way. Pictures macOS draws meanwhile take the offset of
their moment. macOS does not know of any of this and draws nothing for it, so a thread of the driver's own turns the last picture again for every refresh in
between, about 2 ms each. While it moves only the processors draw, in steps of 4 rows; 16 would show at the slow end. At rest it is the GPU again. It is the same when the keyboard goes, and when `shift` changes. No animation on a dark screen. The log says for the first
twenty how many pictures and how long: `BALDUR Lift: 800 rows up, the keyboard has 800: 31 pictures in 204 ms, at most 8 ms apart`.

A key that is pressed changes nothing but the keyboard: its rows go straight into the buffer that is being shown, without waiting for macOS.

## The fingers

`BaldurTouch` decides **where a finger lands**, and it stays that way until it is lifted:

- in the keyboard's rows: it belongs to the keyboard. macOS never hears of it;
- above: macOS gets it at y + `shift`, with the `shift` of the moment it landed, so that nothing jumps under a resting finger when the picture moves.

While the keyboard comes up its rows count at once, wherever it is drawn; when it goes they stop to count at once.

The keyboard's fingers come to `baldur-osk` as reports of the screen's own layout, by **`read` on `/dev/baldurlift`**, which has one reader: the program that
draws the keyboard. No other program, whatever it may listen to, sees them; in the window way every program with the Input Monitoring permission does. **Neither the
driver nor the keyboard logs these touches**; the line about the first five touches after a start leaves them out, and reports that have been read are wiped.

Fingers above the keyboard also come to `baldur-osk` as before, already shifted, so that "which field was tapped" works in desktop points without a change.

## What is not lifted

These get what they had, the keyboard in a window:

- **the lock screen**: macOS's own Accessibility Keyboard, another program's window (`docs/baldur-touch.md`);
- Apple's keyboard, when the menu says so; the nine-key and the floating keyboard: they cover a corner and are moved by hand, so they have no key for it either;
- the desktop held **upright** (`baldur-portrait=1`), `baldur-large=1`, a display scaled to another size, and `baldur-pen=2` and above (the pen would have to be shifted too).

Password fields on the desktop are lifted like all others; secure input concerns the keys and not the picture.

## What to expect

- The menu bar is cut off while the picture is lifted (accepted by the owner). It comes back with the picture.
- Screenshots, recordings and a mirrored monitor show macOS's picture: whole, and without the keyboard.
- A mouse cannot click these keys, and its pointer is not visible in the rows that are cut off.
- Text that grows downwards while the picture is up only in part, and an insertion point that the arrow keys move out of sight, are followed a third of a second later.
- After `baldur-osk` has just started, the first keyboard on a screen where nothing moves comes with macOS's next picture: the driver keeps the last one only from then on.
- The keyboard's upper corners are square in this mode: there is no desktop behind them.

## Risks, and what is done about them

| risk | answer |
|---|---|
| the picture macOS has shown is reused while it is turned again | macOS never draws into a surface that is being shown. The driver holds the last one and gives it back with the next. If it cannot get at it again, there is no animation and the offset comes, or goes, with macOS's next picture |
| `baldur-osk` dies with the picture up | the node closes: whole at once |
| the check of the GPU's work takes the offset for a mistake and switches the GPU off | the check gets the same offset as the blit: tests play it with offsets that change in the middle of a picture |
| the display waits for the animation | a picture of macOS's waits at most for the one that is being drawn, 2 ms; one that the GPU has already is left to finish and the animation leaves that step out |
| a pressed key is drawn into the buffer on the screen | it may be torn for one refresh, 6 ms |
| memory | two copies of the keyboard, 23 MB, from its first appearance in this mode on, and 10 MB in `baldur-osk` |
| the driver refuses the keyboard's picture | the keyboard comes in its window, with the old behaviour, also in the middle of typing, and the next time it is tried again |
| the keyboard changes under a finger (the key, a password field) | that finger does nothing until it lands again, and no key of the other keyboard is held or repeated |

## The lab's round

`baldur-lab=620` with `baldur-pace=1` begins with it (`lifted_keyboard` in `package/BaldurDesktop/lab.sh`, a minute and a half) and leaves `lift.txt`: a tap low in a page of
text brings the keyboard; two taps on the glass, the second where the first tap's line is now, have to give the same insertion point again; four keys, the key for
the window way, the same four keys, the key back, hidden. Each state stays 20 s for a picture of the panel (`baldur-shots=5`), which shows the glass, not macOS's
picture. The film of the same round shows macOS's own picture. The choice made for the test is taken back.

`baldur-osk --where KEY` prints where a key of the docked keyboard is on the glass, worked out from the layout: for such tests only.

**Round 128 (28 December, 00:13): no result for the lift; kernel 125 starts and runs.** `osk-lift-lab`, 622 s, no panic; the kernel's `BALDUR Lift: /dev/baldurlift ready,
3040x1904, the keyboard may have 944 rows` and the keyboard's `keyboard: lifts the picture`. But every line of `lift.txt` and `keys.txt` says `TextEdit does not run`: the test's
`open -a TextEdit` as the user brought no window (the panel's pictures show the empty desktop), so nothing was tapped into, the keyboard came once on a tap (an `AXTextArea`
under the finger) and went a second later when the focus moved to a window, and the kernel never printed a `rows up` line. The test has to open TextEdit the way the video round
opens Safari, and wait for its window, before the round can say anything about the lift. Until it does, the day image carries `baldur-osk-lift=0`.

**Round 140 (28 December, 02:38): no result again; the tool did not know the program by its name.** `osk-lift-lab` on the package of 28 December (the page the user's own, a wait
of up to 60 s for TextEdit), 622 s, no panic, the kernel's `Lift: .. ready` line as before. Every line of `lift.txt` says `TextEdit does not run` once more, the wait ran its whole
60 s, and the taps fell on a Finder window (`tap 1: AXGroup .. -> keep`, no `rows up` line); the panel's picture at 183 s shows Finder's window in front and no TextEdit.
`baldur-screens --characters` and `--fill` looked for the program by its `localizedName`, and the tablet's macOS is in Chinese, where TextEdit is 文本编辑: a running TextEdit
would not have been found either. The tool now takes the bundle's own name (`TextEdit.app`) and its identifier as well, and the test prints whether a TextEdit process exists after
the wait, so that the next round says which it was: a program not found, or an `open` that opened nothing. It runs in the ninth night queue.

**Round 145 (28 December, 03:42): the test runs through; the keyboard came floating, so nothing was lifted.** `osk-lift-lab`, 622 s, no panic. TextEdit is found now (pid 766, the
window sized to the desktop, the page of 120 lines in it, 6852 characters), the tap low in the page brings the keyboard (`tap 1: AXTextArea .. -> SHOW`, the insertion point
after 3220), and every later state has an insertion point. But the kernel printed no `rows up` line, the second tap on the glass gave another line (826, then 1510 at 500,800
where 3220 was due), and the panel's pictures show why: the keyboard came as the floating one, narrower than the panel and off its lower edge, over the page, which stayed
where it was. The keyboard lifts the picture only when docked (`BaldurKeys.m`, `lift = gShown && !gMode.nine && !gMode.floating ..`), and floating is what the user chose last
and the keyboard remembers. The keys of the test are the docked layout's places (`--where`), so they hit other keys of the floating one: `vu` went into line 27, and a tap
on the globe switched to the nine-key layout. The round proves nothing about the lift, and the test has to dock the keyboard first (and give the choice back after), as it
does with the lift's choice. Next round after that.

**Round 148 (28 December, 04:26): the kernel lifts the picture, seen for the first time; the test still ran on the nine keys.** `osk-lift-lab` with the test docking the keyboard
(`--float off`), 622 s, no panic. The kernel's log has the lines the test is for: `BALDUR Lift: 800 rows up, the keyboard has 800: 30 pictures in 174 ms, at most 10 ms apart` at
139.0 s and `0 rows up .. 31 pictures in 174 ms` at 145.6 s, and the panel's picture at 96 s shows it: the whole desktop, Dock included, 800 rows up over the docked 26-key
keyboard, line 27 of the page at the top where line 1 was, the lift key lit. But the first two thirds of the test ran on the keyboard the user chose last, nine keys in Chinese,
which the keyboard remembers like the floating one, and `--float off` does not touch: the nine keys are a block of their own, neither docked nor floating, and never lift. The taps
meant for the 26 keys hit the nine (`你`, a page of digits), so the insertion points say nothing yet; a tap that hit the language key late in the test gave the 26 keys in English,
docked, and with them the lift. The tool now takes `--nine on|off` and `--chinese on|off` as well, and the test sets all three before it opens the page and gives them back
after. Runs again in the thirteenth night queue; what is measured then is the insertion points and the keys, since the lift itself is seen.

**Round 152 (28 December, 05:24): the test passes whole.** `osk-lift-lab` with the keyboard set docked, 26 keys, English before the page; 622 s, no panic. The page
opens with the insertion point at 0; the tap at 500,1600 brings the keyboard and puts it after 3,220 (line 57); the kernel: `Lift: 800 rows up, the keyboard has 800: 58
pictures in 196 ms, at most 8 ms apart`; a tap at 500,500 of the lifted glass gives another line (2,593); the tap at 500,800, the place in the lifted picture where the
first one was, gives 3,220 again: the picture is up by the keyboard's 800 rows, and the fingers land where they see. `n`, `i`, space, return add four characters and move
the point to 3,224; the key on the keyboard switches to the window making room (`room: the window went up by 0 and is lower by 313`, the kernel `0 rows up .. 43
pictures in 200 ms`); four keys more, 3,228; the key again lifts (`528 rows up, the keyboard has 800: 30 pictures in 178 ms`, less now that the line is lower in the
window); hidden, `0 rows up .. 49 pictures in 203 ms`. The pictures: the page lifted over the docked keyboard with the typed letters in line 57, later the page back
down with them. The keys test after it typed 7 and 16 characters as it should. The keyboard's own choices (floating, nine keys, Chinese) were given back at the end.
What the lab cannot judge is how it feels: `baldur-osk-lift` goes into the everyday image after the owner has seen it once.

**28 December, 10:20 to 11:01: the owner's first look (day109, logs 153 and 154).** `day109` is day108's words with `baldur-osk-lift=1` (`local/scripts/d109.sh`).
On the first boot (log 153, 15 minutes, no lab) the keyboard did not lift: the owner's own choice was the nine Chinese keys, and after a change to the 26 keys
still nothing moved. The kernel log has no `BALDUR Lift:` line from 116 s to 968 s (the ring had lost the start), so the keyboard never asked: the conditions of
`carry()` (docked, not the nine keys, the lift chosen) were not all met, most likely the floating keyboard remembered from an earlier day, which takes over as soon
as the nine keys are left. The second boot was `day109-look` (log 154: the everyday words with `baldur-lab=600 baldur-lab-apps=0 baldur-lab-collect=100`, the
collection at 500 s with the new `keyboard.txt` report): docked, 26 keys, Chinese, the lift chosen; six lifts of 800 rows (45 to 60 pictures in 194 to 201 ms, at
most 11 ms apart) and six back; `keyboard.txt` says `Floating = 0; NineKeys = 0; Chinese = 1; Lift = 1`, the kernel's offer 3040 x 1904 with up to 944 rows. The
owner: it works; into the everyday image (day109, docs/performance.md). Two things follow. **The nine keys, the owner's daily layout, do not lift** (a block of their
own; `refresh()` ends the lift with `m.nine`), so a lift for them is the next piece of this driver. And the lab's `collect()` writes `keyboard.txt` (the choices and
`debug.baldur_lift`) in every round from package 126f on. The same package makes the Y700 menu come back after a choice that only switches something, since by
touch one sets several things in a row (`BaldurMenu.m`, `keep`; the entries that open something else or turn the picture over close it as before).

## Files

`package/BaldurGopDisplay`: `PanelLiftMessage.h` (what the two sides say to each other), `PanelLift.h` (geometry, clock, bands, fingers; no kernel headers,
`tests/panel_lift.cpp`), `PanelTurn.cpp` (`tests/panel_turn_ways.cpp` plays whole pictures with it), `PanelLiftNode.cpp` (the node, `tests/panel_lift_node.cpp`).
`package/adreno840/BaldurGpuTurn.inc`: one more number, where on the panel the picture begins. `package/BaldurTouch/BaldurTouch.cpp`: whose a finger is.
`package/BaldurDesktop/osk`: `BaldurLift.h` (how far, which rows, `tests/osk_lift.c`), `BaldurLift.m` (the node, `tests/osk_lift_node.m`), `BaldurKeys.m` (the way and the key,
`tests/osk_look.m` plays it with a pretended driver).
