PYTHON ?= $(if $(wildcard .venv/bin/python),.venv/bin/python,python3)
RUN    := bash tools/verify/run_logged.sh

# GNU Arm Embedded 9-2019-q4-major (GCC 9.2.1), matching the documented build
# compiler. Override TOOLCHAIN=... for a different installation.
TOOLCHAIN ?= tools/toolchain/gcc-arm-none-eabi-9-2019-q4-major/bin
CC      := $(TOOLCHAIN)/arm-none-eabi-gcc
OBJCOPY := $(TOOLCHAIN)/arm-none-eabi-objcopy
NM      := $(TOOLCHAIN)/arm-none-eabi-nm
SIZE    := $(TOOLCHAIN)/arm-none-eabi-size

CFLAGS  := -mcpu=cortex-m3 -mthumb -O2 -ffunction-sections -Wall -Wextra -ffreestanding \
           -Isrc -Isrc/usb -Isrc/usb/include -Isrc/usb/gd32
LDFLAGS := -T tc22_app.ld --specs=nano.specs --specs=nosys.specs -Wl,--gc-sections \
           -Wl,-u,usb_debug_tx_dropped -Wl,-u,usb_debug_rx_dropped -Wl,-u,usb_protocol_log \
           -Wl,-Map=build/tc22_fw.map

