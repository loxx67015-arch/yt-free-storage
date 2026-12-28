"""Exercise the real Google resumable client with offline HTTP responses."""
from pathlib import Path
import tempfile
import threading
import sys
from unittest.mock import patch
import httplib2
from googleapiclient.discovery_cache import get_static_doc

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "channel"))
import channel

chunk = 8 * 1024 * 1024
size = 116124436
received = 0


def respond(self, connection, url, method, body, headers, *args, **kwargs):
    global received
    if method == "POST":
        return httplib2.Response({"status": "200", "location": "https://example.invalid/session"}), b""
    assert method == "PUT"
    end = min(received + chunk, size)
    assert headers["content-range"] == f"bytes {received}-{end-1}/{size}"
    assert len(body.read()) == end - received
    received = end
    if end < size:
        return httplib2.Response({"status": "308", "range": f"bytes=0-{end-1}"}), b""
    return httplib2.Response({"status": "201"}), b'{"id":"abcdefghijk","status":{"privacyStatus":"unlisted"}}'


with tempfile.TemporaryDirectory() as d, patch.object(httplib2.Http, "_conn_request", respond):
    video = Path(d) / "test.mp4"
    with video.open("wb") as file:
        file.truncate(size)
    api = channel.make_api(get_static_doc("youtube", "v3"), channel.Credentials("offline"))
    progress = []
    result = channel.upload(api, video, "test", "unlisted", "", progress.append, threading.Event())
    assert result == ("abcdefghijk", "unlisted") and received == size
    assert progress == [int(n / size * 100) for n in range(chunk, size, chunk)]
    print("14 chunks verified, including 13 HTTP 308 responses without Location")
