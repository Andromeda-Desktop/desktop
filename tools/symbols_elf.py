"""ELF build IDs and the ELF files inside release packages, for tools/symbols-check.py and tools/trace-report.py."""

import subprocess
import sys
import tarfile

NT_GNU_BUILD_ID = 3


class Elf:
    """The build ID and the names of the sections with content of a 64-bit little-endian ELF file."""

    def __init__(self, data):
        def u(at, size):
            return int.from_bytes(data[at:at + size], "little")

        headers, size, count, names_index = u(0x28, 8), u(0x3A, 2), u(0x3C, 2), u(0x3E, 2)
        sections = [(u(at, 4), u(at + 4, 4), u(at + 0x18, 8), u(at + 0x20, 8))
                    for at in range(headers, headers + size * count, size)]
        self.build_id = None
        self.sections = set()
        names = sections[names_index][2] if names_index < len(sections) else 0
        for name, kind, offset, length in sections:
            if kind == 7:  # SHT_NOTE
                self._notes(data[offset:offset + length])
            if kind not in (0, 8):  # SHT_NULL, SHT_NOBITS
                self.sections.add(data[names + name:data.index(b"\0", names + name)].decode())

    def _notes(self, notes):
        while len(notes) >= 12:
            name, length, kind = (int.from_bytes(notes[i:i + 4], "little") for i in (0, 4, 8))
            start = 12 + (name + 3 & ~3)
            if kind == NT_GNU_BUILD_ID and notes[12:15] == b"GNU":
                self.build_id = notes[start:start + length].hex()
            notes = notes[start + (length + 3 & ~3):]


def members(package):
    """(name, content) of each regular ELF file of a package."""
    unpack = ["dpkg-deb", "--fsys-tarfile"] if package.suffix in (".deb", ".ddeb") else ["zstd", "-dcq"]
    with subprocess.Popen([*unpack, package], stdout=subprocess.PIPE) as process:
        with tarfile.open(fileobj=process.stdout, mode="r|") as tar:
            for member in tar:
                if member.isreg():
                    data = tar.extractfile(member).read()
                    if data[:6] == b"\x7fELF\x02\x01":
                        yield member.name.removeprefix("./"), data
    if process.returncode:
        sys.exit(f"::error::cannot read {package}")
