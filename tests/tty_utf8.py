"""실제 Kilo에서 UTF-8 입력, 화면 출력, 검색, 저장 결과를 검사한다."""

import fcntl
import os
from pathlib import Path
import pty
import re
import select
import signal
import struct
import subprocess
import tempfile
import termios
import time


KILO = Path(__file__).resolve().parents[1] / "kilo"
SHOW = b"\x1b[?25h"
ANSI = re.compile(r"\x1b\[[0-9;?]*[a-zA-Z]")


class Terminal:
    def __init__(self, path):
        self.master, slave = pty.openpty()
        self.pending = b""
        self.set_size(80)
        try:
            self.proc = subprocess.Popen(
                [KILO, path], stdin=slave, stdout=slave, stderr=slave
            )
        finally:
            os.close(slave)

    def set_size(self, columns):
        size = struct.pack("HHHH", 10, columns, 0, 0)
        fcntl.ioctl(self.master, termios.TIOCSWINSZ, size)

    def frame(self, keys="", cursor=None):
        """커서 표시 명령까지 한 화면을 읽고 모든 출력이 UTF-8인지 확인한다."""
        if keys:
            os.write(self.master, keys.encode())
        deadline = time.monotonic() + 5
        while SHOW not in self.pending:
            timeout = max(0, deadline - time.monotonic())
            if not select.select([self.master], [], [], timeout)[0]:
                raise TimeoutError(self.pending[-200:])
            self.pending += os.read(self.master, 65536)
        data, _, self.pending = self.pending.partition(SHOW)
        self.raw = data.decode("utf-8")
        if cursor:
            row, col = cursor
            assert self.raw.endswith(f"\x1b[{row};{col}H"), self.raw[-100:]
        return ANSI.sub("", self.raw)

    def close(self):
        try:
            os.write(self.master, b"\x11")
            assert self.proc.wait(timeout=4) == 0
        finally:
            os.close(self.master)

    def stop(self):
        if self.proc.poll() is None:
            self.proc.terminate()
            self.proc.wait(timeout=4)
        os.close(self.master)


def edit(path):
    # 긴 한글 파일명과 탭이 포함된 주석을 사용한다. 마지막 줄은 줄바꿈이 없다.
    path.write_bytes("\ufeff\t// 한글 주석과 주석\r\n끝".encode())
    tty = Terminal(path)
    try:
        first = tty.frame(cursor=(1, 1))
        assert path.name in first and "한글 주석과 주석" in first
        assert "Search:" in tty.frame("\x06")
        tty.frame("주", (1, 17))
        result = tty.frame("석", (1, 17))
        assert "Search: 주석" in result and "\x1b[34m주석" in tty.raw
        tty.frame("\x1b[C", (1, 24))
        tty.frame("\x1b[D", (1, 17))
        assert "Search: 주 " in tty.frame("\x7f")
        tty.frame("석")
        tty.frame("\r", (1, 17))
        tty.frame("\x1b[3~", (1, 17))  # Delete로 '주'를 지운다.

        # VTIME보다 긴 간격을 두어도 미완성 바이트가 화면에 나오면 안 된다.
        encoded = "해".encode()
        os.write(tty.master, encoded[:1])
        assert not select.select([tty.master], [], [], 0.15)[0]
        os.write(tty.master, encoded[1:])
        assert "한글 해석과 주석" in tty.frame(cursor=(1, 19))
        tty.frame("\x7f", (1, 17))
        tty.frame("주", (1, 19))
        tty.frame("\r", (2, 1))
        tty.frame("\x7f", (1, 19))
        tty.frame("\x06")
        tty.frame("끝", (2, 1))
        tty.frame("\x1b", (1, 19))  # 검색 취소 후 원래 위치에 삽입한다.
        tty.frame("석", (1, 21))
        tty.frame("\x1b[3~", (1, 21))
        tty.frame("\x1b[F", (1, 28))
        tty.frame("!", (1, 29))

        # 창을 줄인 뒤에도 커서가 한글의 절반이나 화면 밖에 놓이지 않는다.
        tty.set_size(9)
        os.kill(tty.proc.pid, signal.SIGWINCH)
        tty.frame(cursor=(1, 9))
        tty.frame("\x1b[H", (1, 1))
        tty.frame("\x1b[C", (1, 9))
        tty.frame("\x1b[F", (1, 9))
        tty.frame("\x13")
    except BaseException:
        tty.stop()
        raise
    tty.close()
    assert path.read_bytes() == "\ufeff\t// 한글 주석과 주석!\r\n끝".encode()


def new_file(path):
    tty = Terminal(path)
    try:
        tty.frame(cursor=(1, 1))
        for ch in "A한글B":
            tty.frame(ch)
        tty.frame("\x1b[D", (1, 6))
        tty.frame("\x1b[D", (1, 4))
        tty.frame("\x7f", (1, 2))
        # 검색 취소 직후 도착한 한글의 첫 바이트가 사라지지 않아야 한다.
        tty.frame("\x06")
        tty.frame("\x1b한", (1, 2))
        assert "A한글B" in tty.frame(cursor=(1, 4))
        tty.frame("\x13")
    except BaseException:
        tty.stop()
        raise
    tty.close()
    assert path.read_bytes() == "A한글B\n".encode()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        edit(Path(tmp) / "한글_주석_화면_확인.c")
        new_file(Path(tmp) / "새파일.md")
    print("UTF-8 terminal tests passed.")
