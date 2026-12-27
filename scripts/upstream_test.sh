#!/bin/bash
# Compare main/link.c with unmodified ExpressLRS 3.x and 4.x source on the host.
# --self-check also breaks copies of link.c and requires the tests to notice.
set -euo pipefail
cd "$(dirname "$0")/.."
self_check=false
case "${1:-}" in
    '') ;;
    --self-check) self_check=true ;;
    *) echo "usage: scripts/upstream_test.sh [--self-check]" >&2; exit 2 ;;
esac
root=$PWD
out=$root/.local/upstream-test
c5=upstream/elrs-sdr-tx-esp32c5/firmware/main/core
CC=${CC:-cc}
CXX=${CXX:-c++}
rm -rf "$out"
mkdir -p "$out"

# A result only counts against the revisions in sources.lock, without local edits.
for name in elrs3 ExpressLRS elrs-sdr-tx-esp32c5; do
    want=$(awk -v n="$name" '$1 == n { print $3 }' sources.lock)
    if ! actual=$(git -C "upstream/$name" rev-parse --verify HEAD 2>/dev/null) || [[ "$actual" != "$want" ]]; then
        echo "upstream/$name must be at $want. Run scripts/fetch.sh --references" >&2
        exit 1
    fi
    if [[ -n $(git -C "upstream/$name" status --porcelain) ]]; then
        echo "upstream/$name has local changes" >&2
        exit 1
    fi
done

# Copy whole top-level functions out of files that cannot be built for a host.
# The definition starts on a line containing NAME( and ends at the first "}" in column 0.
extract() {
    local file=$1 name
    shift
    for name in "$@"; do
        awk -v name="$name" -v file="$file" '
            !on && /^[A-Za-z#]/ && !/;[ \t]*$/ && match($0, "(^|[ *:])" name "\\(") {
                on = 1; ++found;
                if (prev ~ /^#if /) { printf "#line %d \"%s\"\n%s\n", NR - 1, file, prev }
                else { printf "#line %d \"%s\"\n", NR, file }
            }
            on { print }
            on && /^}/ { on = 0 }
            { prev = $0 }
            END { if (found != 1 || on) {
                printf "%s: found %d definitions of %s\n", file, found, name > "/dev/stderr"; exit 1 } }
        ' "$file"
    done
}

san=(-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all)
link_object() { "$CC" -std=gnu11 -Wall -Wextra -Werror "${san[@]}" -Imain -c "$1" -o "$out/link.o"; }
link_object main/link.c
"$CC" -std=gnu11 "${san[@]}" -I"$c5" -c "$c5/elrs4_ota.c" -o "$out/elrs4_ota.o"
"$CC" -std=gnu11 "${san[@]}" -I"$c5" -c "$c5/flrc_codec.c" -o "$out/flrc_codec.o"

