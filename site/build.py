#!/usr/bin/env python3
# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
"""Build the PSVR2-DriverKit website into site/_site (Python standard library only).

Each page is site/pages/<name>.html: a JSON front matter block in an HTML comment, then the page's HTML body:

    <!--
    {"path": "features/", "title": "...", "description": "...", "breadcrumb": "Features"}
    -->
    <h1>...</h1> ...

Inside pages and the template, {{root}} is the site's root path (for example /PSVR2-DriverKit/), {{repo}} the
repository URL and {{discord}} the Discord invite. Front matter may also have "related" (paths linked at the end of the page) and "faq": true (its h2
questions and their answers become FAQPage data). Every h2 gets an id and, on guides, a line in the contents list.
The build writes each page to <path>index.html, plus 404.html, sitemap.xml, robots.txt, .nojekyll,
CNAME (when site.json or --cname names a custom domain) and the assets.

    python3 site/build.py [--base-url URL] [--cname DOMAIN] [--out DIR]
"""
import argparse
import datetime
import html
import json
import os
import re
import shutil
import subprocess
import sys
from urllib.parse import urlparse

HERE = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.dirname(HERE)


def load_pages():
    pages = []
    for name in sorted(os.listdir(os.path.join(HERE, "pages"))):
        if not name.endswith(".html"):
            continue
        with open(os.path.join(HERE, "pages", name), encoding="utf-8") as f:
            text = f.read()
        m = re.match(r"\s*<!--\s*(\{.*?\})\s*-->\s*", text, re.S)
        if not m:
            sys.exit(f"{name}: no JSON front matter")
        meta = json.loads(m.group(1))
        meta["body"] = text[m.end():]
        meta["source"] = os.path.join("site", "pages", name)
        if "path" not in meta:
            sys.exit(f"{name}: front matter needs 'path' (\"\" for the home page)")
        for key in ("title", "description"):
            if not meta.get(key):
                sys.exit(f"{name}: front matter needs '{key}'")
        pages.append(meta)
    return pages


def last_modified(paths):
    """The newest git commit date of these files, else today (UTC)."""
    try:
        out = subprocess.run(["git", "-C", REPO_ROOT, "log", "-1", "--format=%cs", "--", *paths],
                             capture_output=True, text=True, check=True).stdout.strip()
        if out:
            return out
    except (OSError, subprocess.CalledProcessError):
        pass
    return datetime.datetime.now(datetime.timezone.utc).date().isoformat()


def plain(fragment):
    """The text of an HTML fragment, one line."""
    return re.sub(r"\s+", " ", html.unescape(re.sub(r"<[^>]+>", " ", fragment))).strip()


def add_heading_ids(body):
    """The body with an id on every h2 that has none, and the (id, text) of each h2."""
    found = []

    def sub(m):
        attrs, inner = m.group(1), m.group(2)
        text = plain(re.sub(r'<span class="status.*?</span>', "", inner, flags=re.S))
        given = re.search(r'\bid="([^"]+)"', attrs)
        slug = given.group(1) if given else re.sub(r"[^a-z0-9]+", "-", text.lower()).strip("-")
        if slug in [i for i, _ in found]:
            sys.exit(f"two h2 headings share the id {slug}")
        found.append((slug, text))
        return m.group(0) if given else f'<h2 id="{slug}"{attrs}>{inner}</h2>'

    return re.sub(r"<h2([^>]*)>(.*?)</h2>", sub, body, flags=re.S), found


def guide(page, body, headings, root, labels):
    """A guide's layout: breadcrumb, heading and lead, contents list, article, related guides."""
    m = re.match(r"\s*(<h1>.*?</h1>\s*(?:<p class=\"lead\">.*?</p>)?)", body, re.S)
    if not m:
        sys.exit(f"{page['source']}: a guide starts with its h1")
    crumbs = (f'<nav class="crumbs" aria-label="Breadcrumb"><a href="{root}">Home</a> <span aria-hidden="true">/</span> '
              f'<span>{html.escape(page.get("breadcrumb", page["title"]))}</span></nav>\n')
    contents = ""
    if len(headings) > 2:
        items = "\n".join(f'<li><a href="#{i}">{html.escape(t)}</a></li>' for i, t in headings)
        contents = (f'<nav class="contents" aria-label="On this page"><div><p>On this page</p>\n<ul>\n{items}\n</ul></div></nav>\n')
    related = ""
    if page.get("related"):
        items = "\n".join(f'<li><a href="{root}{p}">{html.escape(labels[p])}</a></li>' for p in page["related"])
        related = f'<nav class="next" aria-label="Related guides"><h2>Related guides</h2>\n<ul>\n{items}\n</ul></nav>\n'
    return (crumbs + f'<header class="intro article">\n{m.group(1)}</header>\n' + contents +
            f'<div class="article">\n{body[m.end():]}</div>\n' + related)


