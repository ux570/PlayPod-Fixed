<p align="center"><img src="docs/banner.png" alt="Play Pod: SMB Music Player for PS5"></p>

# Play Pod

Play Pod is a music player for jailbroken PS5 consoles. It streams music from a shared folder on your PC or NAS, opens on top of whatever is on screen, and can be controlled from your phone.

> **Beta.** Tested on one PS5 on firmware **13.60**. Other firmware versions are untested.

## Features

### Music
- **Plays from a network share (SMB):** a Windows PC, Mac or NAS. Nothing is copied to the PS5.
- **Also plays from the PS5 and USB drives**, with Tracks, Artists, Albums and Playlists (`.m3u`) views.
- **MP3, FLAC and WAV** everywhere, and **OGG** from the PS5 or USB.
- **Keeps playing in the background** when the card is closed.
- Shuffle, repeat all, repeat one, and a music volume of its own.

### On the TV
- **Hold L3 + R3** to open the player.
- **Cover art** from the song file or its folder, and picture thumbnails for folders.
- **Live spectrum visualizer.**
- **Time-synced lyrics:** press R1 and the cover flips over to show them. They come from an `.lrc` file next to the song, or from [LRCLIB](https://lrclib.net).
- **Set up from the couch:** enter your network share's details with the controller.
- **Made for large libraries:** jump to any letter, or page through the list with L1 and R1.

### On your phone
- **Scan the QR code** in the player and your phone becomes the remote. There is no app to install.
- Play, pause, skip, seek, volume, shuffle and repeat.
- **Browse and search** your music, then play it on the PS5.
- Cover art, with lyrics a tap away.
- Only phones that have scanned the code can control the player.

## Controls

| Button | In the player | In a list |
| --- | --- | --- |
| **L3 + R3** (hold) | Open or close Play Pod | Open or close Play Pod |
| **Up / Down** | Move between rows | Move through the list |
| **Left / Right** | Move along the buttons, or change a setting | Change letter or page |
| **Cross** | Select | Open or play |
| **Circle** | Close | Back one level |
| **Square** | Back to the cover, if lyrics are showing | Back to the player |
| **L1** | – | Previous page |
| **R1** | Show or hide lyrics | Next page |

## Install

You need a jailbroken PS5 with an **ELF loader on port 9021**.

1. Download **`playpod.elf`** from this repository's Releases page.
2. Put it wherever your payload launcher looks for payloads on the PS5, and launch it there. You can also send it from a PC to port 9021 at your PS5's IP address (like `192.x.x.x`) with any payload sender.
3. When the PS5 says **Play Pod is ready**, hold **L3 + R3**.

Launch `playpod.elf` again whenever the PS5 restarts. If your payload launcher can start payloads automatically, add it there. To update, restart the PS5 and launch the new version.

### Connect to your music

Open Play Pod, press **Up** to the top row, then **Left** twice to **Settings**, and press **Cross**. Fill these in with your controller, then choose **Save and connect**:

| Setting | What to enter |
| --- | --- |
| **PC or NAS address** | Its IP address, like `192.x.x.x` |
| **Shared folder name** | The name it's shared under, like `music` |
| **User name**, **Password** | Your sign-in for the PC or NAS. `Guest` with no password works if the share allows it |

Play Pod tells you whether it connected. The password is stored as plain text on the PS5, so an account made just for music is safest. Play Pod only reads from the share.

You can also edit `/user/data/vintendo-music/music.conf` on the PS5. See [music.conf.example](music.conf.example).

### Music on the PS5 or USB

- On the PS5: `/data/vintendo-music/library`
- On a USB drive: a folder named `music`

If you also use a network share, choose **Refresh library** to find this music.

### Using your phone

Open Play Pod, press **Up** to the top row, then **Left** to **Phone**, and press **Cross**. Scan the code with your phone's camera. The phone must be on the same network as the PS5.

## Privacy and security

- **Lyrics:** when a song has no `.lrc` file, its title, artist, album and length are sent to LRCLIB to look them up.
- **Phone remote:** it uses plain HTTP on port 9133 and answers only devices on your local network that have the key from the QR code. Do not forward this port to the internet.
- Nothing else is sent anywhere.

## Known limits

- Play Pod must be started again after the PS5 restarts.
- Tracks, Artists, Albums and Playlists list only music on the PS5 or USB. Network music is under **SMB folders**.
- OGG files do not play from a network share.

## Building from source

On Linux or WSL, run the tests with `./test.sh`. They need only gcc and Python.

To build for the PS5 you need [ps5-payload-sdk](https://github.com/ps5-payload-dev/sdk), LLVM 18 tools, and PS5 builds of libsmb2 6.1.0 and OpenSSL 3:

```
PS5_PAYLOAD_SDK=/path/to/ps5-payload-sdk LIBSMB2_DIR=/path/to/libsmb2 OPENSSL_DIR=/path/to/openssl ./build.sh
```

| Folder | What it is |
| --- | --- |
| `player/` | The music service: library, decoding, lyrics and phone remote |
| `overlay/` | The card, and the loader that runs it inside the PS5 system UI |
| `launcher/` | `playpod.elf`, which installs and starts both |
| `src/` | Code shared by both |
| `third_party/` | Audio decoders and libsmb2 headers |

## Credits and license

Play Pod is free software under the [GNU AGPL v3 or later](LICENSE). Its card is built on the overlay from [dcord](https://github.com/abhi245y/dcord). [NOTICE.md](NOTICE.md) lists everyone whose work it uses.

Play Pod is an unofficial project. It is not affiliated with or endorsed by Sony Interactive Entertainment. "PlayStation" and "PS5" are trademarks of Sony Interactive Entertainment Inc. Use it at your own risk.
