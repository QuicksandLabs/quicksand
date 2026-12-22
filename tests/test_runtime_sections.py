from collections import defaultdict
from pathlib import Path
import struct
import unittest


class RuntimeSections(unittest.TestCase):
    def test_local_runtime_symbols_have_independent_sections(self):
        root = Path(__file__).resolve().parents[1]
        header = struct.Struct("<IIQQQQIIQQ")
        symbol = struct.Struct("<IBBHQQ")
        for image in ("base", "avx2", "team", "team_avx2",
                      "numa", "numa_avx2", "numa_team", "numa_team_avx2"):
            with self.subTest(image=image):
                raw = (root / "build" / f"{image}.o").read_bytes()
                self.assertEqual(raw[:6], b"\x7fELF\x02\x01")
                start = struct.unpack_from("<Q", raw, 40)[0]
                width, count, names_index = struct.unpack_from("<HHH", raw, 58)
                self.assertEqual(width, header.size)
                sections = [header.unpack_from(raw, start + i * width) for i in range(count)]
                names_section = sections[names_index]
                names = raw[names_section[4]:names_section[4] + names_section[5]]

                def section_name(index):
                    begin = sections[index][0]
                    return names[begin:names.index(b"\0", begin)]

                groups = defaultdict(list)
                for section in sections:
                    if section[1] != 2:
                        continue
                    strings = sections[section[6]]
                    text = raw[strings[4]:strings[4] + strings[5]]
                    self.assertEqual(section[9], symbol.size)
                    for offset in range(section[4], section[4] + section[5], symbol.size):
                        name, info, _, index, _, _ = symbol.unpack_from(raw, offset)
                        if not 0 < index < count:
                            continue
                        prefix = b".text." if info == 2 else b".rodata." if info == 1 else None
                        if not prefix or not section_name(index).startswith(prefix):
                            continue
                        key = (info, text[name:text.index(b"\0", name)])
                        groups[key].append(index)
                self.assertTrue(groups)
                for name, indices in groups.items():
                    self.assertEqual(len(indices), len(set(indices)), (name, indices))
