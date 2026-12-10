#!/usr/bin/env python3

# SPDX-FileCopyrightText: 2026 Inria
# SPDX-License-Identifier: LGPL-2.1-only

"""Send images to the tflite_person_detection application and print the
detection results with the inference duration measured on the device.

Images are converted to 96x96 grayscale (center crop, then resize). When an
image is in a directory named "person" or "no_person", the result is checked
against it and the accuracy is printed at the end.
"""

import argparse
import json
import subprocess
import sys
import time
from dataclasses import dataclass
from pathlib import Path
from typing import BinaryIO, Optional, Protocol

import serial
from PIL import Image

IMAGE_SIZE: int = 96
IMAGE_EXTENSIONS: set[str] = {".bmp", ".gif", ".jpeg", ".jpg", ".png", ".webp"}
LABELS: set[str] = {"person", "no_person"}
# The USB to serial bridge of the J-Link on the Nordic DKs loses bytes when a
# whole image is written at once, data is sent in chunks of this size
SERIAL_CHUNK_SIZE: int = 64


class Link(Protocol):
    """Byte stream to the application."""

    def write(self, data: bytes) -> None: ...

    def readline(self, timeout: float) -> bytes: ...

    def close(self) -> None: ...


class SerialLink:
    """Application running on a board, reached through a serial port."""

    def __init__(self, port: str, baudrate: int) -> None:
        self.serial: serial.SerialBase = serial.serial_for_url(
            port, baudrate, timeout=0.1)

    def write(self, data: bytes) -> None:
        for start in range(0, len(data), SERIAL_CHUNK_SIZE):
            self.serial.write(data[start:start + SERIAL_CHUNK_SIZE])
            self.serial.flush()

    def readline(self, timeout: float) -> bytes:
        self.serial.timeout = timeout
        return self.serial.readline()

    def close(self) -> None:
        self.serial.close()


class ProcessLink:
    """Application built for a native board, run as a process."""

    def __init__(self, elf: Path) -> None:
        self.process: subprocess.Popen[bytes] = subprocess.Popen(
            [str(elf)], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        assert self.process.stdin is not None
        assert self.process.stdout is not None
        self.stdin: BinaryIO = self.process.stdin
        self.stdout: BinaryIO = self.process.stdout

    def write(self, data: bytes) -> None:
        self.stdin.write(data)
        self.stdin.flush()

    def readline(self, timeout: float) -> bytes:
        # The native application answers fast enough, a blocking read is used
        del timeout
        return self.stdout.readline()

    def close(self) -> None:
        self.process.kill()
        self.process.wait()


@dataclass
class Result:
    """Detection result of one image."""

    image: Path
    label: str
    person: int
    no_person: int
    inference_us: int
    expected: Optional[str]


def read_json(link: Link, key: str, timeout: float) -> dict[str, object]:
    """Read lines until a JSON object with the given key (or an error)."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        line = link.readline(timeout=max(deadline - time.monotonic(), 0.1))
        if not line.strip().startswith(b"{"):
            continue
        try:
            message = json.loads(line)
        except json.JSONDecodeError:
            continue
        if "error" in message:
            raise RuntimeError(f"device error: {message['error']}")
        if key in message:
            return message
    raise TimeoutError(f"no answer with '{key}' within {timeout} s")


def load_image(path: Path) -> bytes:
    """Return the image as 96x96 grayscale pixels, one byte per pixel."""
    with Image.open(path) as image:
        gray = image.convert("L")
    side = min(gray.size)
    left = (gray.width - side) // 2
    top = (gray.height - side) // 2
    square = gray.crop((left, top, left + side, top + side))
    return square.resize((IMAGE_SIZE, IMAGE_SIZE), Image.Resampling.BILINEAR).tobytes()


def collect_images(paths: list[Path]) -> list[Path]:
    """Expand directories into the image files they contain."""
    images: list[Path] = []
    for path in paths:
        if path.is_dir():
            images += sorted(p for p in path.rglob("*")
                             if p.suffix.lower() in IMAGE_EXTENSIONS)
        else:
            images.append(path)
    return images


def classify(link: Link, image: Path, timeout: float) -> Result:
    """Send one image and return the detection result."""
    link.write(b"c" + load_image(image))
    answer = read_json(link, "label", timeout)
    expected = image.parent.name if image.parent.name in LABELS else None
    return Result(image=image, label=str(answer["label"]),
                  person=int(answer["person"]),  # type: ignore[arg-type]
                  no_person=int(answer["no_person"]),  # type: ignore[arg-type]
                  inference_us=int(answer["inference_us"]),  # type: ignore[arg-type]
                  expected=expected)


def print_summary(results: list[Result]) -> None:
    """Print the average inference duration and the accuracy, if known."""
    durations = [r.inference_us for r in results]
    print(f"\n{len(results)} images, inference: "
          f"avg {sum(durations) / len(durations) / 1000:.1f} ms, "
          f"min {min(durations) / 1000:.1f} ms, max {max(durations) / 1000:.1f} ms")
    checked = [r for r in results if r.expected is not None]
    if checked:
        correct = sum(r.label == r.expected for r in checked)
        print(f"accuracy: {correct}/{len(checked)} "
              f"({100 * correct / len(checked):.1f} %)")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    target = parser.add_mutually_exclusive_group(required=True)
    target.add_argument("-p", "--port", help="serial port of the board, or a pyserial URL "
                        "such as socket://host:20000")
    target.add_argument("--native", type=Path,
                        help="ELF file of the application built for native")
    parser.add_argument("-b", "--baudrate", type=int, default=115200)
    parser.add_argument("-t", "--timeout", type=float, default=30,
                        help="timeout of one inference, in seconds")
    parser.add_argument("images", nargs="+", type=Path,
                        help="image files or directories of images")
    args = parser.parse_args()

    images = collect_images(args.images)
    if not images:
        print("no image found", file=sys.stderr)
        return 1

    link: Link = (ProcessLink(args.native) if args.native
                  else SerialLink(args.port, args.baudrate))
    try:
        link.write(b"i")
        info = read_json(link, "model", timeout=5)
        print(f"model: {info['model']} ({info['width']}x{info['height']}), "
              f"kernels: {info['kernels']}, arena used: {info['arena_used']} bytes\n")
        results: list[Result] = []
        for image in images:
            result = classify(link, image, args.timeout)
            results.append(result)
            check = ""
            if result.expected is not None:
                check = "  ok" if result.label == result.expected else "  WRONG"
            print(f"{str(image):40} {result.label:10} person {result.person:3} %  "
                  f"{result.inference_us / 1000:8.1f} ms{check}")
        print_summary(results)
    finally:
        link.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
