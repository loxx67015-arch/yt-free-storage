# YouTube Storage

## Video format selection

The program creates MP4 with H.264 by default. For a smaller MP4, select **MP4 • compact** (`COMPACT_MP4=1` in the CLI). This profile uses QP 42 and independent frames. Before a large upload, test that the file restores after re-encoding. For the smallest size, select **MOV • lossless** in the converter before you choose a file or add it to the library. In the CLI, use a name with the `.mov` extension in `OUTPUT_FILE`. This mode needs FFmpeg with the PNG codec, a frame width that is a multiple of 8, and audio data storage turned off (`AUDIO=0`).

MOV stores 8 pixels in one byte without loss. With ECC 64, a large file will be about 1.35 times the original size. For small files, the cost of filling the last frame is visible. In a test, YouTube accepted a 21.67 MiB MOV file. From an H.264 1080p stream (54.86 MiB), all 16 MiB of the source data restored with a matching SHA-256. In AV1 1080p (18.67 MiB), the header was damaged. The result depends on how YouTube re-encodes the video. First test a short recording after upload and processing on YouTube. Keep the original.

## Streaming restore on Windows

In the library, click **File from YouTube** and enter a link or ID. If the selected entry has an ID, the program fills it in itself. The result appears in the `files` folder next to the GUI after the CRC32 check. If a file with that name already exists, move it before you try again.

You need a current `yt-dlp.exe` next to the program or in PATH, and OpenCV with FFmpeg. For data in audio, you also need `ffmpeg.exe`. The GUI uses `cookies.txt` next to the program, if it exists. Keep it secret.

PowerShell example from the project root

```powershell
$env:MODE = "2"
$env:INPUT_FILE = Read-Host "YouTube link or ID"
$env:OUTPUT_DIR = "$PWD\files"
.\build-win\Release\yt-storage.exe
```

In the CLI, the `COOKIES` variable sets an optional path to a cookies file. Mode 2 gets direct HTTPS links and reads frames as they arrive. You still need traffic for all required frames. If part of the file is stored in audio, FFmpeg extracts a temporary WAV separately after the frames are read. The GUI enables **Audio header backup** for MP4 by default. The CLI opts in with `AUDIO=1`. New backups are only read when the visual header is damaged or when verifying a new encode.

By default, 191 data bytes have 64 correction bytes. This can repair up to 32 damaged bytes in each block. If a streaming restore fails, look for a `.partial` file in the output folder. It failed the check or was not written fully. On cancel, temporary data is deleted.

For the old 0.1 format, use **Download video** and local restore. Re-encoding on YouTube can damage data irreversibly. Keep a backup and test the restore after upload.

## YouTube channel window (Windows)

Build the GUI, then run `.\channel\build.ps1` with Python 3.12 installed. Keep the entire generated `channel` directory beside the GUI executable. The packaged helper includes Python and the Google client libraries.

1. Open **My channel → API setup**. Enable YouTube Data API v3 in your own Google Cloud project and configure the OAuth consent screen. If the project is in testing, add your Google account as a test user.
2. Create an OAuth client of type **Desktop app** and download its JSON. Use **Connect Google** to choose the file and complete sign-in in your browser. Do not share the JSON or the local sign-in file.
3. Use **Refresh** or **Load more** for the channel's uploads. Select a video to copy its link, open it or restore its file. Playback still uses yt-dlp. Private media may require separate cookies.
4. Select a local library video and choose **To YouTube**. Review the account, title and visibility. Uploads default to private. Google may restrict unverified projects to private uploads. Cancel stops between chunks. Check Studio after an interruption or after the server accepts an upload.
5. For unencrypted v7 recordings, the optional description backup contains the complete header including the original filename. Anyone with access can read it. When the picture and audio headers are both unavailable, the stream reader checks this backup. CRC32 detects accidental damage only. You can also copy the header manually and use the Studio shortcut without API setup.

**Disconnect** clears the local DPAPI-protected session under `%LOCALAPPDATA%\yt-storage`. Revoke app permissions in Google Account settings if needed. The channel module requests read-only and upload access. The GUI does not use browser cookies to publish videos.

