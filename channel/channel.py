"""Windows companion for yt-storage. stdout is a narrow IPC protocol."""
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import threading
import webbrowser
import zlib
import tkinter as tk
from tkinter import ttk, filedialog, messagebox
import win32crypt
from google.oauth2.credentials import Credentials
from google.auth.transport.requests import Request
from google_auth_oauthlib.flow import InstalledAppFlow
from google_auth_httplib2 import AuthorizedHttp
from googleapiclient.discovery import build_from_document
from googleapiclient.http import MediaFileUpload, build_http
from googleapiclient.errors import HttpError

STATE = Path(os.environ["LOCALAPPDATA"]) / "yt-storage"
SESSION = STATE / "google.dpapi"
SCOPES = ["https://www.googleapis.com/auth/youtube." + s for s in ("readonly", "upload")]
TOKEN = "https://oauth2.googleapis.com/token"
ID = re.compile(r"[\w-]{11}", re.ASCII)
FROZEN = getattr(sys, "frozen", False)
BASE = Path(sys.executable).parent.parent if FROZEN else Path(__file__).resolve().parents[1] / "build-win/Release"


def store_session(credentials):
    STATE.mkdir(parents=True, exist_ok=True)
    blob = win32crypt.CryptProtectData(credentials.to_json().encode(), "yt-storage", None, None, None, 1)
    temp = SESSION.with_suffix(".tmp")
    temp.write_bytes(blob)
    temp.replace(SESSION)


def make_api(doc, creds):
    # Keep 308 Resume Incomplete visible to next_chunk, even without Location.
    transport = build_http()
    transport.timeout = 90
    return build_from_document(doc, http=AuthorizedHttp(creds, http=transport))


def connect(config=None):
    if config:
        # Only use the Desktop client fields. Never take endpoints from imported JSON.
        client = json.loads(Path(config).read_text(encoding="utf-8-sig"))["installed"]
        if not client["client_id"].endswith(".apps.googleusercontent.com"):
            raise ValueError("Invalid Desktop client")
        settings = dict(client_id=client["client_id"], client_secret=client["client_secret"],
                        auth_uri="https://accounts.google.com/o/oauth2/v2/auth", token_uri=TOKEN)
        flow = InstalledAppFlow.from_client_config({"installed": settings}, SCOPES,
                                                   autogenerate_code_verifier=True)
        creds = flow.run_local_server(host="127.0.0.1", port=0, timeout_seconds=180,
                                      authorization_prompt_message=None, prompt="consent",
                                      access_type="offline")
    else:
        data = win32crypt.CryptUnprotectData(SESSION.read_bytes(), None, None, None, 1)[1]
        creds = Credentials.from_authorized_user_info(json.loads(data), SCOPES)
        if not creds.valid:
            creds.refresh(Request())
    if FROZEN:
        doc = (Path(sys._MEIPASS) / "youtube.v3.json").read_text(encoding="utf8")
    else:
        from googleapiclient.discovery_cache import get_static_doc
        doc = get_static_doc("youtube", "v3")
    api = make_api(doc, creds)
    items = api.channels().list(part="snippet,contentDetails", mine=True).execute()["items"]
    if not items:
        raise RuntimeError("No YouTube channel on this account.")
    store_session(creds)
    item = items[0]
    return api, item["id"], item["snippet"]["title"], item["contentDetails"]["relatedPlaylists"]["uploads"]


def description_backup(raw):
    if len(raw) != 192 or raw[:9] != b"YTS2\0\0\0\0\x07" or raw[144] != 0:
        return ""
    if zlib.crc32(raw[:140], zlib.crc32(raw[144:])) != int.from_bytes(raw[140:144], "big"):
        return ""
    return "YTS7:" + raw.hex()


