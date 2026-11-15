#!/usr/bin/env python3
"""Single source of truth for the intentional v1.32 USB delta from v1.31.

v1.32 replaces the GD32F10x USBFS stack with the GD32F30x classic USBD stack
for the GD32F303RET6 (GD32F30x HD). The image-level intentional delta is one
interrupt vector: IRQ 20 (USB low-priority) at vector 36. Stock v1.28/v1.31
leaves that slot at the UsageFault/Default spin; v1.32 dispatches the USBD
handler there.

The v1.31 settings/menu delta tables in ``v131_deltas.py`` are unchanged:
the USB work touches neither initialized data nor menu strings.
"""

# Vector index -> new handler symbol. Stock vector 36 = UsageFault spin.
V132_VECTOR_DELTAS = {36: "USB_LP_CAN1_RX0_IRQHandler"}

# Verified GD32F303RET6 USBD hardware facts encoded by the transport.
V132_USBD_VECTOR = 36
V132_USBD_IRQ = 20
V132_USBD_BASE = 0x40005C00
V132_USBD_PMA = 0x40006000
V132_USBD_IRQ_PRIORITY = 0xF0

# Preserved CDC ACM contract.
V132_VID = 0x1209
V132_PID = 0x0001
V132_BCD_DEVICE = 0x0132
V132_BANNER = b"TC22 v1.32 USB debug"
