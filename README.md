# Display Commander test games

Small programs that behave like games, for testing and developing [Display Commander](https://github.com/pmnoxx/display-commander): frame rate limits, frame time graphs, window and fullscreen handling, running in the background. They start within a second, need no save game and do the same thing every time.

So far there is one: `dx11_game.exe` for Direct3D 11. Planned: Direct3D 12, Vulkan, Direct3D 9 and OpenGL.

The camera flies between brick pillars and wooden crates and past 64 anime characters that blow up balloons, float up with them and let the gas out again. The picture is made like that of a real game: textures with mipmaps and anisotropic filtering, a shadow map, animated characters with hair that swings, transparent gas, HDR with tone mapping, and supersampling.

## Build

`build.bat` (or `build.bat x86`) builds `build_x64\dx11_game.exe`. It needs Visual Studio or its Build Tools with C++; CMake and Ninja come with them.

To try Display Commander on it, put ReShade (with add-on support) as `dxgi.dll` and Display Commander's `.addon64` next to the exe.

`python test.py [exe]` checks in about a minute that the game does what its options say. It runs behind the other windows and does not take the focus.

## Options

Every option takes a value: `dx11_game.exe --window borderless --vsync 0 --gpu 8,random,0.3`

| Option | Values (default first) | |
| --- | --- | --- |
| `--cpu`, `--gpu` | `0`, `<ms>[,<kind>[,<amount>[,<period>]]]` | Work in every frame, see below |
| `--fps` | `0` = off | The game's own frame rate limit |
| `--vsync` | `1`, `0` to `4` | Refreshes per frame |
| `--tearing` | `1`, `0` | Allow tearing when `--vsync` is 0 |
| `--window` | `windowed`, `borderless`, `exclusive` | `exclusive` insists on it: once a second it tries again to get exclusive fullscreen |
| `--size` | `1280x720` | Picture size in a window and in exclusive fullscreen |
| `--swap` | `flip_discard`, `flip_sequential`, `discard`, `sequential` | Swap effect; the last two are the old bitblt model |
| `--buffers` | `3`, `1` to `16` | Back buffers (flip model: at least 2) |
| `--latency` | `0` = Windows' default, up to `16` | Maximum frame latency |
| `--waitable` | `0`, `1` | Wait for the swapchain's latency object before every frame (flip model) |
| `--unfocused` | `run`, `pause`, `minimize` | What the game does when it loses the focus; `minimize` also pauses |
| `--focus` | `messages`, `poll` | How it learns about the focus: `WM_ACTIVATEAPP`, or `GetForegroundWindow` in every frame |
| `--mouse` | `free`, `lock` | `lock` hides the cursor and holds it in the middle of the window |
| `--loading` | seconds | A loading screen: no frames for that long |
| `--recreate` | `1` | Create the swapchain again |
| `--scale` | `2`, `1` to `2` | The picture is drawn this many times as wide and as high, then scaled down |
| `--aniso` | `16`, `1` to `16` | Anisotropic filtering |
| `--camera` | `0`, `1` to `64` | `0` flies in a circle, a number stays with that character |
| `--character` | `<file.vrm>` | Other characters, see below. Only at the start |
| `--background` | `0`, `1` | Start behind all windows and never take the focus, for tests while somebody uses the PC |
| `--hud` | `1`, `0` | The text in the corner |
| `--seconds` | `0` = never | Close after that long |
| `--log` | file | Write one line per frame, see below |
| `--at` | seconds | The options after it only count from then on |

CPU work keeps the game's thread busy. GPU work is the time for the whole scene: what the scene itself does not need is filled with more surfaces that are not shown. The game measures this while it runs, so the times are right on any graphics card after about a second. Scaling the picture down and the text come on top, up to half a millisecond.

The least that `--gpu` can reach is the time for the scene alone: about 0.7 ms at 1280x720 and 3 to 4 ms at 4K on a fast graphics card. The text in the corner shows how long it takes on yours. If that is too slow, use `--scale 1` or a smaller `--size`.

Kinds of work, `<amount>` is 0.5 unless given:

| Kind | Every frame takes |
| --- | --- |
| `steady` | the given time |
| `random` | up to `<amount>` (0.3 = 30 %) more or less, in the same order in every run |
| `alternate` | `<amount>` more and less in turn |
| `spike` | the given time, but every `<period>`th (120) frame `<amount>` (5) times as long |
| `sine` | `<amount>` more and less in a wave of `<period>` frames |
| `step` | `<amount>` less for half of the `<period>`, then `<amount>` more |

Keys: up/down change the GPU work, left/right the CPU work, V switches vsync, A anisotropic filtering, C the camera, W the window mode, U what happens without the focus, M locks the mouse, Esc quits.

## Examples

```
dx11_game.exe --vsync 0 --gpu 8,random,0.3                      GPU heavy and uneven
dx11_game.exe --vsync 0 --cpu 6,spike,5,200                     CPU heavy with a hitch every 200 frames
dx11_game.exe --vsync 0 --cpu 5 --gpu 5,alternate,0.4           Mixed, every second frame is slower on the GPU
dx11_game.exe --unfocused pause                                 Stops when you Alt+Tab
dx11_game.exe --window exclusive --size 1920x1080               Wants exclusive fullscreen
dx11_game.exe --gpu 5 --at 5 --gpu 10 --at 10 --window borderless --seconds 15     Changes while it runs
```

## Log

`--log frames.csv` writes one line per frame: `start_ms`, `present_ms` and `presented_ms` are when the frame started and when `Present` was called and returned, on the clock of PresentMon's `--qpc_time_ms`. `cpu_ms` and `gpu_ms` are the work the frame was given, `gpu_measured_ms` is what the GPU really needed (0: not measured), `active` is 1 while the game thinks it has the focus.

What happens while it runs (steps of `--at`, focus, exclusive fullscreen) is printed with the same clock.

## Characters

`--character <file.vrm>` takes any avatar in the VRM 1.0 format, for example one exported from VRoid Studio or made with [Charakuru](https://github.com/nanocle/Charakuru). The movement is calculated for its skeleton at the start. VRM 0.x files are not supported.

The character inside the exe is [VRM1_Constraint_Twist_Sample](https://github.com/vrm-c/vrm-specification/tree/master/samples), (c) 2022 pixiv Inc., under the [VRM Public License 1.0](https://vrm.dev/licenses/1.0/), which allows to use, change and redistribute it.
