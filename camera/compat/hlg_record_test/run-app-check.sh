#!/usr/bin/env bash
set -euo pipefail

cd "${YAAP_ROOT:-$HOME/YAAP}"
out=out/target/product/pdx217
lib=libpdx217_camera_aidl_bridge.so
src="$out/vendor/lib64/$lib"
dest="/vendor/lib64/$lib"
logs="${PDX217_LOG_DIR:-$HOME/다운로드/217}/hlg-app-check-$(date +%Y%m%d-%H%M%S)"
[[ -f "$src" ]] || { echo "Missing bridge library: $src"; exit 1; }
mkdir -p "$logs"
provider=android.hardware.camera.provider.ICameraProvider/internal/0
pkg=org.pdx217.hlgtest
logpid=""
declare -A saved=()

wait_provider() {
    for ((i=0;i<45;i++)); do
        if adb shell service check "$provider" | grep -q ': found'; then return 0; fi
        sleep 1
    done
    echo "Camera AIDL provider not available" >&2
    return 1
}
restart_camera() {
    adb shell setprop ctl.restart vendor.somc.hardware.camera-provider-1-0
    sleep 3
    wait_provider
    adb shell setprop ctl.restart cameraserver
    sleep 3
    wait_provider
}
stop_log() {
    if [[ -n "$logpid" ]]; then
        kill "$logpid" 2>/dev/null || true
        wait "$logpid" 2>/dev/null || true
        logpid=""
    fi
}
cleanup() {
    stop_log
    adb shell am force-stop "$pkg" >/dev/null 2>&1 || true
    # Restore the previous properties; leave the new library installed.
    for prop in "${!saved[@]}"; do
        adb shell "setprop vendor.camera.pdx217.$prop '${saved[$prop]}'" || true
    done
    restart_camera || true
    echo "Logs: $logs"
}

adb root
adb wait-for-device
adb remount
adb shell pm path "$pkg" | grep -q '^package:' || {
    echo "The previously built HLG test app is not installed."
    exit 1
}
for prop in hlg_camera_mask hlg_framework_test hlg_encoder_p010; do
    value="$(adb shell getprop "vendor.camera.pdx217.$prop" | tr -d '\r')"
    [[ "$value" =~ ^[0-9a-fA-FxX]*$ ]] || { echo "Unexpected property: $prop"; exit 1; }
    saved[$prop]="$value"
done
trap cleanup EXIT
trap 'exit 130' INT TERM
adb pull "$dest" "$logs/$lib.before" >/dev/null
adb push "$src" "$dest.new"
adb shell "chmod 644 '$dest.new' && mv '$dest.new' '$dest' && restorecon '$dest'"
adb shell setprop vendor.camera.pdx217.hlg_camera_mask 29
adb shell setprop vendor.camera.pdx217.hlg_framework_test 1
adb shell setprop vendor.camera.pdx217.hlg_encoder_p010 0
for entry in hlg_camera_mask:29 hlg_framework_test:1 hlg_encoder_p010:0; do
    prop="${entry%:*}"
    [[ "$(adb shell getprop "vendor.camera.pdx217.$prop" | tr -d '\r')" == "${entry#*:}" ]] || {
        echo "Property not applied: $prop"
        exit 1
    }
done
restart_camera
echo "Experimental HLG enabled for the verified rear cameras."
echo "Keep the screen unlocked."
adb shell am force-stop "$pkg"
id="query-cam0-$(date +%s%N)"
adb logcat -T 1 -v threadtime -s Pdx217HlgRecord Pdx217CameraAidl Pdx217HdrRuntime CameraService Camera3-Device AndroidRuntime > "$logs/query.log" &
logpid=$!
sleep 1
adb shell am start -W -n "$pkg/.RecordActivity" --es camera 0 --ei width 1920 --ei height 1080 --ei pw 960 --ei ph 720 --ei seconds 3 --ez hdr true --ez pair true --es run_id "$id" > "$logs/query.start" || true
for ((i=0;i<35;i++)); do
    if grep -E 'PASS_RECORD|FAIL_RECORD|FAIL:' "$logs/query.log" | grep -Fq "run=$id "; then break; fi
    sleep 1
done
stop_log
adb shell am force-stop "$pkg" >/dev/null 2>&1 || true
grep -E 'SESSION_QUERY|PASS_RECORD|FAIL_RECORD|HLG10 query:|HLG10 reject:|STOP:|FAIL:' "$logs/query.log" > "$logs/summary.txt" || true
if grep -q 'SESSION_QUERY supported=true' "$logs/query.log"; then
    echo "Query returned supported." | tee -a "$logs/summary.txt"
else
    echo "Query not verified; check the query log." | tee -a "$logs/summary.txt"
fi
cat "$logs/summary.txt"
if [[ -t 0 ]]; then
    echo "Open Aperture in video mode and check HDR. Open Sony Camera and Video Pro, then check the affected functions."
    echo "Do not repeat the earlier camera matrix. Return to the launcher before pressing Enter."
    adb logcat -T 1 -v threadtime -s Pdx217CameraAidl Pdx217HdrRuntime CameraService Camera3-Device CameraApp CameraX Camera2CameraImpl AndroidRuntime CCodec Pdx217CameraZoom ActivityManager ActivityTaskManager DEBUG libc cameraserver CameraDevice-JV-0 CameraCaptureSession CameraDeviceClient Surface > "$logs/app-check.log" &
    logpid=$!
    read -r -p "Press Enter when finished: " _ || true
    stop_log
    grep -E 'CameraService::connect call|FATAL EXCEPTION|AndroidRuntime:.*(Exception|Process:|at jp\.co\.sony|at com\.sonymobile)|HLG10 (client:|reject:|query:|route:|pair:|bridge:|native encoder:|hidden stream:|reconfigure:)|P010 preview: (active stream=|retained stream=|retained backend stream changed)|Set of requested inputs/outputs not supported|Zoom capability|Pdx217CameraZoom|Fatal signal|Process .*jp\.co\.sony\.mc\.cameraapp' "$logs/app-check.log" |
        tail -240 > "$logs/app-check-summary.txt" || true
fi
