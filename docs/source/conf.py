import base64
import hashlib
import html as _html
import json
import re
import shutil
from pathlib import Path
from urllib.parse import unquote
from xml.sax.saxutils import escape

project = "capnp-janet"
copyright = "2026, Rohit Goswami"
author = "Rohit Goswami"
release = "0.3.5"

extensions = [
    "sphinx_copybutton",
    "sphinx_design",
    "sphinxcontrib.mermaid",
]

templates_path = ["_templates"]
exclude_patterns = ["_build", "skills"]

html_theme = "shibuya"
html_static_path = ["_static"]
html_css_files = ["navigation.css", "custom.css", "services.css"]
html_favicon = "_static/favicon.svg"
html_extra_path = [
    "llms.txt",
    "robots.txt",
    "404.html",
    "_headers",
    "capnp-janet-badge.svg",
    "capnp-janet-badge-light.svg",
    "capnp-janet-shield.svg",
    "capnp-janet-shield-light.svg",
    "uses-capnp-janet.svg",
    "uses-capnp-janet-light.svg",
    "badge-endpoint.json",
    "uses-badge-endpoint.json",
]
html_title = "capnp-janet documentation"
html_baseurl = "https://capnp-janet.rgoswami.me/"

html_context = {
    "source_type": "github",
    "source_user": "HaoZeke",
    "source_repo": "capnp-janet",
    "source_version": "main",
    "source_docs_path": "/docs/orgmode/",
}

html_sidebars = {
    "**": [
        "sidebars/localtoc.html",
        "sidebars/repo-stats.html",
        "sidebars/edit-this-page.html",
    ],
}

html_theme_options = {
    "show_ai_links": False,
    "github_url": "https://github.com/HaoZeke/capnp-janet",
    "accent_color": "orange",
    "dark_code": True,
    "globaltoc_expand_depth": 1,
    "nav_links": [
        {"title": "Install", "url": "install", "summary": "pixi, Meson, embed"},
        {"title": "Tutorial", "url": "tutorial", "summary": "First buffer and AddressBook"},
        {"title": "Architecture", "url": "architecture", "summary": "C core, Janet module, packs"},
        {"title": "Guide", "url": "guide", "summary": "Builders, lists, unions, RPC"},
        {"title": "Reference", "url": "reference", "summary": "C and Janet entry points"},
        {"title": "Parity", "url": "parity", "summary": "Cap'n Proto 1.4.0"},
        {"title": "Contributing", "url": "contributing", "summary": "Tests, codegen, releases"},
        {"title": "Wire", "url": "wire", "summary": "Packed, canonical, evolution"},
        {
            "title": "Ecosystem",
            "children": [
                {
                    "title": "c-capnproto",
                    "url": "https://c-capnproto.rgoswami.me",
                    "summary": "Pure C runtime and capnpc-c",
                    "external": True,
                },
                {
                    "title": "capnp-fortran",
                    "url": "https://capnp-fortran.rgoswami.me",
                    "summary": "F2018 runtime, plugin, RPC",
                    "external": True,
                },
                {
                    "title": "capnp-ts",
                    "url": "https://capnp-ts.rgoswami.me",
                    "summary": "TypeScript wire runtime and capnpc-ts",
                    "external": True,
                },
                {
                    "title": "Cap'n Proto",
                    "url": "https://capnproto.org",
                    "summary": "The reference C++ implementation and the wire spec",
                    "external": True,
                },
                {
                    "title": "SciMap bearings",
                    "url": "https://scimap.rgoswami.me/#stack=capnp-fortran,capnp-janet,capnp-ts",
                    "summary": "Dependency map, integration guides, and badge builder",
                    "external": True,
                },
            ],
        },
        {"title": "Citing", "url": "citing", "summary": "Citation metadata and self-hosted badges"},
        {"title": "GitHub", "url": "https://github.com/HaoZeke/capnp-janet", "external": True},
    ],
}

copybutton_prompt_text = r">>> |\.\.\. |\$ |In \[\d*\]: | {2,5}\.\.\.: | {5,8}: "
copybutton_prompt_is_regexp = True
copybutton_exclude = ".linenos, .gp, .go"
copybutton_line_continuation_character = "\\"
copybutton_here_doc_delimiter = "EOF"


