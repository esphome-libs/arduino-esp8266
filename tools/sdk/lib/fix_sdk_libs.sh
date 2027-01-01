#!/bin/bash
set -e

add_path_ifexist() {
	if [[ -d $1 ]]; then
		export PATH=$( realpath $1 ):$PATH
		return 0
	fi
	return 1
}

if ! which xtensa-lx106-elf-ar | grep "tools/xtensa-lx106-elf/bin" >>/dev/null; then
	add_path_ifexist "../../../xtensa-lx106-elf/bin" || add_path_ifexist "../../xtensa-lx106-elf/bin"
fi
WORK_SPACE=${PWD}

VERSION=$(basename ${PWD})

addSymbol_system_func1() {
	if ! xtensa-lx106-elf-nm  user_interface.o | grep -q " T system_func1"; then # Don't add symbol if it already exists
		ADDRESS=$1
		xtensa-lx106-elf-objcopy --add-symbol system_func1=.irom0.text:${ADDRESS},function,global user_interface.o
	fi
}

patchFile() {
	FILE=$1
	ADDRESS=$2 # DO NOT PASS AS HEX!
	LENGTH=$3 # DO NOT PASS AS HEX!
	EXPECTED=$4
	REPLACEWITH=$5
	if [[ "$(dd if=$FILE bs=1 count=$LENGTH skip=$ADDRESS status=none | base64 -w0)" = "$EXPECTED" ]]; then
		echo "Patching  $VERSION $1 ..."
		echo $5 | base64 -d | dd of=$FILE bs=1 count=$LENGTH seek=$ADDRESS conv=notrunc
	elif ! [[ "$(dd if=$FILE bs=1 count=$LENGTH skip=$ADDRESS status=none | base64 -w0)" = "$REPLACEWITH" ]]; then
		echo "PATCH FAILED!"
		echo "dd if=$FILE bs=1 count=$LENGTH skip=$ADDRESS status=none | base64 -w0"
		dd if=$FILE bs=1 count=$LENGTH skip=$ADDRESS status=none | hexdump -C
		dd if=$FILE bs=1 count=$LENGTH skip=$ADDRESS status=none | base64 -w0
		echo ""
		exit 1
	fi
}

grepPatchFiles() {
	local SDKVER OLDNAME NEWNAME FILES OLDNAME64 NEWNAME64 FILE OFFSET PATTERN
	SDKVER="${1}"
	OLDNAME="${2}"
	NEWNAME="${3}"
	FILES="${4}"
  [[ "${SDKVER:0:9}" != "NONOSDK30" ]] && return
	if [[ -z "${FILES}" ]]; then
		echo "grepPatchFile: bad input: file specification required"
		exit 1
  fi
	if [[ "${#OLDNAME}" != "${#NEWNAME}" ]]; then
		echo "grepPatchFile: bad input: old name ${OLDNAME}(${#OLDNAME}) and new name ${NEWNAME}(${#NEWNAME}) must be the same length."
		exit 1
	fi
	OLDNAME64=( `echo -n "${OLDNAME}" | base64 -w0` )
	NEWNAME64=( `echo -n "${NEWNAME}" | base64 -w0` )

  while read -u3 FILE OFFSET PATTERN; do
		if [[ "${#OLDNAME}" == "${#PATTERN}" ]] && [[ "${OLDNAME}" == "${PATTERN}" ]]; then
			patchFile "$FILE" "$OFFSET" "${#PATTERN}" "${OLDNAME64}" "${NEWNAME64}"
		else
			echo "grepPatchFile: bad parameters FILE=${FILE} OFFSET=${OFFSET} PATTERN=${PATTERN}"
			exit 1
		fi
  done 3< <( grep --with-filename --byte-offset --only-matching --text "${OLDNAME}" $FILES | tr ":" " " )
	return
}

redefineSym() {
	local SDKVER OLDNAME NEWNAME FILES FILE EXTRA PATTERN
	SDKVER="${1}"
	OLDNAME="${2}"
	NEWNAME="${3}"
	FILES="${4}"
	[[ "${SDKVER:0:9}" != "NONOSDK30" ]] && return
	if [[ -z "${FILES}" ]]; then
		echo "redefineSym: bad input: file specification required"
		exit 1
  fi
	PATTERN="UND ${OLDNAME}"
	for FILE in $FILES ; do
		echo "xtensa-lx106-elf-objcopy --redefine-sym ${OLDNAME}=${NEWNAME} \"$FILE\""
		echo "Before:"
		xtensa-lx106-elf-nm "$FILE" | grep ${OLDNAME} | sort -u
		xtensa-lx106-elf-objcopy --redefine-sym ${OLDNAME}=${NEWNAME} "$FILE"
		echo "After:"
		xtensa-lx106-elf-nm "$FILE" | grep ${OLDNAME} | sort -u
	done
	return
}

