"""Run with python tests/roundtrip.py path/to/yt-storage.exe."""
import os
import shutil
from pathlib import Path
import subprocess
import sys
import tempfile

exe = Path(sys.argv[1]).resolve()


def run(success=True, **settings):
    env = dict(os.environ, AUDIO="0", VERIFY="1",
               WIDTH="1920", HEIGHT="1080", FPS="30")
    env.update({k: str(v) for k, v in settings.items()})
    result = subprocess.run([exe], env=env, stdin=subprocess.DEVNULL,
                            capture_output=True, timeout=120)
    assert (result.returncode == 0) == success, result.stdout[-500:] + result.stderr[-500:]


with tempfile.TemporaryDirectory() as folder:
    root = Path(folder)
    source = root / "data.bin"
    source.write_bytes(os.urandom(1200007))
    for compact, color, bits, ecc, suffix, password in [(0, 0, 1, 48, "mp4", " \u041f\u0430\u0440\u043e\u043b\u044c\U0001f512 "),
                                        (0, 0, 2, 64, "mp4", " \u590f "),
                                        (0, 0, 1, 64, "mov", ""),
                                        (0, 1, 1, 64, "mp4", " YUV \U0001f512 "),
                                        (1, 1, 1, 64, "mp4", ""),
                                        (1, 1, 1, 48, "mp4", "\u6d4b\u8bd5")]:
        video = root / f"{compact}-{color}-{bits}-{ecc}.{suffix}"
        dest = root / video.stem / suffix
        dest.mkdir(parents=True)
        output = dest / source.name
        run(MODE=0, INPUT_FILE=source, OUTPUT_FILE=video, PASSWORD=password,
            ECC=ecc, BITS_PER_PIXEL=bits, COLOR_420=color, COMPACT_MP4=compact)
        restore = dict(MODE=1, INPUT_FILE=video, OUTPUT_DIR=dest)
        if password:
            wrong = password.strip() if password != password.strip() else password + "!"
            run(False, PASSWORD=wrong, **restore)
            assert not output.exists()
        run(PASSWORD=password, **restore)
        assert output.read_bytes() == source.read_bytes()
        if color:
            ffmpeg = exe.with_name("ffmpeg.exe")
            if not ffmpeg.exists():
                ffmpeg = shutil.which("ffmpeg")
            if not ffmpeg:
                raise RuntimeError("Color regression test requires FFmpeg")
            transcoded = dest / "transcoded.mp4"
            subprocess.run([ffmpeg, "-v", "error", "-i", video, "-c:v", "libx264",
                            "-preset", "veryfast", "-qp", "42", transcoded],
                           check=True, timeout=120)
            output.unlink()
            run(MODE=1, PASSWORD=password, INPUT_FILE=transcoded, OUTPUT_DIR=dest)
            assert output.read_bytes() == source.read_bytes()
        output.write_bytes(b"keep")
        run(False, PASSWORD=password, **restore)
        assert output.read_bytes() == b"keep"
        print(compact, color, bits, ecc, suffix, "passed")
