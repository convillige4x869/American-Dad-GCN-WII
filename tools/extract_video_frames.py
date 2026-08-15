"""Prepare native RGB565 frames for the native Wii build.

The Wii build deliberately does not depend on Python or FFmpeg at runtime.
Run this once on a development computer before copying the app to an SD card.
"""

from pathlib import Path
import av
import numpy as np


ROOT = Path(__file__).resolve().parents[1]
VIDEO = ROOT / "American Dad Intro - For Speedruns.mp4"
OUTPUT = ROOT / "video_frames"
RAW_PART_PREFIX = ROOT / "video_frames.rgb565.part"
ASSETS = ROOT / "assets"
RAW_PART_FRAMES = 64
VIDEO_FRAME_COUNT = 901
VIDEO_PNG_PART_FRAMES = 100
VIDEO_PNG_PART_COUNT = (VIDEO_FRAME_COUNT + VIDEO_PNG_PART_FRAMES - 1) // VIDEO_PNG_PART_FRAMES


def to_gx_rgb565(frame) -> bytes:
    pixels = frame.to_ndarray(format="rgb24").astype(np.uint16, copy=False)
    height, width, _ = pixels.shape
    padded_height = (height + 3) & ~3
    padded_width = (width + 3) & ~3
    if padded_height != height or padded_width != width:
        padded = np.zeros((padded_height, padded_width, 3), dtype=np.uint16)
        padded[:height, :width] = pixels
        pixels = padded
    rgb565 = ((pixels[:, :, 0] >> 3) << 11) | ((pixels[:, :, 1] >> 2) << 5) | (pixels[:, :, 2] >> 3)
    tiled = rgb565.reshape(padded_height // 4, 4, padded_width // 4, 4).transpose(0, 2, 1, 3)
    return tiled.astype(">u2", copy=False).tobytes()


def convert_overlay_frames() -> None:
    for png_path in sorted(ASSETS.glob("*.png")):
        raw_path = png_path.with_suffix(".rgb565")
        with av.open(str(png_path)) as container:
            frame = next(container.decode(video=0))
        raw_path.write_bytes(to_gx_rgb565(frame))
        print(f"overlay: {raw_path.name}")


def clear_raw_parts() -> None:
    for path in ROOT.glob("video_frames.rgb565.part*"):
        path.unlink()


def raw_part_path(part_index: int) -> Path:
    return Path(f"{RAW_PART_PREFIX}{part_index:03d}")


def main() -> None:
    OUTPUT.mkdir(exist_ok=True)
    clear_raw_parts()
    raw_file = None
    part_index = -1
    frames_in_part = 0
    try:
        with av.open(str(VIDEO)) as container:
            stream = container.streams.video[0]
            for index, frame in enumerate(container.decode(stream)):
                if frames_in_part == 0:
                    part_index += 1
                    raw_file = raw_part_path(part_index).open("wb")
                png_part = index // VIDEO_PNG_PART_FRAMES
                part_directory = OUTPUT / f"part{png_part:03d}"
                part_directory.mkdir(exist_ok=True)
                path = part_directory / f"frame_{index:04d}.png"
                if not path.exists():
                    frame.to_image().save(path, optimize=True)
                raw_file.write(to_gx_rgb565(frame))
                frames_in_part += 1
                if frames_in_part == RAW_PART_FRAMES:
                    raw_file.close()
                    raw_file = None
                    frames_in_part = 0
                print(f"{index + 1}: {path.name}")
    finally:
        if raw_file is not None:
            raw_file.close()
    convert_overlay_frames()


if __name__ == "__main__":
    main()
