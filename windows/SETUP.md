# The installer for Windows: a first try, step by step

`xtfs-setup.exe` puts XTFS on a Windows computer: XTFS sticks open as drives when they're plugged
in, and an icon by the clock closes them. **Version 1.0 opened a stick twice on Windows, as two drives; 1.1 fixed that. 1.2 hides Windows's own empty drive, and has opened a stick on one Windows computer. 1.3 formats sticks with a partition table, and has not run there yet.**
Try it with a stick whose files you have somewhere else.

64-bit Windows 10 or 11, and an administrator's password.

## Putting it on

1. Copy `xtfs-setup.exe` to the Windows computer and double-click it.
   - Windows may say "Windows protected your PC": the file isn't signed. Click "More info", then
     "Run anyway".
   - Windows asks whether the program may change the computer: say yes.
2. It says what it will do. Press OK. It takes up to a minute if WinFsp has to be installed.

   *Right:* "XTFS is on this computer now." If it shows something else, write the words down
   (with the number in them) and stop.
3. Look by the clock (maybe behind the small arrow): there's an icon of a removable drive, "XTFS
   sticks". Click it.

   *Right:* a menu; with no stick in, it says "No XTFS stick is in".

## A stick

4. Plug in an XTFS stick (made on FreeBSD-X, or in Part B of TEST.md). If Windows offers to format
   it, press Cancel.

   *Right:* within about 5 seconds a new drive shows in File Explorer, with the stick's name.
5. Open it, copy a file to it, open the file from it.
6. Click the icon by the clock, choose "Close X: ..., to pull it out".

   *Right:* the drive goes from File Explorer and a note says the stick can be pulled out. Pull it out.
7. Plug it in again. *Right:* the drive comes back, the file is there.
8. Pull it out **without** closing it. *Right:* the drive goes; Windows goes on working. Plug it
   in again: it opens, and files copied more than 10 seconds before are there.
9. Restart Windows with the stick in. *Right:* after signing in, the drive and the icon are there.

## Making a stick XTFS here

10. Close the stick's drive with the icon (step 6) but leave it plugged in. In the icon's menu
    choose "Administrator window". It lists the disks. Then, with the stick's number for `N`:

        xtfs format N Stick

    *Right:* after typing `ERASE` it says it opens by itself, and the drive shows.

## Taking it off

11. Settings > Apps > Installed apps > XTFS > Uninstall.

    *Right:* "XTFS is off this computer"; the icon is gone, `C:\Program Files\XTFS` is gone a few
    seconds later, and a plugged-in XTFS stick isn't opened any more. WinFsp stays (it has its own
    entry there).

## What to tell afterwards

- the Windows version (type `winver`), and the last step that went right
- the words of anything it showed that wasn't in "Right"
- the file `C:\Program Files\XTFS\xtfs.log` (what the service did, with times)

## Known

- A stick closed by the icon is opened again only after it was pulled out.
- The setup file isn't signed, so Windows warns about it (step 1).
- Windows gives the stick a drive letter of its own, empty, since it can't read it. While the XTFS
  drive is open that one is hidden; for a moment after plugging in, and after closing, it shows. If
  Windows offers to format it, say no.
- A stick set up with a GPT partition of XTFS's own type gets no such letter, and no question
  whether to format it. `xtfs format N` makes one (from version 1.3). On FreeBSD (this erases the
  stick; `da0` is an example):

      gpart create -s gpt da0
      gpart add -a 1m -t '!f355a792-b5bb-4611-9349-884e4cbbdacb' da0
      newfs_xtfs -L Stick -u 1001 /dev/da0p1

- After XTFS was ended by force that letter stays away until the stick is plugged in again.
- The setup program and the icon speak Korean on a Korean Windows; the typed commands are English.
- WinFsp inside it is GPLv3: give the installer to others only together with the note where
  WinFsp's source is (the installed `WinFsp-License.txt` has it).