def jsonld_for(page, cfg, canonical, home, modified):
    graph = []
    if page["path"] == "":
        app = {
            "@type": "SoftwareApplication",
            "@id": home + "#software",
            "name": cfg["name"],
            "description": page["description"],
            "url": home,
            "applicationCategory": "DriverApplication",
            "operatingSystem": "Linux, macOS 15, Windows 11",
            "softwareRequirements": "Sony PlayStation VR2 headset with Sony's PS VR2 PC adapter; Steam and SteamVR for SteamVR games; on macOS a Mac with an M4 chip or newer; on Windows an NVIDIA graphics card and Sony's PlayStation VR2 App",
            "license": cfg["license_url"],
            "isAccessibleForFree": True,
            "downloadUrl": cfg["repo"] + "/releases/latest",
            "codeRepository": cfg["repo"],
            "image": home + cfg["og_image"],
        }
        code = {
            "@type": "SoftwareSourceCode",
            "@id": home + "#source",
            "name": cfg["name"],
            "description": "Source code of PSVR2-DriverKit: Monado fork with the PS VR2 and Sense drivers, the native SteamVR driver and the DriverKit app.",
            "codeRepository": cfg["repo"],
            "programmingLanguage": ["C", "C++", "Rust", "Shell", "Python"],
            "runtimePlatform": ["Linux", "macOS", "Windows 11"],
            "license": cfg["license_url"],
            "targetProduct": {"@id": home + "#software"},
        }
        site = {"@type": "WebSite", "@id": home + "#website", "name": cfg["name"], "url": home}
        graph += [site, app, code]
    else:
        crumbs = [{"@type": "ListItem", "position": 1, "name": "Home", "item": home},
                  {"@type": "ListItem", "position": 2, "name": page.get("breadcrumb", page["title"]),
                   "item": canonical}]
        graph.append({"@type": "BreadcrumbList", "itemListElement": crumbs})
        about = {"name": page["title"], "description": page["description"], "url": canonical, "inLanguage": "en",
                 "dateModified": modified, "isPartOf": {"@id": home + "#website"}}
        if page.get("faq"):
            parts = re.split(r"<h2[^>]*>(.*?)</h2>", page["body"], flags=re.S)[1:]
            about["mainEntity"] = [{"@type": "Question", "name": plain(q),
                                    "acceptedAnswer": {"@type": "Answer", "text": plain(re.sub(r"\{\{\w+\}\}", "", a))}}
                                   for q, a in zip(parts[::2], parts[1::2])]
        graph.append({"@type": "FAQPage" if page.get("faq") else "WebPage", **about})
    return json.dumps({"@context": "https://schema.org", "@graph": graph}, indent=1, ensure_ascii=False)


