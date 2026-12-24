# Video on the GPU (0.23.0)

imagepp makes H.264 video (MP4 transcodes and the HLS / DASH ladders) with a GPU or another hardware
encoder when one works, and with the CPU (libx264) when none does. Nothing has to be set: the default
`VIDEO_ENCODER=auto` tries them at startup and the CPU is always the last step. A server without any
of them works exactly as before 0.23.0.

```mermaid
flowchart LR
  start[server starts] --> auto{VIDEO_ENCODER=auto}
  auto --> nv[NVENC: NVIDIA GPU]
  nv -->|test encode fails or no driver| va[VAAPI: Intel / AMD GPU]
  va -->|fails or no /dev/dri| qs[QSV: Intel Quick Sync]
  qs -->|fails| v4[V4L2 M2M: board encoder, Raspberry Pi 4]
  v4 -->|fails or no /dev/video*| cpu[CPU: libx264]
  nv -->|works| chain[chain: every encoder that passed, then the CPU]
  va -->|works| chain
  qs -->|works| chain
  v4 -->|works| chain
  cpu --> chain
  chain --> job[each video job]
  job -->|fails on the hardware| next[same job again with the next encoder]
  next --> cpuend[the CPU last: the job still finishes]
```

## What runs where

| Part of a job | Where |
|---------------|-------|
| reading (decoding) the original | CPU |
| turning, scaling, crops, `g_face`, watermarks / layers, `e_grayscale`, `fps_` | CPU (ffmpeg filters) |
| **H.264 encoding** (`f_mp4`, `sp_hls`, `sp_dash`) | **GPU / hardware encoder**, else CPU |
| H.265 (`vc_h265`), VP9 (`f_webm`), AV1, sound, posters, waveforms, timeline sprites | CPU |

Encoding is the slow part of a transcode, so this is where the GPU helps most. The finished frames
are copied to the GPU once (`hwupload` for VAAPI / QSV; NVENC and V4L2 take them from memory).

## Settings

| Variable | Default | |
|----------|---------|--|
| `VIDEO_ENCODER` | `auto` | `auto` · `cpu` · `nvenc` · `vaapi` · `qsv` · `v4l2m2m`. A named one is tested at startup too; if it fails the CPU is used and the log says why |
| `VAAPI_DEVICE` | `/dev/dri/renderD128` | the GPU device for `vaapi` and `qsv` |
| `VIDEO_ENCODER_CHECK` | `true` | `false`: a named encoder is used without the startup test (each job still falls back to the CPU) |
| `VIDEO_ENCODER_FAILS` | `3` | jobs in a row that failed on an encoder (and then worked on the next one) before it is left out |
| `VIDEO_ENCODER_PAUSE` | `600` | seconds it is left out; then it is tried again |

`VIDEO_ENCODER=cpu` switches the hardware off completely.

**Quality.** `q_` maps to the encoder's own constant-quality setting (NVENC `-cq`, VAAPI `-qp`, QSV
`-global_quality`, all close to libx264's `crf`); `br_` caps the bitrate as before. V4L2 encoders only
take a bitrate, so imagepp works one out from the size, frame rate and `q_` (720p at 30 fps, `q_70`:
about 3 Mbit/s). At the same bitrate a GPU encoder looks a little worse than libx264; newer GPUs are
close. The HLS / DASH ladders use the same bitrates on every encoder.

**Jobs at once.** Consumer NVIDIA cards allow only a few NVENC sessions at once (5 to 8, by driver),
and one HLS / DASH job uses one session per size (up to 4). With NVENC keep `MEDIA_WORKERS` at 1 or 2;
a job that finds no free session simply fails over to the CPU.

## Where to see it

- The startup log: `🎬 Video encoder: nvenc (h264_nvenc), then cpu` or
  `🎬 Video encoder: cpu (libx264), no GPU or hardware encoder found`.
- `GET /health`: `"media": {"encoder": "nvenc", …}`.
- `GET /api/v1/system`: `media.encoder` with `mode`, `active`, `chain`, what was `tried` at startup
  (and the error of each that failed), `jobs` per encoder, `failures`, `fallbacks`, `paused`.
- `GET /api/v1/media/jobs?list=true`: each job's `encoder` and `fallbackFrom`; the dashboard's
  **Video jobs** page shows the encoder and "made on NVIDIA GPU" / "made on the CPU (nvenc failed)".
- A job that fails on the hardware writes `⚠️ Video encoder nvenc failed (…); making it again with cpu`.

## Without Docker

ffmpeg must have the encoder (`ffmpeg -hide_banner -encoders | grep h264_`). Ubuntu's and Debian's
ffmpeg packages have all four.

