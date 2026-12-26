# Trying xtfs.exe on Windows

Part A uses an image file, so no disk is touched. Do part B only if A went well. Stop at the
first thing that goes wrong, and note the step and what the window said (a photo is fine).

You need: a 64-bit PC with Windows 10 or 11, `xtfs.exe`, and for part B a USB stick or memory card
**with nothing on it that you want to keep**.

## Before you start

1. Install WinFsp from https://winfsp.dev (the default choices are fine).
2. Make the folder `C:\xtfs` and copy `xtfs.exe` into it.
3. Open **two** PowerShell windows as administrator: right-click Start, then Terminal (Admin).
   In both, type:

       cd C:\xtfs

   They're called window 1 and window 2 below. If Windows warns about an unknown program,
   that's because it isn't signed: More info, then Run anyway.

## Part A: an image file

4. Window 1. This makes an empty 1 GB file:

       fsutil file createnew C:\xtfs\stick.img 1073741824

5. Window 1. Answer `ERASE`; it erases only that file:

       .\xtfs.exe format stick.img Test

   *Right:* "It's XTFS now".

6. Window 1. It stays busy while the drive is open:

       .\xtfs.exe mount stick.img X

   *Right:* "It's drive X: now". In File Explorer there's a drive X: called Test.

7. Window 2. Copy real files, and compare every one:

       robocopy C:\Windows\Media X:\Media /E /COPY:DT /DCOPY:T /R:0 /NFL /NDL
       $a = Get-ChildItem C:\Windows\Media -Recurse -File -Force | Get-FileHash | ForEach-Object Hash | Sort-Object
       $b = Get-ChildItem X:\Media -Recurse -File -Force | Get-FileHash | ForEach-Object Hash | Sort-Object
       "files: $($a.Count) and $($b.Count), different: $(@(Compare-Object $a $b).Count)"

   *Right:* the two numbers are the same, and different: 0.

8. In File Explorer, on X:
   - make a folder with a Korean name, and in it a text document; write something and save it
   - rename the document so that only a capital letter changes (`a.txt` to `A.txt`)
   - copy a large file there (some hundred MB) and open or play it
   - delete the folder Media

   *Right:* it all works as on any stick.

9. Window 1: press Ctrl+C.
   *Right:* "Closed. The stick can be pulled out.", and X: is gone.

10. Window 1:

        .\xtfs.exe check stick.img
        .\xtfs.exe mount stick.img X

    *Right:* "well", and in X: everything from step 8 is still there. Close it with Ctrl+C.

## Part B: a real stick or card

**Everything on it is erased.** Unplug other USB disks first.

11. Plug it in. If Windows offers to format it, press Cancel. Window 1:

        .\xtfs.exe list

    Find its line by its size and name. It has to say `(removable)` and must **not** say
    `(Windows is on it)`. Its number is written `N` below: type the number instead.

12. Window 1. Before you type `ERASE`, read the name and size it shows once more:

        .\xtfs.exe format N Stick

    If it's "in use", close the File Explorer windows that show the stick and try again.

13. Do steps 6 to 10 again with `N` instead of `stick.img`.

14. Pull it out while it's open: `mount N X`, copy a file to X:, wait 10 seconds, pull it out.
    *Right:* window 1 says it was pulled out, and Windows goes on working. Plug it in again (the
    number may have changed: `list`), then `check` and `mount`: the file is there.

15. If you have FreeBSD-X with XTFS: open the stick there too, look at the files from Windows, add
    one, close it, and look at it on Windows again.

## What to tell afterwards

- the Windows version (type `winver`), and the last step that went right
- for each thing that went wrong: the step, and the words in the window
- if Windows showed a blue screen, or Explorer hung: what you did just before

To clean up: delete `C:\xtfs`, and remove WinFsp in Settings > Apps if you don't want it.
