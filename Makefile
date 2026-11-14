PYTHON ?= $(if $(wildcard .venv/bin/python),.venv/bin/python,python3)

# GNU Arm Embedded 9-2019-q4-major (GCC 9.2.1), matching the documented build
# compiler. Override TOOLCHAIN=... for a different installation.
TOOLCHAIN ?= tools/toolchain/gcc-arm-none-eabi-9-2019-q4-major/bin
CC      := $(TOOLCHAIN)/arm-none-eabi-gcc
OBJCOPY := $(TOOLCHAIN)/arm-none-eabi-objcopy
NM      := $(TOOLCHAIN)/arm-none-eabi-nm
SIZE    := $(TOOLCHAIN)/arm-none-eabi-size

CFLAGS  := -mcpu=cortex-m3 -mthumb -O2 -Wall -Wextra -ffreestanding -Isrc
LDFLAGS := -T tc22_app.ld --specs=nano.specs --specs=nosys.specs -Wl,--gc-sections -Wl,-Map=build/tc22_fw.map

SRCS    := $(wildcard src/*.c) reconstruction/heater_irq128.c reconstruction/temperature128.c reconstruction/tip_gate128.c reconstruction/control128.c
ASMS    :=
ASSETS  :=
OBJS    := $(SRCS:.c=.o)
RECOVERY_OBJS := build/rtos128.o build/rtos128_port.o build/startup128.o build/clock128.o build/preset128.o build/data128.o build/reset128_entry.o

.PHONY: all dry-run syntax-check verify verify-reconstruction clean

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

build/tc22_fw.bin: $(SRCS) $(ASMS) $(ASSETS) $(wildcard src/*.h) $(RECOVERY_OBJS) tc22_app.ld
	@mkdir -p build
	$(CC) $(CFLAGS) $(SRCS) $(ASMS) $(RECOVERY_OBJS) $(LDFLAGS) -lm -lgcc -o build/tc22_fw.elf
	$(OBJCOPY) -O binary build/tc22_fw.elf $@
	$(NM) -n build/tc22_fw.elf > build/tc22_fw.nm
	$(SIZE) build/tc22_fw.elf

dry-run: build/tc22_fw_dryrun.bin

build/tc22_fw_dryrun.bin: $(SRCS) $(ASMS) $(ASSETS) $(wildcard src/*.h) $(RECOVERY_OBJS) tc22_app.ld
	@mkdir -p build
	$(CC) $(CFLAGS) -DTC22_DRY_RUN_HEATER_DISABLED $(SRCS) $(ASMS) $(RECOVERY_OBJS) -T tc22_app.ld --specs=nano.specs --specs=nosys.specs -Wl,--gc-sections -Wl,-Map=build/tc22_fw_dryrun.map -lm -lgcc -o build/tc22_fw_dryrun.elf
	$(OBJCOPY) -O binary build/tc22_fw_dryrun.elf $@
	$(NM) -n build/tc22_fw_dryrun.elf > build/tc22_fw_dryrun.nm
	$(SIZE) build/tc22_fw_dryrun.elf

syntax-check:
	$(CC) $(CFLAGS) -fsyntax-only $(SRCS)

verify-reconstruction:
	$(PYTHON) tests/emulator_guard.py
	$(PYTHON) tools/stock_reference.py --output-dir build/reconstruction
	$(PYTHON) tools/scatter_reference.py --output-dir build/reconstruction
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
	$(PYTHON) tests/verify_build.py
	$(PYTHON) tools/image_diff.py --image build/tc22_fw.bin --elf build/tc22_fw.elf
	$(PYTHON) tools/image_diff.py --image build/tc22_fw_dryrun.bin --elf build/tc22_fw_dryrun.elf
	$(PYTHON) tests/test_reset_images.py
	$(PYTHON) tests/test_data_relocations.py
	$(PYTHON) tests/test_differential.py
	$(PYTHON) tests/test_e2e_unicorn.py
	$(PYTHON) -m unittest discover -s tests -p test_full_system_diff.py -v
	$(PYTHON) tests/verify_screens_parity.py

clean:
	rm -rf src/*.o build
