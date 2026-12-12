# Syntropy

Syntropy is a pathfinding mod for Minecraft Bedrock on Windows x64

give it coordinates in chat to travel there, or mark two corners to clear or fill the blocks between them

still in beta, theres more work to do with movement and server corrections

the DLL targets Bedrock executable `1.21.2.02`, Windows package `1.21.202.0` — its hooks and memory layouts depend on that build

## build

install Visual Studio 2022 with **Desktop development with C++** and the Windows SDK, then put CMake 3.23 or newer and Git on your PATH

run this from the repository root

```bat
build.bat
```

the first build downloads libhat, MinHook and EnTT

the Release build ends up in `dist\Syntropy.dll`, with the dependency licenses in `dist\licenses\`

the build also keeps `dist\Syntropy.pdb`, keep it with the dll from the same build so a crash can be traced back to the source

## travel

load the DLL with your native mod loader and type `#syntropy` for the command list

close minecraft before loading another build so the new session uses the new dll

the `#` prefix is optional and command names ignore case, so `#Render OFF` and `render off` do the same thing

while Syntropy is loaded, regular chat messages and slash commands stay blocked

```text
#goto -120 64 0
#goto status
#cancel
```

manual goto finishes when youre settled at the requested X/Z column, the requested Y doesnt keep it running

for example, `#goto 100 100 100` can finish at `100 70 100` — it releases movement and sends `[Syntropy] Path complete` once

this also applies to `#checkpoint go`, since it uses the same travel command

mining and selection jobs keep their own height and reach checks, standing below a work target doesnt mean the job is done

| command | use |
| --- | --- |
| `#goto settings` | show swimming, parkour, water drops and search radius |
| `#goto swim on` | allow swimming on the next route, also takes `off` |
| `#goto parkour off` | disable gap jumps on the next route, also takes `on` |
| `#goto waterdrop on` | allow checked drops into water on the next route, also takes `off` |
| `#goto radius 6` | search within six chunks, accepts 2–12 |
| `#goto nodes 524288` | state limit for the next route, accepts 4096–1048576 |
| `#goto stats` | show the current or last search and its walking comparison |
| `#follow camera on` | turn the camera during first-person travel and mining |
| `#follow camera off` | leave the camera free |

## terrain

the search can use the full height of the current dimension, a mountain isnt rejected just because its above the starting Y

it compares reachable steps around ridges, headroom, footing, water and protected blocks using the tool the miner can actually select

search state stays alive between ticks, the queue keeps one entry for each open state and updates it when a cheaper arrival is found

walking nodes keep their costs and parent links, break and place lists only exist for nodes that need those actions

each slice reuses a small scratch buffer for temporary lookups, the native block pointers are discarded before the next slice reads the world again

there are two limits, `Search Budget ms` shares a soft time slice across the main search, joins, walking comparisons and continuations, while `Search Node Limit` bounds the accumulated states

the defaults are 4 ms and 524288 states, `#goto nodes 1048576` allows a larger next route when the terrain needs it

the state limit grows memory use as the search discovers terrain, it isnt allocated up front and a native block read can still run past the time slice

a completed route that needs mining gets a second check with breaking disabled, a walk within the cut cost plus 4 movement cost units wins

those units are planner costs, not seconds, the small extra margin covers some uncertainty around selecting a tool and getting the cut through

partial routes compare against the same endpoint so a cheap path to somewhere else cant replace the intended passage

while a search is unfinished it can publish a walking prefix, digging and building wait for a resolved route, background continuations only add walking steps

reaching that prefix keeps the pending search instead of starting the same work again, a completed result gets a fresh terrain check before its joined from the players current feet

the final chain checks the chosen transitions directly, discarded neighbors dont need to be rebuilt just to validate a step, each next step still has its execution checks

the planner only knows chunks the client has received, its frontier choices are local decisions and dont promise the shortest route through terrain it hasnt seen

`#goto stats` separates expanded states, discovered states, open states, reopened states, cost prunes, retained frontier candidates and block reads

the time shown is search work and temporary cleanup accumulated across slices, it doesnt include the wait between game ticks, the counters belong to the current or latest search episode rather than every route since startup

an expanded state isnt a complete route, several routes share the same states and the search keeps the cheapest arrival it knows

snow layers use their collision height instead of their visual outline, one layer is walkable air over the real floor and thicker layers are partial surfaces

the live player node comes from its feet, not the height of the snow texture, small steps check support over the whole footprint across both surface heights

unknown snow outlines stay blocked, snow blocks and powder snow keep their normal solid and hazard checks

## mob avoidance

goto samples nearby mobs every three navigation ticks and tries to keep distance before they reach the player

