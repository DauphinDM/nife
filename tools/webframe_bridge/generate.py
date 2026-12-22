import argparse
import json
import re
from pathlib import Path


TYPES = {"bool": 1, "i32": 2, "bytes": 3}


def unique(pairs):
    result = dict(pairs)
    if len(result) != len(pairs):
        raise ValueError("duplicate schema key")
    return result


def validate(schema, grants):
    if not isinstance(schema, dict) or schema.keys() != {"commands", "events"}:
        raise ValueError("expected commands and events")
    capabilities = set()
    for group, items in schema.items():
        if not isinstance(items, dict):
            raise ValueError("expected named entries")
        codes = set()
        for name, spec in items.items():
            fields = {"id", "type"}
            if group == "commands":
                fields.update(("result", "capability"))
            if not re.fullmatch("[A-Z][A-Za-z0-9]{0,47}", name) or not isinstance(spec, dict) or spec.keys() != fields:
                raise ValueError(f"invalid entry: {name}")
            code = spec["id"]
            if type(code) is not int or not 1 <= code <= 255 or code in codes:
                raise ValueError(f"invalid or duplicate id: {name}")
            codes.add(code)
            for key in fields & {"type", "result"}:
                if not isinstance(spec[key], str) or spec[key] not in TYPES:
                    raise ValueError(f"invalid type: {name}")
            if group == "commands":
                cap = spec["capability"]
                if not isinstance(cap, str) or not re.fullmatch("[a-z][a-z0-9.-]*", cap):
                    raise ValueError(f"invalid capability: {name}")
                capabilities.add(cap)
    if set(grants) - capabilities:
        raise ValueError("unknown capability grant")


def encoder(name, kind, code, typ):
    param, size, write = {
        "bool": ("bool", "1", "frame[7] = value ? 1 : 0;"),
        "i32": ("i32", "4", "Buffer.Write32(ref frame, 7, value);"),
        "bytes": ("in buffer", "Buffer.Length(in value)", "Buffer.Copy(in value, 0, ref frame, 7, size);"),
    }[typ]
    reply = kind == 2
    return f"""
{'private' if reply else 'public'} buffer {name}({'i32 request, ' if reply else ''}{param} value) {{
    i32 size = {size};
    if (size > 32761) {{ return Buffer.New(0); }}
    mut buffer frame = Buffer.New(7 + size);
    frame[0] = {kind};
    frame[1] = {code};
    Buffer.Write32(ref frame, 2, {'request' if reply else '0'});
    frame[6] = {TYPES[typ]};
    {write}
    mut buffer text = Buffer.New(2 * (7 + size));
    if (!Buffer.HexEncode(in frame, ref text)) {{ return Buffer.New(0); }}
    return text;
}}
"""


def host(schema, grants):
    source = "namespace Bridge;\nusing std;\n"
    for name, spec in schema["events"].items():
        source += encoder("Emit" + name, 3, spec["id"], spec["type"])
    dispatch = """
public buffer Dispatch(in buffer message, i32 length) {
    if (length < 14 || length > 65536 || length > Buffer.Length(in message) || length % 2 != 0) {
        return Buffer.New(0);
    }
    mut buffer text = Buffer.New(length);
    Buffer.Copy(in message, 0, ref text, 0, length);
    mut buffer frame = Buffer.New(length / 2);
    if (Buffer.HexDecode(in text, ref frame) != length / 2) { return Buffer.New(0); }
    i32 request = Buffer.Read32(in frame, 2);
    if (frame[0] != 1 || request <= 0) { return Buffer.New(0); }
"""
    for name, spec in schema["commands"].items():
        if spec["capability"] not in grants:
            continue
        code, typ, result = spec["id"], spec["type"], spec["result"]
        source += encoder("Reply" + name, 2, code, result)
        check, arg = {
            "bool": ("length == 16 && frame[7] <= 1", "frame[7] == 1"),
            "i32": ("length == 22", "Buffer.Read32(in frame, 7)"),
            "bytes": ("length >= 14", "in payload"),
        }[typ]
        dispatch += f"""    if (frame[1] == {code} && frame[6] == {TYPES[typ]} && {check}) {{
"""
        if typ == "bytes":
            dispatch += """        mut buffer payload = Buffer.New(length / 2 - 7);
        Buffer.Copy(in frame, 7, ref payload, 0, length / 2 - 7);
"""
        output = "buffer" if result == "bytes" else result
        dispatch += f"""        {output} answer = Handle{name}({arg});
        return Reply{name}(request, {'in ' if result == 'bytes' else ''}answer);
    }}
"""
    return source + dispatch + "    return Buffer.New(0);\n}\n"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("schema", type=Path)
    parser.add_argument("out", type=Path)
    parser.add_argument("--grant", action="append", default=[])
    args = parser.parse_args()
    try:
        schema = json.loads(args.schema.read_text(), object_pairs_hook=unique)
        validate(schema, args.grant)
    except ValueError as error:
        parser.error(str(error))
    js = Path(__file__).with_name("client.js").read_text()
    js += "((commands, events, call, listen) => {\n"
    for name, spec in schema["commands"].items():
        js += f'commands.{name} = value => call({spec["id"]}, {TYPES[spec["type"]]}, {TYPES[spec["result"]]}, value);\n'
    for name, spec in schema["events"].items():
        js += f'events.{name} = callback => listen({spec["id"]}, {TYPES[spec["type"]]}, callback);\n'
    args.out.mkdir(parents=True, exist_ok=True)
    (args.out / "bridge.js").write_text(js + "});\n")
    (args.out / "bridge.nife").write_text(host(schema, args.grant))


if __name__ == "__main__":
    main()
