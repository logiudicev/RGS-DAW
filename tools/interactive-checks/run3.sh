#!/bin/bash
/tmp/xup.sh
# DISP W H ZOOM CFG [extra env]
set -u
mkdir -p "$CFG/rgs-daw"
printf "{\"uiZoom\": %s, \"skin\": \"%s\", \"musicFolder\": \"/tmp/music\"}\n" "$ZOOM" "${SKIN:-Default}" > "$CFG/rgs-daw/settings.json"
cd /home/claude/rgs-daw
env ${EXTRA:-} CLAP_PATH=$PWD/build/linux-debug/test-plugins/good VST3_PATH=$PWD/build/linux-debug/test-plugins/good DISPLAY=$DISP XDG_CONFIG_HOME=$CFG RGSDAW_NO_FILE_DIALOG=1 RGSDAW_PROJECTS_DIR=/tmp/n/proj ./build/linux-release/bin/rgs-daw > /tmp/app.log 2>&1 &
echo $! > /tmp/app.pid
sleep 6
wid=$(DISPLAY=$DISP xdotool search --pid $(cat /tmp/app.pid) --onlyvisible | head -1)
DISPLAY=$DISP xdotool windowsize $wid $W $H windowmove $wid 0 0
sleep 1.5
