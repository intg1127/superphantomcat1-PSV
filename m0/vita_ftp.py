"""
vita_ftp.py -- drive VitaShell's built-in FTP server from this machine.

VitaShell: open it, press SELECT (FTP), note the address it shows
(e.g. ftp://192.168.1.23:1337), then:

    python m0/vita_ftp.py ls                 # list ux0:/data
    python m0/vita_ftp.py push               # upload m0/eboot.bin to ux0:/app/<TITLE>/eboot.bin
    python m0/vita_ftp.py push --vpk         # upload the whole vpk instead (needs manual install)
    python m0/vita_ftp.py pull               # fetch soloader.log + newest psp2core dump to E:\\data
    python m0/vita_ftp.py watch              # poll the log until it stops growing, then pull

The host defaults to the VITA_HOST env var or is passed with --host.
Note: FTP only works while VitaShell is in the foreground.
"""

import argparse
import ftplib
import io
import os
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LOCAL_DATA = r"E:\data"
TITLE_ID = "SLDR00002"

# VitaShell exposes the device roots as directories; accept both forms.
CANDIDATE_ROOTS = ["/ux0", "ux0:", "ux0", ""]


def connect(host, port, user, password, timeout=20):
    ftp = ftplib.FTP()
    ftp.connect(host, port, timeout=timeout)
    ftp.login(user, password)
    ftp.set_pasv(True)
    return ftp


def resolve_root(ftp):
    """Find the prefix that ux0: maps to on this FTP server."""
    for root in CANDIDATE_ROOTS:
        try:
            names = ftp.nlst(root + "/")
            return root if names is not None else root
        except ftplib.error_perm:
            continue
    return "/ux0"


def upload(ftp, local_path, remote_dir, remote_name=None):
    remote_name = remote_name or os.path.basename(local_path)
    size = os.path.getsize(local_path)
    with open(local_path, "rb") as f:
        ftp.storbinary("STOR %s/%s" % (remote_dir, remote_name), f, blocksize=32 * 1024)
    print("uploaded %s -> %s/%s (%d bytes)" % (local_path, remote_dir, remote_name, size))


def download(ftp, remote_path, local_path):
    os.makedirs(os.path.dirname(local_path), exist_ok=True)
    with open(local_path, "wb") as f:
        ftp.retrbinary("RETR %s" % remote_path, f.write, blocksize=32 * 1024)
    print("downloaded %s -> %s (%d bytes)" % (remote_path, local_path, os.path.getsize(local_path)))


def listdir(ftp, path):
    lines = []
    ftp.retrlines("LIST %s" % path, lines.append)
    return lines


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("action", choices=["ls", "push", "pull", "watch"])
    ap.add_argument("--host", default=os.environ.get("VITA_HOST", ""))
    ap.add_argument("--port", type=int, default=int(os.environ.get("VITA_PORT", "1337")))
    ap.add_argument("--user", default="anonymous")
    ap.add_argument("--password", default="")
    ap.add_argument("--vpk", action="store_true", help="push the vpk instead of eboot.bin")
    ap.add_argument("--path", default="data", help="subdirectory of ux0: to list")
    args = ap.parse_args()

    if not args.host:
        sys.exit("need --host (or VITA_HOST=...)")

    ftp = connect(args.host, args.port, args.user, args.password)
    print("connected to %s:%d" % (args.host, args.port))
    root = resolve_root(ftp)
    print("ux0: is at %r" % root)

    if args.action == "ls":
        for line in listdir(ftp, "%s/%s" % (root, args.path)):
            print("  ", line)

    elif args.action == "push":
        if args.vpk:
            vpk = os.path.join(ROOT, "dist", "m0-supercat.vpk")
            upload(ftp, vpk, root + "/data")
            print("now install it from VitaShell (the whole vpk).")
        else:
            eboot = os.path.join(ROOT, "m0", "eboot.bin")
            appdir = "%s/app/%s" % (root, TITLE_ID)
            print("target:", appdir)
            upload(ftp, eboot, appdir, "eboot.bin")

    elif args.action == "pull":
        os.makedirs(LOCAL_DATA, exist_ok=True)
        try:
            download(ftp, root + "/data/soloader.log", os.path.join(LOCAL_DATA, "soloader.log"))
        except ftplib.error_perm as e:
            print("soloader.log not fetched:", e)
        # newest core dump
        try:
            lines = listdir(ftp, root + "/data")
            dumps = sorted(l.split()[-1] for l in lines if "psp2core" in l)
            if dumps:
                name = dumps[-1]
                download(ftp, root + "/data/" + name, os.path.join(LOCAL_DATA, name))
            else:
                print("no psp2core dump found")
        except ftplib.error_perm as e:
            print("listing dumps failed:", e)

    elif args.action == "watch":
        # wait until soloader.log stops growing, then pull everything
        last_size, stable = -1, 0
        while True:
            try:
                size = ftp.size(root + "/data/soloader.log")
            except ftplib.error_perm:
                size = None
            if size == last_size:
                stable += 1
                if stable >= 3:
                    print("log stopped growing at %s bytes" % size)
                    break
            else:
                stable = 0
                last_size = size
                print("log size:", size)
            time.sleep(5)
        main_pull = ["pull", "--host", args.host, "--port", str(args.port)]
        print("run: python m0/vita_ftp.py " + " ".join(main_pull))


if __name__ == "__main__":
    main()
