# Why your antivirus might warn about Nice Crash

Nice Crash is free and open source, and it isn't made by a company. Its programs aren't signed with a
paid certificate, and each release is new to Windows. Antivirus programs and Windows SmartScreen are wary of
programs like that. Some antivirus programs also guess from what a program does. A launcher that downloads and
installs its own updates, or a tool that uses your graphics card, can look like real malware to them. When they
guess wrong, they often show general names such as `Wacatac` or `Sabsik`. On Microsoft Defender, a name ending in
`!ml` means its machine learning guessed: the file didn't match known malware.

## What each program in the download is

| File | What it does |
| --- | --- |
| `NiceCrash.exe` | Starts the launcher in `build\`. |
| `build\NiceCrash.exe` | The launcher. It connects only to GitHub, to check for and download new releases. You can turn that off in Settings > Builds > *Check for updates*. It checks every download's SHA-256 against GitHub's before using it. |
| `build\import.exe` | Indexes the files of your own disc. |
| `build\enhance.exe` | *Enhance my game*: makes a sharpened copy of your intro video, or of the menu, HUD and font art. It runs when you press *Enhance…* in Settings > Graphics (or *Try again* after it fails), never on its own. |
| `build\NiceCrashGame.exe`, `build\NiceCrashGame64.exe` | The game, 32-bit and 64-bit. |
| `build\tools\dtk\dtk.exe` | [decomp-toolkit](https://github.com/encounter/decomp-toolkit)'s disc reader, built by us from its unchanged source (v1.8.0) so it needs no Microsoft runtime. It opens your .iso, .rvz or .wbfs. |
| `build\tools\realesrgan\` | [Real-ESRGAN ncnn Vulkan](https://github.com/xinntao/Real-ESRGAN-ncnn-vulkan)'s upscaler, unchanged, with Microsoft's own `vcomp140.dll`. It uses your graphics card only while *Enhance my game* runs, and never on its own. |
| `autorun.cmd` | Launch settings for Batocera (Linux). Windows doesn't use it. |

Nice Crash never asks for administrator rights. It doesn't install a service or add itself to Windows' startup, it
doesn't change the registry, and on Windows it runs no scripts. It puts a shortcut on your desktop and in the Start
menu only if *Desktop shortcut* and *Start menu entry* are ticked when you set it up (they start ticked). Its files go
in its own folder, in `%LOCALAPPDATA%\NiceCrash`, in Windows' temporary folder, and in any disc or game data folder you
pick under Settings > Files. Screenshots go in `Pictures\Nice Crash`. It makes `Music\Nice Crash` only when you press
*Open music folder*.

## Check that your download is the real one

Each release lists the SHA-256 of the zip and of every program in it (`NiceCrash-…-windows-x64.sha256.txt` on the
release page). In PowerShell:

```powershell
Get-FileHash .\NiceCrash-v0.6.7-windows-x64.zip
```

If the hash matches, the file is exactly the one we published. You can also paste a hash into
[VirusTotal](https://www.virustotal.com)'s search to see what antivirus programs say about it, without uploading
anything. If nobody has uploaded that file yet, VirusTotal finds nothing, which isn't a warning.

## If your antivirus removed or blocked a file

1. Put it back: in Windows, open *Windows Security* > *Virus & threat protection* > *Protection history* and restore
   it. The launcher has a *Windows Security* link for this when the game file goes missing. Other antivirus programs
   keep removed files in their quarantine. Or unzip the whole download again.
2. Report the false alarm, so the next release isn't blocked too. For Microsoft Defender, use
   [Microsoft's submission page](https://www.microsoft.com/en-us/wdsi/filesubmission). For other antivirus programs,
   use their maker's false-positive form.
3. Tell us in an [issue](https://github.com/ablindingnight/nice-crash/issues). Include the detection name, the file,
   and your antivirus program and its version.

If you'd rather not trust our programs, you can build Nice Crash yourself from its source (see the README).
