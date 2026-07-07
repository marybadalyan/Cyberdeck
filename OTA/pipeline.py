"""
OTA Pipeline — Spotify → YouTube → download
-------------------------------------------
One script that does the whole thing:
  1. Parse your Spotify playlists          → spotify_playlists.csv
  2. Find each track on YouTube            → playlists/<name>/tracks.csv
  3. Download mp3 + thumbnail for each      → playlists/<name>/*.mp3, *.jpg
                                           → playlists/<name>/mapping.json

Usage:
    python pipeline.py                 # all playlists
    python pipeline.py <playlist>      # one playlist only
    python pipeline.py --no-export     # skip Spotify, reuse existing CSV

The first run opens a browser for Spotify login; the token is cached in
.spotify_token_cache so later runs (and the bot) are non-interactive.
"""

import csv
import json
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import webbrowser
from http.server import BaseHTTPRequestHandler, HTTPServer
from urllib.parse import parse_qs, urlparse

import spotipy
from spotipy.oauth2 import SpotifyOAuth

HERE = os.path.dirname(os.path.abspath(__file__))

# ── Config ─────────────────────────────────────────────────────────────────
CLIENT_ID     = "750d57379bb446a7b77facffbd74e146"
CLIENT_SECRET = "6e2e54ea11da4992900c553663609ce4"
AUTH_PORT     = 5000
REDIRECT_URI  = f"http://127.0.0.1:{AUTH_PORT}/callback"

CSV_FILE   = os.path.join(HERE, "spotify_playlists.csv")
OUTPUT_DIR = os.path.join(HERE, "playlists")
BITRATE    = "128K"
IMG_W      = 128
IMG_H      = 48
# ─────────────────────────────────────────────────────────────────────────────


# ── generic helpers ──────────────────────────────────────────────────────────

def safe_name(artist, song):
    name = f"{artist} - {song}"
    return "".join(c if c not in r'\/:*?"<>|' else "_" for c in name)


def read_csv():
    if not os.path.exists(CSV_FILE):
        return []
    with open(CSV_FILE, newline="", encoding="utf-8") as f:
        return list(csv.DictReader(f))


def write_csv(rows):
    with open(CSV_FILE, "w", newline="", encoding="utf-8") as f:
        writer = csv.DictWriter(f, fieldnames=["Playlist", "Artist", "Song"])
        writer.writeheader()
        writer.writerows(rows)


def load_tracks(folder):
    tracks_file = os.path.join(folder, "tracks.csv")
    if not os.path.exists(tracks_file):
        return []
    with open(tracks_file, newline="", encoding="utf-8") as f:
        return list(csv.DictReader(f))


def save_tracks(folder, rows):
    os.makedirs(folder, exist_ok=True)
    with open(os.path.join(folder, "tracks.csv"), "w", newline="", encoding="utf-8") as f:
        writer = csv.DictWriter(f, fieldnames=["Artist", "Song", "YouTube URL"])
        writer.writeheader()
        writer.writerows(rows)


def update_mapping(folder):
    """(Re)write mapping.json from tracks.csv — only rows with a URL are listed."""
    mapping = [
        {"mp3": safe_name(r["Artist"], r["Song"]) + ".mp3",
         "jpg": safe_name(r["Artist"], r["Song"]) + ".jpg",
         "artist": r["Artist"], "song": r["Song"]}
        for r in load_tracks(folder)
        if r.get("YouTube URL", "").startswith("https://")
    ]
    with open(os.path.join(folder, "mapping.json"), "w", encoding="utf-8") as f:
        json.dump(mapping, f, indent=2, ensure_ascii=False)


# ── YouTube search + download ─────────────────────────────────────────────────

def youtube_search(artist, song):
    result = subprocess.run(
        ["yt-dlp", "--no-download", "--print", "webpage_url", f"ytsearch1:{artist} {song}"],
        capture_output=True, text=True,
    )
    url = result.stdout.strip()
    return url if url.startswith("https://") else None


