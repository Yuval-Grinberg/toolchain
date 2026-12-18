import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

import tifile  # noqa: E402


class TiFileTest(unittest.TestCase):
    def test_round_trip(self):
        blob = tifile.make_appvar("UTLOG", b"TEST a PASS\nDONE 0\n")
        self.assertEqual(tifile.read_appvar(blob), ("UTLOG", b"TEST a PASS\nDONE 0\n"))

    def test_layout(self):
        blob = tifile.make_appvar("X", b"ab")
        self.assertEqual(blob[:11], b"**TI83F*\x1a\x0a\x00")
        self.assertEqual(len(blob), 55 + 2 + 0x0D + 2 + 2 + 2 + 2)
        self.assertEqual(blob[55 + 4], 0x15)  # AppVar

    def test_bad_checksum(self):
        blob = bytearray(tifile.make_appvar("X", b"ab"))
        blob[-3] ^= 1
        with self.assertRaises(ValueError):
            tifile.read_appvar(bytes(blob))

    def test_params(self):
        name, text = tifile.read_appvar(tifile.params_appvar({"halt": 1, "cpu6": 0}))
        self.assertEqual((name, text), ("UTPARAM", b"cpu6=0\nhalt=1\n"))


if __name__ == "__main__":
    unittest.main()