- **NVIDIA**: the NVIDIA driver (`nvidia-smi` works). Nothing else.
- **Intel** (NUC, laptops): `sudo apt install intel-media-va-driver vainfo` (Broadwell and newer;
  `i965-va-driver` for older chips). The user that runs imagepp must be in the `render` group:
  `sudo usermod -aG render $USER`, then log in again.
- **AMD**: `sudo apt install mesa-va-drivers vainfo`, the same `render` group.
- **Raspberry Pi 4 / 3**: the H.264 encoder is `/dev/video11` (`v4l2m2m`); the user must be in the
  `video` group. The Raspberry Pi 5 has no H.264 encoder chip, so it uses the CPU.
- Other ARM boards: only a V4L2 "mem2mem" encoder works with ffmpeg as it is. Rockchip boards (RK3588
  …) need a special ffmpeg build (`h264_rkmpp`), which imagepp does not use yet, so they use the CPU.
  NPUs (AI chips) are not video encoders: ffmpeg cannot encode on them.

## Docker

The image (linux/amd64) has the Intel VAAPI drivers; NVIDIA's libraries come from the NVIDIA
Container Toolkit. The linux/arm64 image uses the CPU, or `v4l2m2m` on a Raspberry Pi 4.

```bash
# NVIDIA (install the NVIDIA Container Toolkit on the host first)
docker run --gpus all -p 4000:4000 -v imagepp-data:/data -e API_KEY=... -e MASTER_SECRET=... ghcr.io/araham7/imagepp

# Intel / AMD (VAAPI): hand the GPU device in, with the host's render group
docker run --device /dev/dri --group-add "$(getent group render | cut -d: -f3)" \
  -p 4000:4000 -v imagepp-data:/data -e API_KEY=... -e MASTER_SECRET=... ghcr.io/araham7/imagepp

# Raspberry Pi 4
docker run --device /dev/video11 --group-add "$(getent group video | cut -d: -f3)" ... ghcr.io/araham7/imagepp
```

With `deploy/docker-compose.yml`, uncomment the GPU lines under `imagepp:` (they are there, commented).

## Test it on your machine

1. Is the GPU there for ffmpeg at all?

   ```bash
   # NVIDIA
   nvidia-smi
   ffmpeg -hide_banner -f lavfi -i testsrc2=s=1280x720:r=30:d=5 -c:v h264_nvenc -f null -
   # Intel / AMD
   vainfo --display drm --device /dev/dri/renderD128
   ffmpeg -hide_banner -init_hw_device vaapi=va:/dev/dri/renderD128 -filter_hw_device va \
     -f lavfi -i testsrc2=s=1280x720:r=30:d=5 -vf format=nv12,hwupload -c:v h264_vaapi -f null -
   ```

2. Start imagepp and look at the log and `/api/v1/system`:

   ```bash
   API_KEY=$(openssl rand -hex 24) MASTER_SECRET=$(openssl rand -hex 32) ./build/imagepp 2>&1 | grep "Video encoder"
   # in another terminal (same API_KEY):
   curl -s -H "Authorization: Bearer $API_KEY" localhost:4000/api/v1/system | python3 -m json.tool | grep -A30 '"encoder"'
   ```

   `"active": "nvenc"` (or `vaapi`, `qsv`, `v4l2m2m`) means the GPU will be used.

3. Make a video on it and compare with the CPU:

   ```bash
   ID=$(curl -s -H "Authorization: Bearer $API_KEY" -F file=@my-video.mp4 localhost:4000/api/v1/upload | python3 -c "import sys,json;print(json.load(sys.stdin)['id'])")
   time curl -s -o gpu.mp4 "localhost:4000/img/w_1280,f_mp4/$ID"
   curl -s -H "Authorization: Bearer $API_KEY" "localhost:4000/api/v1/media/jobs?list=true" | python3 -m json.tool | grep -E '"(encoder|fallbackFrom)"'
   time curl -s -o hls.m3u8 "localhost:4000/img/sp_hls/$ID"        # the HLS ladder on the GPU
   # the same on the CPU: restart with VIDEO_ENCODER=cpu and ask for w_1279,f_mp4 (a new size, not cached)
   ffprobe -v error -show_entries stream=codec_name,width,height -of compact gpu.mp4
   ```

   While a job runs, `nvidia-smi` shows `ffmpeg` (NVIDIA), `intel_gpu_top` shows "Video" busy (Intel).

4. If the log says `does not work here: …`, the text after it is ffmpeg's own reason (for example
   `Cannot load libcuda.so.1`: no NVIDIA driver in the container; `No VA display found`: no
   `/dev/dri`, or the user is not in the `render` group).
