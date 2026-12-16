#!/bin/sh
# PocketLink on the TrimUI Brick: started by the stock TrimUI menu (Apps)
# or by NextUI (as a pak). Games are read from the SD card's Roms folder;
# saves, settings and the log go to the PocketLink folder on the SD card.
APP_DIR="$(cd "$(dirname "$0")" && pwd)"
SD=/mnt/SDCARD
export PL_DATA_DIR="$SD/PocketLink"
export PL_ROMS_DIR="$SD/Roms"
export HOME="$PL_DATA_DIR"
mkdir -p "$PL_DATA_DIR"
cd "$APP_DIR"

# Full CPU speed while playing (linked games run every player's console).
GOV=/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor
OLD_GOV="$(cat "$GOV" 2>/dev/null)"
echo performance > "$GOV" 2>/dev/null

# Exit code 42 = an update was installed: start the new version.
while :; do
    # Keep the last run's log too: players often restart before sending it.
    [ -f "$PL_DATA_DIR/log.txt" ] && mv -f "$PL_DATA_DIR/log.txt" "$PL_DATA_DIR/log-previous.txt"
    ./pocketlink > "$PL_DATA_DIR/log.txt" 2>&1
    [ $? -eq 42 ] || break
done

[ -n "$OLD_GOV" ] && echo "$OLD_GOV" > "$GOV" 2>/dev/null
sync
