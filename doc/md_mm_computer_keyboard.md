# Computer keyboard (Machinedrum and Monomachine)

The computer keyboard can operate the front panel while the panel window has keyboard focus.
It is on by default in the standalone apps. In plug-ins it is off by default, because a DAW uses
Space, the arrows and letters for its own shortcuts; switch it on in Settings > GUI > Computer
Keyboard. The standalone apps and the plug-ins keep separate settings. In a DAW, the plug-in window
needs keyboard focus, and some hosts must be told to send keys to the plug-in.

The key map was written by nerazin (Stepan), following the useful parts of
[Octemu's keyboard map](https://github.com/markandrus/octemu/blob/3adc0a8e59db4342ee105f937dc620a0039d5b58/src/main.c)
and adapted to the buttons and pages these two machines have.

| Computer key | Machinedrum | Monomachine |
| --- | --- | --- |
| Left / Right / Down / Up | Arrow buttons | Same |
| Return | YES | YES |
| Backspace (Mac Delete / ⌫) | NO | NO |
| Shift + a keyboard button | FUNCTION + that button | Same |
| 1 2 3 4 5 6 7 8 | TRIG 1–8 | TRIG 1–8 |
| Q W E R T Y U I | TRIG 9–16 | TRIG 9–16 |
| Option/Alt + 1–6 | Select tracks 1–6 | Hold/select tracks 1–6 |
| Option/Alt + 7–8 | Select tracks 7–8 | Unassigned |
| Option/Alt + A S D F G H J K | Select tracks 9–16 | Unassigned |
| J | RECORD | RECORD |
| K or Space | PLAY | PLAY |
| L | STOP | STOP |
| Shift + J / K / L | FUNCTION + RECORD / PLAY / STOP (COPY / CLEAR / PASTE) | Same |
| O | KIT | KIT/SONG SETUP |
| P | PATTERN/SONG | SONG MODE |
| N | SCALE | SCALE |
| Backslash (\\) | TEMPO | TEMPO |
| Hold Shift, tap backslash | Tap tempo | Tap tempo |
| B | Bank group | Bank group |
| Z X C V | Bank A/E, B/F, C/G, D/H | Same |
| A S D | Synthesis, Effects, Routing pages | Synthesis, Amplification, Filter pages |
| F G H ; | Unassigned | Effects, LFO 1, LFO 2, LFO 3 pages |
| ] | SYNTHESIS / EFFECTS / ROUTING button | Next data page |
| Shift + ] | FUNCTION + page button (LFO) | FUNCTION + next data page |
| [ | Unassigned | Previous data page |
| M | CLASSIC/EXTENDED | TRIG SELECT |
| F1–F8 | Hold encoder switches A–H | Same |
| Escape | Let go of held panel inputs; with nothing held it works as before (closes settings, or goes to the host) | Same |

The letter and punctuation keys assume a US English layout. The upper Machinedrum tracks use the
home row to avoid the macOS accent dead keys. On a Mac, Option is the Alt key, and Fn may be needed
for F1–F8 when the function row is set to system controls.

## How keys behave

- A key holds its panel button for as long as it is down, like holding the hardware button. OS key
  repeat does not press it again.
- Shift alone does not press FUNCTION, so Shift-click still holds only the clicked button (for
  parameter locks). Hold Shift and press a panel key to engage FUNCTION; it stays held between key
  presses until Shift is released. For tap tempo, keep Shift down and tap backslash once per beat.
- After a Shift-click, Shift stays reserved for the mouse until it is released.
- The keys turn no encoders: hold a trig key (or F1–F8 for an encoder switch) and turn the encoder
  with the mouse.
- Each key keeps the binding it had when pressed, even if Shift or Option is released first.
- Keyboard, mouse and panel MIDI holds are independent: one letting go never releases another.
- Held keys show on the panel like a mouse press. RECORD turns pale coral while held; the recording
  LED still shows the machine's recording state.
- Switching to another window, opening settings, a dialog or a popup menu lets go of held keys, and
  those keep their normal keyboard handling.
- Control and Command combinations are left to the system and the host, except the arrows, Return
  and Backspace.
