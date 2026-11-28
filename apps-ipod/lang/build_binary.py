#!/usr/bin/env python3
"""Build core language files with genlang, including catalogs over 64 KiB.

Each genlang invocation writes a standard subheader. Split the input before
that 16-bit field can overflow, then join the payloads without renumbering IDs.
"""

import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path


HEADER_SIZE = 10
MAX_LENGTH = 0xFFFF
PHRASE_END = re.compile(rb"^\s*</phrase>\s*$", re.MULTILINE)
TRANSLATION = re.compile(rb"<(dest|voice)>\s*(.*?)</\1>", re.DOTALL)
VALUE = re.compile(rb'^[ \t]*[^:\n]+:[ \t]*"(.*)"[ \t\r]*$', re.MULTILINE)


def split_catalog(source):
    flags = b"".join(line for line in source.splitlines(keepends=True)
                     if line.lstrip().startswith(b"#") and
                     (b"LANGUAGE_IS_RTL" in line or b"LANGUAGE_UNITS_FIRST" in line))
    start = 0
    chunk_start = 0
    sizes = {b"dest": 0, b"voice": 0}
    for match in PHRASE_END.finditer(source):
        end = match.end()
        phrase = source[start:end]
        # Pick the longest target variant to bound both binary payloads.
        sizes_in_phrase = {
            kind: max((len(value) for value in VALUE.findall(section)),
                      default=4) + 3
            for kind, section in TRANSLATION.findall(phrase)
        }
        if any(sizes[kind] + size > MAX_LENGTH
               for kind, size in sizes_in_phrase.items()):
            yield flags + source[chunk_start:start]
            chunk_start = start
            sizes = dict.fromkeys(sizes, 0)
        for kind, size in sizes_in_phrase.items():
            sizes[kind] += size
        start = end
    yield flags + source[chunk_start:]


def combine(parts):
    if len(parts) == 1:
        return parts[0]
    count = 0
    payload = bytearray()
    for part in parts:
        entries, _, offset = struct.unpack_from(">HHH", part, 4)
        if part[:4] != parts[0][:4] or offset != HEADER_SIZE:
            raise ValueError("Inconsistent genlang core headers")
        count += entries
        payload.extend(part[offset:])
    header = bytearray(parts[0][:4])
    # Readers of voice files walk the entries by count. The firmware's
    # language reader uses the file length for a large v7 catalog.
    if header[0] == 0x1A and len(payload) > MAX_LENGTH:
        header[1] = 7
    header.extend(struct.pack(">HHH", count, min(len(payload), MAX_LENGTH),
                              HEADER_SIZE))
    return header + payload


def main():
    genlang, english, target, target_id, source, destination = sys.argv[1:]
    source = Path(source).read_bytes()
    with tempfile.TemporaryDirectory(prefix="astrapod-genlang-") as tmp:
        work = Path(tmp)
        updated = work / "updated.lang"
        lng = work / "core.lng"
        voice = work / "core.vstrings"
        language_parts, voice_parts = [], []
        for chunk in split_catalog(source):
            updated.write_bytes(chunk)
            subprocess.run([genlang, f"-e={english}", f"-t={target}",
                            f"-i={target_id}", f"-b={lng}", f"-c={voice}",
                            str(updated)], check=True)
            language_parts.append(lng.read_bytes())
            voice_parts.append(voice.read_bytes())
    Path(destination + ".lng").write_bytes(combine(language_parts))
    Path(destination + ".vstrings").write_bytes(combine(voice_parts))


if __name__ == "__main__":
    main()
