#!/bin/bash
# The host tests: everything that can be checked on this machine, with no phone and no kernel toolchain.
#   - the tools (tests/tools_test.py): the TOML reader, the board files' checks, the generated tables
#   - the loader compiles for the stand-in phone of tests/devices (syntax and types; nothing is linked),
#     so that a key the loader uses and the generator does not write is found here
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."
python3 tests/tools_test.py
python3 tests/bootargs_test.py   # (docs/boot-args.md is what tools/bootargs.py writes: `make docs`)
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
tools/boards.py --alone --devices tests/devices --soc-dir tests/soc gen --out "$out" > /dev/null
if command -v clang > /dev/null; then
	printf '%s\n' '#include <stdint.h>' '#define TOUCH_FW_SIZE 0u' '#define TOUCH_FW_FLAG 0u' 'static const uint8_t touch_fw[1] = { 0 };' > "$out/touchfw.h"
	echo 'static const unsigned char font8x16[95][16] = { { 0 } };' > "$out/font8x16.h"
	LOADER_FLAGS=(--target=aarch64-linux-gnu -ffreestanding -fno-builtin -mgeneral-regs-only -mstrict-align -Os -Wall -Wextra -Werror
		-Wno-unused-function)
	clang "${LOADER_FLAGS[@]}" -fsyntax-only -I"$out/phone-a" -I"$out" loader/mtkloader.c
	clang "${LOADER_FLAGS[@]}" -c -o /dev/null -I"$out/phone-a" -I"$out" loader/start.S
	echo "tests: the loader compiles for the stand-in phone"
	# the same phone on a chip with a GIC-400 and cores numbered by an mpidr list (as the Exynos 7904)
	mkdir -p "$out/v2/soc"
	sed -e 's/^gic_redist = .*/gic = "v2"\ngic_cpu = 0x0c002000/' \
		-e 's/^core_shift = .*/mpidr = [0x100, 0x101, 0x102, 0x103, 0x200, 0x201, 0x000, 0x001]/' \
		tests/soc/mt0001.toml > "$out/v2/soc/mt0001.toml"
	tools/boards.py --alone --devices tests/devices --soc-dir "$out/v2/soc" gen --out "$out/v2" > /dev/null
	grep -q 'HAKIOS_SOC_GIC_VERSION *2' "$out/v2/phone-a/hakios_platform.h"
	clang "${LOADER_FLAGS[@]}" -fsyntax-only -I"$out/v2/phone-a" -I"$out" loader/mtkloader.c
	clang "${LOADER_FLAGS[@]}" -c -o /dev/null -I"$out/v2/phone-a" -I"$out" loader/start.S
	echo "tests: the loader compiles for the stand-in phone with a GICv2"
	# sboot, the loader for S-Boot phones: built for QEMU (no device package needed), with its checks
	# (position independent, no globals, within SBOOT_CHAIN); loader/sboot/emutest.sh runs it in QEMU
	if python3 -c 'import PIL' 2> /dev/null && [ -f /usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf ]; then
		bash loader/sboot/build.sh qemu > /dev/null
		echo "tests: sboot builds"
	else
		echo "tests: no python3-pil or fonts-dejavu-core: sboot was not built"
	fi
else
	echo "tests: no clang on this machine: the loader was not compiled"
fi

# the drivers: each test #includes one driver's .c file and runs it against tests/fakekernel (the kernel
# functions it calls, made of ordinary C) and, where it talks to hardware, a model of that hardware.
# A test lists its scenarios when run without one; each runs in its own process.
HERE=$PWD/tests
SRC=$PWD/kernel/overlay/bsd/dev
CC=${CC:-cc}
DRIVER_FLAGS=(-std=gnu11 -Wall -Wextra -Wno-unknown-pragmas -Wno-unused-parameter -O2 -pthread
	-I"$HERE" -I"$HERE/fakekernel" -I"$SRC" -I"$SRC/.." -I"$out" "$HERE/fakekernel/fakekernel.c")
failed=0
# sboot's partition table reader (loader/sboot/gpt.h), on a disk image in memory
echo "== sboot_gpt_test"
if "$CC" -std=gnu11 -Wall -Wextra -Werror -Wno-unused-function -O2 -I loader/sboot "$HERE/sboot_gpt_test.c" -o "$out/sboot_gpt_test"; then
	for scenario in $("$out/sboot_gpt_test"); do
		"$out/sboot_gpt_test" "$scenario" || failed=1
	done
else
	failed=1
fi
for test in input_queue_test station_test apple80211_test sparse_driver_test guard_test audio_device_test battery_driver_test keys_driver_test example_pwrkey_test; do
	source=$HERE/$test.c
	[ -f "$source" ] || source=$PWD/docs/examples/$test.c    # (the example driver lives beside its guide)
	echo "== $test"
	if ! "$CC" "${DRIVER_FLAGS[@]}" -I"$PWD/docs/examples" "$source" -o "$out/$test"; then
		failed=1
		continue
	fi
	list=$("$out/$test")
	if [ -z "$list" ]; then
		echo "FAIL: $test lists no scenario"
		failed=1
	fi
	for scenario in $list; do
		"$out/$test" "$scenario" || failed=1
	done
done
[ "$failed" = 0 ] || { echo "tests: FAILED (above)"; exit 1; }
echo "tests: ok"
