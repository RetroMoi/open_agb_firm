#!/usr/bin/env python3
"""High-level driver for the LinkRawWireless_demo ROM running on the virtual
GBA harness (gba.py + shim_install.py). Automates keypad input and screen
text capture so the demo's menus/commands can be exercised in CI-like tests
without hardware."""

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import gba
import shim_install

DEFAULT_DEMO_ROM = '/mnt/c/Users/santa/references/roms/LinkRawWireless_demo.gba'

# Command menu indices (see DebugScene::addCommandMenuOptions).
CMD_HELLO = 0
CMD_SIGNAL_LEVEL = 1
CMD_VERSION_STATUS = 2
CMD_SYSTEM_STATUS = 3
CMD_SLOT_STATUS = 4
CMD_CONFIG_STATUS = 5
CMD_BROADCAST = 6
CMD_SETUP = 7
CMD_CMD_18 = 8
CMD_START_HOST = 9
CMD_POLL_CONNECTIONS = 10
CMD_END_HOST = 11
CMD_BCRD_START = 12
CMD_BCRD_POLL = 13
CMD_BCRD_END = 14
CMD_CONNECT = 15
CMD_IS_CONNECTED = 16
CMD_FINISH_CONNECTION = 17
CMD_SEND_DATA = 18
CMD_SEND_DATA_AND_WAIT = 19
CMD_RECEIVE_DATA = 20
CMD_WAIT = 21
CMD_DISCONNECT_CLIENT = 22
CMD_BYE = 30

KEYS = {
    'A': gba.KEY_A, 'B': gba.KEY_B, 'SELECT': gba.KEY_SELECT,
    'START': gba.KEY_START, 'RIGHT': gba.KEY_RIGHT, 'LEFT': gba.KEY_LEFT,
    'UP': gba.KEY_UP, 'DOWN': gba.KEY_DOWN, 'R': gba.KEY_R, 'L': gba.KEY_L,
}


class DemoSession:
    def __init__(self, rom_path=DEFAULT_DEMO_ROM, shim_bin=shim_install.DEFAULT_SHIM_BIN,
                 scan_host=shim_install.DEFAULT_SCAN_HOST, boot_frames=4, link=None,
                 prepare=None):
        self.image, self.meta = shim_install.build_install_image(
            rom_path, shim_bin_path=shim_bin, scan_host=scan_host)
        self.link = link
        self.g = gba.Gba(self.image, self.meta['handler_addr'], link=link)
        if prepare is not None:
            prepare(self.g)
        self.last_cmd_index = 0
        self.g.run_frames(boot_frames)

    # ---------------------------------------------------------------- input
    def press(self, key, hold=1, release=1):
        mask = KEYS[key] if isinstance(key, str) else key
        self.g.set_keys(mask)
        self.g.run_frames(hold)
        self.g.set_keys(0)
        self.g.run_frames(release)

    def wait_frames(self, n):
        self.g.run_frames(n)

    def _move_dialog_cursor(self, cur, target, step=1):
        """Move a selectOption cursor from cur to target with key presses.
        Returns the new cursor (clamped to [0, ...])."""
        if target > cur:
            for _ in range((target - cur) // step):
                self.press('DOWN')
        elif target < cur:
            for _ in range((cur - target) // step):
                self.press('UP')
        return target

    # ---------------------------------------------------------------- screen
    def screen_lines(self):
        return self.g.screen_text(rows=20, cols=30).split('\n')

    def screen_text(self):
        return self.g.screen_text(rows=20, cols=30)

    def find_line(self, prefix):
        for ln in self.screen_lines():
            if ln.startswith(prefix):
                return ln
        return None

    def has_text(self, needle):
        return needle in self.screen_text()

    def dump_screen(self, title=''):
        print('---- %s (cycles=%d irq=%d) ----' % (title, self.g.cycles, self.g.irq_count))
        for ln in self.screen_lines():
            print(ln)
        print('----')

    # -------------------------------------------------------------- actions
    def reset_adapter(self, settle_frames=10):
        self.press('START')
        self.g.run_frames(settle_frames)

    def toggle_verbose(self):
        self.press('B')

    def open_command_menu(self):
        """Press A on the main screen to open 'Which command?'."""
        self.press('A')
        self.g.run_frames(1)

    def menu_to_index(self, cur_index, target_index):
        if target_index > cur_index:
            for _ in range(target_index - cur_index):
                self.press('DOWN')
        elif target_index < cur_index:
            for _ in range(cur_index - target_index):
                self.press('UP')
        return target_index

    def run_command(self, index, settle_frames=2):
        """Open the command menu and execute command at menu index `index`
        (menu cursor starts at the last selected command index)."""
        self.open_command_menu()
        self.menu_to_index(self.last_cmd_index, index)
        self.press('A')
        self.last_cmd_index = index
        self.g.run_frames(settle_frames)

    # Dialog helpers (cursor starts at 0 in every selectOption dialog except
    # the main command menu).
    def dialog_select(self, target, settle_frames=1):
        self._move_dialog_cursor(0, target)
        self.press('A')
        self.g.run_frames(settle_frames)

    def dialog_select_u32(self, value):
        """Complete a selectU32 dialog for `value` (4 selectU8 + confirm)."""
        for shift in (0, 8, 16, 24):
            byte = (value >> shift) & 0xFF
            self._move_dialog_cursor(0, byte)
            self.press('A')
            self.g.run_frames(1)
        # ">> 0x........?" yes/no -> yes (cursor 0)
        self.press('A')
        self.g.run_frames(1)

    def send_data_and_wait_async(self, byte_count=10, include_data=False,
                                 words=None, settle_frames=30):
        """0x25 (SendDataAndWait) in async mode. Returns after settle frames."""
        self.run_command(CMD_SEND_DATA_AND_WAIT)
        # "How many BYTES?" options 0..86
        self.dialog_select(byte_count, settle_frames=2)
        # ">> Include data?" {yes, no}
        if include_data:
            self.dialog_select(0, settle_frames=2)  # yes
            nwords = (byte_count + 3) // 4
            words = list(words or [0] * nwords)
            for w in words[:nwords]:
                self.dialog_select_u32(w)
        else:
            self.dialog_select(1, settle_frames=2)  # no
        # "What mode?" {sync, async}
        self.dialog_select(1, settle_frames=1)  # async (this launches it)
        self.g.run_frames(settle_frames)

    # ------------------------------------------------------------- shim info
    def shim_state(self):
        """Read a few fields of the shim's SioState in EWRAM (0x0203E000)."""
        data = self.g.read_mem(0x0203E000, 0x20)
        magic = data[0:4]
        if magic != b'SHIM':
            return {'magic': magic}
        siocnt = data[4] | (data[5] << 8)
        rcnt = data[6] | (data[7] << 8)
        siodata32 = int.from_bytes(data[8:12], 'little')
        trap_count = int.from_bytes(data[20:24], 'little')
        return {
            'magic': magic,
            'siocnt': siocnt,
            'rcnt': rcnt,
            'siodata32': siodata32,
            'trap_count': trap_count,
            'irq_mode': data[25],
            'forward_on_tick': data[26],
        }
