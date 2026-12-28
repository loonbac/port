#!/bin/sh
# On a disposable emulator, open a form with Name immediately before Password.
# Focus Password after setting Name to Studio. Run with ANDROID_SERIAL set.
set -eu
: "${ANDROID_SERIAL:?select the test emulator}"
adb -s "$ANDROID_SERIAL" shell 'input keycombination SHIFT_LEFT TAB; input keyevent MOVE_END DPAD_RIGHT; input text Q'
adb -s "$ANDROID_SERIAL" exec-out uiautomator dump /dev/tty | python3 -c '
import sys, xml.etree.ElementTree as ET
xml = sys.stdin.buffer.read().split(b"</hierarchy>")[0]
tree = ET.fromstring(xml + b"</hierarchy>")
for field in tree.iter("node"):
    if field.get("focused") == "true" and field.get("text") == "StudioQ":
        break
else:
    sys.exit("Expected StudioQ in the focused name field")
'
