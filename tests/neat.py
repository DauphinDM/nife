#!/usr/bin/env python3
import argparse
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
NEAT = ROOT / "tools" / "neat" / "neat.py"

SAMPLE = """<ui title="Neat Demo" width="900" height="600" theme="dark">
  <row>
    <panel class="hero">
      <heading level="1">Hello &amp; welcome</heading>
      <text muted="true">Build native apps with XML + CSS.</text>
      <grid cols="2">
        <button id="go" action="run" kind="primary" disabled="false">Run</button>
        <button action="close" kind="ghost">Close</button>
      </grid>
      <input id="name" name="name" placeholder="Your name" value="Nife" />
      <textarea placeholder="Notes">line one</textarea>
      <checkbox checked="true">Enable feature</checkbox>
      <select name="mode"><option value="a">Alpha</option><option value="b" selected="true">Beta</option></select>
      <slider min="0" max="10" value="4" />
      <progress value="3" max="10" disabled="true" />
      <image src="assets/logo.svg" alt="Logo" />
      <webframe id="docs" src="https://example.com/docs" title="Docs" toolbar="true" />
      <webview id="mail" src="https://example.com/mail" />
    </panel>
  </row>
</ui>
"""
CSS = ".hero { border-color: #2f6feb; } .neat-button { letter-spacing: 0.01em; }\n"

