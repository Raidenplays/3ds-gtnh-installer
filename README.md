# GTNH 3DS Installer

A small 3DS app that installs the newest build of GTNH 3DS straight onto the console: no PC, no QR codes after the first time.

## Getting it

In FBI: **Remote Install → Enter URL** (or scan a QR code of it):

```
https://github.com/Raidenplays/3ds-gtnh-installer/releases/download/latest/gtnh3ds-installer.cia
```

## Using it

1. Open **GTNH 3DS Installer** from the HOME Menu.
2. First time only: it shows a short code. On your phone go to github.com/login/device, enter the code, and tap **Authorize**.
   The sign-in is kept on the SD card (`sdmc:/3ds/gtnh3ds-installer/token.txt`) and never leaves the 3DS.
3. It shows the newest build. **A** installs it, then **A** again starts the game.

**SELECT** signs out, **START** quits. The game's repo is private; this app holds no game files and no tokens.
