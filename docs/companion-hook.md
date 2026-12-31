# Companion hook

**Draft 0: every name, path, field and limit may change.** Protocol `0`, ABI `1`.

The companion hook lets a second-screen app (a map on a phone, a tracker, an autosplitter) read game state from the
running game without root, `ptrace` or `/proc/<pid>/mem`. It only reads: no writes, no calls into the game, no
network port. A build without a companion module behaves as if the hook were not there.

| Part | What | Files |
|---|---|---|
| Layer 0 | An in-process C ABI. The runtime calls `chk_frame` once per game frame on the game's main thread; the module can call `chk_runtime_info` and `chk_guest_read` (bounded, never faults). One module, loaded from `<data root>/companion/` only when that folder exists | `runtime/companion.h` (the contract), `runtime/companion.c` |
| Layer 1 | A module that serves batched guest-memory reads on a same-user Unix socket. Each read runs at the next `chk_frame` and the answer carries that frame's number | `companion/chk_socket.c`, `companion/build.sh` |

The hook knows nothing about any game. The client brings its own addresses for the game build it supports, and
checks the build id in `hello` before it uses them.

## 1. Turning it on

1. Build the module on Linux: `companion/build.sh` makes `companion/chk_socket.so`.
2. Copy it into `<data root>/companion/`. For Metroid Dread that is `Metroid Dread_data/companion/chk_socket.so`,
   beside the game program. The folder must hold exactly one `*.so`.
3. Start the game. `Metroid Dread.log` says `companion: loaded ./Metroid Dread_data/companion/chk_socket.so (ABI 1)`
   and stderr says `chk_socket: listening on <path>`.

