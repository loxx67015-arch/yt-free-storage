"""Run with python tests/audio_backup.py path/to/yt-storage.exe."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

exe = Path(sys.argv[1]).resolve()
ffmpeg = exe.with_name("ffmpeg.exe")


def run(**kwargs):
    env = dict(os.environ, WIDTH="640", HEIGHT="360", FPS="30", ECC="64",
               COLOR_420="1", COMPACT_MP4="1", VERIFY="1", PASSWORD=" test \u5bc6 ",
               BITS_PER_PIXEL="1")
    env.update({k: str(v) for k, v in kwargs.items()})
    r = subprocess.run([exe], env=env, capture_output=True, timeout=120)
    assert not r.returncode, (r.stdout[-900:], r.stderr[-300:])
    return r.stdout


with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    source = root / "payload.bin"
    source.write_bytes(os.urandom(2500000))
    video = root / "backup.mp4"
    log = run(MODE=0, AUDIO=1, INPUT_FILE=source, OUTPUT_FILE=video)
    assert b"Audio backup verified" in log, log[-500:]
    for name, audio in [("removed", ["-an"]), ("aac", ["-c:a", "aac", "-ar", "44100"]),
                        ("opus", ["-c:a", "libopus", "-b:a", "128k"]),
                        ("crc", ["-c:a", "copy"])]:
        dest = root / name
        edited = root / (name + ".mkv")
        box = "x=224:y=0:w=32:h=2" if name == "crc" else "x=0:y=0:w=640:h=2"
        picture = ["-c:v", "copy"] if name == "removed" else [
            "-vf", f"drawbox={box}:color=black:t=fill:enable=eq(n\\,0)",
            "-c:v", "libx264", "-qp", "0", "-preset", "ultrafast"]
        subprocess.run([ffmpeg, "-v", "error", "-i", video, *picture, *audio, edited],
                       check=True, timeout=90)
        log = run(MODE=1, INPUT_FILE=edited, OUTPUT_DIR=dest)
        assert (b"Recovered header from audio" in log) == (name != "removed")
        assert (dest / source.name).read_bytes() == source.read_bytes()
        print(name, "passed")
    log = run(MODE=0, AUDIO="legacy", INPUT_FILE=source, OUTPUT_FILE=root / "legacy.mp4")
    assert b"Audio track:" in log
    run(MODE=1, INPUT_FILE=root / "legacy.mp4", OUTPUT_DIR=root / "legacy")
    assert (root / "legacy" / source.name).read_bytes() == source.read_bytes()
    print("legacy passed")
