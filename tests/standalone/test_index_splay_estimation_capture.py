import gzip
import importlib.util
import pathlib
import struct
import tempfile
import unittest

PATH = pathlib.Path(__file__).resolve().parents[2] / "tools/index-splay-estimation-capture.py"
spec = importlib.util.spec_from_file_location("capture", PATH)
capture = importlib.util.module_from_spec(spec)
spec.loader.exec_module(capture)


class CaptureTest(unittest.TestCase):
    def test_wired_and_doorman_gzip_segments(self):
        def endpoint(ep, vid):
            return b"\x01" + struct.pack("<HHHBBI", ep, vid, 0x727, 2, 3, 5) + b"dummy" + b"\xff\xff" + struct.pack("<I",0)
        data = bytearray(64)
        data[0:3] = b"\x01\x00\x07"
        data[20:28] = bytes([0xA1,0x21,20,30,40,50,60,70])
        data[12] = 90
        def report(ep, t):
            return b"\x02" + struct.pack("<dHBH", t, ep, 1, len(data)) + data
        segments = [capture.MAGIC+endpoint(1,0x6767)+report(1,5.0),
                    capture.MAGIC+endpoint(2,0x28de)+report(2,6.0)]
        with tempfile.TemporaryDirectory(dir=".") as d:
            f = pathlib.Path(d)/"test.lhraw"
            f.write_bytes(b"".join(gzip.compress(s) for s in segments))
            self.assertEqual(list(capture.rows(f)),[[0.0,1,"doorman",50,20,30,40,90,1,0,1,0,60],
                                                      [1.0,2,"wired_or_other",50,20,30,40,90,1,0,1,0,60]])
            f.write_bytes(segments[0][:-1])
            with self.assertRaises(ValueError):
                list(capture.rows(f))

if __name__ == "__main__":
    unittest.main()
