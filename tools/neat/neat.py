#!/usr/bin/env python3
"""Neat UI compiler: XML layouts + CSS -> a Nife.WebFrame asset project."""
import argparse
import html
import json
import re
import shutil
import subprocess
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

HERE = Path(__file__).resolve().parent
NAME_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_.-]*$")
CLASS_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_-]*$")
ASSET_RE = re.compile(r"^[A-Za-z0-9_][A-Za-z0-9_.-]*(/[A-Za-z0-9_][A-Za-z0-9_.-]*)*$")
CSS_FORBIDDEN = re.compile(r"@import|</style|javascript:|expression\s*\(", re.I)
INTERACTIVE = {
    "button": ("click",),
    "input": ("input", "change"),
    "textarea": ("input", "change"),
    "checkbox": ("change",),
    "select": ("change",),
    "slider": ("input", "change"),
}
ALLOWED_ATTRS = {
    "row": {"id", "class", "aria-label"}, "col": {"id", "class", "aria-label"},
    "panel": {"id", "class", "aria-label"}, "card": {"id", "class", "aria-label"},
    "scroll": {"id", "class", "aria-label"}, "grid": {"id", "class", "aria-label", "cols"},
    "spacer": {"id", "class", "aria-label"}, "divider": {"id", "class", "aria-label"},
    "text": {"id", "class", "aria-label", "muted"}, "label": {"id", "class", "aria-label", "muted"},
    "badge": {"id", "class", "aria-label", "muted"}, "heading": {"id", "class", "aria-label", "level"},
    "button": {"id", "class", "aria-label", "action", "kind", "disabled", "detail"},
    "input": {"id", "class", "aria-label", "type", "name", "value", "placeholder", "min", "max", "step", "disabled", "readonly", "required", "events"},
    "textarea": {"id", "class", "aria-label", "name", "placeholder", "rows", "cols", "value", "disabled", "readonly", "events"},
    "checkbox": {"id", "class", "aria-label", "name", "value", "checked", "disabled", "events", "detail", "label-width"},
    "select": {"id", "class", "aria-label", "name", "value", "disabled", "events"},
    "option": {"value", "selected"},
    "slider": {"id", "class", "aria-label", "name", "min", "max", "step", "value", "disabled", "events"},
    "progress": {"id", "class", "aria-label", "value", "max", "disabled"},
    "image": {"id", "class", "aria-label", "src", "alt"},
    "webview": {"id", "class", "aria-label", "src", "title", "toolbar", "sandbox"},
    "webframe": {"id", "class", "aria-label", "src", "title", "toolbar", "sandbox"},
}
CONTAINERS = {"row", "col", "panel", "card", "grid", "scroll", "webview", "webframe"}

class NeatError(Exception):
    pass

def esc(value):
    return html.escape(str(value), quote=True)

def check_id(value):
    if value is None or value == "":
        return None
    if not NAME_RE.fullmatch(value):
        raise NeatError(f"invalid id '{value}'")
    return value

def check_classes(value):
    if not value:
        return []
    out = []
    for token in str(value).split():
        if not CLASS_RE.fullmatch(token):
            raise NeatError(f"invalid class '{token}'")
        if token not in out:
            out.append(token)
    return out

def bool_attr(value, name):
    if value is None:
        return False
    low = str(value).strip().lower()
    if low in ("true", "1", "yes", "on", ""):
        return True
    if low in ("false", "0", "no", "off"):
        return False
    raise NeatError(f"attribute '{name}' must be true or false")

def safe_asset(value, name, allow_url=False):
    if value is None:
        return None
    text = str(value).strip()
    if not text:
        return ""
    if allow_url:
        if re.match(r"^[A-Za-z][A-Za-z0-9+.-]*:", text):
            if not re.match(r"^https?://", text, re.I):
                raise NeatError(f"attribute '{name}' only allows http(s) URLs or local paths")
            return text
    if "\\" in text or text.startswith("/") or ".." in text.split("/") or re.search(r"[\x00-\x1f\x7f]", text):
        raise NeatError(f"unsafe path in attribute '{name}'")
    if not ASSET_RE.fullmatch(text):
        raise NeatError(f"invalid path in attribute '{name}'")
    return text