# Make an extracted object call the core_ version of a function
callCoreVersion() {
	local OBJ="$1" SYMBOL="$2"
	xtensa-lx106-elf-objcopy --redefine-sym ${SYMBOL}=core_${SYMBOL} "$OBJ"
	if ! xtensa-lx106-elf-nm "$OBJ" | grep -q " U core_${SYMBOL}$"; then
		echo "PATCH FAILED! $OBJ does not call ${SYMBOL}"
		exit 1
	fi
}

# # xtensa-lx106-elf-ar x libwpa2.a eap.o
if [[ "--shell" == "$1" ]]; then
	# need to poke around a bit
	bash --rcfile <(echo ". ~/.bashrc; cd ${WORK_SPACE}")
	exit 0
fi

if [[ ! -f libmain.a ]]; then
	echo -e "\n\n*** Archive libmain.a is missing ***\n\n"
	exit 1
fi

# Remove mem_manager.o from libmain.a to use custom heap implementation,
# and time.o to fix redefinition of time-related functions:
xtensa-lx106-elf-ar d libmain.a mem_manager.o
xtensa-lx106-elf-ar d libmain.a time.o

# Patch WPA2-Enterprise double-free
xtensa-lx106-elf-ar x libwpa2.a eap.o
eapcs=$(sha256sum eap.o | awk '{print $1}')

# Rename `hostname` and `default_hostname` symbols:
xtensa-lx106-elf-ar x libmain.a eagle_lwip_if.o user_interface.o
lwipcs=$(sha256sum eagle_lwip_if.o | awk '{print $1}')
uics=$(sha256sum user_interface.o | awk '{print $1}')
xtensa-lx106-elf-objcopy --redefine-sym hostname=wifi_station_hostname user_interface.o
xtensa-lx106-elf-objcopy --redefine-sym hostname=wifi_station_hostname eagle_lwip_if.o
xtensa-lx106-elf-objcopy --redefine-sym default_hostname=wifi_station_default_hostname user_interface.o
xtensa-lx106-elf-objcopy --redefine-sym default_hostname=wifi_station_default_hostname eagle_lwip_if.o


if [[ ${VERSION} == "NONOSDK221" ]]; then
	addSymbol_system_func1 "0x60"
	patchFile "eap.o" "3055" "2" "wAA=" "8CA=" # WPA2-Enterprise patch which replaces a double-free with nop, see #8082
	patchFile "eap.o" "26352" "9" "dlBvcnRGcmVl" "ejJFYXBGcmVl"   # special vPortFree to recover leaked memory
elif [[ ${VERSION} == "NONOSDK22x"* ]]; then
	addSymbol_system_func1 "0x54"
	patchFile "eap.o" "3059" "2" "wAA=" "8CA=" # WPA2-Enterprise patch which replaces a double-free with nop, see #8082
	patchFile "eap.o" "26356" "9" "dlBvcnRGcmVl" "ejJFYXBGcmVl"   # special vPortFree to recover leaked memory
elif [[ ${VERSION} == "NONOSDK305" ]]; then
	addSymbol_system_func1 "0x54"
	patchFile "eap.o" "67670" "9" "dlBvcnRGcmVl" "ejJFYXBGcmVl"   # special vPortFree to recover leaked memory
else
	echo "WARN: Unknown address for system_func1() called by system_restart_local()"
fi

if [[ $(sha256sum eap.o | awk '{print $1}') != $eapcs ]]; then
	xtensa-lx106-elf-ar r libwpa2.a eap.o
fi
if [[ $(sha256sum user_interface.o | awk '{print $1}') != $uics || $(sha256sum eagle_lwip_if.o | awk '{print $1}') != $lwipcs ]]; then
	xtensa-lx106-elf-ar r libmain.a eagle_lwip_if.o user_interface.o
fi
rm -f eagle_lwip_if.o user_interface.o eap.o

# Make the Wi-Fi interrupt handler call the core_ versions of these functions, which are in
# cores/esp8266/core_esp8266_wifi_tx_order.cpp
xtensa-lx106-elf-ar x libpp.a wdev.o
wdevcs=$(sha256sum wdev.o | awk '{print $1}')
for SYMBOL in lmacProcessRtsStart lmacProcessTXStartData lmacProcessCtsTimeout lmacProcessTxRtsError \
	lmacProcessTxSuccess lmacProcessAckTimeout; do
	callCoreVersion wdev.o ${SYMBOL}
