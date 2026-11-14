#!/usr/bin/env python3
"""Verify timer phase in the board's coarse, fixed-1-ms SysTick model."""
import unittest
from unittest.mock import patch
from test_full_system_diff import TC22BoardSim, STOCK_BIN


class BoardSysTick(unittest.TestCase):
    def test_enable_and_val_clear_do_not_inject_immediate_tick(self):
        board = TC22BoardSim(STOCK_BIN)
        events = []
        writes = [(0xe000e014, 119999), (0xe000e018, 0), (0xe000e010, 7)]
        def execute_slice(budget):
            while writes:
                address, value = writes.pop(0)
                # Emulate the pre-write hook followed by the CPU store.
                board._handle_mmio_write(address, 4, value)
                board.w32(address, value)
        with patch.object(board, "_run_slice", execute_slice), \
                patch.object(board, "_push_exception_frame", events.append):
            board.step_ms(1)
            self.assertEqual(events, [], "Enable was mistaken for timer expiry")
            board.step_ms(1)
            self.assertEqual(events, [15])
            writes.append((0xe000e018, 0))
            board.step_ms(1)
            self.assertEqual(events, [15], "VAL clear was mistaken for timer expiry")
            board.step_ms(1)
            self.assertEqual(events, [15, 15])
            writes.append((0xe000e010, 0))
            board.step_ms(2)
            self.assertEqual(events, [15, 15])


if __name__ == "__main__":
    unittest.main(verbosity=2)
