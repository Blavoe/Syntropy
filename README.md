# Syntropy

Syntropy is a pathfinding mod for Minecraft Bedrock on Windows x64. Give it coordinates in chat and it will walk there, or mark two corners to clear or fill the blocks between them.

> Syntropy is still in development and currently in beta.

The DLL targets Bedrock executable version `1.21.2.02` (Windows package `1.21.202.0`). Its hooks and memory layouts depend on that build.

## Build

Install Visual Studio 2022 with the **Desktop development with C++** workload and the Windows SDK. Put CMake 3.23 or newer and Git on your PATH, then run this from the repository root.

```bat
build.bat
```

The first build downloads libhat, MinHook and EnTT. The Release DLL lands in `dist\Syntropy.dll`, with the dependency licenses in `dist\licenses\`.

## Travel

Load the DLL with your native mod loader and type `syntropy` in chat to list the commands. The `#` prefix is optional for every command. For example, `goto status` and `#goto status` do the same thing. While Syntropy is loaded, it blocks regular chat messages and slash commands.

To walk to a block, enter its feet coordinates, for example `#goto -120 64 0`. The planner can mine through obstacles. Use `#goto status` to see what it is doing and `#cancel` to stop.

| Command | Use |
| --- | --- |
| `#goto settings` | Show swimming, parkour, water drops and search radius. |
| `#goto swim on`, `#goto parkour off`, `#goto waterdrop on` | Set travel options for the next route. Each takes `on` or `off`. |
| `#goto radius 6` | Search within six chunks. The range is 2–12. |
| `#route` | List the path display options. For example, `#route arrows off` hides the arrows. |
| `#follow camera on` | Turn the camera during first-person travel and mining. Use `#follow camera off` to turn it off. |

Use `#checkpoint` to mark where you stand, or `#checkpoint -120 64 0` to mark another spot. Type `#checkpoint go` to walk back, `#checkpoint show` to see the coordinates, or `#checkpoint clear` to remove the mark. Leaving the world or changing dimensions also clears it.

## Clear or fill an area

Stand at opposite corners and mark them with `#sel 1` and `#sel 2`. Either command also takes coordinates. For example, these three commands clear a 5 × 4 area from Y 68 down through Y 64.

```text
#sel 1 10 64 20
#sel 2 14 68 23
#cleararea layers 68 64
```

- `#cleararea` clears the whole selection from the top down. Use `#cleararea nearest` or `#cleararea random` for a different order.
- `#sel fill obsidian` fills the marked area using obsidian from your inventory.
- `#sel status` shows the corners and progress. Use `#sel pause`, `#sel resume` or `#sel cancel` to control the job.
- `#sel clear` removes the marks and stops the selection job. Blocks already changed stay in place.

A selection can contain up to 32,768 blocks, including both corners. The limit on each horizontal axis is 256 blocks. Y ranges from −64 to 319.

Settings and startup diagnostics are in `%LOCALAPPDATA%\Syntropy\settings.json` and `%LOCALAPPDATA%\Syntropy\startup.log`.
for now this is over a year of work, im still working on this, i have to test other things and upload them just need to make them work correctly, still needing a lot of work and improvements.
