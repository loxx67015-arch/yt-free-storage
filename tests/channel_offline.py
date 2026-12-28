"""Offline channel tests. Run with the channel virtual environment."""
from pathlib import Path
import tempfile
import os
import subprocess
import sys
import threading
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "channel"))
import channel as ch


def test():
    with tempfile.TemporaryDirectory() as temp:
        base = Path(temp)
        source, video = base / "demo.bin", base / "sample.mp4"
        source.write_bytes(os.urandom(1600000))
        env = dict(os.environ, INPUT_FILE=str(source), OUTPUT_FILE=str(video),
                   COLOR_420="1", COMPACT_MP4="1", WIDTH="640", HEIGHT="360",
                   BITS_PER_PIXEL="1", MODE="0", AUDIO="1", PASSWORD="", FPS="20", ECC="64")
        subprocess.run([ch.BASE / "yt-storage.exe"], env=env, check=True, stdout=subprocess.DEVNULL)
        backup = ch.inspect_video(video)
        assert backup.startswith("YTS7:") and len(backup) == 389
        packet = bytearray.fromhex(backup[5:])
        packet[144] = 1
        packet[140:144] = ch.zlib.crc32(packet[:140], ch.zlib.crc32(packet[144:])).to_bytes(4, "big")
        assert not ch.description_backup(packet)
        api = Mock()
        insert = api.videos.return_value.insert
        status = Mock()
        status.progress.return_value = 0.5
        insert.return_value.next_chunk.side_effect = [
            (status, None), (None, {"id": "abcdefghijk", "status": {"privacyStatus": "private"}})]
        progress = []
        flag = threading.Event()
        result = ch.upload(api, video, "demo", "private", backup, progress.append, flag)
        assert result == ("abcdefghijk", "private") and progress == [50]
        assert insert.call_args.kwargs["body"]["snippet"]["description"] == backup
        assert not insert.call_args.kwargs["notifySubscribers"]
        flag.set()
        try:
            ch.upload(api, video, "cancel", "private", "", progress.append, flag)
            raise AssertionError("cancel ignored")
        except InterruptedError:
            pass
        root = ch.tk.Tk()
        root.withdraw()
        app = ch.Window(root, offline=True)
        app.api = api
        app.playlist = "test"
        api.playlistItems.return_value.list.return_value.execute.return_value = {
            "items": [{"snippet": {"resourceId": {"videoId": "abcdefghijk"},
                       "title": "sample", "publishedAt": "2026-01-01"}}]}
        app.run = lambda task, done, text: done(task())
        app.refresh()
        app.table.selection_set("abcdefghijk")
        with patch.object(ch.messagebox, "askyesno", return_value=True), patch("builtins.print") as output:
            app.restore()
            output.assert_called_once_with("RESTORE abcdefghijk", flush=True)
        root = ch.tk.Tk()
        root.withdraw()
        app = ch.Window(root, video, offline=True)
        with patch.object(app, "resume"):
            app.inspected(backup)
        assert app.privacy.get() == "private" and not app.include.get()
        root.destroy()
        for call in insert.call_args_list:
            call.kwargs["media_body"].stream().close()
        print("Verified header, privacy, upload, cancel, channel list and restore action")


if __name__ == "__main__":
    test()
