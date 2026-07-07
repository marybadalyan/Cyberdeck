"""
OTA Music Bot (Telegram)
------------------------
Second half of the OTA setup — drives pipeline.py over Telegram and serves the
downloaded files to the ESP32 over HTTP.

    /add <playlist> | <artist> | <song>   add & download one track
    /sync [playlist]                       re-export Spotify + download new tracks
    /list [playlist]                       list playlists, or tracks in one
    /status                                downloaded/total per playlist

Run pipeline.py once from a terminal first so the Spotify login is cached.
"""

import asyncio
import os
import socket
import threading
from functools import partial
from http.server import HTTPServer, SimpleHTTPRequestHandler

from telegram import Update
from telegram.ext import ApplicationBuilder, CommandHandler, ContextTypes

import pipeline
from pipeline import (
    CSV_FILE,
    OUTPUT_DIR,
    load_tracks,
    read_csv,
    safe_name,
    search_and_download,
    write_csv,
)

TOKEN = "8719578177:AAHmo-pOzGVEx5-nKAmos6OfeLJCJaxAJyI"
HTTP_PORT = 8080


# ── file server (for the ESP32) ──────────────────────────────────────────────

def get_local_ip():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(("8.8.8.8", 80))
        return s.getsockname()[0]
    finally:
        s.close()


def start_file_server():
    handler = partial(SimpleHTTPRequestHandler, directory=os.path.dirname(os.path.abspath(__file__)))
    server = HTTPServer(("0.0.0.0", HTTP_PORT), handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server


# ── commands ─────────────────────────────────────────────────────────────────

async def cmd_start(update: Update, ctx: ContextTypes.DEFAULT_TYPE):
    await update.message.reply_text(
        "OTA Music Bot\n\n"
        "/add <playlist> | <artist> | <song> — add & download a track\n"
        "/sync — re-export Spotify and download new tracks\n"
        "/sync <playlist> — sync one playlist only\n"
        "/list — show all playlists\n"
        "/list <playlist> — show tracks in a playlist\n"
        "/status — show all playlists and track counts"
    )


async def cmd_add(update: Update, ctx: ContextTypes.DEFAULT_TYPE):
    parts = [p.strip() for p in " ".join(ctx.args).split("|")]
    if len(parts) != 3:
        await update.message.reply_text("Usage: /add <playlist> | <artist> | <song>")
        return

    playlist, artist, song = parts
    await update.message.reply_text(f"Searching YouTube for {artist} - {song}...")

    # add to master CSV if not already there
    rows = read_csv()
    if not any(r["Playlist"] == playlist and r["Artist"] == artist and r["Song"] == song for r in rows):
        rows.append({"Playlist": playlist, "Artist": artist, "Song": song})
        write_csv(rows)

    try:
        url = await asyncio.to_thread(search_and_download, playlist, artist, song)
        await update.message.reply_text(f"Done!\n{artist} - {song}\n{url}")
    except Exception as e:
        await update.message.reply_text(f"Failed: {e}")


async def cmd_sync(update: Update, ctx: ContextTypes.DEFAULT_TYPE):
    playlist = " ".join(ctx.args).strip() or "."
    await update.message.reply_text(f"Syncing {'all playlists' if playlist == '.' else playlist}…")

    lines = []
    try:
        # pipeline.sync is blocking (yt-dlp/ffmpeg) — run it off the event loop
        await asyncio.to_thread(pipeline.sync, playlist, lines.append, True)
    except Exception as e:
        await update.message.reply_text(f"Sync failed: {e}")
        return

    out = "\n".join(lines).strip()
    await update.message.reply_text(out[-3500:] if out else "Sync complete.")


async def cmd_list(update: Update, ctx: ContextTypes.DEFAULT_TYPE):
    playlist = " ".join(ctx.args).strip()

    if not playlist or playlist == ".":
        playlists = sorted(os.listdir(OUTPUT_DIR)) if os.path.isdir(OUTPUT_DIR) else []
        if not playlists:
            await update.message.reply_text("No playlists found.")
            return
        await update.message.reply_text(
            "*Playlists:*\n" + "\n".join(f"• {p}" for p in playlists), parse_mode="Markdown"
        )
        return

    tracks = load_tracks(os.path.join(OUTPUT_DIR, playlist))
    if not tracks:
        await update.message.reply_text(f"No tracks found for playlist '{playlist}'")
        return
    lines = [f"{i+1}. {r['Artist']} - {r['Song']}" for i, r in enumerate(tracks)]
    await update.message.reply_text(f"*{playlist}*\n" + "\n".join(lines), parse_mode="Markdown")


async def cmd_status(update: Update, ctx: ContextTypes.DEFAULT_TYPE):
    if not os.path.isdir(OUTPUT_DIR):
        await update.message.reply_text("No playlists found.")
        return

    lines = []
    for playlist in sorted(os.listdir(OUTPUT_DIR)):
        folder = os.path.join(OUTPUT_DIR, playlist)
        tracks = load_tracks(folder)
        downloaded = sum(
            1 for r in tracks
            if os.path.exists(os.path.join(folder, safe_name(r["Artist"], r["Song"]) + ".mp3"))
        )
        lines.append(f"{playlist}: {downloaded}/{len(tracks)} tracks")

    await update.message.reply_text("\n".join(lines) if lines else "No playlists found.")


# ── main ─────────────────────────────────────────────────────────────────────

if __name__ == "__main__":
    os.makedirs(OUTPUT_DIR, exist_ok=True)
    start_file_server()
    ip = get_local_ip()
    print(f"File server running → http://{ip}:{HTTP_PORT}/playlists/")
    print(f"ESP32 base URL:       http://{ip}:{HTTP_PORT}/playlists/<playlist>/")

    app = ApplicationBuilder().token(TOKEN).build()
    app.add_handler(CommandHandler("start", cmd_start))
    app.add_handler(CommandHandler("add", cmd_add))
    app.add_handler(CommandHandler("sync", cmd_sync))
    app.add_handler(CommandHandler("list", cmd_list))
    app.add_handler(CommandHandler("status", cmd_status))
    print("Bot running...")
    app.run_polling()