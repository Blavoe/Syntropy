# Syntropy

A native pathfinding and automation mod for Minecraft Bedrock on Windows x64

Syntropy can travel to coordinates, navigate rough terrain and water, mine obstacles, avoid nearby mobs (beta work) and clear or fill selected areas

**Supported version:** Bedrock `1.21.2.02` (Windows package `1.21.202.0`)

>Still in beta. Native hooks and offsets are tied to this game build no need to say but Obviously this is very inspired in Baritone


## Getting started

Load `Syntropy.dll` with a native mod loader, then type `#syntropy` in chat for the full command list

```text
#goto 100 64 -300    travel to coordinates
#goto stats          inspect the current path search
#cancel              stop navigation
#checkpoint          save your current position
#checkpoint go       return to it
#render off          hide the neon path overlay
#follow camera on    turn the camera while moving
#sel 1               mark the first corner
#sel 2               mark the second corner
#cleararea           clear the selected region
#sel fill obsidian   fill it using blocks from your inventory
```

`#goto` finishes at the target X/Z column. Mining and selection jobs still check height and reach

## Features

- Incremental pathfinding with walking, swimming, water climbs and mining costs
- Tool-aware mining, mob avoidance and route recovery
- Neon path rendering, checkpoints and smooth camera following
- Region selection, clearing and filling (Soon it will have a layer mine order (optional))

## Building

Requires Visual Studio 2022 with C++ tools, the Windows SDK, CMake 3.23+ and Git

```bat
build.bat
```

The first build fetches libhat, MinHook and EnTT. Output goes to `dist\Syntropy.dll` with matching debug symbols in `dist\Syntropy.pdb`

Settings and logs are stored in `%LOCALAPPDATA%\Syntropy`