build() {
    local v=$1 role=$2 src dir=$out/v$1-$2 f flags units
    [[ $v == 3 ]] && src=upstream/elrs3/src || src=upstream/ExpressLRS/src
    mkdir -p "$dir"
    # GPIO_PIN_NSS_2 marks a second radio. The bench has one.
    flags=(-std=gnu++17 -w "${san[@]}" -DTARGET_NATIVE "-DTARGET_$role" "-DCRSF_${role}_MODULE"
           -DPROGMEM= "-DELRS=$v" -I"$dir" -Itests/upstream -Imain -I"$c5" -I"$src/include")
    # The power counts are upstream's own native-test values, used only for a version label.
    [[ $v == 3 ]] && flags+=(-DGPIO_PIN_NSS_2=UNDEF_PIN) \
        || flags+=(-DPOWER_OUTPUT_VALUES_COUNT=4 -DPOWER_OUTPUT_VALUES_DUAL_COUNT=0)
    for f in "$src"/lib/*/; do flags+=("-I$f"); done
    if [[ $role == TX ]]; then
        extract "$src/src/tx_main.cpp" LinkStatsFromOta \
            $([[ $v == 3 ]] && echo ProcessTLMpacket || echo ProcessOtaDataDl ProcessDownlinkPacket) \
            UpdateTlmRatioEffective GenerateSyncPacketData SendRCdataToRF nonceAdvance \
            timerCallback TXdoneISR >"$dir/tx_main.inc"
        [[ $v == 3 ]] || extract "$src/lib/CrsfProtocol/CRSFRouter.cpp" \
            CRSFRouter::SetHeaderAndCrc CRSFRouter::makeLinkStatisticsPacket >"$dir/CRSFRouter.inc"
    else
        extract "$src/src/rx_main.cpp" HandleFHSS LinkStatsToOta \
            $([[ $v == 3 ]] || echo GenerateOtaDataDl HandleSendDataDl updateTelemetryBurst) TentativeConnection \
            ProcessRfPacket_RC updateSwitchModePendingFromOta ProcessRfPacket_SYNC >"$dir/rx_main.inc"
    fi
    units=("$src/src/common.cpp" "$src/lib/OTA/OTA.cpp" "$src/lib/CRC/crc.cpp"
                 "$src"/lib/FHSS/{FHSS,random}.cpp "$src"/lib/StubbornSender/*.cpp "$src"/lib/StubbornReceiver/*.cpp)
    [[ $v == 3 ]] && units+=("$src/lib/Handset/CRSF.cpp")
    for f in "${units[@]}"; do
        "$CXX" "${flags[@]}" -c "$f" -o "$dir/$(basename "$f").o"
    done
    "$CXX" "${flags[@]}" -c "tests/upstream/$(tr A-Z a-z <<<"$role").cpp" -o "$dir/test.o"
}

build_v4_acq() {
    local src=upstream/ExpressLRS/src dir=$out/v4-ACQ f flags
    mkdir -p "$dir"
    flags=(-std=gnu++20 -w "${san[@]}" -DTARGET_NATIVE -DTARGET_RX -DCRSF_RX_MODULE
           -DPROGMEM= -DELRS=4 -DPOWER_OUTPUT_VALUES_COUNT=4 -DPOWER_OUTPUT_VALUES_DUAL_COUNT=0
           -I"$dir" -Itests/upstream -Imain -I"$c5" -I"$src/include")
    for f in "$src"/lib/*/; do flags+=("-I$f"); done
    extract "$src/src/rx_main.cpp" \
        checkGeminiMode minLqForChaos getRFlinkInfo SetRFLinkRate HandleFHSS \
        LinkStatsToOta GenerateOtaDataDl HandleSendDataDl HandleFreqCorr \
        updatePhaseLock HWtimerCallbackTick switchAntenna updateDiversity \
        HWtimerCallbackTock LostConnection TentativeConnection GotConnection \
        ProcessRfPacket_RC updateSwitchModePendingFromOta ProcessRfPacket_SYNC \
        ProcessRFPacket RXdoneISR TXdoneISR updateTelemetryBurst cycleRfMode \
        updateSwitchMode main_loop >"$dir/rx_acquire.inc"
    for f in "$out"/v4-RX/*.o; do
        [[ $(basename "$f") == test.o ]] || cp "$f" "$dir/"
    done
    "$CXX" "${flags[@]}" -c tests/upstream/acquire.cpp -o "$dir/test.o"
}

link_test() {
    local dir=$out/$1
    "$CXX" "${san[@]}" "$dir"/*.o "$out/link.o" "$out/elrs4_ota.o" "$out/flrc_codec.o" -lm -o "$dir/test"
}

for v in 3 4; do for role in TX RX; do build $v $role; link_test v$v-$role; done; done
build_v4_acq
link_test v4-ACQ
for v in 3 4; do for role in TX RX; do "$out/v$v-$role/test"; done; done
"$out/v4-ACQ/test"
echo "main/link.c matches ExpressLRS 3 and 4 in every compared case"
$self_check || exit 0

# test binary | sed edit that puts one plausible mistake into link.c
caught=0
while IFS='|' read -r name edit; do
    sed "$edit" main/link.c >"$out/mutant.c"
    if cmp -s main/link.c "$out/mutant.c"; then
        echo "self-check edit no longer applies: $edit" >&2
        exit 1
    fi
    link_object "$out/mutant.c"
    link_test "$name"
    if "$out/$name/test" >"$out/mutant.log" 2>&1; then
        echo "NOT CAUGHT by $name: $edit" >&2
        exit 1
    fi
    grep -q '^FAIL v' "$out/mutant.log" || { cat "$out/mutant.log" >&2; exit 1; }
    caught=$((caught + 1))
done <<'EDITS'
v3-TX|s/0x2e57/0x2e55/
v3-TX|s/version == 4 ? 40 : 41/version == 4 ? 40 : 40/
v3-TX|s/(1 + slot % 4) << 2/(slot % 4) << 2/
v3-TX|s/6 << 4;/7 << 4;/
v3-RX|s/6 << 4;/7 << 4;/
v3-TX|s/1023 + 819/1023 + 800/
v3-TX|s,128 / 1602,128 / 1601,
v4-TX|s/214013u/214015u/
v4-TX|s/d\[0\] == 2 ? 0 : nonce/nonce/
v4-TX|s/d\[3\] = 27;/d[3] = 26;/
v4-RX|s/d\[3\] = 27;/d[3] = 26;/
v4-RX|s/4 << 1 : 0/3 << 1 : 0/
v4-TX|s/> 992) << 7/>= 992) << 7/
v4-TX|s/(nonce >> 3) \& 1/(nonce >> 4) \& 1/
v4-RX|s/(nonce >> 3) \& 1/(nonce >> 4) \& 1/
v4-TX|s/slot % 4 == 1/slot % 4 == 2/
v4-TX|s/slot % 32 == 5/slot % 32 == 9/
v4-TX|s/ch >= 33/ch >= 34/
v4-TX|s/slot%16 != 14/slot%16 != 15/
v4-RX|s/l->uid + 2, 2/l->uid + 1, 2/
v4-RX|s/d\[6\] |= 64/d[6] |= 0/
v4-TX|s/d\[0\] < 2 \&\&/d[0] < 3 \&\&/
v4-TX|s/packet\[2\]>>7,27/packet[3]>>7,27/
v4-TX|s/0xd5 : 0/0xd4 : 0/
v4-ACQ|s/index % 80 == 0/index % 160 == 0/
v4-ACQ|s/version == 4 ? 40 : 41/version == 4 ? 39 : 41/
v4-ACQ|s/slot \/ 4 % HOPS/slot \/ 5 % HOPS/
v4-ACQ|s/d\[1\] = index;/d[1] = (index + 1) % HOPS;/
v4-ACQ|s/d\[2\] = nonce;/d[2] = nonce + 1;/
v4-ACQ|s/d\[3\] = 27;/d[3] = 28;/
EDITS
echo "self-check: all $caught broken copies of link.c were caught"