def _ensure_sitemap(app, exception):
    if exception is not None:
        return
    out = Path(app.outdir)
    sm = out / "sitemap.xml"
    if sm.exists():
        return
    base = (getattr(app.config, "html_baseurl", "") or "").rstrip("/")
    if not base:
        return
    skip = {"search.html", "genindex.html", "404.html"}
    urls = []
    for f in sorted(out.rglob("*.html")):
        rel = f.relative_to(out).as_posix()
        if f.name in skip or rel.startswith("_"):
            continue
        loc = f"{base}/" if rel == "index.html" else f"{base}/{rel}"
        urls.append(f"  <url><loc>{escape(loc)}</loc></url>")
    xml = (
        '<?xml version="1.0" encoding="utf-8"?>\n'
        '<urlset xmlns="http://www.sitemaps.org/schemas/sitemap/0.9">\n'
        + "\n".join(urls)
        + "\n</urlset>\n"
    )
    sm.write_text(xml, encoding="utf-8")


def _link_org_chapter(app, pagename, templatename, context, doctree):
    """Point the edit link at the chapter, omitting generated reference pages."""
    chapter = Path(app.srcdir).parent / "orgmode" / f"{pagename}.org"
    if context.get("page_source_suffix"):
        context["page_source_suffix"] = ".org" if chapter.is_file() else None


def _inline_org_to_markdown(line: str) -> str:
    line = re.sub(r"\[\[file:([^\]]+?)\.org\]\[([^\]]+)\]\]", r"[\2](\1.html)", line)
    line = re.sub(r"\[\[([^\]]+)\]\[([^\]]+)\]\]", r"[\2](\1)", line)
    line = re.sub(r"\[\[([^\]]+)\]\]", r"<\1>", line)
    line = re.sub(r"(?<!\w)=([^=\n]+)=(?!\w)", r"`\1`", line)
    line = re.sub(r"(?<!\w)~([^~\n]+)~(?!\w)", r"`\1`", line)
    return line


def _org_to_markdown(text: str, base_url: str) -> str:
    out: list[str] = []
    in_src = False
    in_export = False
    in_quote = False
    skip_rst_block = False
    for raw in text.splitlines():
        low = raw.strip().lower()
        if not in_src and not in_export:
            if low.startswith("#+title:"):
                out.append("# " + raw.split(":", 1)[1].strip())
                out.append("")
                continue
            if re.match(r"^#\+(options|author|date|startup|property):", low):
                continue
            if low.startswith("#+begin_src"):
                parts = raw.strip().split(None, 2)
                lang = parts[1] if len(parts) > 1 else ""
                out.append(f"```{lang}")
                in_src = True
                continue
            if low.startswith("#+begin_export"):
                in_export = True
                skip_rst_block = False
                continue
            if low.startswith("#+begin_quote"):
                in_quote = True
                continue
            if low.startswith("#+end_quote"):
                in_quote = False
                continue
            if re.match(r"^#\+caption:", low):
                out.append("*" + raw.split(":", 1)[1].strip() + "*")
                continue
            if re.match(r"^#\+(name|attr_)", low):
                continue
            heading = re.match(r"^(\*+)\s+(.*)$", raw)
            if heading:
                level = min(len(heading.group(1)) + 1, 6)
                out.append("#" * level + " " + _inline_org_to_markdown(heading.group(2).strip()))
                continue
            if re.match(r"^\|[-+]+\|$", raw.strip()):
                out.append(raw.replace("+", "|"))
                continue
            converted = _inline_org_to_markdown(raw)
            out.append(f"> {converted}" if in_quote and converted.strip() else converted)
        elif in_src:
            if low.startswith("#+end_src"):
                out.append("```")
                in_src = False
            else:
                out.append(raw)
        elif in_export:
            if low.startswith("#+end_export"):
                in_export = False
                skip_rst_block = False
                continue
            stripped = raw.strip()
            if stripped.startswith(".. "):
                skip_rst_block = True
                continue
            if skip_rst_block:
                if not stripped or raw.startswith((" ", "\t")):
                    continue
                skip_rst_block = False
            prose = re.sub(
                r":doc:`([^`<]+?)(?:\s*<([^>]+)>)?`",
                lambda m: f"[{m.group(1).strip()}]({base_url}/{(m.group(2) or m.group(1)).strip()}.html)",
                raw,
            )
            prose = re.sub(r"``([^`]+)``", r"`\1`", prose)
            out.append(prose)
    rendered = re.sub(r"\n{3,}", "\n\n", "\n".join(out)).strip()
    return rendered + "\n"


