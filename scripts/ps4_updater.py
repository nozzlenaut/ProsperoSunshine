#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Windows-friendly, LAN-only installer for the experimental PS4 host.

The PS4 needs GoldHEN's ELF loader. No GitHub token, FTP, USB, or console
Internet access is needed. Download and verify before stopping the old host.
"""
import hashlib
import ipaddress
import json
import queue
import re
import socket
import threading
import time
from pathlib import Path
from urllib import error, request
from urllib.parse import urlsplit

REPO = "nozzlenaut/ProsperoSunshine"
RELEASES = f"https://api.github.com/repos/{REPO}/releases"
TAG = re.compile(r"ps4-14\.02-build-(\d+)-(\d+)")
ELF_NAME = "prospero_sunshine_ps4.elf"
MAX_ELF = 64 * 1024 * 1024
PORTS = (47984, 47989, 47990)
HEADERS = {"User-Agent": "ProsperoSunshine-PS4-Updater/1", "Accept": "application/vnd.github+json"}


class UpdateError(Exception):
    pass


class GitHubRedirect(request.HTTPRedirectHandler):
    """Keep GitHub's HTTPS downloads on GitHub-controlled asset hosts."""
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        parsed = urlsplit(newurl)
        if parsed.scheme != "https" or parsed.hostname not in {
            "github.com", "api.github.com", "release-assets.githubusercontent.com",
            "objects.githubusercontent.com", "github-releases.githubusercontent.com",
        } or parsed.username or parsed.password or parsed.port not in (None, 443):
            raise UpdateError("GitHub returned an unexpected download redirect.")
        return super().redirect_request(req, fp, code, msg, headers, newurl)


