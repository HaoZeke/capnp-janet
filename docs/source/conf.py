project = "capnp-janet"
copyright = "2026, Rohit Goswami"
author = "Rohit Goswami"
release = "0.3.3"

extensions = [
    "sphinx_copybutton",
    "sphinx_design",
    "sphinxcontrib.mermaid",
]

templates_path = ["_templates"]
exclude_patterns = ["_build"]

html_theme = "shibuya"
html_static_path = ["_static"]
html_css_files = ["navigation.css"]
html_extra_path = [
    "llms.txt",
    "llms-full.txt",
    "robots.txt",
    "404.html",
    "_headers",
    "capnp-janet-badge.svg",
    "capnp-janet-shield.svg",
    "uses-capnp-janet.svg",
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


def _ensure_sitemap(app, exception):
    if exception is not None:
        return
    from pathlib import Path
    from xml.sax.saxutils import escape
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
    from pathlib import Path

    chapter = Path(app.srcdir).parent / "orgmode" / f"{pagename}.org"
    if context.get("page_source_suffix"):
        context["page_source_suffix"] = ".org" if chapter.is_file() else None


def setup(app):
    app.connect("html-page-context", _link_org_chapter)
    app.connect("build-finished", _ensure_sitemap)
