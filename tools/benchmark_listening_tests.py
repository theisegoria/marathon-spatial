#!/usr/bin/env python3
"""Small malformed-input tests; does not play audio."""
import tempfile
import unittest
import wave
from pathlib import Path
from benchmark_listening import inspect


class ListeningBenchmarkTests(unittest.TestCase):
    def test_silent_and_wrong_format_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "fixture.wav"
            for channels in (1, 2):
                with wave.open(str(path), "wb") as output:
                    output.setnchannels(channels)
                    output.setsampwidth(2)
                    output.setframerate(48000)
                    output.writeframes(bytes(channels * 2 * 64))
                with self.assertRaises(ValueError):
                    inspect(path)

    def test_peak_rms_and_hash_are_reported(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "fixture.wav"
            with wave.open(str(path), "wb") as output:
                output.setnchannels(2)
                output.setsampwidth(2)
                output.setframerate(48000)
                output.writeframes(b"\x00\x40\x00\xc0" * 64)
            result = inspect(path)
            self.assertEqual(result["peak"], .5)
            self.assertEqual(result["frames"], 64)
            self.assertEqual(len(result["sha256"]), 64)


if __name__ == "__main__":
    unittest.main()
