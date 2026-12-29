#!/bin/sh
# On a disposable emulator, open a form with Name immediately before Password.
# Focus Password after setting Name to Studio. Run with ANDROID_SERIAL set.
set -eu
: "${ANDROID_SERIAL:?select the test emulator}"
adb -s "$ANDROID_SERIAL" shell 'input keycombination SHIFT_LEFT TAB; input keyevent MOVE_END DPAD_RIGHT; input text Q'
adb -s "$ANDROID_SERIAL" exec-out uiautomator dump /dev/tty | awk '
{ xml = xml (NR > 1 ? "\n" : "") $0 }
END {
    i = index(xml, "</hierarchy>")
    if (i == 0) {
        print "Expected </hierarchy> in uiautomator dump" > "/dev/stderr"
        exit 1
    }
    xml = substr(xml, 1, i - 1)
    found = 0
    while (match(xml, /<node([[:space:]][^>]*)?>/)) {
        tag = substr(xml, RSTART + 5, RLENGTH - 6)
        if (tag ~ /(^|[[:space:]])focused="true"([[:space:]\/]|$)/ \
            && tag ~ /(^|[[:space:]])text="StudioQ"([[:space:]\/]|$)/) {
            found = 1
            break
        }
        xml = substr(xml, RSTART + RLENGTH)
    }
    if (!found) {
        print "Expected StudioQ in the focused name field" > "/dev/stderr"
        exit 1
    }
}
'
