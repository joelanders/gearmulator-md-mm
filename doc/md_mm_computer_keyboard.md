# Computer keyboard (Machinedrum and Monomachine)

The front panel can be played from the computer keyboard, with keys you choose. Nothing is bound at
first. In Settings > Computer Keyboard, press Learn next to a control and then the key you want for
it, or use "Learn all in order" to go through a whole section. Keys are learned as this computer
reports them, so any keyboard layout works and nothing is assumed about which keys you want.

## Where it works

- It is on in the standalone apps. In plug-ins it starts off, because a DAW uses keys for its own
  shortcuts; switch it on on the same settings page. The standalone apps and the plug-ins have
  separate switches but share the keys.
- The panel window needs keyboard focus. In a DAW, some hosts must be told to send keys to the
  plug-in, and some keep certain keys for themselves.
- Keys can be learned while the switch is off.

## How keys behave

- A bound key holds its panel button for as long as it is down, like holding the hardware button.
  OS key repeat does not press it again.
- FUNCTION is a control like any other. Bind a key to it, hold that key and press another bound key
  for FUNCTION combinations. For tap tempo, hold the FUNCTION key and tap the TEMPO key once per beat.
- Shift does not add FUNCTION, and Shift-click works as before. A bound key pressed with Shift held
  is still the same key. On Windows and Linux, a key whose character changes with Shift on your
  layout may not match while Shift is held.
- Keys you have not bound keep their usual job. Command and Control combinations stay with the
  system and the host.
- Escape cannot be bound. It lets go of held panel inputs; with nothing held it works as before
  (it closes settings, or goes to the host). While learning, it cancels learning.
- A key drives one control, and a control has one key. Learning a key that is bound elsewhere moves
  it.
- The data entry encoders' push switches can be bound. Turning encoders from the keyboard is not
  supported: hold a key and turn the encoder with the mouse.
- Keyboard, mouse and panel MIDI holds are independent: one letting go never releases another.
- Held keys show on the panel like a mouse press.
- Switching to another window, opening settings, a dialog or a popup menu lets go of held keys, and
  those keep their normal keyboard handling.
- With the settings page open, "Last key" shows what each key you press would do, or that it is not
  bound. If nothing shows up, the keys are not reaching the app.

## The key file

The keys are saved straight away, one file per machine, in the data folder that holds the `roms`
folder: `computerKeyboard_Machinedrum.txt` and `computerKeyboard_Monomachine.txt`. It is plain text
and can be passed to someone else. It works fully for someone on the same operating system and
keyboard layout; from another operating system, letters and digits carry over. Replace the file while
the app and any plug-ins are closed.

```
gearmulator-keys 1
platform mac
button Trigger1 49 18 1
button Function 9 48 Tab
push DataEntryA 63236 122 F1
```

Each line binds one control: `button` or `push`, the control's name, the key code, the native key
code (macOS only, `-1` elsewhere) and the key's name as it was learned, which is only for display.
Lines starting with `#` are comments. Lines that cannot be used, such as controls the machine does
not have, are skipped.

## Credits

The keyboard hold handling, the panel feedback, the focus handling and the real-window tests are
nerazin's (Stepan), from nerazin/gearmulator-md-mm-test, where they came with a fixed key map
following [Octemu's](https://github.com/markandrus/octemu/blob/3adc0a8e59db4342ee105f937dc620a0039d5b58/src/main.c).
Learned keys replace that map so that no keyboard layout is assumed; letting users choose their own
keys follows joelanders/gearmulator-md-mm#91.
