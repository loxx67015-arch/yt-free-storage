# YouTube Storage

## Выбор видеоформата

По умолчанию программа создаёт MP4 с H.264. Для меньшего MP4 выберите **MP4 • компактный** (`COMPACT_MP4=1` в CLI). Этот профиль использует QP 42 и независимые кадры. Перед массовой загрузкой проверяйте восстановление после перекодирования. Для минимального объёма выберите **MOV • без потерь** в конвертере перед выбором файла или добавлением в библиотеку. В CLI укажите имя с расширением `.mov` в `OUTPUT_FILE`. Режим требует FFmpeg с кодеком PNG, ширины кадра, кратной 8, и отключённого хранения данных в звуке (`AUDIO=0`).

MOV хранит 8 пикселей в одном байте без потерь. При ECC 64 большой файл займёт примерно в 1,35 раза больше исходного размера. У маленьких файлов заметна стоимость заполнения последнего кадра. В тесте YouTube принял MOV размером 21,67 МиБ. Из потока H.264 1080p (54,86 МиБ) восстановились все 16 МиБ исходных данных с совпадением SHA-256. В AV1 1080p (18,67 МиБ) повредился заголовок. Результат зависит от перекодирования конкретного ролика. Сначала проверьте короткую запись после загрузки и обработки на YouTube. Сохраните оригинал.

## Потоковое восстановление в Windows

В библиотеке нажмите **Файл из YouTube** и укажите ссылку или ID. Если у выбранной записи есть ID, программа подставит его сама. Результат появится в папке `files` рядом с GUI после проверки CRC32. Если файл с таким именем уже есть, переместите его перед повторной попыткой.

Нужны актуальный `yt-dlp.exe` рядом с программой или в PATH и OpenCV с FFmpeg. Для данных в звуке нужен также `ffmpeg.exe`. GUI использует `cookies.txt` рядом с программой, если он есть. Храните его в секрете.

Пример для PowerShell из корня проекта

```powershell
$env:MODE = "2"
$env:INPUT_FILE = Read-Host "Ссылка YouTube или ID"
$env:OUTPUT_DIR = "$PWD\files"
.\build-win\Release\yt-storage.exe
```

В CLI переменная `COOKIES` задаёт необязательный путь к файлу cookies. Режим 2 получает прямые HTTPS-ссылки и читает кадры по мере поступления. Трафик для всех нужных кадров всё равно потребуется. Если часть файла хранится в звуке, FFmpeg отдельно извлекает временный WAV после чтения кадров. В новых записях данные в звуке по умолчанию отключены. Для включения отметьте «Данные в звуке» или задайте `AUDIO=1`.

По умолчанию на 191 байт данных приходится 64 байта коррекции. Это позволяет исправить до 32 повреждённых байтов в каждом блоке. При ошибке потокового восстановления ищите файл `.partial` в папке результата. Он не прошёл проверку или записан не полностью. При отмене временные данные удаляются.

Для старого формата 0.1 используйте **Скачать видео** и локальное восстановление. Перекодирование на YouTube может необратимо повредить данные. Сохраняйте резервную копию и проверяйте восстановление после загрузки.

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
> - `ECC`: Reed-Solomon parity bytes per 255-symbol block: `0`, `16`, `32` or `64` (default)
> - `AUDIO`: Set to `1` to store the file tail in audio (default `0`)
> - `VERIFY`: Set to `0` to skip decoding the produced video again (faster, no safety net)
> - `YT_FFMPEG`: Path to the ffmpeg executable used to mux and extract the audio track

## Windows GUI

The same library ships with a native Windows GUI (`yt-storage-gui.exe`) built on the Win32 API, so nothing beyond OpenCV is needed.

Download the prebuilt OpenCV Windows package ([opencv-4.10.0-windows.exe](https://github.com/opencv/opencv/releases)) and extract it into `third_party`, so that `third_party\opencv\build\x64\vc16` exists. Then run:

```bat
build-windows.bat
```

The build produces `build-win\Release\yt-storage-gui.exe` (GUI) and `build-win\Release\yt-storage.exe` (command line), with the OpenCV DLLs copied next to them. In the GUI choose the mode, the input file, the output video (or the folder the restored file goes to) and press **Начать**; progress and log output are shown in the window.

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

### The audio data track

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

With the optional audio track enabled the same 10 MB file comes out as 47 frames and 44.4 MB: the 446 bytes carried by the audio channel cost about 30 KB, or 0.07% of the file. With `AUDIO=0` the video is 44.39 MB, so the audio channel is effectively free.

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