def run(cmd, cwd=None, status=0):
    proc = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True, timeout=60)
    if proc.returncode != status:
        raise AssertionError(f"{cmd}: expected {status}, got {proc.returncode}: {proc.stdout} {proc.stderr}")
    return proc

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--nifec", type=Path, default=ROOT / "build" / "nifec")
    parser.add_argument("--nifeweb-pack", type=Path, default=ROOT / "build" / "nifeweb-pack")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="nife-neat-") as tmp:
        work = Path(tmp)
        xml = work / "app.ui.xml"
        css = work / "app.ui.css"
        xml.write_text(SAMPLE, encoding="utf-8")
        css.write_text(CSS, encoding="utf-8")
        assets = work / "assets"
        assets.mkdir()
        (assets / "logo.svg").write_text('<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 8 8"><circle cx="4" cy="4" r="4"/></svg>\n', encoding="utf-8")
        out = work / "ui"
        run([sys.executable, str(NEAT), "build", str(xml), "--css", str(css),
             "--assets", str(assets), "-o", str(out)])
        manifest = json.loads((out / "webframe.json").read_text(encoding="utf-8"))
        assert manifest == {"name": "Neat Demo", "entry": "index.html", "width": 900, "height": 600}, manifest
        html = (out / "web" / "index.html").read_text(encoding="utf-8")
        for needle in ("Hello &amp; welcome", 'id="go"', 'data-neat-action="run"',
                       'neat-label-text', 'data-neat-id="docs"', 'data-neat-id="mail"', '<iframe', 'neat-webview-bar',
                       'sandbox="allow-scripts allow-forms allow-same-origin allow-popups"',
                       'id="neat-root"', 'class="neat-root neat-theme-dark"'):
            assert needle in html, f"missing {needle!r} in generated HTML"
        assert html.count("<iframe") == 2, "expected two webview frames"
        assert 'src="https://example.com/docs"' in html and 'src="https://example.com/mail"' in html
        assert "<script>" not in html and "<style>" not in html and " style=" not in html
        assert "selected" in html and 'checked' in html
        progress_html = html[html.index("<progress"):].split("</progress>", 1)[0]
        assert 'disabled="disabled"' in progress_html
        app_css = (out / "web" / "app.css").read_text(encoding="utf-8")
        assert "--neat-bg" in app_css and CSS.strip() in app_css and ".neat-webview-frame" in app_css
        assert ".neat-input:disabled" in app_css and ".neat-check:has(input:disabled)" in app_css
        assert "[hidden]" in app_css
        app_js = (out / "web" / "app.js").read_text(encoding="utf-8")
        assert "data-neat-event" in app_js and "window.nife.send" in app_js and "data-neat-webview-reload" in app_js
        assert "data-neat-label-width" in app_js and "minWidth" in app_js
        assert "neat-label-text" in app_js and "neat-detail" in app_js
        node = shutil.which("node")
        if node:
            run([node, str(ROOT / "tests" / "neat_preview_runtime_test.js"), str(ROOT / "tools" / "neat" / "runtime.js")])
        assert "neat: \"webview\"" in app_js and "querySelector(\"iframe\")" in app_js
        assert (out / "web" / "neat-frames.json").read_text(encoding="utf-8") == '{"frames":true}\n'
        assert (out / "web" / "assets" / "logo.svg").read_bytes() == (assets / "logo.svg").read_bytes()

        # Neat source references only markup and stylesheet paths. The native
        # runtime helper is staged, with no WebFrame helper dependency.
        app = work / "app.nife"
        app.write_text(
            'using Neat;\npublic i32 Main() => Neat.Run("Neat Demo", 900, 600, "app.ui.xml", "app.ui.css");\n',
            encoding="utf-8",
        )
        linux_out = work / "linux-out"
        linux_out.mkdir()
        run([str(args.nifec), "--target", "linux-x64", "--lib-dir", str(ROOT / "lib"),
             "-o", str(linux_out / "app"), str(app)])
        assert (linux_out / "libneatui.so").is_file(), "libneatui.so was not staged"
        assert not (linux_out / "libnifeweb.so").exists(), "Neat must not stage libnifeweb"
        windows_stage = args.nifec.resolve().parent / "share" / "nife" / "native" / "windows-x64" / "neatui.dll"
        if windows_stage.is_file():
            windows_out = work / "windows-out"
            windows_out.mkdir()
            run([str(args.nifec), "--target", "windows-x64", "--lib-dir", str(ROOT / "lib"),
                 "-o", str(windows_out / "app.exe"), str(app)])
            assert (windows_out / "neatui.dll").is_file(), "neatui.dll was not staged"
            assert (windows_out / "WebView2Loader.dll").is_file(), "WebView2 sidecars were not staged"
            assert not (windows_out / "nifeweb.dll").exists(), "Neat must not stage nifeweb.dll"
        else:
            print("neat: Windows Neat helper not staged; skipping Windows staging assertion")

        catalog = json.loads((ROOT / "lib" / "catalog.json").read_text(encoding="utf-8"))
        neat_entry = next(item for item in catalog if item["name"] == "Neat")
        assert neat_entry["requires"] == [], neat_entry
        neat_source = (ROOT / "lib" / "Neat.nife").read_text(encoding="utf-8")
        assert "using WebFrame" not in neat_source and "nifeweb_" not in neat_source
        assert "RunPack" not in neat_source and "OpenPack" not in neat_source
        assert "neatui_host_create" in neat_source

        strict = work / "strict.ui.xml"
        strict.write_text('''<ui title="Strict" class="root-extra" theme="light">
  <col class="layout">
    <heading level="3" aria-label="Title">Hi</heading>
    <text muted="1">Muted</text>
    <button id="go" action="run.now" kind="danger" disabled="yes" aria-label="Go">Go</button>
    <input name="n" events="change" required="on" readonly="1" />
    <textarea name="notes" value="prefilled">ignored</textarea>
    <checkbox id="ok" name="ok" class="check-extra" checked="yes" value="1" label-width="160" detail="Secondary">Yes</checkbox>
    <select name="mode"><option value="a" selected="1">Alpha</option></select>
    <slider name="level" min="2" max="8" step="2" value="4" disabled="true" />
    <webview id="docs" src="https://example.com/docs" title="Docs" toolbar="false" />
    <webview id="plain" src="https://example.com/plain" toolbar="false" />
  </col>
</ui>''', encoding="utf-8")
        strict_out = work / "strict"
        run([sys.executable, str(NEAT), "build", str(strict), "-o", str(strict_out)])
        strict_html = (strict_out / "web" / "index.html").read_text(encoding="utf-8")
        for needle in ('class="neat-root neat-theme-light root-extra"', 'neat-heading-3',
                       'aria-label="Title"', 'class="neat-text neat-muted"', 'neat-button-danger',
                       'data-neat-action="run.now"', 'disabled="disabled"', 'data-neat-event="change"',
                       'id="ok"', 'checked="checked"', 'class="neat-check check-extra"', 'class="neat-input"', 'class="neat-label-text"', 'data-neat-label-width="160"', 'neat-detail', '<option value="a" selected>Alpha</option>',
                       'class="neat-slider neat-range"', 'id="docs" class="neat-webview"',
                       'id="plain" class="neat-webview"', '>prefilled</textarea>'):
            assert needle in strict_html, f"missing {needle!r} in strict HTML"
        assert '<label class="neat-check check-extra"><input data-neat-id="ok" class="neat-input" id="ok"' in strict_html, "checkbox user class must stay on wrapper, not input"
        slider_html = strict_html[strict_html.index('class="neat-slider neat-range"'):].split(">", 1)[0]
        assert 'disabled="disabled"' in slider_html, "disabled slider must render disabled"
        plain_slice = strict_html[strict_html.index('data-neat-id="plain"'):]
        assert "neat-webview-bar" not in plain_slice, "toolbar=false without title should omit bar"
        docs_slice = strict_html[strict_html.index('data-neat-id="docs"'):strict_html.index('data-neat-id="plain"')]
        assert "neat-webview-bar" in docs_slice, "title should show webview bar"

        selects = work / "selects.ui.xml"
        selects.write_text('''<ui title="Selects">
  <col>
    <select id="s1" name="s1" value="b"><option value="a">Alpha</option><option value="b">Beta</option></select>
    <select id="s2" name="s2" value="missing"><option value="a">Alpha</option><option value="b">Beta</option></select>
    <select id="s3" name="s3" value="a"><option value="a">Alpha</option><option value="b" selected="1">Beta</option></select>
    <select id="s4" name="s4" value="b"><option value="a" selected="1">Alpha</option><option value="b">Beta</option></select>
    <select id="s5" name="s5" value="dup"><option value="dup">First</option><option value="dup">Second</option></select>
    <select id="s6" name="s6" value="x&quot;y"><option value="x&quot;y">A &amp; B</option></select>
  </col>
</ui>''', encoding="utf-8")
        selects_out = work / "selects"
        run([sys.executable, str(NEAT), "build", str(selects), "-o", str(selects_out)])
        select_html = (selects_out / "web" / "index.html").read_text(encoding="utf-8")
        def select_fragment(select_id):
            start = select_html.index(f'data-neat-id="{select_id}"')
            return select_html[start:select_html.index("</select>", start)]
        assert '<option value="a">Alpha</option><option value="b" selected>Beta</option>' in select_fragment("s1")
        assert '<option value="a" selected>Alpha</option><option value="b">Beta</option>' in select_fragment("s2")
        assert '<option value="a">Alpha</option><option value="b" selected>Beta</option>' in select_fragment("s3")
        assert '<option value="a">Alpha</option><option value="b" selected>Beta</option>' in select_fragment("s4")
        assert '<option value="dup">First</option><option value="dup" selected>Second</option>' in select_fragment("s5")
        assert '<option value="x&quot;y" selected>A &amp; B</option>' in select_fragment("s6")

        bad_cases = {
            "unknown_tag": "<ui><marquee>nope</marquee></ui>",
            "bad_scheme": '<ui><webview src="javascript:alert(1)" /></ui>',
            "bad_image": '<ui><image src="../secret.png" /></ui>',
            "bad_image_url": '<ui><image src="https://example.com/a.png" /></ui>',
            "duplicate_id": '<ui><button id="a">A</button><button id="a">B</button></ui>',
            "loose_text": "<ui><row>loose</row></ui>",
            "style_attr": '<ui><row style="color:red" /></ui>',
            "unknown_root_attr": '<ui bogus="1" />',
            "unknown_input_attr": '<ui><input bogus="1" /></ui>',
            "bad_kind": '<ui><button kind="loud">x</button></ui>',
            "bad_action": '<ui><button action="bad action">x</button></ui>',
            "bad_select": "<ui><select><button>x</button></select></ui>",
            "bad_bool": '<ui><checkbox checked="maybe">x</checkbox></ui>',
            "bad_progress_disabled": '<ui><progress disabled="maybe" /></ui>',
            "bad_slider_disabled": '<ui><slider disabled="maybe" /></ui>',
            "bad_label_width": '<ui><checkbox label-width="-1">x</checkbox></ui>',
            "bad_check_class": '<ui><checkbox class="bad@class">x</checkbox></ui>',
            "bad_theme": '<ui theme="neon" />',
            "bad_grid": '<ui><grid cols="9" /></ui>',
        }
        for name, source in bad_cases.items():
            path = work / f"{name}.xml"
            path.write_text(source, encoding="utf-8")
            proc = subprocess.run([sys.executable, str(NEAT), "build", str(path), "-o", str(work / name)],
                                  capture_output=True, text=True, timeout=60)
            assert proc.returncode != 0, f"{name} should fail"
        for name, css_source in {
            "bad_import": "@import 'https://evil.example/x.css';\n",
            "bad_url": "body { background: url(https://evil.example/x.png); }\n",
        }.items():
            bad_css = work / f"{name}.css"
            bad_css.write_text(css_source, encoding="utf-8")
            proc = subprocess.run([sys.executable, str(NEAT), "build", str(xml), "--css", str(bad_css),
                                   "-o", str(work / name)], capture_output=True, text=True, timeout=60)
            assert proc.returncode != 0, f"forbidden CSS should fail: {name}"
    print("neat: compiler validation, native helper staging, catalog independence, and Neat library checks passed")
    return 0

if __name__ == "__main__":
    try:
        sys.exit(main())
    except (AssertionError, OSError, subprocess.TimeoutExpired) as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        sys.exit(1)
