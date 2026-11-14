"""Reject an emulator that skips a Thumb branch target after a false IT store.

This 12-byte program reproduces corruption observed with Unicorn 2.1.4 and
UC_HOOK_MEM_WRITE. No firmware, compiler, exception model or MMIO is involved.
Unicorn 2.1.3 passes. Keep this check even when changing the dependency version.
"""
from functools import lru_cache

import unicorn
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_MCLASS, UC_HOOK_MEM_WRITE
from unicorn.arm_const import (
    UC_CPU_ARM_CORTEX_M3, UC_ARM_REG_R0, UC_ARM_REG_R2,
    UC_ARM_REG_R5, UC_ARM_REG_LR, UC_ARM_REG_PC,
)


@lru_cache(maxsize=1)
def require_correct_thumb_execution():
    vm = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
    vm.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_M3)
    vm.mem_map(0x1000, 0x1000)
    # 1000: movs r2,#7; bx lr
    # 1004: cmp r0,#0; it ls; strls r0,[r5]; b 0x1000
    vm.mem_write(0x1000, bytes.fromhex("07227047002898bf2860f9e7"))
    vm.reg_write(UC_ARM_REG_R5, 0x1900)
    writes = []
    vm.hook_add(UC_HOOK_MEM_WRITE,
                lambda uc, access, address, size, value, data:
                writes.append((address, size, value)))
    for value in (0, 1, 0, 1):
        writes.clear()
        vm.reg_write(UC_ARM_REG_R0, value)
        vm.reg_write(UC_ARM_REG_R2, 0)
        vm.reg_write(UC_ARM_REG_LR, 0x1801)
        vm.emu_start(0x1005, 0x1800, count=100)
        if (vm.reg_read(UC_ARM_REG_R2) != 7 or
                vm.reg_read(UC_ARM_REG_PC) != 0x1800 or
                writes != ([(0x1900, 4, 0)] if value == 0 else [])):
            raise RuntimeError(
                f"Unicorn {unicorn.__version__} fails the Thumb IT/store/branch "
                "execution check. Firmware comparisons are invalid. Use the "
                "project .venv with reconstruction/requirements.txt.")


if __name__ == "__main__":
    require_correct_thumb_execution()
    print(f"Unicorn {unicorn.__version__}: Thumb execution check passed")