class NoRedirect(request.HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        raise UpdateError("Unexpected redirect from the console.")


github = request.build_opener(GitHubRedirect())
# Never send LAN requests through a proxy configured for Internet access.
local = request.build_opener(request.ProxyHandler({}), NoRedirect())


def read_limited(opener, url, limit, headers=None, method="GET", timeout=20):
    req = request.Request(url, headers=headers or {}, method=method)
    with opener.open(req, timeout=timeout) as response:
        data = response.read(limit + 1)
    if len(data) > limit:
        raise UpdateError("Response exceeded the expected size limit.")
    return data


def select_release(releases, build_number=None):
    """Select by build number/attempt, never GitHub's PS5/default release."""
    candidates = []
    for release in releases:
        match = TAG.fullmatch(release.get("tag_name", ""))
        commit = release.get("target_commitish", "")
        if (not match or release.get("draft") or not release.get("prerelease")
                or not re.fullmatch(r"[0-9a-f]{40}", commit)):
            continue
        if build_number is not None and int(match.group(1)) != build_number:
            continue
        assets = {a.get("name"): a for a in release.get("assets", [])
                  if a.get("state") == "uploaded"}
        if ELF_NAME not in assets or "SHA256SUMS" not in assets:
            continue
        candidates.append((tuple(map(int, match.groups())), release, assets))
    if not candidates:
        if build_number is not None:
            raise UpdateError(f"No published PS4 experimental build #{build_number} found.")
        raise UpdateError("No published PS4 experimental builds found yet.")
    _, release, assets = max(candidates, key=lambda item: item[0])
    return release, assets


def latest_release(build_number=None):
    # The release list also includes prereleases, unlike /releases/latest.
    releases = json.loads(read_limited(github, RELEASES + "?per_page=100", 8 * 1024 * 1024, HEADERS))
    if not isinstance(releases, list):
        raise UpdateError("Unexpected GitHub release response.")
    return select_release(releases, build_number)


def download_asset(release, assets, name, limit):
    asset = assets[name]
    # Use the validated tag and a fixed file name, not an arbitrary URL supplied by metadata.
    url = f"https://github.com/{REPO}/releases/download/{release['tag_name']}/{name}"
    size = asset.get("size")
    if not isinstance(size, int) or not 0 < size <= limit:
        raise UpdateError(f"Unexpected size for {name}.")
    data = read_limited(github, url, limit, {"User-Agent": HEADERS["User-Agent"]})
    if len(data) != size:
        raise UpdateError(f"Incomplete download: {name}.")
    digest = asset.get("digest")
    if digest and digest != "sha256:" + hashlib.sha256(data).hexdigest():
        raise UpdateError(f"GitHub asset digest did not match: {name}.")
    return data


def verify_elf(data, sums):
    # The release checksum covers the exact ELF we're sending. Reject other
    # filenames and non-64-bit little-endian x86-64 ELF data as a second check.
    fields = sums.decode("ascii").strip().split()
    if (len(fields) != 2 or fields[1].lstrip("*") != ELF_NAME
            or not re.fullmatch(r"[0-9a-fA-F]{64}", fields[0])):
        raise UpdateError("Invalid release checksum file.")
    if hashlib.sha256(data).hexdigest() != fields[0].lower():
        raise UpdateError("SHA-256 mismatch. Nothing was sent to the PS4.")
    if len(data) < 64 or data[:7] != b"\x7fELF\x02\x01\x01" or data[18:20] != b"\x3e\x00":
        raise UpdateError("The downloaded file is not a compatible x86-64 ELF.")


def console_ip(value):
    try:
        addr = ipaddress.IPv4Address(value.strip())
    except ValueError as exc:
        raise UpdateError("Enter the PS4's IPv4 address (such as 192.168.1.100).") from exc
    # Require an RFC1918 home-network address; never target the Internet.
    if not any(addr in ipaddress.IPv4Network(net) for net in
               ("10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16")):
        raise UpdateError("Enter a private LAN address for the PS4.")
    return str(addr)


def port_open(host, port):
    try:
        with socket.create_connection((host, port), timeout=2):
            return True
    except ConnectionRefusedError:
        return False
    except TimeoutError:
        # Some PS4 network configurations silently drop closed-port probes.
        # A timeout is UNKNOWN, not closed: require an acknowledged stop or
        # explicit local verification before sending another payload.
        return None
    except OSError as exc:
        raise OSError(f"Could not check port {port}: {exc}") from exc


def host_ports(host):
    return tuple(port_open(host, p) for p in PORTS)


def describe_ports(ports):
    labels = {True: "open", False: "refused", None: "timed out"}
    return "PS4 ports: " + ", ".join(f"{port}: {labels[state]}" for port, state in zip(PORTS, ports))


def stopped_ports(ports, allow_unknown=False):
    return not any(ports) and (allow_unknown or None not in ports)


def api(host, path, method="GET"):
    url = f"http://{host}:47990/api/{path}"
    return json.loads(read_limited(local, url, 128 * 1024, method=method, timeout=5))


def status(host):
    try:
        result = api(host, "status")
    except error.HTTPError as exc:
        # Older builds don't implement /api/status.
        if exc.code in (400, 404, 405):
            return None
        raise
    except json.JSONDecodeError:
        return None
    return result if isinstance(result, dict) else None


def wait_stopped(host, timeout=40, allow_unknown=False):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        if stopped_ports(host_ports(host), allow_unknown):
            # Closed listeners alone don't prove the old process exited.
            # The PS4 host's shutdown watchdog is 10 s; wait beyond it before
            # sending another payload, even after a manual stop.
            time.sleep(12)
            if stopped_ports(host_ports(host), allow_unknown):
                return
        time.sleep(1)
    raise UpdateError("Old host did not stop. Restart the PS4 before retrying.")


def send_payload(host, data):
    # Do not probe the loader with an empty connection: it treats each
    # connection as a payload. This is the standard GoldHEN TCP transfer.
    with socket.create_connection((host, 9090), timeout=10) as sock:
        sock.settimeout(60)
        sock.sendall(data)


def wait_started(host, commit, timeout=60):
    deadline = time.monotonic() + timeout
    first_game_ports = None
    while time.monotonic() < deadline:
        try:
            https, http, pairing = host_ports(host)
            if pairing:
                info = status(host)
                if not info or info.get("commit") != commit[:8]:
                    raise UpdateError("Host is online, but its reported build is not the expected build.")
                # A matching build ID confirms startup even when a firewall
                # filters one of the separate GameStream ports.
                return True
            if https and http:
                # The pairing thread may bind slightly later. Wait before
                # treating it as a console-only page, and never claim a verified
                # build when only the game-stream listeners are reachable.
                first_game_ports = first_game_ports or time.monotonic()
                if time.monotonic() - first_game_ports >= 10:
                    return False
            else:
                first_game_ports = None
        except (OSError, error.URLError):
            pass
        time.sleep(1)
    raise UpdateError("Payload sent, but the host could not be verified. Check the PS4 and Moonlight before retrying.")


def update(host, report, confirm_stopped=lambda: False, force_restart=False, build_number=None):
    host = console_ip(host)
    report("Checking GitHub for a successful PS4 build…")
    release, assets = latest_release(build_number)
    commit = release["target_commitish"]
    tag = release["tag_name"]
    report(f"Found {tag} ({commit[:8]}).")
    report("Checking the PS4 host…")
    ports = host_ports(host)
    report(describe_ports(ports))
    if ports[2]:
        info = status(host)
        if info and info.get("commit") == commit[:8]:
            if not force_restart:
                report("Already running the selected build. Nothing to update.")
                return
            report("Restart requested; reloading the current build.")
    elif any(ports):
        raise UpdateError("The host is running, but its pairing page is console-only or unreachable. "
                          "Stop it in the PS4 browser at http://127.0.0.1:47990, "
                          "then click Update / Start again. To enable remote stopping, see the README's pin_lan option.")

    report("Downloading and verifying the ELF…")
    sums = download_asset(release, assets, "SHA256SUMS", 4096)
    data = download_asset(release, assets, ELF_NAME, MAX_ELF)
    verify_elf(data, sums)
    # Save the verified build locally, even if the console is unreachable later.
    cache = Path.home() / "ProsperoSunshine" / "builds" / tag
    cache.mkdir(parents=True, exist_ok=True)
    (cache / ELF_NAME).write_bytes(data)
    (cache / "SHA256SUMS").write_bytes(sums)

    # Recheck after download. Don't stop anything until the replacement is verified.
    ports = host_ports(host)
    report(describe_ports(ports))
    allow_unknown = False
    if any(ports):
        if not ports[2]:
            raise UpdateError("The host is running with a console-only or unreachable pairing page. Stop it on the PS4 and retry.")
        # Identify the pairing page before calling its destructive endpoint.
        pending = api(host, "pairings")
        if not isinstance(pending, list):
            raise UpdateError("The PS4 pairing page did not return the expected response.")
        report("Stopping the old host (any stream will end)…")
        result = api(host, "quit", "POST")
        if not isinstance(result, dict) or result.get("ok") is not True:
            raise UpdateError("The old host did not accept the stop request.")
        # An acknowledged shutdown plus the watchdog delay is sufficient to
        # tolerate filtered ports, but any open listener still blocks loading.
        allow_unknown = True
    elif None in ports:
        report("No host ports responded; some timed out. Confirm Sunshine is stopped on the console.")
        if not confirm_stopped():
            raise UpdateError("Host state could not be confirmed. Nothing was sent to the PS4.")
        allow_unknown = True
    report("Waiting for the old host to be fully stopped…")
    wait_stopped(host, allow_unknown=allow_unknown)
    report("Sending the verified payload to GoldHEN on port 9090…")
    try:
        send_payload(host, data)
    except OSError as exc:
        raise UpdateError(f"GoldHEN BinLoader on port 9090: {exc}. Make sure BinLoader is enabled; "
                          "check whether the host started before retrying.") from exc
    report("Waiting for the PS4 host to start…")
    verified = wait_started(host, commit)
    if verified:
        report(f"Success! {tag} is running and its commit was verified. Test streaming in Moonlight.")
    else:
        report("Host ports are online. The pairing page is console-only, so the build ID "
               "could not be verified remotely. Check Moonlight or the PS4 pairing page.")


def gui():
    # Import here so the updater's core can be tested headless in CI.
    import tkinter as tk
    from tkinter import ttk, messagebox
    root = tk.Tk()
    root.title("ProsperoSunshine – PS4 updater 1.2")
    root.geometry("620x490")
    root.minsize(480, 320)
    frame = ttk.Frame(root, padding=18)
    frame.pack(fill="both", expand=True)
    ttk.Label(frame, text="PS4 updater", font=("Segoe UI", 20, "bold")).pack(anchor="w")
    ttk.Label(frame, text="GoldHEN and BinLoader must be enabled. Updates end active streams.",
              wraplength=510).pack(anchor="w", pady=(5, 15))
    ttk.Label(frame, text="PS4 IP address").pack(anchor="w")
    ip = ttk.Entry(frame)
    ip.pack(fill="x", pady=(4, 12))
    ttk.Label(frame, text="Build number (blank = latest; enter an older number to roll back)").pack(anchor="w")
    build_entry = ttk.Entry(frame)
    build_entry.pack(fill="x", pady=(4, 12))
    restart_requested = tk.BooleanVar(value=False)
    restart_box = ttk.Checkbutton(frame, text="Restart even when up to date (apply new bitrate)",
                                  variable=restart_requested)
    restart_box.pack(anchor="w", pady=(0, 8))
    settings = Path.home() / "ProsperoSunshine" / "console.txt"
    try:
        ip.insert(0, console_ip(settings.read_text()))
    except (OSError, UpdateError):
        pass
    messages = queue.Queue()
    log = tk.Text(frame, height=7, wrap="word", state="disabled")
    busy = False

    def append(line):
        log.configure(state="normal")
        log.insert("end", line + "\n")
        log.see("end")
        log.configure(state="disabled")

    def confirm_stopped():
        # Worker waits for the main Tk thread to show the dialog. Never call Tk
        # widgets directly from the download/network thread.
        answer = []
        done = threading.Event()
        messages.put(("confirm", (answer, done)))
        done.wait()
        return bool(answer and answer[0])

    def worker(host, force_restart, build_number):
        try:
            update(host, lambda line: messages.put(("line", line)), confirm_stopped, force_restart, build_number)
        except Exception as exc:
            messages.put(("line", f"Update stopped: {exc}"))
        finally:
            messages.put(("done", None))

    def start():
        nonlocal busy
        try:
            host = console_ip(ip.get())
        except UpdateError as exc:
            messagebox.showerror("PS4 updater", str(exc))
            return
        build_text = build_entry.get().strip()
        if build_text and not re.fullmatch(r"[1-9][0-9]{0,8}", build_text):
            messagebox.showerror("PS4 updater", "Enter a valid build number, or leave it blank for the latest.")
            return
        build_number = int(build_text) if build_text else None
        target = f"experimental PS4 build #{build_number}" if build_number else "the latest experimental PS4 build"
        if not messagebox.askokcancel("Update / Start", f"Install {target}? This may interrupt streaming."):
            return
        try:
            settings.parent.mkdir(parents=True, exist_ok=True)
            settings.write_text(host)
        except OSError:
            pass
        busy = True
        button.configure(state="disabled")
        ip.configure(state="disabled")
        restart_box.configure(state="disabled")
        build_entry.configure(state="disabled")
        threading.Thread(target=worker, args=(host, restart_requested.get(), build_number), daemon=True).start()

    def poll():
        nonlocal busy
        while not messages.empty():
            kind, message = messages.get_nowait()
            if kind == "line":
                append(message)
            elif kind == "confirm":
                answer, done = message
                try:
                    answer.append(messagebox.askyesno(
                        "Confirm Sunshine is stopped",
                        "Some PS4 ports timed out. The updater cannot tell whether the host is stopped.\n\n"
                        "On the PS4, open http://127.0.0.1:47990 and stop the host if the page loads. "
                        "Also check that Moonlight cannot connect.\n\n"
                        "Have you verified Sunshine is not running? Only choose Yes if it is stopped.",
                        default="no"))
                finally:
                    done.set()
            else:
                busy = False
                button.configure(state="normal")
                ip.configure(state="normal")
                restart_box.configure(state="normal")
                build_entry.configure(state="normal")
        root.after(100, poll)

    def close():
        if busy:
            messagebox.showinfo("PS4 updater", "Please wait until the current update finishes.")
        else:
            root.destroy()

    button = ttk.Button(frame, text="Update / Start", command=start)
    button.pack(anchor="w", pady=(0, 12))
    log.pack(fill="both", expand=True)
    append("Ready. Enter your console's IP address.")
    root.protocol("WM_DELETE_WINDOW", close)
    root.after(100, poll)
    root.mainloop()


if __name__ == "__main__":
    gui()