def _write_discovery_artifacts(app, exception):
    if exception is not None or app.builder.name != "html":
        return
    repo_root = Path(__file__).resolve().parents[2]
    org_root = repo_root / "docs" / "orgmode"
    out_dir = Path(app.outdir)
    base_url = (getattr(app.config, "html_baseurl", "") or "").rstrip("/")

    for filename in ("CITATION.cff", "codemeta.json"):
        src = repo_root / filename
        if src.is_file():
            shutil.copy2(src, out_dir / filename)

    badge_src = Path(__file__).resolve().parent / "badge-endpoint.json"
    if badge_src.is_file():
        badge_payload = json.loads(badge_src.read_text(encoding="utf-8"))
        rel = (getattr(app.config, "release", "") or "").strip()
        if rel:
            ver = rel if rel.startswith("v") else f"v{rel}"
            badge_payload["message"] = f"{app.config.project} {ver}"
        (out_dir / "badge-endpoint.json").write_text(
            json.dumps(badge_payload, ensure_ascii=False, indent=2) + "\n",
            encoding="utf-8",
        )

    index_file = Path(__file__).resolve().parent / "llms.txt"
    index_text = index_file.read_text(encoding="utf-8").strip() if index_file.is_file() else ""
    if index_text:
        (out_dir / "index.md").write_text(index_text + "\n", encoding="utf-8")

    sections = []
    if index_text:
        sections.append(f"<!-- source: docs/source/llms.txt -->\n\n{index_text}")
    for page in sorted(org_root.rglob("*.org")):
        rel_org = page.relative_to(org_root)
        md_text = _org_to_markdown(page.read_text(encoding="utf-8"), base_url)
        if rel_org.as_posix() != "index.org":
            md_dest = out_dir / rel_org.with_suffix(".md")
            md_dest.parent.mkdir(parents=True, exist_ok=True)
            md_dest.write_text(md_text, encoding="utf-8")
        rel_repo = page.relative_to(repo_root).as_posix()
        sections.append(f"<!-- source: {rel_repo} -->\n\n{md_text.strip()}")

    (out_dir / "llms-full.txt").write_text(
        "\n\n---\n\n".join(sections) + "\n", encoding="utf-8"
    )

    skill_src = Path(__file__).resolve().parent / "skills" / "capnp-janet" / "SKILL.md"
    well_known_root = out_dir / ".well-known"
    well_known = well_known_root / "agent-skills"
    skill_dir = well_known / "capnp-janet"
    skill_dir.mkdir(parents=True, exist_ok=True)
    skills = []
    if skill_src.is_file():
        skill_dest = skill_dir / "SKILL.md"
        shutil.copy2(skill_src, skill_dest)
        digest = hashlib.sha256(skill_dest.read_bytes()).hexdigest()
        skills.append(
            {
                "name": "capnp-janet",
                "type": "skill-md",
                "description": "Use capnp-janet, a native Cap'n Proto runtime and schema compiler plugin for Janet and standalone C embedders.",
                "url": f"{base_url}/.well-known/agent-skills/capnp-janet/SKILL.md",
                "digest": f"sha256:{digest}",
            }
        )
    payload = {
        "$schema": "https://schemas.agentskills.io/discovery/0.2.0/schema.json",
        "skills": skills,
    }
    (well_known / "index.json").write_text(
        json.dumps(payload, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )

    api_catalog = {
        "linkset": [
            {
                "anchor": f"{base_url}/",
                "service-doc": [
                    {"href": f"{base_url}/llms.txt", "type": "text/markdown"},
                    {"href": f"{base_url}/llms-full.txt", "type": "text/markdown"},
                    {
                        "href": f"{base_url}/.well-known/agent-skills/capnp-janet/SKILL.md",
                        "type": "text/markdown",
                    },
                ],
                "describedby": [
                    {"href": f"{base_url}/codemeta.json", "type": "application/ld+json"},
                    {"href": f"{base_url}/CITATION.cff", "type": "text/yaml"},
                    {
                        "href": f"{base_url}/.well-known/agent-skills/index.json",
                        "type": "application/json",
                    },
                    {"href": f"{base_url}/badge-endpoint.json", "type": "application/json"},
                ],
            }
        ]
    }
    (well_known_root / "api-catalog").write_text(
        json.dumps(api_catalog, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )

    security_txt = """-----BEGIN PGP SIGNED MESSAGE-----
Hash: SHA512

Contact: mailto:security@rgoswami.me
Contact: https://github.com/HaoZeke/capnp-janet/security/advisories/new
Expires: 2027-12-31T23:59:59.000Z
Encryption: openpgp4fpr:74b1f67d8e43a94a755407689ccce36402cb49a6
Preferred-Languages: en
Canonical: https://capnp-janet.rgoswami.me/.well-known/security.txt

-----BEGIN PGP SIGNATURE-----

iHUEARYKAB0WIQTLWnIjE7Jxfx+YNxaG0nKo6W94UwUCazcQnwAKCRCG0nKo6W94
U4oUAP4naecdCBRPtdu+uQqcqgPT7BJl11KC9zeQD+x4yTKyTAD/XcqYUolEg6V8
BFHq0nXsMO2ReMy4VN3CAnY6HX4uwAc=
=yKld
-----END PGP SIGNATURE-----
"""
    (well_known_root / "security.txt").write_text(security_txt, encoding="utf-8")


_SCRIPT_TAG_RE = re.compile(r"<script\b([^>]*)>(.*?)</script>", re.IGNORECASE | re.DOTALL)
_SCRIPT_ATTR_RE = re.compile(
    r"""([a-zA-Z_:][-a-zA-Z0-9_:.]*)(?:\s*=\s*(?:"([^"]*)"|'([^']*)'|([^\s"'=<>`]+)))?"""
)
_EXECUTABLE_SCRIPT_TYPES = frozenset(
    {
        "",
        "text/javascript",
        "application/javascript",
        "text/ecmascript",
        "application/ecmascript",
        "module",
    }
)
_FINGERPRINTED_ASSET_RE = re.compile(r"\.[0-9a-f]{8,}\.(?:css|js)$", re.IGNORECASE)
_CSP_HEADER_RE = re.compile(
    r"^([ \t]*Content-Security-Policy:[ \t]*)(.+)$", re.IGNORECASE | re.MULTILINE
)


def _parse_script_attrs(attr_text):
    attrs = {}
    for m in _SCRIPT_ATTR_RE.finditer(attr_text):
        key = m.group(1).lower()
        val = (
            m.group(2)
            if m.group(2) is not None
            else (m.group(3) if m.group(3) is not None else (m.group(4) or ""))
        )
        attrs[key] = _html.unescape(val)
    return attrs


def _harden_scripts_and_headers(app, exception):
    if exception is not None or app.builder.name not in ("html", "dirhtml"):
        return
    root = Path(app.outdir).resolve()
    sri_cache = {}
    inline_hashes = set()
    for page in sorted(root.rglob("*.html")):
        rel = page.relative_to(root)
        if rel.parts and rel.parts[0] in ("_static", "_sources"):
            continue
        original = page.read_text(encoding="utf-8")
        page_dir = page.parent.resolve()

        def replace(match, _page_dir=page_dir):
            attrs_text, body = match.group(1), match.group(2)
            attrs = _parse_script_attrs(attrs_text)
            if "src" not in attrs:
                stype = attrs.get("type", "").split(";", 1)[0].strip().lower()
                if stype in _EXECUTABLE_SCRIPT_TYPES and body:
                    digest = base64.b64encode(
                        hashlib.sha256(body.encode("utf-8")).digest()
                    ).decode("ascii")
                    inline_hashes.add(f"'sha256-{digest}'")
                return match.group(0)
            src = attrs.get("src", "").strip()
            if not src or src.startswith(
                ("http://", "https://", "//", "data:", "blob:")
            ):
                return match.group(0)
            clean_src = unquote(src.split("?", 1)[0].split("#", 1)[0])
            if not clean_src:
                return match.group(0)
            target = (
                root / clean_src.lstrip("/")
                if clean_src.startswith("/")
                else _page_dir / clean_src
            )
            try:
                resolved = target.resolve()
            except OSError:
                return match.group(0)
            if not resolved.is_relative_to(root) or not resolved.is_file():
                return match.group(0)
            integrity = sri_cache.get(resolved)
            if integrity is None:
                integrity = "sha384-" + base64.b64encode(
                    hashlib.sha384(resolved.read_bytes()).digest()
                ).decode("ascii")
                sri_cache[resolved] = integrity
            if "integrity" in attrs:
                if attrs["integrity"] == integrity:
                    return match.group(0)
                updated_attrs = re.sub(
                    r"""\bintegrity\s*=\s*(?:"[^"]*"|'[^']*'|[^\s"'=<>`]+)""",
                    f'integrity="{integrity}"',
                    attrs_text,
                    count=1,
                    flags=re.IGNORECASE,
                )
                return f"<script{updated_attrs}>{body}</script>"
            return f'<script{attrs_text} integrity="{integrity}">{body}</script>'

        updated = _SCRIPT_TAG_RE.sub(replace, original)
        if updated != original:
            page.write_text(updated, encoding="utf-8")

    headers_path = root / "_headers"
    if not headers_path.is_file():
        return
    sorted_hashes = sorted(inline_hashes)

    def rewrite_policy(match):
        prefix, policy = match.group(1), match.group(2)
        out_directives = []
        for directive in (d.strip() for d in policy.split(";") if d.strip()):
            parts = directive.split()
            if parts and parts[0].lower() == "script-src":
                filtered = [
                    tok for tok in parts[1:] if tok.lower() != "'unsafe-inline'"
                ]
                new_tokens = []
                inserted = False
                for tok in filtered:
                    new_tokens.append(tok)
                    if not inserted and tok.lower() == "'self'":
                        for h in sorted_hashes:
                            if h not in filtered:
                                new_tokens.append(h)
                        inserted = True
                if not inserted:
                    for h in sorted_hashes:
                        if h not in new_tokens:
                            new_tokens.append(h)
                out_directives.append("script-src " + " ".join(new_tokens))
            else:
                out_directives.append(directive)
        return prefix + "; ".join(out_directives)

    text = headers_path.read_text(encoding="utf-8")
    rewritten = _CSP_HEADER_RE.sub(rewrite_policy, text)
    existing_headings = {
        line.strip()
        for line in rewritten.splitlines()
        if line and not line[0].isspace()
    }
    static_dir = root / "_static"
    additions = []
    if static_dir.is_dir():
        for asset in sorted(static_dir.rglob("*")):
            if asset.is_file() and _FINGERPRINTED_ASSET_RE.search(asset.name):
                rel_path = "/" + asset.relative_to(root).as_posix()
                if rel_path not in existing_headings:
                    additions.append(
                        f"{rel_path}\n"
                        "  ! Cache-Control\n"
                        "  Cache-Control: public, max-age=31536000, immutable"
                    )
    if additions:
        rewritten = rewritten.rstrip("\n") + "\n\n" + "\n\n".join(additions) + "\n"
    if rewritten != text:
        headers_path.write_text(rewritten, encoding="utf-8")


def setup(app):
    app.connect("html-page-context", _link_org_chapter)
    app.connect("build-finished", _ensure_sitemap)
    app.connect("build-finished", _write_discovery_artifacts)
    app.connect("build-finished", _harden_scripts_and_headers, priority=950)