## Density and streaming

At 1080p, ECC 64 stores about 190 KiB per frame after the header. ECC 48 increases capacity by 8.4% and corrects up to 24 damaged bytes per codeword instead of 32. Keep ECC 64 for important uploads.

**MP4 • color +50%** stores a binary value in each Y, U and V sample of an 8-bit 4:2:0 stream. Four pixels carry six bits. Version 6 interleaves bytes across planes to spread channel-specific damage across Reed-Solomon blocks. The first 192 bytes stay in luma for format detection. Windows and FFmpeg are required for writing and reading, including streaming. Set `COLOR_420=1` with standard MP4, `BITS_PER_PIXEL=1`, width divisible by 8 and height divisible by 4. Use ECC 64. Older readers cannot decode v6.

A 16 MiB sample with ECC 64 at 1080p took 58 frames instead of 87. The color MP4 was 111.6 MiB. Higher density reduces duration but can increase storage and transfer costs. The sample survived local libx264 veryfast re-encoding at QP 42 and 46. YouTube processing may change chroma or resolution. Keep the original and verify a short upload before relying on this mode.

**MP4 • color compact** combines `COLOR_420=1` and `COMPACT_MP4=1`. The encoder uses independent H.264 frames at QP 38, chroma QP offset +6 and fast start. It shares the v6 decoder with regular color. Choose ECC 64 for the largest correction margin. With ECC 48, color carries about 62.6% more data per frame than monochrome ECC 64.

Local tests used one 16 MiB sample at 1080p and a second libx264 veryfast encode. Pass means byte-for-byte equality.

| Profile | Upload size | QP 42 | QP 46 |
| --- | ---: | --- | --- |
| Color ECC 64 | 111.6 MiB | Pass | Pass |
| Color compact ECC 64 | 80.6 MiB | Pass | Pass |
| Color ECC 48 | 104.0 MiB | Pass | 1,804 lost blocks |
| Color compact ECC 48 | 75.0 MiB | Pass | 2,265 lost blocks |

These local tests do not predict a particular YouTube transcode. The regular color profile with ECC 64 also passed a separate 1080p YouTube test. Compact color and ECC 48 still need upload verification.

The console reports cumulative video timing after header and password handling. Frame input includes network waits, video decoding and frame preparation. RS decode measures the main parallel correction pass. Other time includes unpacking bytes, recovery retries, decryption, checksums and writing. Peak repairs and the count of blocks above 24 are diagnostic indicators, not a simulation of another ECC setting.

**Experimental 2-bit MP4 (CLI only)** uses four brightness levels and doubles payload density at equal ECC. Select standard MP4 with `BITS_PER_PIXEL=2` in the CLI. A 16 MiB sample took 44 frames instead of 87 with ECC 64. Local H.264 re-encoding at QP 32 passed, but QP 36 failed. A 1080p YouTube H.264 test lost over 99% of blocks. Use 1-bit MOV with ECC 64 for uploads. The GUI stops severely damaged 2-bit streams after checking at least 4096 blocks if over 90% were lost. CLI mode 2 continues for partial recovery. Fewer frames do not guarantee a smaller video.

Windows streaming uses one connection by default. Enable **Parallel YT** for four concurrent HTTPS range requests. Performance depends on the network and server. If a transfer fails midstream, retry with this option off. The decoder receives them in order. If parallel startup fails, the app retries with a single stream. When direct FFmpeg startup fails in single-connection mode, the app tries sequential HTTP ranges to preserve raw YUV planes. Set `CONNECTIONS=1` for direct streaming or choose 2–8 for parallel requests in CLI mode 2.

## Password protection

You can protect the file in the video with a password. The payload is XORed with a ChaCha20 keystream. The key comes from the password through PBKDF2-HMAC-SHA256 with a random salt.

In the GUI, check **Require password** in the converter or library before you add a file. The program asks for the password, and the video is encrypted with it. If you restore a protected video from YouTube, or restore it locally, the program asks for the password.