def inspect_video(path):
    ff = BASE / "ffmpeg.exe"
    cmd = [str(ff) if ff.exists() else "ffmpeg.exe", "-v", "error", "-nostdin",
           "-i", str(path), "-map", "0:v:0", "-frames:v", "1", "-pix_fmt", "gray",
           "-f", "rawvideo", "-"]
    try:
        pixels = subprocess.check_output(cmd, stderr=subprocess.DEVNULL,
                                         creationflags=subprocess.CREATE_NO_WINDOW, timeout=20)
    except (OSError, subprocess.SubprocessError):
        return ""
    raw = bytes(sum((x >> 7) << (7 - j) for j, x in enumerate(pixels[i:i+8]))
                for i in range(0, min(1536, len(pixels)), 8))
    return description_backup(raw)


def upload(api, path, title, visibility, description, progress, cancel):
    if not title or len(title) > 100 or any(c in title for c in "<>"):
        raise ValueError("Invalid title")
    if visibility not in ("private", "unlisted"):
        raise ValueError("Invalid visibility")
    body = {"snippet": {"title": title, "description": description},
            "status": {"privacyStatus": visibility}}
    media = MediaFileUpload(str(path), mimetype="video/quicktime" if path.suffix.lower() == ".mov"
                            else "video/mp4", chunksize=8 * 1024 * 1024, resumable=True)
    try:
        request = api.videos().insert(part="snippet,status", body=body, media_body=media,
                                      notifySubscribers=False)
        response = None
        while response is None:
            if cancel.is_set():
                raise InterruptedError()
            status, response = request.next_chunk(num_retries=3)
            if status:
                progress(int(status.progress() * 100))
    finally:
        media.stream().close()
    vid = response["id"]
    if not ID.fullmatch(vid):
        raise ValueError("Invalid response")
    return vid, response.get("status", {}).get("privacyStatus", "check Studio")


