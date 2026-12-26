# The shop

An Open Shop Channel client in the app list. Status (2026-12-26): browsing, search,
installing and updates work in Dolphin. On a Wii the list comes in 1.3 s, with its icons,
and installing and cancelling work; an update is found there, but installing one is not
tried yet.

## The service

- `http://hbb1.oscwii.org/api/v4/contents`: every app, 480 KB of JSON (310 apps, 303 of
  them for a Wii), without a redirect to HTTPS. `/api/contents/SLUG/icon.png` and
  `/api/contents/SLUG/SLUG.zip` are an app's files: this held for all 310, so HBC makes
  the addresses from the slug and ignores the ones in the list.
- [Guidelines](https://docs.oscwii.org/repository-manager/api/guidelines): credit, the
  words "Open Shop Channel client", no ads, no selling. The shop and About have them.
- HBC sends no Wii number or other data about the console, and reads the list once a run.

## What is in the ZIPs

The file lists of all 310, read on 2026-12-26:

| Found | What HBC does |
|---|---|
| Everything under `apps/SLUG/` (most) | installs it |
| Folders of their own at the top (`/mame/`, `/wiiflow/`) | installs them, and says so first |
| Loose files at the top (`README`, `database.txt`) | only where there is none |
| A second app's folder (`postloader`, `wii64`, `WiiMC-SS`) | only where there is none |
| `__MACOSX/` | leaves it out |
| Files in `/private`, `/bootmii`, `/hbc`, `/title`...: none | would refuse the app |
| Up to 4731 files (`cavestory`) | takes 8192 |
| Both `boot.dol` and `boot.elf` (`ARCME`, `dkjunior`) | installs both |
| ZIPs over 40 MB: 7, up to 75 MB | holds the ZIP in memory; says so when it does not fit |

A name that means another on FAT (`private.`, `HOMEBR~1`) is refused; no app has one.

## Updates

An app is marked when its `meta.xml` on the card has another version than the list, that
one is not older (numbers first, then release dates), and its program is not the list's
(size, then MD5). The last because of these 9, whose list and ZIP disagree: `lilyskate`,
`CrashMii`, `wiireaction`, `newobit`, `memrrtiks-wii`, `genplus-gx`, `wiishell`,
`usb-loader`, `fbzx-wii`. The list's MD5 was right for all 12 programs tried.

Not found: an app without a version in its `meta.xml`, in a folder with another name, or
changed in the shop under the same version. A second app's folder that is there already
stays as it is, and the question says so.

## Security

HTTP is not encrypted: whoever controls the network on the way can swap an app. The CRCs
in a ZIP find damage, not that. The list's MD5 comes the same way, so it would not help.
The shop says this the first time.

## Left

1. On a Wii: an update, the largest ZIP that fits, Nintendont's extra folder,
   repeated starts of the network before and after.
2. Update all at once.
3. Removing an app from its page in the shop.
4. HTTPS with a certificate check. If the service stops answering over HTTP, the shop
   stops until this is there.
5. ZIPs that do not fit in memory: unpack as they arrive. Typing on a USB keyboard.
