#!/usr/bin/env python3
"""Exercise independent imagery/DEM availability through the built Metal CLI.

Run on macOS: python3 maps-core/ios/cli/tests/test_elevated_raster_availability.py
    /absolute/path/to/omm-render
"""

import http.server
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import threading
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "docs/tav/tools"))
from tav import TavTree


def png(rgb):
    def chunk(kind, data):
        return (struct.pack(">I", len(data)) + kind + data
                + struct.pack(">I", zlib.crc32(kind + data)))

    return (b"\x89PNG\r\n\x1a\n"
            + chunk(b"IHDR", struct.pack(">IIBBBBB", 256, 256, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress((b"\0" + bytes(rgb) * 256) * 256))
            + chunk(b"IEND", b""))


def main():
    renderer = str(Path(sys.argv[1]).resolve())
    tree = TavTree()
    tree.add_pyramid(0, 0, 0, 14)
    availability = tree.encode()
    dem = png((128, 0, 0))  # Terrarium: flat terrain at sea level.
    imagery = png((40, 180, 90))
    requests = []

    class Handler(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            requests.append(self.path)
            if self.path.endswith(".tav"):
                data = availability
            else:
                data = dem if self.path.startswith("/dem/") else imagery
            self.send_response(200)
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def log_message(self, *_args):
            pass

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    base = f"http://127.0.0.1:{server.server_port}"
    try:
        with tempfile.TemporaryDirectory(prefix="omm-availability-") as directory:
            root = Path(directory)
            camera = root / "camera.json"
            camera.write_text(json.dumps({
                "width": 512, "height": 512, "is3d": True,
                "camera": {"center": [8.03, 46.6], "cameraZoom": 1500, "pitch": 0},
            }))
            cases = {
                "legacy": {"availabilityUrl": base + "/legacy.tav"},
                "dem-only": {"elevationAvailabilityUrl": base + "/dem-only.tav"},
                "distinct": {
                    "availabilityUrl": base + "/imagery.tav",
                    "elevationAvailabilityUrl": base + "/dem.tav",
                },
            }
            for presentation in ("raster-only", "outline-only"):
                for name, indices in cases.items():
                    requests.clear()
                    layer = root / "layer.json"
                    settings = {
                        "type": "elevated-raster",
                        "maxZoom": 19,
                        "elevationUrl": base + "/dem/{z}/{x}/{y}.png",
                        "elevationMaxZoom": 14,
                        "terrainPresentation": presentation,
                        **indices,
                    }
                    if presentation == "raster-only":
                        settings["url"] = base + f"/image/{name}/{{z}}/{{x}}/{{y}}.png"
                    layer.write_text(json.dumps(settings))
                    subprocess.run([
                        renderer, "--layer", str(layer), "--config", str(camera),
                        "--timeout", "30", "--output", str(root / f"{presentation}-{name}.png"),
                    ], check=True, capture_output=True, text=True, timeout=60)
                    image_zooms = [int(path.split("/")[3]) for path in requests
                                   if path.startswith(f"/image/{name}/")]
                    dem_zooms = [int(path.split("/")[2]) for path in requests
                                 if path.startswith("/dem/")]
                    assert dem_zooms, (presentation, name, "no DEM requested")
                    assert max(dem_zooms) <= 14, (presentation, name, dem_zooms)
                    if presentation == "raster-only":
                        assert image_zooms, (name, "no imagery requested")
                        if name == "dem-only":
                            assert max(image_zooms) >= 18, image_zooms
                        else:
                            assert max(image_zooms) <= 14, (name, image_zooms)
                        expected_indices = indices.values()
                    else:
                        assert not image_zooms, (name, "outline-only requested imagery")
                        expected_indices = [indices.get("elevationAvailabilityUrl", indices.get("availabilityUrl"))]
                        if name == "distinct":
                            assert "/imagery.tav" not in requests, "Outline layer must use the DEM index"
                    for url in expected_indices:
                        assert url.removeprefix(base) in requests, (presentation, name, url)
                    print(f"PASS {presentation}/{name}: DEM z{max(dem_zooms)}")
    finally:
        server.shutdown()
        server.server_close()
        thread.join()


if __name__ == "__main__":
    main()