class Window:
    def __init__(self, root, video=None, offline=False):
        self.root, self.video = root, video
        self.api = None
        self.busy = False
        self.cancel = threading.Event()
        self.backup = ""
        root.title("yt-storage   /   YouTube")
        root.geometry("780x535")
        root.minsize(700, 505)
        root.protocol("WM_DELETE_WINDOW", self.close)
        root.option_add("*Font", "{Segoe UI} 10")
        page = ttk.Frame(root, padding=18)
        page.pack(fill="both", expand=True)
        self.title = tk.StringVar(value="Connect your YouTube channel")
        ttk.Label(page, textvariable=self.title, font=("Segoe UI", 15, "bold")).pack(anchor="w")
        bar = ttk.Frame(page)
        bar.pack(fill="x", pady=10)
        self.controls = []

        def button(parent, label, command):
            widget = ttk.Button(parent, text=label, command=command)
            widget.pack(side="left", padx=(0, 6))
            self.controls.append(widget)
            return widget

        button(bar, "Connect Google…", self.login)
        button(bar, "Disconnect", self.logout)
        button(bar, "YouTube Studio", lambda: webbrowser.open("https://studio.youtube.com/"))
        button(bar, "API setup", self.setup)
        self.status = tk.StringVar(value="Choose API setup for first-time connection or open Studio.")
        ttk.Label(page, textvariable=self.status, wraplength=655).pack(side="bottom", anchor="w", pady=6)
        self.meter = ttk.Progressbar(page, maximum=100)
        self.meter.pack(side="bottom", fill="x", pady=6)
        if video:
            ttk.Label(page, text=str(video), wraplength=650).pack(anchor="w", pady=4)
            ttk.Label(page, text="Video title").pack(anchor="w")
            self.name = tk.StringVar(value="yt-storage • " + video.stem[:72])
            ttk.Entry(page, textvariable=self.name).pack(fill="x", pady=5)
            self.privacy = tk.StringVar(value="private")
            ttk.Combobox(page, state="readonly", textvariable=self.privacy,
                         values=("private", "unlisted")).pack(anchor="w", pady=5)
            self.include = tk.BooleanVar()
            self.check = ttk.Checkbutton(page, variable=self.include, state="disabled",
                                         text="Include recovery header in description (reveals original filename)")
            self.check.pack(anchor="w", pady=6)
            self.note = tk.StringVar(value="Checking for a compatible v7 header…")
            ttk.Label(page, textvariable=self.note, wraplength=650).pack(anchor="w")
            actions = ttk.Frame(page)
            actions.pack(fill="x", pady=12)
            button(actions, "Upload…", self.send)
            button(actions, "Copy video path", lambda: self.copy(str(video)))
            button(actions, "Copy header", self.copy_header)
            self.stop = ttk.Button(actions, text="Cancel upload", command=self.cancel.set, state="disabled")
            self.stop.pack(side="right")
            if not offline:
                self.run(lambda: inspect_video(video), self.inspected, "Reading the first frame…")
        else:
            actions = ttk.Frame(page)
            actions.pack(fill="x", pady=(0, 8))
            button(actions, "Refresh", self.refresh)
            button(actions, "Load more", self.more)
            button(actions, "Copy link", lambda: self.selected(self.copy))
            button(actions, "Open video", lambda: self.selected(webbrowser.open))
            button(actions, "Restore file…", self.restore)
            self.table = ttk.Treeview(page, columns=("name", "date", "access"), show="headings",
                                      selectmode="browse")
            for col, label, width in [("name", "Channel uploads", 400), ("date", "Date", 105),
                                      ("access", "Visibility", 95)]:
                self.table.heading(col, text=label)
                self.table.column(col, width=width, stretch=col == "name")
            scroll = ttk.Scrollbar(page, command=self.table.yview)
            self.table.configure(yscrollcommand=scroll.set)
            scroll.pack(side="right", fill="y")
            self.table.pack(fill="both", expand=True)
            self.table.bind("<Double-1>", lambda _: self.selected(webbrowser.open))
            if not offline:
                self.resume()


    def close(self):
        if self.busy:
            self.status.set("Wait for this operation to finish. You can cancel an upload between chunks.")
        else:
            self.root.destroy()

    def run(self, task, done, text, uploading=False):
        if self.busy:
            return
        self.busy = True
        self.status.set(text)
        for widget in self.controls:
            widget.configure(state="disabled")
        if uploading:
            self.stop.configure(state="normal")

        def finish(data, error):
            self.busy = False
            for widget in self.controls:
                widget.configure(state="normal")
            if uploading:
                self.stop.configure(state="disabled")
            if error:
                self.status.set(error + (" Check Studio before retrying." if uploading else ""))
            else:
                self.status.set("Ready")
                done(data)

        def worker():
            data, error = None, None
            try:
                data = task()
            except InterruptedError:
                error = "Upload stopped."
            except HttpError as exc:
                error = f"YouTube API error {exc.resp.status}. Check API access, quota and permissions."
            except (ValueError, KeyError):
                error = "Invalid data. Check Desktop OAuth settings or the video details."
            except Exception as exc:
                error = f"Operation failed ({type(exc).__name__}). Check your connection and reconnect Google."
            self.root.after(0, finish, data, error)

        threading.Thread(target=worker, daemon=True).start()

    def setup(self):
        if messagebox.askokcancel("Google Cloud setup",
                "1. Enable YouTube Data API v3 in a Google Cloud project.\n"
                "2. Configure consent and add your account as a test user if required.\n"
                "3. Create an OAuth client for Desktop app and download the JSON.\n"
                "4. Choose Connect Google and select that file.\n\n"
                "Use your own project. Keep the JSON private. Open Google Cloud?"):
            webbrowser.open("https://console.cloud.google.com/apis/library/youtube.googleapis.com")

    def inspected(self, value):
        self.backup = value
        if value:
            self.note.set("Optional. Anyone who can view the description can decode the header.")
            self.check.configure(state="normal")
        else:
            self.note.set("Description backup requires an unencrypted v7 video. Upload still works.")
        self.resume()

    def resume(self):
        if SESSION.exists():
            self.run(connect, self.connected, "Reading connected channel…")
        else:
            self.status.set("Choose API setup or use Studio without a local Google connection.")

    def login(self):
        config = filedialog.askopenfilename(title="Google OAuth desktop client", filetypes=[("JSON", "*.json")])
        if config:
            self.run(lambda: connect(config), self.connected, "Complete sign-in in your browser (3 minutes).")

    def connected(self, info):
        self.api, self.channel_id, name, self.playlist = info
        self.title.set(name + "  ·  " + self.channel_id)
        if not self.video:
            self.refresh()

    def logout(self):
        if not messagebox.askyesno("Disconnect", "Remove the saved sign-in from this computer?"):
            return
        SESSION.unlink(missing_ok=True)
        self.api = None
        if not self.video:
            self.table.delete(*self.table.get_children())
        self.title.set("Connect your YouTube channel")
        self.status.set("Local sign-in removed. Google account permissions can be revoked separately.")

    def refresh(self):
        if not self.api:
            return self.resume()
        self.table.delete(*self.table.get_children())
        self.next_page = ""
        self.more()

    def more(self):
        if not self.api:
            return self.resume()
        if self.next_page is None:
            self.status.set("No more uploads.")
            return

        def fetch():
            return self.api.playlistItems().list(part="snippet,status", playlistId=self.playlist,
                        maxResults=50, pageToken=self.next_page or None).execute(num_retries=2)

        def show(page):
            self.next_page = page.get("nextPageToken")
            for entry in page.get("items", []):
                item = entry["snippet"]
                vid = item["resourceId"]["videoId"]
                if ID.fullmatch(vid) and not self.table.exists(vid):
                    self.table.insert("", "end", iid=vid, values=(item["title"], item["publishedAt"][:10],
                                      entry.get("status", {}).get("privacyStatus", "")))
            self.status.set(f"{len(self.table.get_children())} uploads loaded. Private videos may need cookies.txt to restore.")

        self.run(fetch, show, "Loading uploads…")

    def selected(self, action):
        rows = self.table.selection()
        if rows and not self.busy:
            action("https://youtu.be/" + rows[0])
        elif not rows:
            self.status.set("Select a channel video first.")

    def restore(self):
        rows = self.table.selection()
        if rows and messagebox.askyesno("Restore file", "Stream this video and restore the file locally?"):
            print("RESTORE " + rows[0], flush=True)
            self.root.destroy()
        elif not rows:
            self.status.set("Select a channel video first.")

    def copy(self, text):
        self.root.clipboard_clear()
        self.root.clipboard_append(text)
        self.status.set("Copied to clipboard.")

    def copy_header(self):
        if self.backup and self.include.get():
            self.copy(self.backup)
        else:
            self.status.set("Enable the recovery header first. It is unavailable for encrypted or older videos.")

    def send(self):
        if not self.api:
            self.status.set("Connect Google first or open YouTube Studio for manual upload.")
            return
        title, access = self.name.get().strip(), self.privacy.get()
        desc = self.backup if self.include.get() else ""
        if not title or len(title) > 100 or "<" in title or ">" in title:
            self.status.set("Enter 1–100 title characters without angle brackets.")
            return
        if not messagebox.askyesno("Confirm YouTube upload",
                f"{self.title.get()}\n{self.video.name}\nTitle: {title}\nVisibility: {access}\n"
                f"Description backup: {'Yes' if desc else 'No'}\n\nUpload now?"):
            return
        self.cancel.clear()
        self.meter["value"] = 0

        def progress(n):
            print("PROGRESS", n, flush=True)
            self.root.after(0, lambda: self.meter.configure(value=n))

        def complete(result):
            vid, visibility = result
            print("UPLOADED " + vid, flush=True)
            self.copy("https://youtu.be/" + vid)
            messagebox.showinfo("Upload accepted", f"Visibility: {visibility}\nhttps://youtu.be/{vid}\n"
                                "Link copied. Check processing in YouTube Studio.")
            self.root.destroy()

        self.run(lambda: upload(self.api, self.video, title, access, desc, progress, self.cancel),
                 complete, "Uploading in 8 MiB chunks…", uploading=True)


if __name__ == "__main__":
    root = tk.Tk()
    if sys.argv[1:] == ["--self-test"]:
        root.withdraw()
        app = Window(root, offline=True)
        root.update_idletasks()
        root.destroy()
        print("Channel UI ready")
    else:
        Window(root, Path(sys.argv[1]) if len(sys.argv) == 2 else None)
        root.mainloop()
