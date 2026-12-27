#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Test synthetic reads from packaged binaries. Use a disposable dpkg root when privileged."""
import hashlib
from pathlib import Path
import os
import shutil
import subprocess as sp
import tempfile

ROOT = Path(__file__).resolve().parent.parent
TEST = ROOT / "build/test_vmfs6"
NAME = "infiltrator-filesystem-vmfs6"


def run(*args):
    return sp.run(args, check=True, stdout=sp.PIPE, timeout=120).stdout


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def compare(tmp):
    img = tmp / "synthetic.img"
    run(TEST, "--export-synthetic", img)
    original = digest(img)
    expected = tmp / "expected"
    data = bytes((i * 37 + i // 1024 + 11) & 255 for i in range(1048576 + 8193))
    expected.write_bytes(data)
    print("Generated VMFS6 single-extent fixture", original)
    print("Fragmented test payload", len(data), hashlib.sha256(data).hexdigest())
    listing = run("debugvmfs6", img, "ls").splitlines()
    for entry in (b"payload.bin", b"hello.txt", b".fdc.sf", b".fbb.sf",
                  b".pbc.sf", b".pb2.sf", b".sbc.sf"):
        assert listing.count(entry) == 1, entry
    # Debian vmfs6-tools 0.2.1 writes a version banner to stdout.
    for name, want in (("/hello.txt", b"hello"), ("/payload.bin", data)):
        result = run("debugvmfs6", img, "cat", name)
        assert result in (want, b"VMFS version: 6\n" + want), name
    print("debugvmfs6 independently listed metadata and read both files")

    dest = tmp / "root"
    db = dest / "var/lib/dpkg"
    db.mkdir(parents=True)
    (db / "status").touch()
    cmd = ["dpkg", "--root=" + str(dest), "--log=" + str(tmp / "dpkg.log")]
    install = os.geteuid() == 0
    if not install:
        print("Unprivileged run. Comparing extracted payloads only.")
    packages = tmp / "packages"
    run("bash", ROOT / "scripts/documentation-package.sh", packages)
    prior, = packages.glob("*.deb")
    if install:
        run(*cmd, "-i", prior)
    else:
        run("dpkg-deb", "-x", prior, dest)
    module = dest / "System/Filesystems/VMFS6.so"
    manual = dest / "System/Resources/Documentation/Filesystem-VMFS6.pdf"
    assert not module.exists() and manual.is_file()
    print("Documentation package baseline", run("dpkg-deb", "-f", prior, "Version").decode().strip())
    for suffix in ("", "+native1"):
        version = (ROOT / "VERSION").read_text().strip() + suffix
        package = ROOT / "build/candidate" / f"{NAME}_{version}_amd64.deb"
        assert run("dpkg-deb", "-f", package, "Package").strip().decode() == NAME
        assert run("dpkg-deb", "-f", package, "Version").strip().decode() == version
        if install:
            run(*cmd, "-i", package)
            state = run("dpkg-query", "--admindir=" + str(db), "-W",
                        "-f=" + r"${Status} ${Version}", NAME).decode()
            assert state == "install ok installed " + version, state
            assert module.stat().st_uid == module.stat().st_gid == 0
        else:
            shutil.rmtree(dest)
            run("dpkg-deb", "-x", package, dest)
        assert manual.read_bytes() == (ROOT / "docs/VMFS6.pdf").read_bytes()
        firmware = tmp / "firmware.so"
        run("objcopy", "--dump-section", ".infiltrator_boot=" + str(firmware),
            module, tmp / "copy.so")
        for so in (module, firmware):
            output = run(TEST, so, img, "/payload.bin", expected)
            assert output.count(b"VMFS6 file comparison PASS") == 2
            print(version, so.name, "read the complete file at 512 and 4096 bytes per sector")
        assert digest(img) == original
        changed = tmp / ("modified" + suffix + ".img")
        run(TEST, module, "--write-synthetic", changed)
        # Construct the complete expected file independently and check
        # both bytes at the boundaries and all unrelated metadata.
        patch = bytes([0, 255]) + b"Write" + bytes([1, 2])
        wanted = data[:1048576-4] + patch + data[1048576+5:]
        got = run("debugvmfs6", changed, "cat", "/payload.bin")
        assert got in (wanted, b"VMFS version: 6\n"+wanted)
        with img.open("rb") as before, changed.open("rb") as after:
            for block in range(img.stat().st_size // 1048576):
                expect = bytearray(before.read(1048576))
                if block == 17+15:
                    expect[-4:] = patch[:4]
                if block == 17+19:
                    expect[:5] = patch[4:]
                assert after.read(1048576) == expect, block
            assert not after.read(1)
        print(version, "independent fragmented overwrite and full-image isolation passed")
    if install:
        run(*cmd, "--purge", NAME)
        assert not module.exists() and not manual.exists()
        print("Package removal passed.")
    print("Synthetic image unchanged. No real ESXi capture tested.")


if __name__ == "__main__":
    if not __debug__:
        raise SystemExit("Assertions must be enabled")
    os.chdir(ROOT)
    if not shutil.which("debugvmfs6"):
        raise SystemExit("check-interchange requires debugvmfs6 from vmfs6-tools")
    with tempfile.TemporaryDirectory(prefix="vmfs6-interchange-") as folder:
        compare(Path(folder))
