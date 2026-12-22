import json
import subprocess
import sys
import tempfile
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
SCHEMA = {
    "commands": {
        "Echo": {"id": 1, "type": "bytes", "result": "bytes", "capability": "echo"},
        "Negative": {"id": 2, "type": "i32", "result": "bool", "capability": "echo"},
        "Flag": {"id": 3, "type": "bool", "result": "i32", "capability": "echo"},
        "Denied": {"id": 4, "type": "bytes", "result": "bytes", "capability": "admin"},
    },
    "events": {"Packet": {"id": 1, "type": "bytes"}},
}

HOST = """
namespace Bridge;
using std;

public buffer HandleEcho(in buffer data) {
    i32 length = Buffer.Length(in data);
    mut buffer copy = Buffer.New(length);
    Buffer.Copy(in data, 0, ref copy, 0, length);
    return copy;
}

public bool HandleNegative(i32 value) => value < 0;
public i32 HandleFlag(bool value) => value ? -7 : 7;

public i32 Main() {
    if (Args.Count() == 0) {
        buffer data = Str.ToBuffer("event");
        buffer packet = EmitPacket(in data);
        Console.WriteBytes(in packet, Buffer.Length(in packet));
        return 0;
    }
    buffer text = Str.ToBuffer(Args.Get(0));
    i32 length = Buffer.Length(in text);
    mut buffer input = Buffer.New(length + 1);
    Buffer.Copy(in text, 0, ref input, 0, length);
    buffer reply = Dispatch(in input, length);
    Console.WriteBytes(in reply, Buffer.Length(in reply));
    return 0;
}
"""

CLIENT = """
const assert = require("node:assert/strict");
const host = (...args) => require("node:child_process").execFileSync("./host", args, {encoding:"utf8"});
const sent = [];
global.window = { nife: {send: text => sent.push(text)} };
require("./bridge.js");
const receive = window.nife.onmessage;
const {commands, events} = window.bridge;
async function run() {
    for (const bad of ["00", "01010000000003", "01010100008003", "0101010000000g",
        "010101000000030", "01050100000003", "01040100000003", "02010100000003",
        "0103010000000102", "01030100000001", "010201000000020000", "0101010000000200000000",
        "01010100000003" + "00".repeat(32762)]) assert.equal(host(bad), "");
    await assert.rejects(commands.Echo([]), TypeError);
    await assert.rejects(commands.Echo(new Uint8Array(32762)), RangeError);
    await assert.rejects(commands.Negative(2147483648), TypeError);
    await assert.rejects(commands.Flag(0), TypeError);
    const bytes = Uint8Array.of(0, 128, 255);
    const max = new Uint8Array(32761).fill(255);
    const calls = [commands.Echo(bytes), commands.Echo(max), commands.Echo(new Uint8Array()),
                   commands.Negative(-2147483648), commands.Flag(true)];
    assert.equal(sent[1].length, 65536);
    const replies = sent.map(text => host(text));
    receive(replies[0].replace(/^0201/, "0202"));
    receive(replies[0].slice(0, 12) + "0101");
    receive(replies[3].slice(0, -2) + "02");
    replies.reverse().forEach(receive);
    assert.deepEqual(await Promise.all(calls), [bytes, max, new Uint8Array(), true, -7]);
    const packets = [];
    const off = events.Packet(data => packets.push(data));
    const packet = host();
    receive(packet.replace(/^030100/, "030101"));
    receive(packet + "xx");
    receive(packet);
    off();
    receive(packet);
    assert.deepEqual(packets, [new TextEncoder().encode("event")]);
}
run().catch(error => { console.error(error); process.exit(1); });
"""


def browser(compiler, packer, native, work, env):
    work.mkdir()
    schema = work / "schema.json"
    schema.write_text(json.dumps(SCHEMA))
    subprocess.run([sys.executable, ROOT / "tools/webframe_bridge/generate.py", schema,
                    work, "--grant", "echo"], check=True)
    web = work / "web"
    web.mkdir()
    (work / "bridge.js").rename(web / "bridge.js")
    (work / "webframe.json").write_text(json.dumps({
        "name": "Typed bridge", "entry": "index.html", "width": 640, "height": 480}))
    (web / "index.html").write_text('<script src="bridge.js"></script><script src="test.js"></script>')
    (web / "test.js").write_text("""
        window.addEventListener("unhandledrejection", e => window.nife.send(String(e.reason)));
        window.addEventListener("load", async () => {
            const input = new Uint8Array([0, 127, 128, 255]);
            const output = await window.bridge.commands.Echo(input);
            const negative = await window.bridge.commands.Negative(-1);
            window.nife.send(String(output) === String(input) && negative ? "ok" : "failed");
        });
    """)
    handlers = HOST.split("public i32 Main()")[0].replace("using std;", "using std;\nusing WebFrame;")
    (work / "host.nife").write_text(handlers + """
public i32 Main() {
    u64 host = WebFrame.Open("Typed bridge", 640, 480, "app.nwap");
    if (host == 0 || WebFrame.Load(host, "index.html") != 0) { return 1; }
    mut buffer data = Buffer.New(65537);
    mut buffer event = Buffer.New(1024);
    mut bool loaded = false;
    mut i32 n = 0;
    while (true) {
        if (WebFrame.Wait(host, 50) < 0) { return 2; }
        if (WebFrame.Poll(host, ref event, 1024) > 0) {
            if (WebFrame.EventKind(in event) == WebFrame.EventLoadFinished()) { loaded = true; }
            if (WebFrame.EventKind(in event) >= WebFrame.EventLoadFailed()) { return 3; }
        }
        if (n == 0) { n = WebFrame.PollMessage(host, ref data, 65537); }
        if (!loaded || n == 0) { continue; }
        if (n == 2 && data[0] == 111 && data[1] == 107) { break; }
        buffer reply = Dispatch(in data, n);
        i32 length = Buffer.Length(in reply);
        if (length == 0 || WebFrame.SendBuffer(host, in reply, length) < 0) { return 4; }
        n = 0;
    }
    WebFrame.Close(host);
    return 0;
}
""")
    subprocess.run([packer, "pack", ".", "-o", "app.nwap"], cwd=work, check=True)
    subprocess.run([compiler, "--target", "linux-x64", "--native-dir", native, "-o", "host",
                    "host.nife", "bridge.nife"], cwd=work, check=True)
    subprocess.run(["./host"], cwd=work, env=env, timeout=30, check=True)


def main():
    compiler = Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory() as temp:
        work = Path(temp)
        schema = work / "schema.json"
        schema.write_text(json.dumps(SCHEMA))
        generate = [sys.executable, ROOT / "tools/webframe_bridge/generate.py", schema, work]
        subprocess.run(generate, check=True)
        assert "Handle" not in (work / "bridge.nife").read_text()
        subprocess.run([*generate, "--grant", "echo"], check=True)
        (work / "host.nife").write_text(HOST)
        (work / "test.js").write_text(CLIENT)
        subprocess.run([compiler, "--target", "linux-x64", "-o", "host", "host.nife", "bridge.nife"],
                       cwd=work, check=True)
        subprocess.run(["node", "test.js"], cwd=work, check=True, timeout=40)
        schema.write_text('{"commands":{},"commands":{},"events":{}}')
        assert subprocess.run(generate, capture_output=True).returncode == 2


if __name__ == "__main__":
    main()
