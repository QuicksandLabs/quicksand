import hashlib
import os
import random
import shutil
import struct
import subprocess
import unittest
from pathlib import Path

from support import ROOT


DRIVER = ROOT / "build" / "digest-test"


class CompilerDigests(unittest.TestCase):
    def verify(self, cases):
        data = bytearray()
        expected = []
        for source, offset, chunk in cases:
            data.extend(struct.pack("<III", len(source), offset, chunk))
            data.extend(source)
            expected.append(hashlib.sha256(source).hexdigest())
        commands = [[Path(os.getenv("QS_DIGEST_TEST", DRIVER)).resolve()]]
        emulator = os.getenv("QS_QEMU") or shutil.which("qemu-x86_64")
        if emulator:
            commands.extend([[emulator, "-cpu", cpu, DRIVER] for cpu in ["qemu64", "max,-sha-ni", "max"]])
        for command in commands:
            with self.subTest(command=command):
                result = subprocess.run(command, input=data, capture_output=True, timeout=30)
                self.assertEqual(result.returncode, 0, result.stderr[:500])
                self.assertNotIn(b"Sanitizer", result.stderr)
                self.assertEqual(result.stdout.decode().splitlines(), expected)

    def test_standard_sha256_vectors(self):
        self.verify([
            (b"", 0, 1),
            (b"abc", 1, 2),
            (b"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 7, 11),
            (b"a" * 1000000, 63, 1023),
        ])

    def test_unaligned_blocks_fragmentation_and_padding_boundaries(self):
        rng = random.Random(3201)
        cases = []
        for n in [*range(257), 511, 512, 513, 4095, 4096, 4097, 65535, 65536, 65537]:
            cases.append((rng.randbytes(n), n % 64, 1 + n % 67))
        for offset in range(64):
            for chunk in [1, 7, 55, 56, 63, 64, 65, 120, 128, 129, 257, 1024]:
                cases.append((rng.randbytes(768 + offset), offset, chunk))
        cases.append((rng.randbytes(1 << 20), 63, 8193))
        self.verify(cases)