Without the folder the runtime loads nothing and logs nothing. With the folder and no module, or with more than one,
it loads nothing and says so in one log line. Windows builds load no module in draft 0 (the module finds the
runtime's functions by dynamic linking, which only the Linux build exports).

## 2. Layer 0 in short

`runtime/companion.h` is the full contract; the points that matter to a module author:

- **`chk_frame(info)`** runs on the game's main thread at the end of its present (`vi_show_buffer`, after the frame
  pacing wait), before the next frame's update. Presents by other threads (Metroid Dread's loading screens) get no
  call. `info` has `frame` (the runtime's count of presented images), `time_ns` (`CLOCK_MONOTONIC`),
  `presents_since_last` (1 in steady play, more after a load) and `paused` (always 0 for now, also while
  photo mode or a menu holds the game). The game waits for it: keep it under 1 ms.
- **`chk_module_load(info)`** (optional) runs once before the game starts. Return non-zero to unload, for example
  when `abi_version` or the build id does not fit.
- **`chk_runtime_info()`**: runtime name and version, game title, title id, the main module's build id, the guest
  memory base and size, every code module's name, base, size and build id.
- **`chk_game_state()`** (optional; look it up with `dlsym`, NULL = not offered): what the game reported through
  its own script calls: area, room, the speedrun timer, and a ring of the last 32 events (`newgame`, `load`, `area`,
  `room`, `item`, `boss`, `emmi`, `death`). Call it inside `chk_frame` only and copy what you need. Metroid Dread's
  events are listed in [speedrun.md](speedrun.md).
- **`chk_guest_read(addr, buf, n)`**: at most 16 MiB. The runtime checks the range against its mapped guest memory,
  then copies with `process_vm_readv` on its own process, so a page that goes away returns an error instead of
  crashing. Any thread may call it; only reads inside `chk_frame` are frame-consistent.

## 3. The socket (layer 1)

| Item | Value |
|---|---|
| Path | `$XDG_RUNTIME_DIR/<runtime name>/<title id>.sock` |
| Metroid Dread | `$XDG_RUNTIME_DIR/SwitchRecomp/010093801237C000.sock` |
| `<runtime name>` | `runtime.name` of the hello (`SwitchRecomp`) |
| `<title id>` | 16 upper-case hex digits |
| Type | `AF_UNIX`, `SOCK_STREAM` |
| Folder | made with mode `0700`. If it exists, it must be a real folder (not a symlink) owned by the game's user with no group or other bits, or the module does not start the socket |
| Socket file | mode `0600` |
| Who may connect | the same user only. The server reads `SO_PEERCRED` of every connection and closes it at once when the uid differs (no message) |
| No `XDG_RUNTIME_DIR` | no socket (no `/tmp` fallback). The game log says `companion: ... refused to load (chk_module_load returned 3)` |
| Path already in use | if a live server answers on the path (another game process of the same title), this one does not start (returns 7). A dead socket file from an earlier run is removed and replaced |
| TCP / network | none |
| Clients at once | 8 (`limits.max_clients`) |
| Lifetime | from the module load (about 0.1 s after the game starts) to the game's exit; the file is removed at a normal exit |

The socket exists before the game runs its first frame. Reads sent then wait until the first frame (about 3 s after
start in tests).

## 4. Framing

Both directions: a 4-byte **little-endian** unsigned length `L`, then `L` bytes of one message.

- A message is one JSON object, UTF-8, no byte order mark.
- Client messages: `L` at most `limits.max_message` (65,536). A longer one gets error `too_large` and the server
  closes the connection.
- Server messages have no fixed upper bound; a `read` answer is at most about 1.4 MB (1 MiB of data as base64 plus
  the JSON around it).

### Why JSON (draft 0)

Every language reads it with its standard library, so the second-screen side needs no codec of its own; one
encoding covers control and data. The cost: base64 makes data 4/3 larger and costs CPU on both sides, which is why a
read is capped at 1 MiB. The server thread does all encoding, not the game thread. A later draft may add a binary
data frame or shared memory for bulk data (the minimap grid is 14 MB); `caps` will say so.

### Numbers

- Guest addresses, lengths, ids, frame numbers and nanoseconds are JSON **integers**. Guest addresses are below
  2^37, so every value fits a 64-bit float exactly (JavaScript).
- The server accepts integers from 0 to 2^53 − 1 only: no sign, no fraction, no exponent. Anything else is
  `bad_json`.
- `title_id` and every `build_id` are hex **strings** (they do not fit a double).

## 5. Messages

The server speaks first. Then the client sends `read` messages; the server answers each with one `read` or one
`error` message.

### 5.1 `hello` (server → client, once, first)

```json
{"type":"hello","proto":0,
 "runtime":{"name":"SwitchRecomp","version":"unknown","abi":1},
 "game":{"title":"Metroid Dread","title_id":"010093801237C000",
         "build_id":"646761F643AFEBB379EDD5E6A5151AF2CEF93DC1000000000000000000000000"},
 "modules":[{"name":"rtld","base":134217728,"size":16384,"build_id":"6F8B1226CC8CD958021D6BFD226EBF23F892AB9B000000000000000000000000"},
            {"name":"main","base":134238208,"size":1923190784,"build_id":"646761F643AFEBB379EDD5E6A5151AF2CEF93DC1000000000000000000000000"},
            {"name":"subsdk0","base":2057433088,"size":6971392,"build_id":"50…"},
            {"name":"sdk","base":2064408576,"size":13844480,"build_id":"2D…"}],
 "guest_size":137438953472,
 "caps":["read"],
 "limits":{"max_message":65536,"max_ranges":256,"max_read_bytes":1048576,"max_pending":8,"max_clients":8}}
```

| Field | Type | Meaning |
|---|---|---|
| `type` | string | `"hello"` |
| `proto` | integer | protocol major version. Draft 0 is `0`. A client that does not know the number must disconnect |
| `runtime.name` | string | the runtime (`"SwitchRecomp"`); also the socket's folder name |
| `runtime.version` | string | the installed release's version (the `version` line of `update.txt` beside the program), or `"unknown"` (a build from source) |
| `runtime.abi` | integer | the layer-0 ABI version (`1`) |
| `game.title` | string | the game's name as the runtime knows it, may be `""` |
| `game.title_id` | string | 16 hex digits |
| `game.build_id` | string | 64 hex digits: the main module's 32-byte build id. Metroid Dread 2.1.0 = `646761F643AFEBB3…`; the first 16 digits are the usual short form. **Check it before using any offset** |
| `modules[]` | array | the game's code modules, in load order |
| `modules[].name` | string | `rtld`, `main`, `subsdk0`, `sdk`, … |
| `modules[].base` | integer | guest address of the module's start. Game offsets are `main` + offset |
| `modules[].size` | integer | bytes |
| `modules[].build_id` | string | 64 hex digits |
| `guest_size` | integer | size of the guest address space (128 GiB) |
| `caps` | array of strings | what this server can do: `"read"`, and `"state"` when the runtime offers game events (5.5). Ignore names you do not know |
| `limits` | object | the limits in section 7 |

Ignore unknown fields: later drafts only add fields.

### 5.2 `read` (client → server)

```json
{"type":"read","id":7,"ranges":[[1300000000,8],[134238208,4]]}
```

| Field | Type | Rule |
|---|---|---|
| `type` | string | `"read"` |
| `id` | integer | required, 0 … 2^53 − 1. Chosen by the client; the answer repeats it. Use a new id per read |
| `ranges` | array of `[address, length]` | required, 1 … 256 pairs. `address`: guest address, integer. `length`: 1 … 1,048,576. The lengths together at most 1,048,576 |
| anything else | any | ignored |

The server checks the message at once. A bad one gets an `error` at once (section 6). A good one waits for the next
frame of the game's main thread: at the end of that frame the server copies every range of every waiting read,
then answers.

### 5.3 `read` answer (server → client)

```json
{"type":"read","id":7,"frame":2817,"time_ns":1286439841617400,"presents_since_last":1,
 "frame_cost_ns":7524,"wait_ns":6112385,
 "results":[{"ok":false,"error":"unmapped"},{"ok":true,"data":"AAAAAA=="}]}
```

| Field | Type | Meaning |
|---|---|---|
| `type` | string | `"read"` |
| `id` | integer | the read's id |
| `frame` | integer | the runtime's count of presented images at the frame the read ran in. Every read answered in the same frame has the same number. It counts every present, so it jumps over images that another thread presented (loading screens) |
| `time_ns` | integer | `CLOCK_MONOTONIC` of the game process when that frame's hook started, ns. Same clock as `clock_gettime(CLOCK_MONOTONIC)` / Python `time.monotonic_ns()` on the same machine |
| `presents_since_last` | integer | images presented since the previous hook call, this one included. `1` in steady play. Above 1: the game was loading (another thread presented), so the game's main loop did not run in between. `0` only for the first frame of the process |
| `frame_cost_ns` | integer | time the module spent in that frame's hook (all reads of all clients answered in that frame), ns. This is the delay the reads added to the game |
| `wait_ns` | integer | from the server accepting the read to the hook that ran it, ns (both on the server's clock) |
| `results` | array | one entry per range, in the request's order |
| `results[].ok` | boolean | `true`: `data` holds the bytes |
| `results[].data` | string | standard base64 (RFC 4648, with `=` padding) of exactly `length` bytes, present only when `ok` |
| `results[].error` | string | present only when not `ok`: `"unmapped"` (some byte of the range is not readable guest memory at that frame), `"bad_range"`, `"platform"` (the platform cannot read safely; draft 0 only on non-Linux builds) |

A failed range does not fail the read: the other ranges are still copied from the same frame.

### 5.4 `error` (server → client)

```json
{"type":"error","id":6,"code":"too_large","message":"the ranges add up to more than limits.max_read_bytes"}
```

| Field | Type | Meaning |
|---|---|---|
| `type` | string | `"error"` |
| `id` | integer or `null` | the request's id when the server could read one, else `null` |
| `code` | string | section 6 |
| `message` | string | for people; do not parse it |

### 5.5 `state` (client → server, when `caps` has `"state"`)

```json
{"type":"state","id":9,"since":12}
```

The answer comes at once, from a copy the module makes at the end of each frame (no wait for the next frame):

```json
{"type":"state","id":9,"frame":5385,"run":"running","splits":2,"real_ns":44070000000,"game_ns":44070000000,
 "area":"s208_bossrush_strong_rcs_x2","room":"collision_camera_021","event_seq":14,
 "events":[{"seq":13,"frame":4159,"kind":"boss","name":"SP_RCW_000A_chozorobotsoldier"},
           {"seq":14,"frame":5385,"kind":"boss","name":"SP_RCW_001_chozorobotsoldier"}]}
```

| Field | Type | Meaning |
|---|---|---|
| `since` | integer, optional | send only events with a higher `seq` (default 0: all the ring holds) |
| `frame` | integer | the frame the copy was made at |
| `run` | string | the speedrun timer: `"idle"`, `"running"` or `"finished"` |
| `splits`, `real_ns`, `game_ns` | integer | splits made, real time and time without loads of the run |
| `area`, `room` | string | the game's own names (`s010_cave`, `collision_camera_002`), `""` before the first |
| `event_seq` | integer | `seq` of the newest event; poll with `since` set to it |
| `events[]` | array | oldest first; the ring holds the last 32, so a client that polls less than once per 32 events misses some (it sees a gap in `seq`) |
| `events[].kind` | string | `newgame`, `load`, `area`, `room`, `item`, `boss`, `emmi`, `death` |
| `events[].name` | string | what the game named: the area, room, boss spawn point, starting area of a new game; may be `""` |

## 6. Errors

| `code` | When | Connection |
|---|---|---|
| `bad_json` | not one JSON object; a key or `type` that is not a plain string; a number that is negative, fractional, has an exponent or is ≥ 2^53; a range that is not a pair of integers; bytes after the object | stays open |
| `unknown_type` | `type` missing, or not `"read"` (or `"state"` when offered) | stays open |
| `bad_request` | `read` or `state` without an integer `id`; no `ranges` or an empty list; a range of length 0 | stays open |
| `too_large` | more than 256 ranges; lengths over 1,048,576 together | stays open |
| `too_large` | a message longer than 65,536 bytes (`id` `null`) | **closed** after the error |
| `busy` | 8 reads of this connection already wait for a frame; or the server is out of memory | stays open |
| `busy` | 8 clients already connected (`id` `null`), sent right after connect instead of `hello` | **closed** |

Other ways the server closes a connection, with no message: a peer of another user; more than 16 MiB of answers
the client has not read (a client that stops reading is dropped). After a close, connect again for a new `hello`.

Order: answers to reads come in the order the reads were accepted. An `error` is sent at once, so it can arrive
before the answer to an earlier read. Match by `id`.

## 7. Limits

| Name (in `hello.limits`) | Value |
|---|---|
| `max_message` | 65,536 bytes of JSON per client message |
| `max_ranges` | 256 ranges per read |
| `max_read_bytes` | 1,048,576 bytes per read (all ranges) |
| `max_pending` | 8 reads per connection waiting for a frame |
| `max_clients` | 8 connections |
| (not in hello) | 16 MiB of unread answers per connection |

## 8. Timing, consistency and cost

**When a read runs.** At the end of the game main thread's frame: after its update and render, after the frame
pacing wait, before the next frame's update. Every read waiting at that moment runs then. A read sent during a load
waits until the main thread presents again (about 10 s for the first load of a save). A client that needs a time-out
sets its own; closing the connection drops its waiting reads.

**When the answer leaves.** The module's server thread sends the answers. The game thread never wakes it (on a busy
machine a wake-up can hand the game thread's CPU to the woken thread); while a client waits for a read, the server
thread looks for finished reads every millisecond. So an answer leaves at most about 1 ms after its frame.

**Every frame.** Keep two reads in flight: then each frame has one waiting, and the client gets an answer for every
presented frame.

**What is consistent.** All ranges of one read, and all reads answered with the same `frame`, are copied in one
`chk_frame` call on the main thread, while the main thread writes nothing. For Metroid Dread a write-watch test
(every write to the minimap's data and Samus's position on it, over about 330 s of play, menus and one load) found
the main thread the only writer, so those read consistently. The game writes the position's x and y with two separate
stores; read at any other time, x can be one frame newer than y.

**What is not.** Other game threads and the runtime's own threads run in parallel with `chk_frame`. In Metroid Dread:
two polling threads on core 1 all the time, the audio renderer, the GPU thread and the input/cheat loop. Data they
write can tear. Check who writes an address before relying on it being consistent.

**Pointers.** A read cannot follow pointers. Read the pointer in one read and the target in a later one, and read the
pointer again in the same batch as the target to check it did not change.

**Cost.** `chk_frame` runs on the game's main thread, so its time delays the next frame. The cost is the reads: a few
µs per range (a check of the mapped blocks under a lock and one `process_vm_readv`), about 0.85 ms per MiB. With a
module loaded and nothing to read, `chk_frame` costs well under 1 µs. Keep each frame's reads under 1 ms
(`frame_cost_ns` in the answer).

**Timers (off by default).** Two environment variables log the cost, as median and max per 1,000 frames:

| Variable | Logs | Where |
|---|---|---|
| `SWR_COMPANION_STATS=1` | the time of each whole `chk_frame` call, measured by the runtime around the module | `Metroid Dread.log`: <samp>companion: chk_frame over 1000 frames (to frame N): median X us, max Y us</samp> |
| `CHK_SOCKET_STATS=1` | the socket module's read service, frames with reads only | stderr: <samp>chk_socket: read service over 1000 frames (to frame N): median X us, max Y us</samp> |

## 9. Example session

Bytes are shown as `[length] json`; addresses in decimal. The client reads the first 16 bytes of the `main` module
twice, then makes two mistakes.

```
connect $XDG_RUNTIME_DIR/SwitchRecomp/010093801237C000.sock

S: [1243] {"type":"hello","proto":0,"runtime":{"name":"SwitchRecomp","version":"0.6.2","abi":1},
           "game":{"title":"Metroid Dread","title_id":"010093801237C000","build_id":"646761F643AFEBB379ED…"},
           "modules":[{"name":"rtld","base":134217728,…},{"name":"main","base":134238208,…},…],"guest_size":…,
           "caps":["read"],"limits":{…}}
   client: proto is 0, build_id is the one it knows, main = 134238208

C: [  57] {"type":"read","id":1,"ranges":[[134238208,16]]}
C: [  57] {"type":"read","id":2,"ranges":[[134238208,16]]}
S: [ 177] {"type":"read","id":1,"frame":2213,"time_ns":…,"presents_since_last":1,"frame_cost_ns":4120,
           "wait_ns":610233,"results":[{"ok":true,"data":"…24 base64 characters…"}]}
S: [ 177] {"type":"read","id":2,"frame":2213,…}                           same frame: both waited for it

C: [   5] hello
S: [  86] {"type":"error","id":null,"code":"bad_json","message":"a message is one JSON object"}
C: [  41] {"type":"read","id":3,"ranges":[[0,8]]}
S: [ 120] {"type":"read","id":3,"frame":2214,…,"results":[{"ok":false,"error":"unmapped"}]}
```

The lengths and the version are illustrative.

A minimal client in Python (standard library only) that reads `main`'s first 16 bytes once per frame:

```python
import base64, glob, json, os, socket, struct

path = glob.glob(os.path.join(os.environ["XDG_RUNTIME_DIR"], "SwitchRecomp", "*.sock"))[0]
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM); s.connect(path)
buf = b""
def recv():
    global buf
    while len(buf) < 4 or len(buf) < 4 + struct.unpack_from("<I", buf)[0]:
        buf += s.recv(1 << 20)
    n = struct.unpack_from("<I", buf)[0]; m, buf = buf[4:4 + n], buf[4 + n:]
    return json.loads(m)
def send(obj):
    b = json.dumps(obj).encode(); s.sendall(struct.pack("<I", len(b)) + b)

hello = recv(); assert hello["proto"] == 0
main = next(m["base"] for m in hello["modules"] if m["name"] == "main")
for i in range(2):                       # two in flight: an answer every frame
    send({"type": "read", "id": i, "ranges": [[main, 16]]})
for i in range(2, 602):                  # about 10 s at 60 FPS
    a = recv(); send({"type": "read", "id": i, "ranges": [[main, 16]]})
    print(a["frame"], base64.b64decode(a["results"][0]["data"]).hex())
```

## 10. Versioning

- `proto` changes only for a change that breaks a draft-0 client. New messages, fields or capabilities are added
  without a change and listed in `caps`; clients ignore what they do not know.
- Layer 0 has its own `CHK_ABI_VERSION` (`1`), sent as `runtime.abi`. Structs carry `struct_size` and only grow.
- Draft 0 has no compatibility promise: names, paths, fields and limits may change before draft 1.

## 11. Not in draft 0

Writes, calls into the game, input, drawing, shared memory for bulk data and Windows. Each would be a separate,
opt-in change. Game events (5.5) are the one place the runtime brings game knowledge: the event names come from the
game's own script calls, listed in [speedrun.md](speedrun.md).