In the CLI, set the `PASSWORD` variable for mode 0 to encrypt with a password. For mode 1 or 2, set `PASSWORD` to skip the prompt. Without `PASSWORD`, the CLI asks for the password on the console only when the video is protected.

New videos use UTF-8 passwords and preserve surrounding spaces. Older Windows videos use the original system code page. The filename remains visible. CRC32 detects accidental damage and does not authenticate the file.

Password-protected headers (v5 and later) store a salt, nonce and key check. The same password is required when recovering a header from audio.

## Description

I read somewhere that if you upload a video to YouTube, it doesn't take up any space on your Google Drive. So, theoretically, you could zip up all the files you want to store on Google Drive, convert it into a video and upload it to YouTube, right?

But how to do it?

Well, luckily, each file is essentially a stream of 0s and 1s, which can be represented as a black or white pixel in a frame. Multiple such frames would then make a video.

Et voila! That's exactly what I've done. Install the [dependencies](#dependencies) and proceed to build the [examples](./example/) I've provided on both encryption and decryption to and from video files.

> [!WARNING]
> The "encryption" being used in this context is just a fancy way of saying that the file is being converted into a video. It's not actually encrypted in any way that a lay-person might think of when they hear the word "encrypted". The same goes for "decryption".

## Dependencies

To make and read from a video file, I've used OpenCV, a popular library, compatible with both C++ and python alongside ffmpeg. You may install them using:

```bash
sudo apt install ffmpeg libopencv-dev
```

Like the fool I am, I built the library from source, since I wanted to use GPU acceleration (I hear you, setting up CuDA and CuDNN is a hassle). But that's not necessary for this project. You can follow any guide availble on the internet on how to build opencv from scratch for that matter. The cmake command I used (for local build on my system) was:

```bash
cmake \
-D WITH_QT=ON \
-D WITH_CUDA=ON \
-D WITH_CUDNN=ON \
-D WITH_FFMPEG=ON \
-D OPENCV_DNN_CUDA=0N \
-D CUDA_ARCH_BIN=7.5 \
-D CMAKE_C_COMPILER=gcc-12 \
-D CMAKE_CXX_COMPILER=g++-12 \
-D OPENCV_EXTRA_MODULES_PATH=/home/adit/Documents/opencv_contrib/modules \
-D PYTHON3_EXECUTABLE=/usr/bin/python3 \
-D PYTHON_LIBRARIES=/usr/local/lib/python3.12/dist-packages \
-D VIDEO_CODEC_SDK_PATH=/opt/nvidia_video_codec_sdk \
-D CMAKE_BUILD_TYPE=Release ..
```

Needless to say, change the paths and versions to match your system.

## Running

Clone the project and navigate to the root directory:

```bash
git clone https://github.com/loxx67015-arch/yt-free-storage.git
cd yt-free-storage
```

Clone the submodules:

```bash
git submodule init
git submodule update
```

Build the project:

```bash
mkdir build
cd build
cmake ..
make
```

> [!IMPORTANT]
> To run the example, you absolutely need to provide the following environment variables:
>
> - `INPUT_FILE`: The absolute or relative path to the file you want to convert into a video
> - `MODE`: `0` for encryption and `1` for decryption (defaults to `0`)

Execute the program:

```bash
./yt-storage
```

> [!TIP]
> Optionally, you can provide multiple other environment variables to customize the output video:
>
> - `OUTPUT_FILE`: The name of the output video file (defaults to `output.mp4`)
> - `WIDTH`: The width of the output video (defaults to `1920`)
> - `HEIGHT`: The height of the output video (defaults to `1080`)
> - `FPS`: The frames per second of the output video (defaults to `30`)
> - `ECC`: Reed-Solomon parity bytes per 255-symbol block: `0`, `16`, `32`, `48` or `64` (default)
> - `AUDIO`: Use `1` for a header backup, `0` for no audio (CLI default) or `legacy` for the previous file-tail format.
> - `VERIFY`: Set to `0` to skip decoding the produced video again (faster, no safety net)
> - `YT_FFMPEG`: Path to the ffmpeg executable used to mux and extract the audio track

## Windows GUI

The same library ships with a native Windows GUI (`yt-storage-gui.exe`) built on the Win32 API, so nothing beyond OpenCV is needed.

Download the prebuilt OpenCV Windows package ([opencv-4.10.0-windows.exe](https://github.com/opencv/opencv/releases)) and extract it into `third_party`, so that `third_party\opencv\build\x64\vc16` exists. Then run:

```bat
build-windows.bat
```

The build produces `build-win\Release\yt-storage-gui.exe` (GUI) and `build-win\Release\yt-storage.exe` (command line), with the OpenCV DLLs copied next to them. In the GUI choose the mode, the input file, the output video (or the folder the restored file goes to) and press **Start**; progress and log output are shown in the window.

## Docker

Of course, setting up the environment can be a hassle, so I've provided a [Dockerfile](./docker/build.dockerfile) to build the project in a container. To build the image locally, run:

```bash
docker build -t yt-storage -f docker/build.dockerfile .
```

Alternatively, you can use the [pre-buit image](https://hub.docker.com/r/jadit19/yt-storage) over at Docker Hub (supports both amd64 and arm64 architecture):

```bash
docker pull jadit19/yt-storage
```

Make sure you've got the file you want to encrypt / decrypt in the [files](./files) directory. To run the container, execute:

```bash
docker run -v $(pwd)/files:/files -e INPUT_FILE="<file_name>" -e MODE="<0/1>" jadit19/yt-storage
```

Remember that the `INPUT_FILE` environment variable should be the base name of the file you want to encrypt / decrypt, and the `MODE` environment variable should be `0` for encryption and `1` for decryption.

If you are like me and prefer using docker compose, you can use the [encrypt.compose.yaml](./docker/encrypt.compose.yaml) and [decrypt.compose.yaml](./docker/decrypt.compose.yaml) files to run the encryption and decryption processes respectively after specifying the required environment variables:

```bash
docker compose -f docker/encrypt.compose.yaml up
```

```bash
docker compose -f docker/decrypt.compose.yaml up
```

For testing purposes, I've provided a sample file that you can decrypt post downloading from YouTube: [https://youtu.be/9h4u79ppbXM](https://youtu.be/9h4u79ppbXM)

## Internal working

### Video layout (format v2)

The video is a bit stream at one bit per pixel: every bit is a black or white pixel, so a frame of the chosen size carries `width * height` bits.

The first 144 bytes of a version 4 video are a header, written one bit per pixel. It holds a magic marker, the format version, the bits per pixel, the parity size, the length of the original file, the number of Reed-Solomon codewords, a CRC32 of the original file and its name.

The payload follows the header: the file is split into 191-byte blocks by default, each block gets 64 parity bytes, and groups of 32 codewords are interleaved so neighbouring pixels belong to different codewords. A localised defect (a compression artefact, a damaged block, a re-encode) is therefore spread over the group instead of destroying one block.

### Audio header backup

For MP4 files lasting at least two seconds, **Audio header backup** writes a v7 header with the resolution, color mode, file metadata, optional password parameters and a separate header CRC32. A two-second AAC track carries a copy in a 255-byte Reed-Solomon codeword with 60 parity bytes. The file remains entirely in the picture. A missing audio track is harmless when the video header is intact. The backup cannot replace missing frames or repair payload errors. Do not remove the original until the uploaded stream has passed verification.

Older apps cannot read v7. Disable backup for MOV or to write earlier formats. Short clips skip backup automatically. Test with `python tests/audio_backup.py build-win/Release/yt-storage.exe`.

### Legacy audio data track (AUDIO=legacy)

When enabled, the tail of the file travels in the audio track. OpenCV cannot write audio, so the encoder shells out to `ffmpeg` (looked up through `YT_FFMPEG`, next to the executable, then `PATH`) to mux the picture with an AAC track.

The audio channel is designed for a lossy codec: 32 sine carriers, 100 Hz apart, each simply switched on or off for 10 ms. Every carrier completes a whole number of cycles per symbol, so the waveform is zero on each symbol boundary and the symbols need no fade, which in turn keeps the 100 Hz grid exactly orthogonal. One symbol carries 32 bits, i.e. 400 bytes per second, and a carrier is detected by its energy, so the channel does not care about the phase, the exact waveform or the encoder's delay. The bits are whitened with a known mask, so about half of the carriers are active and the decoder derives its threshold from the loudest carrier of each symbol. A six-symbol preamble with a known on/off pattern gives the decoder the frame start with sample accuracy.

The audio slice is Reed-Solomon protected and interleaved exactly like the picture. The header records how many bytes of the file live in the audio track, and the whole file is still covered by one CRC32, so a damaged audio track makes decoding fail loudly instead of returning wrong bytes.

The capacity depends on the video duration, which depends on how much the picture carries: the encoder solves that dependency before writing, puts as much of the file into the audio track as fits and keeps the rest in the picture. Because the video bitrate is enormous compared with any codec-safe audio signal, the audio track adds a small amount relative to the picture (see the measurements below).

Without `ffmpeg` the encoder logs a warning and stores everything in the picture, so the result is still complete.

### What makes it fast and small

- **Reed-Solomon instead of 7x repetition.** Format v1 stored every bit seven times, so almost 87% of the video was redundancy. RS(255, 223) adds 14% and still repairs up to 16 damaged symbols per block.
- **Streaming.** The file is read in 8 KB stripes and frames are written as they fill up, so memory use does not grow with the input.
- **Two threads.** One thread fills the next frame while another compresses the previous one.
- **Automatic verification.** After writing, the encoder decodes the video it just produced and compares it with the source. If the payload does not come back, the broken video is deleted and the operation fails with the reason. `VERIFY=0` skips this check.

### Measured here

MPEG-4 part 2 through OpenCV, 1920x1080, 30 fps:

| | v1 (7x repetition) | v2 (1 bit/px) |
|---|---|---|
| payload per frame | 37 KB | 226 KB |
| frames for a 10 MB file | 270 | 45 |
| video size for 10 MB | ~77 MB (computed from the layout) | 42.6 MB |
| encode + verify | — | 3.3 s |

With the legacy audio track enabled the same 10 MB file comes out as 47 frames and 44.4 MB: the 446 bytes carried by the audio channel cost about 30 KB, or 0.07% of the file. With `AUDIO=0` the video is 44.39 MB, so the audio channel is effectively free.

### Ideas that were tested and dropped

- **16 levels per pixel (4 bits).** The quantiser of the stock encoder smears them: even at the highest quality setting most symbols came back wrong.
- **Bits in the colour channels.** MPEG-4 uses 4:2:0 chroma, so both chroma planes together are subsampled to one sample per 2x2 block - at most +0.5 bit per pixel, and those samples are quantised harder than luma.
- **Raw PCM in the audio track.** It would carry far more data, but every upload is re-encoded to AAC, which destroys sample-exact values. The data channel above is modulation that survives the re-encode.
- **Tuning the encoder quality.** This OpenCV build ignores `VIDEOWRITER_PROP_QUALITY` for `mp4v` (files written at quality 1 and 95 are byte-identical), so the verification pass is what guards against a payload the codec cannot carry.

> [!NOTE]
> Videos written by version 0.1 (the old 7x repetition layout, including the sample video linked above) are still readable: the decrypter recognises the old magic and falls back to the 0.1 layout. Those videos carry no checksum, so the restored file cannot be verified.

## Future works

For added security, the read stream can be encoded using the OpenSSL library and require a key to decrypt. Moreover, encrypting entire folders (as a zip file) could be a potential.

Also, this thing could do with some optimization, which are two ways I can think of right now:

1. Black and white pixels are not the only way to represent bits. I could use the RGB channels to represent 3 bits per pixel, which would reduce the size of the video by a third.

2. Each pixel's intensity is represented by a byte, which is 8 bits long (0-255). Hence, using only this, a single pixel could store 8 bits / 1 byte, which is 8 times more than the current implementation.

## Disclaimer

This is _just_ a proof-of-concept project that I made for fun and partly because I like C++.
