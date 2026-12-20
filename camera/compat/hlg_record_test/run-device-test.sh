#!/usr/bin/env bash
set -euo pipefail

# Keep all output in the existing PRO-I workspace.
cd "${YAAP_ROOT:-$HOME/YAAP}"
out="out/target/product/pdx217"
logs="${PDX217_LOG_DIR:-$HOME/다운로드/217}/hlg-integration-$(date +%Y%m%d-%H%M%S)"
mkdir -p "$logs"
apk="$out/system/app/Pdx217HlgRecordTest/Pdx217HlgRecordTest.apk"
if [[ ! -f "$apk" ]]; then
    apk="$(find "$out" -type f -name Pdx217HlgRecordTest.apk -print -quit)"
fi
[[ -f "$apk" && -f "$out/vendor/lib64/libpdx217_camera_aidl_bridge.so" &&
   -f "$out/vendor/bin/pdx217_hlg_probe" ]] || { echo "Build artifacts missing"; exit 1; }

provider=android.hardware.camera.provider.ICameraProvider/internal/0
package=org.pdx217.hlgtest
wait_provider() {
    for ((i=0;i<45;i++)); do
        if adb shell service check "$provider" | grep -q ': found'; then
            return 0
        fi
        sleep 1
    done
    echo "Camera AIDL provider not available"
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

adb root
adb wait-for-device
adb remount
adb push "$out/vendor/lib64/libpdx217_camera_aidl_bridge.so" /vendor/lib64/libpdx217_camera_aidl_bridge.so.new
adb push "$out/vendor/bin/pdx217_hlg_probe" /vendor/bin/pdx217_hlg_probe.new
adb shell 'chmod 644 /vendor/lib64/libpdx217_camera_aidl_bridge.so.new &&
    chmod 755 /vendor/bin/pdx217_hlg_probe.new &&
    mv /vendor/lib64/libpdx217_camera_aidl_bridge.so.new /vendor/lib64/libpdx217_camera_aidl_bridge.so &&
    mv /vendor/bin/pdx217_hlg_probe.new /vendor/bin/pdx217_hlg_probe &&
    restorecon /vendor/lib64/libpdx217_camera_aidl_bridge.so /vendor/bin/pdx217_hlg_probe'
adb install -r -g "$apk"

logpid=""
cleanup() {
    if [[ -n "$logpid" ]]; then kill "$logpid" 2>/dev/null || true; wait "$logpid" 2>/dev/null || true; fi
    adb shell am force-stop "$package" >/dev/null 2>&1 || true
    adb shell 'setprop vendor.camera.pdx217.hlg_framework_test 0;
        setprop vendor.camera.pdx217.hlg_encoder_p010 0;
        setprop vendor.camera.pdx217.tp10_verify 0' || true
    restart_camera || true
    echo "Logs and videos: $logs"
}
trap cleanup EXIT
trap 'exit 130' INT TERM
adb shell 'setprop vendor.camera.pdx217.tp10_cache 0;
    setprop vendor.camera.pdx217.tp10_vector 0;
    setprop vendor.camera.pdx217.capture_tp10 0;
    setprop vendor.camera.pdx217.tp10_direct 1;
    setprop vendor.camera.pdx217.tp10_verify 0;
    setprop vendor.camera.pdx217.hlg_encoder_p010 0;
    setprop vendor.camera.pdx217.hlg_framework_test 1'
restart_camera
: > "$logs/summary.txt"
record_case() {
    local label="$1" w="$2" h="$3" hdr="$4" pair="$5" texture="${6:-false}"
    local log="$logs/$label.log" result="" video=""
    local id="$label-$(date +%s%N)"
    adb shell am force-stop "$package"
    adb logcat -T 1 -s Pdx217HlgRecord Pdx217CameraAidl Pdx217HdrRuntime CameraService Camera3-Device CCodec ACodec MediaCodec > "$log" &
    logpid=$!
    sleep 1
    adb shell am start -W -n "$package/.RecordActivity"         --ei width "$w" --ei height "$h" --ei seconds 10         --ez hdr "$hdr" --ez pair "$pair" --ez texture "$texture" --es run_id "$id" > "$logs/$label.start" || true
    for ((i=0;i<55;i++)); do
        result="$(grep -E 'Pdx217HlgRecord: (PASS_RECORD|FAIL_RECORD|FAIL:)' "$log" | grep -F "run=$id " | tail -1 || true)"
        [[ -z "$result" ]] || break
        sleep 1
    done
    kill "$logpid" 2>/dev/null || true
    wait "$logpid" 2>/dev/null || true
    logpid=""
    adb shell am force-stop "$package"
    if [[ -z "$result" ]]; then result="TIMEOUT: no final recording result"; fi
    printf '%s: %s\n' "$label" "$result" | tee -a "$logs/summary.txt"
    grep -E 'Pdx217HlgRecord: (CAPTURE count|ENCODED FORMAT|STOP:|START|Sony metadata)' "$log" |
        tail -8 | tee -a "$logs/summary.txt" || true
    grep -E 'Pdx217CameraAidl: (HLG10 client:|HLG10 reject:|HLG10 route:|HLG10 native encoder: restored|HLG10 pair:|HLG10 bridge: request)' "$log" |
        tail -16 | tee -a "$logs/summary.txt" || true
    if [[ "$result" == *" path="* ]]; then
        video="${result##* path=}"
        video="${video%$'\r'}"
        adb pull "$video" "$logs/$label.mp4" >/dev/null || return 1
        if command -v ffprobe >/dev/null; then
            ffprobe -v error -select_streams v:0                 -show_entries stream=codec_name,profile,pix_fmt,width,height,color_space,color_transfer,color_primaries,color_range,avg_frame_rate,nb_frames                 -of default=noprint_wrappers=1 "$logs/$label.mp4" |
                tee "$logs/$label.ffprobe"
            if [[ "$hdr" == true ]]; then
                if grep -q 'pix_fmt=.*10' "$logs/$label.ffprobe" &&
                    grep -q '^color_transfer=arib-std-b67$' "$logs/$label.ffprobe" &&
                    grep -q '^color_primaries=bt2020$' "$logs/$label.ffprobe"; then
                    echo "$label: FILE HLG10 VERIFIED" | tee -a "$logs/summary.txt"
                else
                    echo "$label: FILE HLG10 NOT VERIFIED" | tee -a "$logs/summary.txt"
                    return 1
                fi
            fi
        else
            echo "$label: ffprobe absent; verify bitstream manually" | tee -a "$logs/summary.txt"
        fi
        [[ "$result" == *PASS_RECORD* ]] && return 0
    fi
    return 1
}
raw_pair() {
    local label="$1" w="$2" h="$3"
    adb shell /vendor/bin/pdx217_hlg_probe "$w" pair-native 120 "$h"         > "$logs/$label.pair.log" 2>&1 || true
    grep -E '^Configure|^Returned|^Encoder returned|^Stream summary:|^Output arrival fps=|^PASS:|^FAIL:'         "$logs/$label.pair.log" | tee -a "$logs/summary.txt" || true
    grep -q '^PASS: HLG10 paired HAL buffers' "$logs/$label.pair.log"
}
test_hlg() {
    local label="$1" w="$2" h="$3"
    adb shell setprop vendor.camera.pdx217.hlg_encoder_p010 0
    if record_case "$label-native" "$w" "$h" true true; then return 0; fi
    if raw_pair "$label" "$w" "$h"; then
        if grep -q 'HLG10 not exposed by camera characteristics' "$logs/$label-native.log"; then return 0; fi
        # Compare a GPU preview consumer only when the raw paired HAL path works.
        if record_case "$label-texture" "$w" "$h" true true true; then return 0; fi
    fi
    if grep -q 'HLG10 not exposed by camera characteristics' "$logs/$label-native.log"; then return 0; fi
    adb shell setprop vendor.camera.pdx217.hlg_encoder_p010 1
    if record_case "$label-p010" "$w" "$h" true true; then return 0; fi
    adb shell setprop vendor.camera.pdx217.hlg_encoder_p010 0
    record_case "$label-encoder-only" "$w" "$h" true false || true
}

# Run the baseline once; use the alternate encoder route only for failures.
record_case sdr-1080 1920 1080 false true || true
test_hlg hlg-1080 1920 1080
if grep -q 'HLG10 not exposed by camera characteristics' "$logs/hlg-1080-native.log"; then
    raw_pair hlg-4k 3840 2160 || true
    raw_pair hlg-wide4k 3840 1644 || true
else
    test_hlg hlg-4k 3840 2160
    test_hlg hlg-wide4k 3840 1644
fi
echo "===== SUMMARY ====="
cat "$logs/summary.txt"
