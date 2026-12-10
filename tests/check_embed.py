"""Verify the template embedder can package only the browser assets a project uses."""
import gzip
import hashlib
from pathlib import Path
import re
import subprocess
import sys
from tempfile import TemporaryDirectory

embed = Path(__file__).resolve().parents[1] / "tools/embed.py"


def embedded_bytes(generated, symbol):
    array = generated.split(f"static const char {symbol}[] = {{", 1)[1].split("};", 1)[0]
    return bytes(int(byte, 16) for byte in re.findall(r"0x([0-9a-f]{2})", array))


with TemporaryDirectory() as directory:
    root = Path(directory)
    templates = root / "templates"
    templates.mkdir()
    (templates / "home.html").write_text("<h1>Home</h1>")
    css = root / "app.css"
    css.write_text("body { color: navy; }")
    output = root / "assets.gen.c"
    command = [sys.executable, embed, output, "--templates", templates]

    subprocess.run([*command, "--css", css], check=True)
    generated = output.read_text()
    assert 'const bare_templates app_templates' in generated
    assert '.name = "home"' in generated
    assert 'const bare_asset app_css_asset' in generated
    assert "app_htmx" not in generated
    assert "app_alpine" not in generated

    subprocess.run(command, check=True)
    generated = output.read_text()
    assert 'const bare_templates app_templates' in generated
    assert "app_css" not in generated

    script = root / "app.js"
    script.write_text("console.log('loaded');\n" * 100)
    font = root / "interface.woff2"
    font.write_bytes(bytes(range(256)) * 4)
    manifest = root / "manifest.webmanifest"
    manifest.write_text('{"name":"Fixture"}')
    binary = root / "file.unknown"
    binary.write_bytes(b"\x00\xff\x00")
    command = [sys.executable, embed, output, "--assets", script, font, manifest, binary]
    subprocess.run(command, check=True)
    generated = output.read_text()
    assert "const bare_named_asset app_assets[]" in generated
    assert "const size_t app_asset_count" in generated
    for index, (source, mime) in enumerate(((script, "text/javascript; charset=utf-8"),
                                             (font, "font/woff2"), (manifest, "application/manifest+json"),
                                             (binary, "application/octet-stream"))):
        raw = source.read_bytes()
        assert f'.name = "{source.name}", .asset = {{.content_type = "{mime}"' in generated
        assert hashlib.sha256(raw).hexdigest()[:16] in generated
        assert embedded_bytes(generated, f"asset_{index}_bytes") == raw
    assert gzip.decompress(embedded_bytes(generated, "asset_0_gzip")) == script.read_bytes()
    assert "asset_1_gzip" not in generated
    assert "asset_2_gzip" not in generated
    assert "asset_3_gzip" not in generated
    subprocess.run(command, check=True)
    assert output.read_text() == generated

    nested = root / "nested"
    nested.mkdir()
    duplicate = nested / script.name
    duplicate.write_text("duplicated")
    denied = subprocess.run([*command, duplicate], capture_output=True, text=True)
    assert denied.returncode and "duplicate asset name app.js" in denied.stderr

print("Optional embedded browser assets and named binary assets ok")
