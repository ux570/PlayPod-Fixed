# Third-party notices

Play Pod is licensed under the GNU Affero General Public License, version 3 or later (see [LICENSE](LICENSE)). It includes or links the work below.

| Work | Used for | License |
| --- | --- | --- |
| [dcord](https://github.com/abhi245y/dcord) | The in-game overlay that the card and its audio relay are built on (`overlay/`, `src/`), modified | AGPL-3.0-or-later |
| [ps5-dualsense-overlay](https://github.com/erickdavestech/ps5-dualsense-overlay) and [shsrv](https://github.com/ps5-payload-dev/shsrv) by John Törnblom | The loader in `overlay/vendor/shellui-loader/`, modified. See its `SOURCES.md` | GPL-3.0-or-later |
| Kabuki weather card | The HTTPS client used to fetch lyrics (`player/musicd.cpp`), modified | GPL-3.0-or-later |
| [dr_libs](https://github.com/mackron/dr_libs) (dr_mp3, dr_flac, dr_wav) by David Reid | Audio decoding | Public domain or MIT-0 |
| [stb_vorbis](https://github.com/nothings/stb) by Sean Barrett | Audio decoding | Public domain or MIT |
| [libsmb2](https://github.com/sahlberg/libsmb2) 6.1.0 by Ronnie Sahlberg | Network shares, statically linked | LGPL-2.1-or-later |
| [OpenSSL](https://www.openssl.org) 3.5.2 | HTTPS, statically linked | Apache-2.0 |
| [ps5-payload-sdk](https://github.com/ps5-payload-dev/sdk) by John Törnblom | Build tools and runtime | See the project |

libsmb2 can be replaced: `build.sh` relinks Play Pod with whichever build `LIBSMB2_DIR` points to.

Lyrics are provided by [LRCLIB](https://lrclib.net).