an escape can route around obstacles for up to ten walking steps rather than requiring the first two steps to be safer, with a bounded search budget

when a mob closes in and no safe step exists, goto keeps the destination and retries as the mobs move instead of cancelling the whole trip

it still wont force a walk into an unverified block, a dangerous drop or lava just to keep moving; enclosed spaces can leave no safe exit

## tools and mining

hotbar selection uses the native inventory field, the same route used by HDLMs autotool

Syntropy waits for matching native sender evidence and a stable held item before starting its mining click, a tool already held can settle without a forced slot round trip

that evidence means the game sent its equipment state, it isnt an acknowledgement from the server

the hotbar gets first choice, a backpack tool is moved only when theres no useful hotbar match and a usable destination slot exists

inventory moves watch the actual source and destination cells, one pending move isnt sent again every few ticks

if you press a hotbar key during a cut, that choice becomes the tool for that block and wont be immediately replaced by the old automatic choice

waiting for a tool doesnt count as failed mining, a cut with no progress gets one clean restart before another route is considered

new searches avoid a stalled cut for 200 active navigation ticks while its block and recorded tool stack stay the same, a new route clears that history

## renders and checkpoints

`#render off` hides Syntropys overlays — the neon path, arrows, glow, destination, checkpoint and selection marks

it doesnt stop navigation or erase the checkpoint, `#render on` shows the enabled overlays again

renders start on in a fresh profile, the setting is saved when you change it

both path styles draw up to 192 nearby upcoming steps, the overlay keeps positions and action colors without copying the miners block lists

the neon renderer keeps full glow and animated arrows close to you, switches to a lighter ribbon farther out and a thin guide line at long distance

a vertex budget also keeps winding routes from building unlimited glow in one frame, checkpoint and action markers still draw at their original positions

mesh submission runs after the movement lock is released so native rendering cant hold up route planning and packet callbacks

`#follow camera on` now steers from each rendered view instead of waiting for another client update, with frame time smoothing and no fixed 120 ms input wait

camera turns use Windows mouse events on the render pass, the built in perspective and focus checks still prevent background or third person steering

the frame cost still depends on hardware and server conditions, these changes do not guarantee a particular fps inside minecraft

some world items have a potion variant with no matching definition in this game build, the native name code can crash while rendering them

the name guard returns `unknown potion` when that definition is missing, bedrock constructs the fallback string and valid definitions keep their native name path

the guard stays active with `#render off`, it doesnt change the item data or the inventory

| command | use |
| --- | --- |
| `#render on` | enable the master render switch |
| `#render off` | hide every Syntropy overlay |
| `#render status` | show the master switch state |
| `#route` | show the individual path display options |
| `#route arrows off` | hide arrows while keeping the other path options |
| `#checkpoint` | save where youre standing |
| `#checkpoint -120 64 0` | save another position |
| `#checkpoint go` | travel back to its X/Z column |
| `#checkpoint show` | show its saved coordinates |
| `#checkpoint clear` | remove the mark |

leaving the world or changing dimensions clears the checkpoint and selection marks

chat messages share one prefix, white brackets and the same blue name color used by HDLM

## clear or fill an area

stand at opposite corners and mark them with `#sel 1` and `#sel 2`, both commands also accept coordinates

this clears a 5 × 4 area from Y 68 through Y 64

```text
#sel 1 10 64 20
#sel 2 14 68 23
#cleararea layers 68 64
```

- `#cleararea` clears the whole selection from the top down
- `#cleararea nearest` or `#cleararea random` changes the visit order
- `#sel fill obsidian` fills the marked area using obsidian from your inventory
- `#sel status` shows the corners and confirmed progress
- `#sel pause`, `#sel resume` and `#sel cancel` control the active job
- `#sel clear` removes the marks and stops the job, blocks already changed stay in place

a selection can contain up to 32768 blocks including both corners, each horizontal axis is limited to 256 blocks and Y stays between -64 and 319

## source

- `Syntropy_path` searches the terrain and validates possible steps
- `Syntropy_navigation` runs routes, handles recovery and coordinates command jobs
- `Syntropy_miner` handles native mining and its confirmation state

settings and startup diagnostics live in `%LOCALAPPDATA%\Syntropy\settings.json` and `%LOCALAPPDATA%\Syntropy\startup.log`

the startup log includes the `Syntropy pathfinding-08` build tag, image offsets for the resolved native calls and `potion name guard ready` after the callbacks are enabled, keep the last startup section with a Windows crash report so both refer to the same build

an exception offset alone doesnt show the call stack or which pointer failed

old command aliases and old settings labels still load, saved settings use english keys