SRCS    := $(wildcard src/*.c) $(wildcard src/usb/*.c) $(wildcard src/usb/gd32/*.c) \
           reconstruction/heater_irq128.c reconstruction/temperature128.c reconstruction/tip_gate128.c reconstruction/control128.c
USB_HDRS := $(wildcard src/usb/*.h) $(wildcard src/usb/include/*.h) $(wildcard src/usb/gd32/*.h)
ASMS    :=
ASSETS  :=
OBJS    := $(SRCS:.c=.o)
RECOVERY_OBJS := build/rtos128.o build/rtos128_port.o build/startup128.o build/clock128.o build/preset128.o build/data128.o build/reset128_entry.o

.PHONY: all dry-run syntax-check verify verify-fast verify-check verify-reconstruction test-one audit-deltas status clean

all: build/tc22_fw.bin

build/rtos128.o: reconstruction/rtos128.c reconstruction/rtos128.h
	@mkdir -p build
	$(CC) $(CFLAGS) -fno-strict-aliasing -DTC22_RUNTIME_APPLICATION -c $< -o $@

build/rtos128_port.o: reconstruction/rtos128_port.S
	@mkdir -p build
	$(CC) $(CFLAGS) -DTC22_RUNTIME_APPLICATION -c $< -o $@

build/startup128.o: reconstruction/startup128.c
	@mkdir -p build
	$(CC) $(CFLAGS) -DTC22_RUNTIME_APPLICATION -c $< -o $@

build/clock128.o: reconstruction/clock128.c
	@mkdir -p build
	$(CC) $(CFLAGS) -fno-strict-aliasing -DTC22_RUNTIME_APPLICATION -c $< -o $@

build/preset128.o: reconstruction/preset128.c
	@mkdir -p build
	$(CC) $(CFLAGS) -DTC22_RUNTIME_APPLICATION -c $< -o $@

build/data128.o: reconstruction/data128.c
	@mkdir -p build
	$(CC) $(CFLAGS) -c $< -o $@

build/reset128_entry.o: reconstruction/reset128_entry.S
	@mkdir -p build
	$(CC) $(CFLAGS) -DTC22_RUNTIME_APPLICATION -c $< -o $@

build/tc22_fw.bin: $(SRCS) $(ASMS) $(ASSETS) $(wildcard src/*.h) $(USB_HDRS) $(RECOVERY_OBJS) tc22_app.ld
	@mkdir -p build
	$(CC) $(CFLAGS) $(SRCS) $(ASMS) $(RECOVERY_OBJS) $(LDFLAGS) -lm -lgcc -o build/tc22_fw.elf
	$(OBJCOPY) -O binary build/tc22_fw.elf $@
	$(NM) -n build/tc22_fw.elf > build/tc22_fw.nm
	$(SIZE) build/tc22_fw.elf

dry-run: build/tc22_fw_dryrun.bin

# v1.32 USB bring-up: heater-disabled, and the stock PC13/VBUS auto-reset is
# bypassed so a live app can be tested with a normal USB cable.
usb-test-dryrun: build/tc22_fw_usbtest.bin

build/tc22_fw_usbtest.bin: $(SRCS) $(ASMS) $(ASSETS) $(wildcard src/*.h) $(USB_HDRS) $(RECOVERY_OBJS) tc22_app.ld
	@mkdir -p build
	$(CC) $(CFLAGS) -DTC22_DRY_RUN_HEATER_DISABLED -DTC22_USB_DEBUG $(SRCS) $(ASMS) $(RECOVERY_OBJS) -T tc22_app.ld --specs=nano.specs --specs=nosys.specs -Wl,--gc-sections -Wl,-Map=build/tc22_fw_usbtest.map -lm -lgcc -o build/tc22_fw_usbtest.elf
	$(OBJCOPY) -O binary build/tc22_fw_usbtest.elf $@
	$(NM) -n build/tc22_fw_usbtest.elf > build/tc22_fw_usbtest.nm
	$(SIZE) build/tc22_fw_usbtest.elf

build/tc22_fw_dryrun.bin: $(SRCS) $(ASMS) $(ASSETS) $(wildcard src/*.h) $(USB_HDRS) $(RECOVERY_OBJS) tc22_app.ld
	@mkdir -p build
	$(CC) $(CFLAGS) -DTC22_DRY_RUN_HEATER_DISABLED $(SRCS) $(ASMS) $(RECOVERY_OBJS) -T tc22_app.ld --specs=nano.specs --specs=nosys.specs -Wl,--gc-sections -Wl,-u,usb_debug_tx_dropped -Wl,-u,usb_debug_rx_dropped -Wl,-u,usb_protocol_log -Wl,-Map=build/tc22_fw_dryrun.map -lm -lgcc -o build/tc22_fw_dryrun.elf
	$(OBJCOPY) -O binary build/tc22_fw_dryrun.elf $@
	$(NM) -n build/tc22_fw_dryrun.elf > build/tc22_fw_dryrun.nm
	$(SIZE) build/tc22_fw_dryrun.elf

syntax-check:
	$(CC) $(CFLAGS) -fsyntax-only $(SRCS)

verify-reconstruction:
	$(PYTHON) tests/emulator_guard.py
	$(PYTHON) tools/verify/stock_reference.py --output-dir build/reconstruction
	$(PYTHON) tools/verify/scatter_reference.py --output-dir build/reconstruction
	$(CC) $(CFLAGS) -fno-strict-aliasing -fsyntax-only reconstruction/rtos128.c
	$(PYTHON) tests/test_stock_rtos_primitives.py
	$(PYTHON) tests/test_stock_rtos_port.py
	$(PYTHON) tests/test_stock_startup.py
	$(PYTHON) tests/test_stock_clock.py
	$(PYTHON) tests/test_stock_scatter.py
	$(PYTHON) tests/test_stock_preset.py
	$(PYTHON) tests/test_board_systick.py
	$(PYTHON) tests/test_exact_encoding.py
	$(PYTHON) tests/test_stock_heater_irq.py
	$(PYTHON) tests/test_stock_temperature.py
	$(PYTHON) tests/test_stock_tip_gate.py
	$(PYTHON) tests/test_stock_control.py

verify: all dry-run syntax-check verify-reconstruction
	@$(RUN) --name verify_build -- $(PYTHON) tests/verify_build.py
	@$(RUN) --name image_diff_normal -- $(PYTHON) tools/verify/image_diff.py --image build/tc22_fw.bin --elf build/tc22_fw.elf
	@$(RUN) --name image_diff_dryrun -- $(PYTHON) tools/verify/image_diff.py --image build/tc22_fw_dryrun.bin --elf build/tc22_fw_dryrun.elf
	@$(RUN) --name reset_images -- $(PYTHON) tests/test_reset_images.py
	@$(RUN) --name data_relocations -- $(PYTHON) tests/test_data_relocations.py
	@$(RUN) --name differential -- $(PYTHON) tests/test_differential.py
	@$(RUN) --name e2e_unicorn -- $(PYTHON) tests/test_e2e_unicorn.py
	@$(RUN) --name v131_ui -- $(PYTHON) tests/test_v131_ui.py
	@$(RUN) --name v132_usb -- $(PYTHON) tests/test_v132_usb.py
	@$(RUN) --name usb_protocol -- $(PYTHON) tests/test_usb_protocol.py
	@$(RUN) --name full_system -- $(PYTHON) -m unittest discover -s tests -p test_full_system_diff.py -v
	@$(RUN) --name screens_parity -- $(PYTHON) tests/verify_screens_parity.py
	@$(PYTHON) tools/verify/verify_stamp.py --write

# Fast developer loop: build + non-UI suites + the v1.31 acceptance checks.
# Use this while iterating; reserve `make verify` for the final validation.
verify-fast: all dry-run syntax-check
	@$(PYTHON) tools/verify/verify_stamp.py --check --brief || true
	@$(RUN) --name verify_build -- $(PYTHON) tests/verify_build.py
	@$(RUN) --name reset_images -- $(PYTHON) tests/test_reset_images.py
	@$(RUN) --name data_relocations -- $(PYTHON) tests/test_data_relocations.py
	@$(RUN) --name differential -- $(PYTHON) tests/test_differential.py
	@$(RUN) --name e2e_unicorn -- $(PYTHON) tests/test_e2e_unicorn.py
	@$(RUN) --name v131_ui -- $(PYTHON) tests/test_v131_ui.py
	@$(RUN) --name v132_usb -- $(PYTHON) tests/test_v132_usb.py
	@$(RUN) --name usb_protocol -- $(PYTHON) tests/test_usb_protocol.py

# Does the working tree still match the last full `make verify`?
verify-check:
	@$(PYTHON) tools/verify/verify_stamp.py --check

# One glance at lock state, newest logs and the verify stamp.
status:
	@bash tools/verify/test_status.sh

# Run a single test file with its log kept under build/logs/.
#   make test-one T=tests/test_v131_ui.py
test-one:
	@test -n "$(T)" || { echo "usage: make test-one T=tests/test_x.py"; exit 2; }
	@$(RUN) --name "$$(basename $(T) .py)" -- $(PYTHON) $(T)

# Pre-change impact audit: list every stock-label/version/settings assumption
# encoded in the tests before editing shared behavior.
audit-deltas:
	$(PYTHON) tools/verify/audit_test_deltas.py

clean:
	rm -rf src/*.o build
