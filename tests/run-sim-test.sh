#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
#
# Load the real xgzp6899d driver against the simulated sensor
# (tests/xgzp6899d-sim.c) and check what userspace sees: pressure and
# temperature values worked out by hand from the datasheet formulas, one
# conversion per read, a time-out when data-ready never comes, and the
# probe errors for bad properties and bad factory coefficients.
#
#   make && make sim && sudo sh tests/run-sim-test.sh

set -eu
cd "$(dirname "$0")/.."

DRV=./xgzp6899d.ko
SIM=./tests/xgzp6899d-sim.ko
P=/sys/module/xgzp6899d_sim/parameters
pass=0
fail=0

ok() { pass=$((pass + 1)); echo "   ok    $*"; }
bad() { fail=$((fail + 1)); echo "   FAIL  $*"; }

unload() {
	rmmod xgzp6899d_sim 2>/dev/null || true
	rmmod xgzp6899d 2>/dev/null || true
}
trap unload EXIT

iio_dev() {
	for d in /sys/bus/iio/devices/iio:device*; do
		[ -e "$d/name" ] || continue
		if [ "$(cat "$d/name")" = xgzp6899d ]; then
			echo "$d"
			return 0
		fi
	done
	return 1
}

load_sim() {
	rmmod xgzp6899d_sim 2>/dev/null || true
	insmod "$SIM" "$@"
}

# check NAME ACTUAL EXPECTED
check() {
	if [ "$2" = "$3" ]; then ok "$1 = $2"; else bad "$1 = $2, expected $3"; fi
}

# pressure RAW EXPECTED: set the next result, read in_pressure_input
pressure() {
	echo "$1" > "$P/pressure_raw"
	check "pressure raw $1" "$(cat "$D/in_pressure_input")" "$2"
}

# probe_fails "MODULE ARGS" "dmesg text"
probe_fails() {
	n=$(dmesg | wc -l)
	# shellcheck disable=SC2086
	load_sim $1
	if iio_dev > /dev/null; then
		bad "probe with '$1' should fail"
	elif dmesg | tail -n +"$((n + 1))" | grep -q "$2"; then
		ok "probe with '$1' fails: $2"
	else
		bad "probe with '$1' failed without '$2' in the log"
	fi
}

unload
modprobe industrialio
insmod "$DRV"

echo "== range -500..+500 Pa (full scale 500 Pa = 2^21 counts)"
load_sim
D=$(iio_dev) && ok "probe: $D" || { bad "no IIO device after probe"; exit 1; }

# kPa = raw / 2^21 * 500 / 1000, truncated to nano-kPa
pressure 0          0.000000000
pressure 1048576    0.250000000     # 2^20
pressure 15728640   -0.250000000    # 0xF00000 = -2^20
pressure 2097152    0.500000000     # 2^21 = full scale
pressure 1          0.000000238     # one count = 2.384e-7 kPa
pressure 16777215   -0.000000238    # 0xFFFFFF = -1
pressure 8388607    1.999999761     # largest 24-bit value
pressure 8388608    -2.000000000    # 0x800000 = most negative

c0=$(cat "$P/conversions")
cat "$D/in_pressure_input" > /dev/null
check "conversions per read" "$(($(cat "$P/conversions") - c0))" 1

# Coefficients 0x0a, 80: Byte1 = +2^10, Shift_N = 8
#   offset = 25 * 2^8 - 1024 = 5376, scale = 1000 / 2^8 m°C per count
check "in_temp_offset" "$(cat "$D/in_temp_offset")" 5376
check "in_temp_scale" "$(cat "$D/in_temp_scale")" 3.906250000
echo 3072 > "$P/temp_raw"       # (3072 - 1024) / 256 + 25 = 33 °C
check "in_temp_raw" "$(cat "$D/in_temp_raw")" 3072
echo 64512 > "$P/temp_raw"      # 0xFC00 = -1024: (-1024 - 1024) / 256 + 25 = 17 °C
check "in_temp_raw (negative)" "$(cat "$D/in_temp_raw")" -1024
check "temperature in m°C" \
	"$(awk -v r="$(cat "$D/in_temp_raw")" -v o="$(cat "$D/in_temp_offset")" \
		-v s="$(cat "$D/in_temp_scale")" 'BEGIN { printf "%d", (r + o) * s }')" 17000

echo 1 > "$P/never_ready"
if cat "$D/in_pressure_input" > /dev/null 2>&1; then
	bad "read with data-ready stuck low should fail"
else
	ok "read with data-ready stuck low fails (time-out)"
fi
echo 0 > "$P/never_ready"
echo 1048576 > "$P/pressure_raw"
check "read after the time-out" "$(cat "$D/in_pressure_input")" 0.250000000

echo "== range 0..40 kPa"
load_sim pmin=0 pmax=40000
D=$(iio_dev) && ok "probe: $D" || { bad "no IIO device after probe"; exit 1; }
pressure 2097152    40.000000000
pressure 1048576    20.000000000

echo "== negative Byte1 (coefficient 0x8a: Byte1 = -2^10)"
load_sim tcoef1=0x8a
D=$(iio_dev) && ok "probe: $D" || { bad "no IIO device after probe"; exit 1; }
check "in_temp_offset" "$(cat "$D/in_temp_offset")" 7424  # 6400 + 1024

echo "== probe errors"
probe_fails "no_range=1"              "cfsensor,pmin-pascal missing"
probe_fails "tcoef2=250"              "implausible temperature coefficients"
probe_fails "pmin=500 pmax=-500"      "is not below pmax"
probe_fails "pmin=-2000000 pmax=0"    "not supported"

echo "== driver unbind and rebind"
load_sim
rmmod xgzp6899d
if iio_dev > /dev/null; then bad "IIO device left after rmmod"; else ok "rmmod removes the IIO device"; fi
insmod "$DRV"
D=$(iio_dev) && ok "insmod binds again: $D" || bad "no IIO device after insmod"
check "read after rebind" "$(cat "$D/in_pressure_input")" 0.250000000

echo "== $pass passed, $fail failed"
[ "$fail" -eq 0 ]