done
# wDev_ProcessFiq() clears the interrupt, then reads which receive buffer was filled last. A frame that arrives in
# between is handled in this run but raises the interrupt again. The next run finds the last buffer already handled and
# no buffer after it, takes that for an error and loops forever. Skip that error check, and leave when no finished frame
# is found. The three patches, in order:
#  1. the error check always passes: "l32i.n aX, aY, 8" (load the next buffer) becomes "movi.n aX, 1"
#  2. no finished frame found: "beqz.n aX" jumps to the exit check instead of the frame handler
#  3. the relocation of that jump, so the linker keeps the new target
# Only the normal receive path: promiscuous mode has its own copy of the check, which is unchanged.
if [[ ${VERSION} == "NONOSDK221" ]]; then
	patchFile "wdev.o" "2114" "4" "KC8WIg==" "DBIWIg=="
	patchFile "wdev.o" "2128" "2" "nL4=" "nO4="
	patchFile "wdev.o" "23132" "4" "OwgAAA==" "PggAAA=="
elif [[ ${VERSION} == "NONOSDK22x"* ]]; then
	patchFile "wdev.o" "5822" "4" "qC3cCg==" "DBrcCg=="
	patchFile "wdev.o" "5855" "2" "nLA=" "rAA="
	patchFile "wdev.o" "25608" "4" "tgMAAA==" "uwMAAA=="
elif [[ ${VERSION} == "NONOSDK305" ]]; then
	patchFile "wdev.o" "5858" "4" "qC3cCg==" "DBrcCg=="
	patchFile "wdev.o" "5891" "2" "nLA=" "rAA="
	patchFile "wdev.o" "63076" "4" "2gMAAA==" "3wMAAA=="
else
	echo "WARN: Unknown addresses in wDev_ProcessFiq() for ${VERSION}"
fi
if [[ $(sha256sum wdev.o | awk '{print $1}') != $wdevcs ]]; then
	xtensa-lx106-elf-ar r libpp.a wdev.o
fi
rm -f wdev.o

# Make the library call the core_ versions of these functions, which are in
# cores/esp8266/core_esp8266_wifi_low_heap.cpp
redirectToCore() {
	local LIB="$1" SYMBOL="$2" OBJ OLDCS
	shift 2
	for OBJ in "$@"; do
		xtensa-lx106-elf-ar x "$LIB" "$OBJ"
		OLDCS=$(sha256sum "$OBJ" | awk '{print $1}')
		callCoreVersion "$OBJ" ${SYMBOL}
		if [[ $(sha256sum "$OBJ" | awk '{print $1}') != $OLDCS ]]; then
			xtensa-lx106-elf-ar r "$LIB" "$OBJ"
		fi
		rm -f "$OBJ"
	done
}
redirectToCore libmain.a ieee80211_phy_init app_main.o user_interface.o
if [[ ${VERSION} != "NONOSDK221" ]]; then # calls it only from libmain.a
	redirectToCore libnet80211.a ieee80211_phy_init wl_cnx.o
fi
redirectToCore libnet80211.a ieee80211_deliver_data ieee80211_sta.o
redirectToCore libnet80211.a pbuf_alloc ieee80211_hostap.o
redirectToCore libnet80211.a ets_post ieee80211_hostap.o
# NONOSDK305 checks these allocations itself. ieee80211_output.o also calls esf_buf_alloc, but for data frames, which do
# not use the heap, so it is neither redirected nor in the check below.
if [[ ${VERSION} != "NONOSDK305" ]]; then
	redirectToCore libnet80211.a esf_buf_alloc ieee80211_ets.o
fi
for SYMBOL in ieee80211_phy_init ieee80211_deliver_data; do
	if xtensa-lx106-elf-nm -A lib*.a 2>/dev/null | grep " U ${SYMBOL}$"; then
		echo "PATCH FAILED! Not all callers of ${SYMBOL} are redirected"
		exit 1
	fi
done

if [[ ${VERSION:0:9} == "NONOSDK30" ]]; then
	# v3.0.0 and up use a non-standard pvPortMalloc.
	# SDK Library global replace
	redefineSym "${VERSION}" "pvPortMalloc" "sdk3_pvPortMalloc" '*.a'
	xtensa-lx106-elf-objcopy --weaken-symbol load_non_32_wide_handler libmain.a
fi
