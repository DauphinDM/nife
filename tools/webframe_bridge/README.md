# WebFrame bridge

Save this trusted build input as `schema.json`:

```json
{
  "commands": {
    "Negative": {"id": 1, "type": "i32", "result": "bool", "capability": "math"}
  },
  "events": {
    "Packet": {"id": 1, "type": "bytes"}
  }
}
```

Run `python3 tools/webframe_bridge/generate.py schema.json generated --grant math`.
Repeat `--grant` for each allowed capability. Without grants, dispatch denies every command.
Only granted handlers are compiled into the dispatch table. Grants apply to the entire page;
do not grant capabilities to untrusted content. Validate application-specific arguments in handlers.

Compile `generated/bridge.nife` alongside a handler file:

```nife
namespace Bridge;
using std;

public bool HandleNegative(i32 value) => value < 0;
```

In the host's `WebFrame.PollMessage` loop, pass each positive byte count to
`buffer reply = Bridge.Dispatch(in message, length);`. Send nonempty replies with
`WebFrame.SendBuffer(host, in reply, Buffer.Length(in reply))`.
Send `Bridge.EmitPacket(in data)` buffers the same way. Empty output means malformed,
denied, unknown or oversized; do not send it.

Pack `generated/bridge.js` as a classic script and load it before the app. It owns
`window.nife.onmessage`. Each event has one listener; registration returns an unsubscribe function.

```js
const off = window.bridge.events.Packet(bytes => console.log(bytes));
const negative = await window.bridge.commands.Negative(-3);
```

Names start with an uppercase ASCII letter followed by up to 47 ASCII letters or digits.
Keep IDs stable and unique within each group (1–255). Regenerate both ends together.
Types are `bool`, `i32` and `bytes` (JS `Uint8Array`, Nife `in buffer` argument or `buffer` result).
The ABI 2 text frame is hex: kind (1 request, 2 reply, 3 event), ID, little-endian
positive i32 request number (zero for events), type (1 bool, 2 i32, 3 bytes), then
one payload (0/1 byte, little-endian i32, or up to 32,761 bytes).
The client matches replies by request number, ID and type, allows 256 pending calls,
and rejects unanswered calls after 30 seconds. A timeout does not cancel host work.

Linux round trip: `python3 tests/webframe_bridge.py /path/to/nifec` (requires Node).
