#!/usr/bin/env python3
"""Single source of truth for the intentional v1.31 deltas from stock v1.28.

Before changing a shared default, version or user-visible label, run
``make audit-deltas`` and update the tables here plus the corresponding test
expectations. Keeping the deltas in one importable module means the low-level
relocation/reset audits and the pre-change audit cannot drift apart.

``V131_STRING_DELTAS`` maps the exact NUL-terminated stock menu string bytes to
the v1.31 replacement bytes. It covers only the relocated menu metadata strings
(the reference/v128-data-relocations.json "string" records); runtime-only
strings (dialog options, Theme 1 cards, status lines) are not part of the
initialized-data audit.
"""

# Stock English menu labels/units -> v1.31 wording (both include the trailing NUL).
V131_STRING_DELTAS = {
    b'DTC Enable\x00': b'Enable Boost\x00',
    b'DTC Inter\x00': b'Trigger Power\x00',
    b'DTC Min Temp\x00': b'Min Boost Temp\x00',
    b'DTC Max Temp\x00': b'Max Boost Temp\x00',
    b'DTC Ratio\x00': b'Boost Ratio\x00',
    b'Station\x00': b'Station Settings\x00',
    b'Tools\x00': b'Tool Settings\x00',
    b'Restore\x00': b'Factory Reset\x00',
    b'Set max temp\x00': b'Max Temp Limit\x00',
    b'Set min temp\x00': b'Min Temp Limit\x00',
    b'Set temp step\x00': b'Temp Step Size\x00',
    b'Min input voltage \x00': b'Min Input Voltage\x00',
    b'Theme\x00': b'Home Theme\x00',
    b'Shut wake up\x00': b'Shutdown Wake\x00',
    b'Buzzer volume\x00': b'Buzzer Volume\x00',
    b'LCD brightness\x00': b'LCD Brightness\x00',
    b'Scalding Pprotection\x00': b'Scalding Protection\x00',
    b'DebugInf\x00': b'Debug Info\x00',
    b'Display Temp. Mode\x00': b'Temp Smoothing\x00',
    b'Control_Zone\x00': b'PID Control Zone\x00',
    b'Max_Out\x00': b'Max PID Output\x00',
    b'PID_Freq\x00': b'PID Frequency\x00',
    b'Temp level value 1\x00': b'Preset 1 Temp\x00',
    b'Temp level value 2\x00': b'Preset 2 Temp\x00',
    b'Temp level value 3\x00': b'Preset 3 Temp\x00',
    b'Temp Level Enable\x00': b'Enable Presets\x00',
    b'Set Sleep Temp.\x00': b'Sleep Temp\x00',
    b'Delay Sleep Time\x00': b'Sleep Delay\x00',
    b'Delay Shut Time\x00': b'Shutdown Delay\x00',
    b'Peak power\x00': b'Max Power\x00',
    b'Temp Level\x00': b'Quick Presets\x00',
    b'Offset Temp.\x00': b'Tip Temp Offset\x00',
    b'Calibration\x00': b'Handle TC Curve\x00',
    b'Cal 150\xa1\xe6\x00': b'Pt 1: 150C+Amb\x00',
    b'Cal 250\xa1\xe6\x00': b'Pt 2: 250C+Amb\x00',
    b'Cal 350\xa1\xe6\x00': b'Pt 3: 350C+Amb\x00',
    b'Cal 450\xa1\xe6\x00': b'Pt 4: 450C+Amb\x00',
    b'DTC\x00': b'Dynamic Boost\x00',
    b'PDST Value\x00': b'Sleep Power Min\x00',
}

# Settings bytes that intentionally differ from stock v1.28 after
# Settings_ResetDefaults(): offset -> (stock value, v1.31 value).
# +0x13 is never written by stock; it is preserved on load and used as the
# one-shot migration marker.
V131_SETTINGS_DELTAS = {
    0x10: (0x30, 0xB1),
    0x13: (None, 0x31),
}

# Non-pointer initialized bytes that intentionally differ: the menu unit labels
# are stored inline in the relocated data block, not through a string pointer.
# SRAM address -> (stock byte, v1.31 byte). "Min" only changes its first letter,
# so one byte per unit string.
V131_INIT_BYTE_DELTAS = {
    0x200002AB: (ord("w"), ord("W")),   # DTC ratio unit ℃/w -> ℃/W
    0x20001C6C: (ord("S"), ord("s")),   # Sleep Delay unit S -> s
    0x20001C90: (ord("M"), ord("m")),   # Shutdown Delay unit Min -> min
}

# v1.31 conditional-visibility callbacks installed into otherwise-NULL stock
# menu_item_t.vis words. Address -> (C symbol, stock value). These are function
# pointers in the initialized data block, so the reset/relocation audit must
# normalize them explicitly just like the stock relocation records.
V131_ITEM_VIS_DELTAS = {
    0x20000230: ("Menu_Vis_DtcEnabled", 0),        # g_dtc_items[1]
    0x20000254: ("Menu_Vis_DtcEnabled", 0),        # g_dtc_items[2]
    0x20000278: ("Menu_Vis_DtcEnabled", 0),        # g_dtc_items[3]
    0x2000029C: ("Menu_Vis_DtcEnabled", 0),        # g_dtc_items[4]
    0x20001790: ("Menu_Vis_Hidden", 0),            # g_station_items[3] (Min Input Voltage removed)
    0x200017D8: ("Menu_Vis_StandSleepMode", 0),    # g_station_items[5]
    0x20001B8C: ("Menu_Vis_PresetsEnabled", 0),    # g_temp_level_items[0]
    0x20001BB0: ("Menu_Vis_PresetsEnabled", 0),    # g_temp_level_items[1]
    0x20001BD4: ("Menu_Vis_PresetsEnabled", 0),    # g_temp_level_items[2]
    0x20001DA4: ("Menu_Vis_PowerDropMode", 0),     # g_tools_items[10]
}

# v1.33/v2.0 intentional data-pointer replacements in the stock initialized data block.
# Address -> (C data symbol, stock value).
V133_DATA_PTR_DELTAS = {
    0x20001DCC: ("g_tools_items_ext", 0x20001C3C),  # g_page_tools.items -> extended Tool Settings
}

# 1.28 version literals that must be reviewed when bumping the displayed version.
V131_VERSION_LITERALS = ("APP:1.28", "AppVER:1.28")