def parse_int(value, name, lo, hi, default):
    if value is None:
        return default
    try:
        number = int(str(value).strip(), 10)
    except ValueError:
        raise NeatError(f"attribute '{name}' must be an integer")
    if number < lo or number > hi:
        raise NeatError(f"attribute '{name}' must be between {lo} and {hi}")
    return number

def read_text_input(el):
    return "" if el.text is None else el.text

def compile_xml(xml_text, css_text="", *, title=None, width=None, height=None, name=None):
    if CSS_FORBIDDEN.search(css_text or ""):
        raise NeatError("CSS uses a forbidden construct (@import, javascript:, expression(), or </style)")
    for url in re.findall(r"url\(\s*['\"]?([^)'\"]+)", css_text or "", re.I):
        if re.match(r"^(?:https?:)?//", url, re.I):
            raise NeatError("CSS cannot load remote url() resources")
    try:
        root = ET.fromstring(xml_text)
    except ET.ParseError as exc:
        raise NeatError(f"XML parse error: {exc}")
    if root.tag != "ui":
        raise NeatError("root element must be <ui>")
    if "style" in root.attrib:
        raise NeatError("style attributes are not supported; use CSS")
    allowed_root = {"title", "name", "width", "height", "theme", "class"}
    unknown = set(root.attrib) - allowed_root
    if unknown:
        raise NeatError(f"unsupported <ui> attribute(s): {', '.join(sorted(unknown))}")
    app_title = str(title if title is not None else root.attrib.get("title", "Neat App"))
    app_name = str(name if name is not None else root.attrib.get("name", app_title))
    app_width = parse_int(width if width is not None else root.attrib.get("width"), "width", 1, 16384, 960)
    app_height = parse_int(height if height is not None else root.attrib.get("height"), "height", 1, 16384, 640)
    if not app_title.strip() or len(app_title.encode("utf-8")) > 64:
        raise NeatError("title must be 1..64 UTF-8 bytes")
    theme = root.attrib.get("theme", "auto").strip().lower()
    if theme not in ("auto", "dark", "light"):
        raise NeatError("theme must be auto, dark, or light")
    seen_ids = set()
    counter = [0]
    def next_id():
        counter[0] += 1
        return f"neat-{counter[0]}"
    def take_id(el, tag):
        value = check_id(el.attrib.get("id"))
        if value:
            if value in seen_ids:
                raise NeatError(f"duplicate id '{value}'")
            seen_ids.add(value)
            return value
        return next_id()
    def compile_children(el, parent_tag):
        out = []
        for child in list(el):
            if not isinstance(child.tag, str):
                continue
            if (el.text or "").strip() and el is not child:
                pass
            out.append(compile_element(child))
        text = "".join([el.text or ""] + [c.tail or "" for c in list(el)]).strip()
        if text and parent_tag not in ("button", "text", "label", "heading", "badge", "checkbox", "option"):
            raise NeatError(f"<{parent_tag}> cannot contain loose text '{text[:24]}'")
        return "".join(out)
    def classes_for(el, tag, extra=()):
        classes = [f"neat-{tag}"]
        classes.extend(extra)
        classes.extend(check_classes(el.attrib.get("class")))
        return " ".join(dict.fromkeys(classes))
    def attrs(id_value, classes, extra_attrs=None):
        result = [f'data-neat-id="{esc(id_value)}"', f'class="{esc(classes)}"']
        for key, value in (extra_attrs or {}).items():
            if value is not None and value is not False:
                result.append(f'{key}="{esc(value)}"')
        return " ".join(result)
    def detail_span(el):
        detail = el.attrib.get("detail")
        return f'<small class="neat-detail">{esc(detail.strip())}</small>' if detail and detail.strip() else ""

    def compile_element(el):
        tag = el.tag
        if "style" in el.attrib:
            raise NeatError("style attributes are not supported; use CSS")
        if tag == "option":
            raise NeatError("<option> is only valid inside <select>")
        if tag not in {
            "row","col","panel","card","grid","scroll","spacer","divider","text","label",
            "heading","badge","button","input","textarea","checkbox","select","slider",
            "progress","image","webview","webframe"
        }:
            raise NeatError(f"unsupported element <{tag}>")
        unknown_attrs = set(el.attrib) - ALLOWED_ATTRS[tag]
        if unknown_attrs:
            raise NeatError(f"unsupported <{tag}> attribute(s): {', '.join(sorted(unknown_attrs))}")
        id_value = check_id(el.attrib.get("id"))
        event_id = id_value or next_id()
        if id_value and id_value in seen_ids:
            raise NeatError(f"duplicate id '{id_value}'")
        if id_value:
            seen_ids.add(id_value)
        def common(extra_classes=(), more=None):
            cls = classes_for(el, "webview" if tag == "webframe" else tag, extra_classes)
            extra = {}
            if id_value:
                extra["id"] = id_value
            extra.update(more or {})
            if el.attrib.get("aria-label") is not None and "aria-label" not in extra:
                extra["aria-label"] = el.attrib.get("aria-label")
            return attrs(event_id, cls, extra)
        if tag in ("row", "col", "panel", "card", "scroll"):
            body = compile_children(el, tag)
            return f'<div {common()}>{body}</div>'
        if tag == "grid":
            cols = parse_int(el.attrib.get("cols"), "cols", 1, 8, 2)
            body = compile_children(el, tag)
            return f'<div {common((), {"data-cols": cols})}>{body}</div>'
        if tag == "spacer":
            if list(el) or (el.text or "").strip():
                raise NeatError("<spacer> cannot have content")
            return f'<div {common()}></div>'
        if tag == "divider":
            if list(el) or (el.text or "").strip():
                raise NeatError("<divider> cannot have content")
            return f'<hr {common()}>'
        if tag in ("text", "label", "heading", "badge", "button"):
            if list(el):
                raise NeatError(f"<{tag}> cannot contain child elements")
            text = (el.text or "").strip()
            if tag == "button":
                action = str(el.attrib.get("action", "click"))
                if not re.fullmatch(r"[A-Za-z0-9_.:-]*", action):
                    raise NeatError("invalid button action")
                kind = str(el.attrib.get("kind", "")).strip().lower()
                classes = []
                if kind:
                    if kind not in ("primary", "secondary", "ghost", "danger"):
                        raise NeatError("button kind must be primary, secondary, ghost, or danger")
                    classes.append(f"neat-button-{kind}")
                events = " ".join(INTERACTIVE["button"])
                detail = detail_span(el)
                return (f'<button type="button" {common(classes, {"data-neat-event": events, "data-neat-action": action, "disabled": "disabled" if bool_attr(el.attrib.get("disabled"), "disabled") else None})}>'
                        f'<span class="neat-label-text">{esc(text)}</span>{detail}</button>')
            if tag == "heading":
                level = parse_int(el.attrib.get("level"), "level", 1, 6, 2)
                cls = [f"neat-heading-{level}"] if level != 2 else []
                return f'<h{level} {common(cls)}>{esc(text)}</h{level}>'
            classes = ["neat-muted"] if bool_attr(el.attrib.get("muted"), "muted") else []
            html_tag = "label" if tag == "label" else "span"
            return f'<{html_tag} {common(classes)}>{esc(text)}</{html_tag}>'
        if tag == "input":
            if list(el):
                raise NeatError("<input> cannot contain child elements")
            typ = str(el.attrib.get("type", "text")).strip().lower()
            if typ not in ("text","password","email","number","search","url","tel"):
                raise NeatError("unsupported input type")
            events = " ".join(INTERACTIVE["input"])
            more = {
                "type": typ,
                "name": el.attrib.get("name"),
                "value": el.attrib.get("value"),
                "placeholder": el.attrib.get("placeholder"),
                "min": el.attrib.get("min"),
                "max": el.attrib.get("max"),
                "step": el.attrib.get("step"),
                "data-neat-event": (el.attrib.get("events") or events),
                "data-neat-name": el.attrib.get("name"),
                "disabled": "disabled" if bool_attr(el.attrib.get("disabled"), "disabled") else None,
                "readonly": "readonly" if bool_attr(el.attrib.get("readonly"), "readonly") else None,
                "required": "required" if bool_attr(el.attrib.get("required"), "required") else None,
                "aria-label": el.attrib.get("aria-label"),
            }
            allowed = {"id","class","type","name","value","placeholder","min","max","step","disabled","readonly","required","events","aria-label"}
            unknown = set(el.attrib) - allowed
            if unknown: raise NeatError(f"unsupported <input> attribute(s): {', '.join(sorted(unknown))}")
            return f'<input {common((), more)}>'
        if tag == "textarea":
            if list(el):
                raise NeatError("<textarea> cannot contain child elements")
            events = " ".join(INTERACTIVE["textarea"])
            more = {
                "name": el.attrib.get("name"), "placeholder": el.attrib.get("placeholder"),
                "rows": el.attrib.get("rows"), "cols": el.attrib.get("cols"),
                "data-neat-event": (el.attrib.get("events") or events),
                "data-neat-name": el.attrib.get("name"),
                "disabled": "disabled" if bool_attr(el.attrib.get("disabled"), "disabled") else None,
                "readonly": "readonly" if bool_attr(el.attrib.get("readonly"), "readonly") else None,
                "aria-label": el.attrib.get("aria-label"),
            }
            allowed = {"id","class","name","placeholder","rows","cols","disabled","readonly","events","aria-label","value"}
            unknown = set(el.attrib) - allowed
            if unknown: raise NeatError(f"unsupported <textarea> attribute(s): {', '.join(sorted(unknown))}")
            value = el.attrib.get("value", el.text or "")
            return f'<textarea {common(("neat-textarea",), more)}>{esc(value)}</textarea>'
        if tag == "checkbox":
            if list(el):
                raise NeatError("<checkbox> cannot contain child elements")
            events = " ".join(INTERACTIVE["checkbox"])
            label = (el.text or "").strip()
            label_width = parse_int(el.attrib.get("label-width"), "label-width", 0, 2147483647, 0)
            label_attr = f' data-neat-label-width="{label_width}"' if label_width > 0 else ""
            more = {
                "id": id_value, "type": "checkbox", "name": el.attrib.get("name"), "value": el.attrib.get("value", "on"),
                "checked": "checked" if bool_attr(el.attrib.get("checked"), "checked") else None,
                "disabled": "disabled" if bool_attr(el.attrib.get("disabled"), "disabled") else None,
                "data-neat-event": (el.attrib.get("events") or events),
                "data-neat-name": el.attrib.get("name"),
                "aria-label": el.attrib.get("aria-label"),
            }
            allowed = {"id","class","name","value","checked","disabled","events","aria-label","detail","label-width"}
            unknown = set(el.attrib) - allowed
            if unknown: raise NeatError(f"unsupported <checkbox> attribute(s): {', '.join(sorted(unknown))}")
            return f'<label class="{esc(classes_for(el, "check"))}"><input {attrs(event_id, "neat-input", more)}><span class="neat-label-text"{label_attr}>{esc(label)}</span>{detail_span(el)}</label>'
        if tag == "select":
            events = " ".join(INTERACTIVE["select"])
            entries = []
            for child in list(el):
                if child.tag != "option":
                    raise NeatError("<select> only accepts <option> children")
                if "style" in child.attrib:
                    raise NeatError("style attributes are not supported; use CSS")
                unknown_child = set(child.attrib) - ALLOWED_ATTRS["option"]
                if unknown_child:
                    raise NeatError(f"unsupported <option> attribute(s): {', '.join(sorted(unknown_child))}")
                if list(child):
                    raise NeatError("<option> cannot contain child elements")
                if (child.tail or "").strip():
                    raise NeatError("<select> cannot contain loose text")
                text = (child.text or "").strip()
                value = child.attrib.get("value", text)
                entries.append((value, text, bool_attr(child.attrib.get("selected"), "selected")))
            want = el.attrib.get("value")
            active = -1
            for index, (value, _, selected) in enumerate(entries):
                if selected or (want and value == want):
                    active = index
            if active < 0 and entries:
                active = 0
            options = [
                f'<option value="{esc(value)}"{" selected" if index == active else ""}>{esc(text)}</option>'
                for index, (value, text, _) in enumerate(entries)
            ]
            text = (el.text or "").strip()
            if text: raise NeatError("<select> cannot contain loose text")
            more = {
                "name": el.attrib.get("name"),
                "disabled": "disabled" if bool_attr(el.attrib.get("disabled"), "disabled") else None,
                "data-neat-event": (el.attrib.get("events") or events),
                "data-neat-name": el.attrib.get("name"),
                "aria-label": el.attrib.get("aria-label"),
            }
            allowed = {"id","class","name","value","disabled","events","aria-label"}
            unknown = set(el.attrib) - allowed
            if unknown: raise NeatError(f"unsupported <select> attribute(s): {', '.join(sorted(unknown))}")
            return f'<select {common(("neat-select",), more)}>{"".join(options)}</select>'
        if tag == "slider":
            if list(el):
                raise NeatError("<slider> cannot contain child elements")
            events = " ".join(INTERACTIVE["slider"])
            more = {
                "type": "range", "name": el.attrib.get("name"), "min": el.attrib.get("min", "0"),
                "max": el.attrib.get("max", "100"), "step": el.attrib.get("step", "1"),
                "value": el.attrib.get("value", el.attrib.get("min", "0")),
                "data-neat-event": (el.attrib.get("events") or events),
                "data-neat-name": el.attrib.get("name"),
                "aria-label": el.attrib.get("aria-label"),
                "disabled": "disabled" if bool_attr(el.attrib.get("disabled"), "disabled") else None,
            }
            allowed = {"id","class","name","min","max","step","value","disabled","events","aria-label"}
            unknown = set(el.attrib) - allowed
            if unknown: raise NeatError(f"unsupported <slider> attribute(s): {', '.join(sorted(unknown))}")
            return f'<input {common(("neat-range",), more)}>'
        if tag == "progress":
            if list(el) or (el.text or "").strip():
                raise NeatError("<progress> cannot have content")
            disabled = "disabled" if bool_attr(el.attrib.get("disabled"), "disabled") else None
            more = {"value": el.attrib.get("value", "0"), "max": el.attrib.get("max", "100"), "disabled": disabled}
            return f'<progress {common((), more)}></progress>'
        if tag == "image":
            if list(el): raise NeatError("<image> cannot contain child elements")
            src = safe_asset(el.attrib.get("src"), "src")
            if src == "": raise NeatError("<image> requires src")
            return f'<img {common((), {"src": src, "alt": el.attrib.get("alt", "")})}>'
        if tag in ("webview", "webframe"):
            if list(el):
                raise NeatError(f"<{tag}> cannot contain child elements")
            src = el.attrib.get("src", "")
            if src:
                if re.match(r"^[A-Za-z][A-Za-z0-9+.-]*:", src):
                    if not re.match(r"^https?://", src, re.I):
                        raise NeatError("webview src only allows http(s) URLs or local asset paths")
                else:
                    src = safe_asset(src, "src")
            title_text = str(el.attrib.get("title", ""))
            toolbar = bool_attr(el.attrib.get("toolbar"), "toolbar")
            allowed_sandbox = {"allow-scripts","allow-forms","allow-same-origin","allow-popups",
                               "allow-popups-to-escape-sandbox","allow-modals","allow-downloads"}
            sandbox_text = el.attrib.get("sandbox", "allow-scripts allow-forms allow-same-origin allow-popups")
            tokens = [t for t in sandbox_text.split() if t]
            unknown_tokens = set(tokens) - allowed_sandbox
            if unknown_tokens:
                raise NeatError(f"unsupported webview sandbox token(s): {', '.join(sorted(unknown_tokens))}")
            frame_name = "neat-frame-" + re.sub(r"[^A-Za-z0-9_-]", "-", event_id)
            bar = ""
            if toolbar or title_text:
                bar = (f'<div class="neat-webview-bar"><span class="neat-webview-title">{esc(title_text or src)}</span>'
                       f'<button type="button" class="neat-webview-reload" data-neat-webview-reload '
                       f'aria-label="Reload webview">Reload</button></div>')
            iframe = (f'<iframe class="neat-webview-frame" name="{esc(frame_name)}" src="{esc(src)}" '
                      f'title="{esc(title_text or "WebFrame")}" sandbox="{esc(" ".join(tokens))}" '
                      f'loading="eager" referrerpolicy="no-referrer"></iframe>')
            return f'<div {common()}>{bar}{iframe}</div>'
        raise NeatError(f"unsupported element <{tag}>")
    body_parts = []
    if (root.text or "").strip():
        raise NeatError("<ui> cannot contain loose text")
    for child in list(root):
        if isinstance(child.tag, str):
            body_parts.append(compile_element(child))
        if (child.tail or "").strip():
            raise NeatError("<ui> cannot contain loose text")
    root_class = "neat-root" + (f" neat-theme-{theme}" if theme in ("dark", "light") else "")
    user_classes = check_classes(root.attrib.get("class"))
    if user_classes:
        root_class += " " + " ".join(user_classes)
    html_doc = (
        "<!DOCTYPE html>\n<html lang=\"en\">\n<head>\n<meta charset=\"utf-8\">\n"
        "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">\n"
        f"<title>{esc(app_title)}</title>\n<link rel=\"stylesheet\" href=\"app.css\">\n"
        "<script src=\"app.js\" defer></script>\n</head>\n<body>\n"
        f'<main id="neat-root" class="{esc(root_class)}">\n' + "\n".join(body_parts) + "\n</main>\n</body>\n</html>\n"
    )
    base_css = (HERE / "base.css").read_text(encoding="utf-8")
    runtime_js = (HERE / "runtime.js").read_text(encoding="utf-8")
    final_css = base_css.rstrip() + "\n\n/* app.ui.css */\n" + (css_text or "").rstrip() + "\n"
    manifest = {"name": app_name, "entry": "index.html", "width": app_width, "height": app_height}
    return {
        "manifest": manifest,
        "html": html_doc,
        "css": final_css,
        "js": runtime_js,
        "title": app_title,
    }