def render(template, values):
    def sub(m):
        key = m.group(1)
        if key not in values:
            sys.exit(f"template placeholder {{{{{key}}}}} has no value")
        return values[key]
    return re.sub(r"\{\{(\w+)\}\}", sub, template)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--base-url", help="site URL ending in / (default: site.json, or https://CNAME/ with a CNAME)")
    ap.add_argument("--cname", help="custom domain to write as CNAME (default: site.json's cname)")
    ap.add_argument("--out", default=os.path.join(HERE, "_site"))
    args = ap.parse_args()

    with open(os.path.join(HERE, "site.json"), encoding="utf-8") as f:
        cfg = json.load(f)
    cname = args.cname if args.cname is not None else cfg.get("cname", "")
    base = args.base_url or (f"https://{cname}/" if cname else cfg["base_url"])
    if not base.endswith("/"):
        base += "/"
    root = urlparse(base).path or "/"
    with open(os.path.join(HERE, "templates", "base.html"), encoding="utf-8") as f:
        template = f.read()

    pages = load_pages()
    paths = [p["path"] for p in pages]
    if len(set(paths)) != len(paths):
        sys.exit("two pages share a path")

    out = args.out
    if os.path.isdir(out):
        shutil.rmtree(out)
    os.makedirs(out)
    shutil.copytree(os.path.join(HERE, "assets"), os.path.join(out, "assets"))
    labels = {p["path"]: p.get("link", p.get("breadcrumb", p["title"])) for p in pages}
    footer = []
    for group, hrefs in cfg["footer"]:
        items = "\n".join(f'        <li><a href="{root}{h}">{html.escape(labels[h])}</a></li>' for h in hrefs)
        if group == "Project":
            items += (f'\n        <li><a href="{cfg["discord"]}">Discord server</a></li>'
                      f'\n        <li><a href="{cfg["repo"]}">Source code on GitHub</a></li>'
                      f'\n        <li><a href="{cfg["repo"]}/issues/new/choose">Report a problem</a></li>')
        footer.append(f'    <nav aria-label="{group}">\n      <h2>{group}</h2>\n      <ul>\n{items}\n      </ul>\n    </nav>')
    # The social preview (rendered from site/assets/social-preview.svg) doubles as the Open Graph image.
    shutil.copy(os.path.join(REPO_ROOT, "docs", "images", "social-preview.png"), os.path.join(out, "assets", "og.png"))

    verification = ""
    if cfg.get("google_site_verification"):
        verification += f'<meta name="google-site-verification" content="{html.escape(cfg["google_site_verification"])}">\n'
    if cfg.get("bing_site_verification"):
        verification += f'<meta name="msvalidate.01" content="{html.escape(cfg["bing_site_verification"])}">\n'

    sitemap = []
    for page in pages:
        canonical = base + page["path"]
        nav = []
        for label, href in cfg["nav"]:
            current = ' aria-current="page"' if href == page["path"] else ""
            nav.append(f'        <li><a href="{root}{href}"{current}>{html.escape(label)}</a></li>')
        is404 = page["path"] == "404/"
        modified = last_modified([page["source"]])
        body, headings = add_heading_ids(render(page["body"], {"root": root, "repo": cfg["repo"], "discord": cfg["discord"]}))
        home_page = page["path"] == ""
        values = {
            "title": html.escape(page["title"]),
            "description": html.escape(page["description"]),
            "canonical": html.escape(canonical),
            "robots": "noindex" if is404 else "index, follow",
            "verification": verification,
            "og_type": "website",
            "site_name": html.escape(cfg["name"]),
            "og_image": html.escape(base + cfg["og_image"]),
            "og_image_alt": html.escape(cfg["og_image_alt"]),
            "root": root,
            "repo": cfg["repo"],
            "discord": cfg["discord"],
            "license_url": cfg["license_url"],
            "license_name": html.escape(cfg["license_name"]),
            "nav": "\n".join(nav),
            "footer": "\n".join(footer),
            "layout": "home" if home_page else "guide",
            "jsonld": jsonld_for(page, cfg, canonical, base, modified).replace("</", "<\\/"),
            "content": body if home_page else guide(page, body, headings, root, labels),
        }
        doc = render(template, values)
        if is404:
            target = os.path.join(out, "404.html")
        else:
            target = os.path.join(out, page["path"], "index.html")
            sitemap.append((canonical, modified))
        os.makedirs(os.path.dirname(target), exist_ok=True)
        with open(target, "w", encoding="utf-8") as f:
            f.write(doc)

    with open(os.path.join(out, "sitemap.xml"), "w", encoding="utf-8") as f:
        f.write('<?xml version="1.0" encoding="UTF-8"?>\n'
                '<urlset xmlns="http://www.sitemaps.org/schemas/sitemap/0.9">\n')
        for loc, lastmod in sitemap:
            f.write(f"  <url><loc>{html.escape(loc)}</loc><lastmod>{lastmod}</lastmod></url>\n")
        f.write("</urlset>\n")
    with open(os.path.join(out, "robots.txt"), "w", encoding="utf-8") as f:
        f.write(f"User-agent: *\nAllow: /\n\nSitemap: {base}sitemap.xml\n")
    open(os.path.join(out, ".nojekyll"), "w").close()
    if cname:
        with open(os.path.join(out, "CNAME"), "w") as f:
            f.write(cname + "\n")
    print(f"built {len(pages)} pages into {out} for {base}")


if __name__ == "__main__":
    main()
