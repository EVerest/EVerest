# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest

# The installed System/Linux_Systemd_Rauc scripts pass the location to curl,
# which must not parse URLs starting with '-' as options.
# Passing e.g. -K would load a config file that could circumvent the --proto allow-list.

import base64
import shutil
import socket
import subprocess
import time
from pathlib import Path

import pytest

SECRET = "local file contents"


@pytest.fixture
def modules_dir(request) -> Path:
    return Path(request.config.getoption("--everest-prefix")).resolve() / "libexec/everest/modules"


def option_like_location(tmp_path: Path, url: str) -> str:
    config = tmp_path / "curl.cfg"
    config.write_text(f'proto = "=all"\nurl = "{url}"\n')
    return f"-K{config}"


def run_script(script: Path, *args) -> list[str]:
    if not script.exists():
        pytest.skip(f"{script} is not installed")
    result = subprocess.run(
        [str(script), str(script.parent / "constants.env"), *map(str, args)],
        capture_output=True,
        text=True,
        timeout=60,
    )
    return result.stdout.splitlines()


@pytest.mark.parametrize("script", ["System/firmware_updater.sh", "System/signed_firmware_downloader.sh"])
def test_download_location_is_not_parsed_as_option(modules_dir: Path, tmp_path: Path, script: str):
    secret = tmp_path / "secret"
    secret.write_text(SECRET)
    firmware = tmp_path / "firmware"
    firmware.touch()

    output = run_script(modules_dir / script, option_like_location(tmp_path, secret.as_uri()), firmware, "", "")

    assert "DownloadFailed" in output
    assert "Downloaded" not in output
    assert SECRET not in firmware.read_text()


@pytest.mark.parametrize("script", ["System/diagnostics_uploader.sh", "Linux_Systemd_Rauc/diagnostics_uploader.sh"])
def test_upload_location_is_not_parsed_as_option(modules_dir: Path, tmp_path: Path, script: str):
    diagnostics = tmp_path / "diagnostics"
    diagnostics.write_text(SECRET)
    uploaded = tmp_path / "uploaded"

    output = run_script(modules_dir / script, option_like_location(tmp_path, uploaded.as_uri()), diagnostics.name,
                        diagnostics)

    assert "Uploading" in output
    assert "Uploaded" not in output
    assert not uploaded.exists()


def openssl(*args) -> bytes:
    return subprocess.run(["openssl", *map(str, args)], check=True, capture_output=True).stdout


def create_certificate(directory: Path, curve: str) -> tuple[Path, Path]:
    key, certificate = directory / f"{curve}.key", directory / f"{curve}.pem"
    openssl("req", "-x509", "-newkey", "ec", "-pkeyopt", f"ec_paramgen_curve:{curve}", "-nodes", "-keyout", key, "-out",
            certificate, "-days", "2", "-subj", "/CN=localhost", "-addext", "subjectAltName=DNS:localhost")
    return key, certificate


@pytest.fixture
def https_server(tmp_path: Path):
    """Starts servers for the files in tmp_path that offer the given groups and a certificate with the given curve"""
    processes = []

    def start(curve: str, groups: str) -> tuple[str, Path]:
        key, certificate = create_certificate(tmp_path, curve)
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            port = s.getsockname()[1]
        processes.append(
            subprocess.Popen(["openssl", "s_server", "-accept", f"127.0.0.1:{port}", "-key", key, "-cert", certificate,
                              "-groups", groups, "-WWW", "-quiet"],
                             cwd=tmp_path, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
        for _ in range(50):
            with socket.socket() as s:
                if s.connect_ex(("127.0.0.1", port)) == 0:
                    break
            time.sleep(0.1)
        return f"https://localhost:{port}", certificate

    yield start
    for process in processes:
        process.terminate()
        process.wait()


@pytest.mark.parametrize("curve, groups, expected", [
    ("P-384", "P-256:X25519:P-384", []),
    ("P-256", "P-256", ["WeakCurves:key exchange: secp256r1; certificate chain: prime256v1"]),
])
def test_weak_curves_are_reported_and_accepted(modules_dir: Path, tmp_path: Path, https_server, monkeypatch, curve: str,
                                               groups: str, expected: list[str]):
    version = subprocess.run(["curl", "--version"], capture_output=True, text=True).stdout.split()
    if tuple(map(int, version[1].split(".")[:2])) < (8, 7) or not any(v.startswith("OpenSSL/") for v in version):
        pytest.skip("curl does not report the curves")
    (tmp_path / "image").write_text("image")
    url, certificate = https_server(curve, groups)
    monkeypatch.setenv("CURL_CA_BUNDLE", str(certificate))
    firmware = tmp_path / "firmware"

    output = run_script(modules_dir / "System/firmware_updater.sh", f"{url}/image", firmware)

    assert "Downloaded" in output
    assert "image" in firmware.read_text()
    assert [line for line in output if line.startswith("WeakCurves:")] == expected


@pytest.mark.parametrize("digest", ["sha256", "sha384"])
@pytest.mark.parametrize("curve", ["P-256", "P-384"])
def test_firmware_signature_digests(modules_dir: Path, tmp_path: Path, https_server, monkeypatch, curve: str,
                                    digest: str):
    if shutil.which("openssl") is None:
        pytest.skip("openssl is not installed")
    image = tmp_path / "image"
    image.write_text("image")
    url, certificate = https_server(curve, "P-384")
    monkeypatch.setenv("CURL_CA_BUNDLE", str(certificate))
    firmware = tmp_path / "firmware"
    # s_server -WWW returns the file without a header of its own, so the signed content is what curl stores
    run_script(modules_dir / "System/firmware_updater.sh", f"{url}/image", firmware)
    signature = base64.b64encode(openssl("dgst", f"-{digest}", "-sign", tmp_path / f"{curve}.key", firmware)).decode()

    def verdict(content_signature: str) -> str:
        return run_script(modules_dir / "System/signed_firmware_downloader.sh", f"{url}/image", firmware,
                          content_signature, certificate.read_text())[-1]

    assert verdict(signature) == "SignatureVerified"
    image.write_text("another image")
    assert verdict(signature) == "InvalidSignature"
