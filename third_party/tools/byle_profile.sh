# Sourced by build_offline.sh. Both images use the same media policies.
case "${BYLE_PROFILE:-release}" in
    release)    export BYLE_PROFILE=release; diag=0 ;;
    diagnostic) export BYLE_PROFILE=diagnostic; diag=1 ;;
    *) echo "BYLE_PROFILE must be release or diagnostic" >&2; exit 2 ;;
esac
export XIAOTAI_AUDIO_BLACKBOX=$diag XIAOTAI_MEM_DIAG=$diag XIAOTAI_NET_DIAG=$diag
export XIAOTAI_XBB_SUMMARY_TASK=$diag XIAOTAI_START209=$diag
# RTC wakeups use poll entry/exit and the UART ready edge even with reporting off.
export XIAOTAI_XBB7_STAGES=1 XIAOTAI_XBB8=1
export XIAOTAI_QUIET_LOG=1 XIAOTAI_XBB_DISABLE_MEMORY_TIMER=1
export XIAOTAI_PROFILE_ID=209 XIAOTAI_DIAG191=0
export XIAOTAI_WIFI190=1 XIAOTAI_TIMER192=1 XIAOTAI_199D1=1 XIAOTAI_203D1=1
unset XIAOTAI_UDP205 XIAOTAI_REC205 XIAOTAI_THREAD_STACK_WRAP
defines=(-DXIAOTAI_VOLUME_RPC=1 "-DXIAOTAI_BLE_BENCH=$diag")
unset XIAOTAI_K_PACE XIAOTAI_WX_E XIAOTAI_WX_F XIAOTAI_WX_H
if [[ "$diag" == 1 ]]; then
    defines+=(-DXIAOTAI_START209=1 -DXIAOTAI_RPC208D1=1 -DXIAOTAI_DIAG193=1)
else
    export XIAOTAI_K_PACE=1
    defines+=(-DXIAOTAI_K_PACE=1)
fi
# These flags also select the pinned SDK hooks. Keep them common to both builds.
for feature in ECHO208 GREETING207 PACE206 AEC194 PERF195 195D1 195D2 WECHAT_ANS \
               WX196 WX197 WX198 WX199 199D1 WX200 WX201 WX202 202D1 WX203 203D1 \
               VOICE204 204D1 LEAN205 204D2; do
    defines+=("-DXIAOTAI_${feature}=1")
done
defines+=(-idirafter apps/bylesdk/net_app/net/lwip_2_1_3/lwip/include/src/include/lwip)
export XIAOTAI_SDK_DEFINES="${defines[*]}"
for version in 191 193 197 198 199 200 201 202 203 206; do
    export "XIAOTAI_BR28_AUDIO_$version=1"
done