def fetch_track(url, dest_mp3, dest_jpg):
    with tempfile.TemporaryDirectory() as tmp:
        r = subprocess.run([
            "yt-dlp", "-x", "--audio-format", "mp3", "--audio-quality", BITRATE,
            "--postprocessor-args", "ffmpeg:-ar 44100",
            "--write-thumbnail", "--convert-thumbnails", "jpg",
            "-o", os.path.join(tmp, "track.%(ext)s"),
            url,
        ], capture_output=True, text=True)
        if r.returncode != 0:
            raise RuntimeError(r.stderr.strip().splitlines()[-1] if r.stderr else "yt-dlp failed")

        shutil.copy(os.path.join(tmp, "track.mp3"), dest_mp3)

        thumb = os.path.join(tmp, "track.jpg")
        if not os.path.exists(thumb):
            thumb = os.path.join(tmp, "track.webp")

        r = subprocess.run([
            "ffmpeg", "-y", "-i", thumb,
            "-vf", f"scale={IMG_W}:{IMG_H}:force_original_aspect_ratio=decrease",
            dest_jpg,
        ], capture_output=True, text=True)
        if r.returncode != 0:
            raise RuntimeError(r.stderr.strip().splitlines()[-1] if r.stderr else "ffmpeg failed")


def search_and_download(playlist, artist, song, log=print):
    """Search YouTube, download mp3+jpg, and update tracks.csv / mapping.json.

    Returns the YouTube URL, or raises on failure.
    """
    folder = os.path.join(OUTPUT_DIR, playlist)
    os.makedirs(folder, exist_ok=True)

    name = safe_name(artist, song)
    dest_mp3 = os.path.join(folder, name + ".mp3")
    dest_jpg = os.path.join(folder, name + ".jpg")

    tracks = load_tracks(folder)
    key = (artist, song)
    existing = {(r["Artist"], r["Song"]): r.get("YouTube URL", "").strip() for r in tracks}

    # reuse a URL already set (manually or by a previous run) instead of re-searching
    url = existing.get(key) if (existing.get(key) or "").startswith("https://") else None
    if not url:
        url = youtube_search(artist, song)
        if not url:
            raise RuntimeError("No YouTube result found")

    if not (os.path.exists(dest_mp3) and os.path.exists(dest_jpg)):
        fetch_track(url, dest_mp3, dest_jpg)

    # upsert the row, then rewrite tracks.csv + mapping.json
    if key in existing:
        for r in tracks:
            if (r["Artist"], r["Song"]) == key:
                r["YouTube URL"] = url
    else:
        tracks.append({"Artist": artist, "Song": song, "YouTube URL": url})
    save_tracks(folder, tracks)
    update_mapping(folder)
    return url


# ── Spotify export ─────────────────────────────────────────────────────────────

_auth_code = {"value": None}
_server = None


class _CallbackHandler(BaseHTTPRequestHandler):
    def do_GET(self):
        params = parse_qs(urlparse(self.path).query)
        if "code" in params:
            _auth_code["value"] = params["code"][0]
            body = b"<h2>&#x2705; Authenticated! You can close this tab.</h2>"
            self.send_response(200)
        else:
            body = b"<h2>&#x274C; No code received. Try again.</h2>"
            self.send_response(400)
        self.send_header("Content-Type", "text/html")
        self.end_headers()
        self.wfile.write(body)
        threading.Thread(target=_server.shutdown).start()

    def log_message(self, *args):
        pass


def _get_all_items(sp, result):
    items = list(result["items"])
    while result["next"]:
        result = sp.next(result)
        items.extend(result["items"])
    return items


def _fetch_playlists(sp):
    me = sp.current_user()["id"]
    result = sp.current_user_playlists(limit=50)
    # Only playlists you own — followed/editorial ones aren't readable in
    # Development mode and aren't really "yours" anyway.
    return [
        (p["name"], p["id"])
        for p in _get_all_items(sp, result)
        if p and (p.get("owner") or {}).get("id") == me
    ]


def _fetch_tracks(sp, playlist_id):
    result = sp.playlist_tracks(playlist_id, limit=100)
    tracks = []
    for item in _get_all_items(sp, result):
        track = item.get("track") or item.get("item")
        if not track or item.get("is_local") or track.get("is_local"):
            continue
        artists = ", ".join(a["name"] for a in track.get("artists", []))
        tracks.append((artists, track.get("name", "Unknown")))
    return tracks