def write_project(result, out_dir, assets_dir=None):
    out = Path(out_dir)
    out.mkdir(parents=True, exist_ok=True)
    web = out / "web"
    web.mkdir(exist_ok=True)
    (out / "webframe.json").write_text(json.dumps(result["manifest"], indent=2) + "\n", encoding="utf-8")
    (web / "index.html").write_text(result["html"], encoding="utf-8")
    (web / "app.css").write_text(result["css"], encoding="utf-8")
    (web / "app.js").write_text(result["js"], encoding="utf-8")
    (web / "neat-frames.json").write_text('{"frames":true}\n', encoding="utf-8")
    if assets_dir:
        src_root = Path(assets_dir)
        if not src_root.is_dir():
            raise NeatError(f"assets directory not found: {src_root}")
        asset_root_name = src_root.name
        if not re.fullmatch(r"[A-Za-z0-9_][A-Za-z0-9_.-]*", asset_root_name):
            raise NeatError("assets directory name must be a simple relative folder name")
        for path in sorted(src_root.rglob("*")):
            if not path.is_file():
                continue
            rel = path.relative_to(src_root)
            if any(part.startswith(".") or part == ".." for part in rel.parts):
                continue
            dest = web / asset_root_name / rel
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(path, dest)

def main(argv=None):
    parser = argparse.ArgumentParser(prog="neat.py", description="Compile Neat XML/CSS into a WebFrame asset project")
    sub = parser.add_subparsers(dest="command", required=True)
    build = sub.add_parser("build", help="compile app.ui.xml and optional app.ui.css")
    build.add_argument("xml", type=Path)
    build.add_argument("--css", type=Path, default=None)
    build.add_argument("-o", "--out", type=Path, required=True)
    build.add_argument("--assets", type=Path, default=None)
    build.add_argument("--title", default=None)
    build.add_argument("--name", default=None)
    build.add_argument("--width", default=None)
    build.add_argument("--height", default=None)
    build.add_argument("--pack", type=Path, default=None, help="also pack with nifeweb-pack")
    build.add_argument("--packer", default="nifeweb-pack")
    args = parser.parse_args(argv)
    try:
        xml_text = args.xml.read_text(encoding="utf-8")
        css_text = args.css.read_text(encoding="utf-8") if args.css else ""
        result = compile_xml(xml_text, css_text, title=args.title, name=args.name,
                             width=args.width, height=args.height)
        write_project(result, args.out, args.assets)
        if args.pack:
            args.pack.parent.mkdir(parents=True, exist_ok=True)
            proc = subprocess.run([args.packer, "pack", str(args.out), "-o", str(args.pack)],
                                  capture_output=True, text=True)
            if proc.returncode != 0:
                raise NeatError(proc.stderr.strip() or proc.stdout.strip() or "nifeweb-pack failed")
        print(f"neat: built {args.out}" + (f" and packed {args.pack}" if args.pack else ""))
        return 0
    except (OSError, NeatError) as exc:
        print(f"neat: {exc}", file=sys.stderr)
        return 1

if __name__ == "__main__":
    sys.exit(main())
