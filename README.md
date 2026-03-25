<div align="center">
  <h1>nrun</h1>
  <p>A minimalist, customizable application launcher for Windows.</p>
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="dark.png">
    <img src="light.png" width="50%">
  </picture>
</div>

## Usage

To customize the launcher (theme colors etc.), place [nshell.ini](./nshell.ini)
in the same directory as `nrun.exe`.

| Shortcut                     |                      |
| ---------------------------- | ---------------------|
| `Alt + Space` (configurable) | Toggle launcher      |
| `Return`                     | Run                  |
| `Ctrl + Return`              | Run as administrator |

Right-click an item for more options such as "Open file location".

The more you use an application, the higher it will be ranked.
The list ordering will be better after opening an item once.
History is store in `%AppData%\nshell\history.ini`.

## Installation

Place `nrun.exe` somewhere on you system such as in `C:\Program Files\nshell\`
and create a task to start the launcher during logon:

```
schtasks /create /tn "nrun" /tr "C:\Program Files\nshell\nrun.exe" /sc onlogon /rl highest /f
```

Uninstall with `schtasks /delete /tn "nrun" /f`.

> There are other ways to have a program run during logon, such as placing its shortcut
> in `shell:startup` or via Registry. However, the Windows shell delays starting
> third-party applications so they don't lock up your system during logon.
> The scheduled task method is preferred so the nrun hotkey is immediately available after logon.

## Compiling

1. Install Visual Studio, LLVM.
2. Run `nmake DEBUG=0` in a VS Developer Command Prompt. 
