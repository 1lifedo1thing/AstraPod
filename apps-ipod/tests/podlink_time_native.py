"""Run the PodLink clock tests with the firmware's sscanf."""

from pathlib import Path
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/tests"))
import podlink_time_test as test


def main():
    test.HEADERS["string-extra.h"] = "#include <string.h>\n"
    test.HEADERS["lang.h"] = (
        '#define LANG_CALENDAR_EVENT_FALLBACK 1\n#define str(id) "Event"\n'
    )
    legacy = "TS\t1\t2026-11-29T23:19:50\t-18000"
    extended = legacy + (
        "\t2026-11-30T04:19:50Z\tAmerica/New_York\tEST5EDT,M3.2.0,M11.1.0"
    )
    with tempfile.TemporaryDirectory(prefix="podlink-time-native-") as out:
        scanner = Path(out) / "scanner.c"
        # Use the same symbol as the calls declared by the host's stdio.h.
        scanner.write_text(
            '#include <stdio.h>\n'
            f'#include "{ROOT / "firmware/libc/sscanf.c"}"\n'
        )
        test.SOURCES += (scanner,)
        exe = test.build(Path(out))
        for record, expected in (
            (legacy, "1796012390 -18000 - -"),
            (extended, "1796012390 -18000 America/New_York EST5EDT,M3.2.0,M11.1.0"),
            ("TS\t1\t2026-11-30T09:34:50\t+18900", "1796012390 18900 - -"),
            ("TS\t1\t2026-11-30T04:19:50\t+0", "1796012390 0 - -"),
        ):
            result = subprocess.run([exe, record], capture_output=True, text=True)
            assert result.returncode == 0, (record, result.returncode, result.stderr)
            assert result.stdout.strip() == expected, (record, result.stdout)
        subprocess.run([exe], check=True)


if __name__ == "__main__":
    main()