def _spotify_client():
    global _server
    auth_manager = SpotifyOAuth(
        client_id=CLIENT_ID,
        client_secret=CLIENT_SECRET,
        redirect_uri=REDIRECT_URI,
        scope="playlist-read-private playlist-read-collaborative",
        cache_path=os.path.join(HERE, ".spotify_token_cache"),
        open_browser=False,
    )

    # Reuse a cached token (spotipy auto-refreshes) so login happens only once.
    if not auth_manager.cache_handler.get_cached_token():
        _server = HTTPServer(("0.0.0.0", AUTH_PORT), _CallbackHandler)
        threading.Thread(target=_server.serve_forever, daemon=True).start()
        webbrowser.open(auth_manager.get_authorize_url())
        print(f"🌐  Opening Spotify login… (callback on port {AUTH_PORT})")
        for _ in range(60):
            if _auth_code["value"]:
                break
            time.sleep(1)
        else:
            raise RuntimeError("Spotify login timed out (check the redirect URI).")
        auth_manager.get_access_token(_auth_code["value"], as_dict=False)

    return spotipy.Spotify(auth_manager=auth_manager)


def export_spotify(filter_playlist=".", log=print):
    """Fetch playlists from Spotify and write spotify_playlists.csv."""
    log("Authenticating with Spotify…")
    sp = _spotify_client()

    all_playlists = _fetch_playlists(sp)
    log(f"Found {len(all_playlists)} playlist(s).")

    if filter_playlist != ".":
        playlists = [(n, i) for n, i in all_playlists if n == filter_playlist]
        if not playlists:
            raise RuntimeError(f"Playlist '{filter_playlist}' not found on Spotify.")
        # merge: keep other playlists' rows already in the CSV
        existing_rows = [r for r in read_csv() if r["Playlist"] != filter_playlist]
    else:
        playlists = all_playlists
        existing_rows = []

    rows = list(existing_rows)
    skipped = []
    for name, pid in playlists:
        log(f"  ▸ {name}")
        try:
            for artist, song in _fetch_tracks(sp, pid):
                rows.append({"Playlist": name, "Artist": artist, "Song": song})
        except spotipy.SpotifyException as e:
            log(f"     ⚠️  Skipped (HTTP {e.http_status}) — not readable via the API.")
            skipped.append(name)

    write_csv(rows)
    log(f"✅  Exported {len(rows) - len(existing_rows)} track(s) → {os.path.basename(CSV_FILE)}")
    if skipped:
        log(f"⚠️  Skipped {len(skipped)} playlist(s) Spotify won't share via the API.")


# ── full pipeline ───────────────────────────────────────────────────────────

def sync(filter_playlist=".", log=print, export=True):
    """Export Spotify (optional) → search YouTube → download every new track."""
    if export:
        export_spotify(filter_playlist, log)

    # group CSV rows by playlist
    playlists = {}
    for row in read_csv():
        pl = row["Playlist"].strip()
        if filter_playlist != "." and pl != filter_playlist:
            continue
        playlists.setdefault(pl, []).append((row["Artist"].strip(), row["Song"].strip()))

    if not playlists:
        log(f"No tracks to process for '{filter_playlist}'.")
        return

    for playlist, tracks in playlists.items():
        log(f"=== {playlist} ===")
        for artist, song in tracks:
            folder = os.path.join(OUTPUT_DIR, playlist)
            name = safe_name(artist, song)
            if (os.path.exists(os.path.join(folder, name + ".mp3"))
                    and os.path.exists(os.path.join(folder, name + ".jpg"))):
                log(f"  [skip]     {artist} - {song}  (already downloaded)")
                continue
            log(f"  [download] {artist} - {song} …")
            try:
                url = search_and_download(playlist, artist, song, log=log)
                log(f"             done → {url}")
            except Exception as e:
                log(f"             FAILED: {e}")
        # ensure mapping.json exists even if every track was skipped
        update_mapping(os.path.join(OUTPUT_DIR, playlist))

    log("Done.")


def main():
    args = [a for a in sys.argv[1:]]
    export = "--no-export" not in args
    args = [a for a in args if a != "--no-export"]
    filter_playlist = args[0] if args else "."

    os.makedirs(OUTPUT_DIR, exist_ok=True)
    sync(filter_playlist, log=print, export=export)


if __name__ == "__main__":
    main()