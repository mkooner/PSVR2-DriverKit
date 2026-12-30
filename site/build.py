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
repository URL and {{discord}} the Discord invite. Front matter may also have "related" (paths linked at the end of the page),
"parent" (the path of the page above it in the breadcrumb), "software" (the system and what it needs, for a page about one system) and
"faq": true (its h2 questions and their answers become FAQPage data). Every h2 gets an id and, on guides, a line in the contents list.

Feature tables come from site/features.json: {{features_GROUP}} is one group for Linux, macOS and Windows, {{features_linux}} (or _macos,
_windows) everything for one system, and {{statuses}} what the statuses mean. --docs writes the same tables into README.md and docs/compatibility.md,
between their "features" comments; site/check.py says when they are out of date.
The build writes each page to <path>index.html, plus 404.html, sitemap.xml, robots.txt, .nojekyll,
CNAME (when site.json or --cname names a custom domain) and the assets.

    python3 site/build.py [--base-url URL] [--cname DOMAIN] [--out DIR]
    python3 site/build.py --docs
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


SYSTEMS = (("linux", "Linux"), ("macos", "macOS"), ("windows", "Windows"))
# The Markdown files with feature tables, and the way from each to docs/.
GENERATED = (("README.md", "docs/"), (os.path.join("docs", "compatibility.md"), ""))


def load_features():
    with open(os.path.join(HERE, "features.json"), encoding="utf-8") as f:
        features = json.load(f)
    for group in features["groups"]:
        for row in group["rows"]:
            for key, _ in SYSTEMS:
                if key not in row:
                    sys.exit(f"features.json: {row['id']} says nothing about {key}")
                status, note = cell(row, key)
                if status not in features["statuses"]:
                    sys.exit(f"features.json: {row['id']} has the unknown status {status}")
    return features


def cell(row, system):
    """A feature's status on a system, and the note beside it."""
    found = row[system]
    return (found, "") if isinstance(found, str) else tuple(found)


def feature_tables(features, root):
    """The feature tables as HTML, by the name of their placeholder."""
    def name(row, small=True):
        text = html.escape(row["name"])
        if row.get("page"):
            text = f'<a href="{root}{row["page"]}">{text}</a>'
        return text + (f'<br><small>{html.escape(row["text"])}</small>' if small else "")

    def status(row, system):
        key, note = cell(row, system)
        s = features["statuses"][key]
        return f'<span class="status {s["class"]}">{html.escape(s["label"])}</span>' + (f" {html.escape(note)}" if note else "")

    tables = {}
    for group in features["groups"]:
        rows = "\n".join(f'    <tr><th scope="row">{name(row)}</th>' + "".join(f"<td>{status(row, key)}</td>" for key, _ in SYSTEMS) + "</tr>"
                         for row in group["rows"])
        head = "".join(f'<th scope="col">{label}</th>' for _, label in SYSTEMS)
        tables["features_" + group["id"]] = (f'<div class="table-wrap three"><table>\n  <thead><tr><th scope="col">Feature</th>{head}</tr></thead>\n'
                                             f"  <tbody>\n{rows}\n  </tbody>\n</table></div>")
    for key, _ in SYSTEMS:
        rows = "\n".join(f'    <tr><th scope="row">{name(row)}</th><td>{status(row, key)}</td></tr>'
                         for group in features["groups"] for row in group["rows"] if cell(row, key)[0] not in ("no", "na", "planned"))
        tables["features_" + key] = (f'<div class="table-wrap one"><table>\n  <thead><tr><th scope="col">Feature</th><th scope="col">Status</th></tr></thead>\n'
                                     f"  <tbody>\n{rows}\n  </tbody>\n</table></div>")
    tables["statuses"] = '<dl class="statuses">\n' + "\n".join(
        f'  <div><dt><span class="status {s["class"]}">{html.escape(s["label"])}</span></dt><dd>{html.escape(s["means"])}</dd></div>'
        for s in features["statuses"].values()) + "\n</dl>"
    return tables


def feature_markdown(features, docs):
    """The same table as Markdown, for a file from which docs/ is at `docs`."""
    out = ["| Feature | Linux | macOS (preview) | Windows 11 |", "|---|---|---|---|"]
    for group in features["groups"]:
        out.append(f"| **{group['title']}** | | | |")
        for row in group["rows"]:
            name = row["name"]
            if row.get("doc"):
                name = f"[{name}]({os.path.normpath(os.path.join(docs, row['doc'])).replace(os.sep, '/')})"
                name = name.replace("](README.md#", "](#")
            cells = []
            for key, _ in SYSTEMS:
                status, note = cell(row, key)
                cells.append(features["statuses"][status]["label"] + (f". {note}" if note else ""))
            out.append(f"| {name} | " + " | ".join(cells) + " |")
    return "\n".join(out)


def with_tables(text, features, docs):
    """A Markdown file's text with its feature table as features.json has it."""
    new, n = re.subn(r"(<!-- features:.*?-->\n).*?(\n<!-- /features -->)", lambda m: m.group(1) + "\n" + feature_markdown(features, docs) + "\n" + m.group(2),
                     text, flags=re.S)
    if n != 1:
        sys.exit("a Markdown file has no place, or more than one, for the feature table")
    return new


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


def guide(page, body, headings, root, labels, crumb_names):
    """A guide's layout: breadcrumb, heading and lead, contents list, article, related guides."""
    m = re.match(r"\s*(<h1>.*?</h1>\s*(?:<p class=\"lead\">.*?</p>)?)", body, re.S)
    if not m:
        sys.exit(f"{page['source']}: a guide starts with its h1")
    above = ""
    if page.get("parent"):
        above = f'<a href="{root}{page["parent"]}">{html.escape(crumb_names[page["parent"]])}</a> <span aria-hidden="true">/</span> '
    crumbs = (f'<nav class="crumbs" aria-label="Breadcrumb"><a href="{root}">Home</a> <span aria-hidden="true">/</span> {above}'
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


def jsonld_for(page, cfg, canonical, home, modified, features, crumb_names):
    graph = []
    author = {"@id": home + "#project"}
    if page["path"] == "":
        app = {
            "@type": "SoftwareApplication",
            "@id": home + "#software",
            "name": cfg["name"],
            "description": page["description"],
            "url": home,
            "applicationCategory": "DriverApplication",
            "operatingSystem": "Linux, macOS 15 or newer, Windows 11",
            "featureList": [r["name"] for g in features["groups"] for r in g["rows"] if cell(r, "linux")[0] in ("full", "limits")],
            "softwareRequirements": "Sony PlayStation VR2 headset with Sony's PS VR2 PC adapter; Steam and SteamVR for SteamVR games; on macOS a Mac with an M4 chip or newer; on Windows an NVIDIA graphics card and Sony's PlayStation VR2 App",
            "license": cfg["license_url"],
            "isAccessibleForFree": True,
            "offers": {"@type": "Offer", "price": "0", "priceCurrency": "USD"},
            "author": author,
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
            "author": author,
            "license": cfg["license_url"],
            "targetProduct": {"@id": home + "#software"},
        }
        site = {"@type": "WebSite", "@id": home + "#website", "name": cfg["name"], "url": home, "inLanguage": "en", "publisher": author}
        project = {"@type": "Organization", "@id": home + "#project", "name": cfg["name"], "url": home,
                   "logo": home + "assets/favicon.svg", "sameAs": [cfg["repo"], cfg["discord"]]}
        graph += [site, project, app, code]
    else:
        way = [("Home", home)]
        if page.get("parent"):
            way.append((crumb_names[page["parent"]], home + page["parent"]))
        way.append((page.get("breadcrumb", page["title"]), canonical))
        crumbs = [{"@type": "ListItem", "position": i, "name": name, "item": url} for i, (name, url) in enumerate(way, 1)]
        graph.append({"@type": "BreadcrumbList", "itemListElement": crumbs})
        about = {"name": page["title"], "description": page["description"], "url": canonical, "inLanguage": "en",
                 "dateModified": modified, "isPartOf": {"@id": home + "#website"}}
        if page.get("software"):
            about["about"] = {"@type": "SoftwareApplication", "@id": home + "#software", "name": cfg["name"], "url": home,
                              "applicationCategory": "DriverApplication", "operatingSystem": page["software"]["system"],
                              "softwareRequirements": page["software"]["needs"], "license": cfg["license_url"], "isAccessibleForFree": True,
                              "offers": {"@type": "Offer", "price": "0", "priceCurrency": "USD"}, "downloadUrl": cfg["repo"] + "/releases/latest"}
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
    ap.add_argument("--docs", action="store_true", help="only write the feature tables into README.md and docs/compatibility.md")
    args = ap.parse_args()
    features = load_features()
    if args.docs:
        for name, docs in GENERATED:
            path = os.path.join(REPO_ROOT, name)
            with open(path, encoding="utf-8", newline="") as f:
                old = f.read()
            new = with_tables(old, features, docs)
            if new != old:
                with open(path, "w", encoding="utf-8", newline="") as f:
                    f.write(new)
            print(f"{name}: {'written' if new != old else 'up to date'}")
        return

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
    crumb_names = {p["path"]: p.get("breadcrumb", p["title"]) for p in pages}
    tables = feature_tables(features, root)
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
        modified = last_modified([page["source"]] + (["site/features.json"] if "{{features_" in page["body"] else []))
        body, headings = add_heading_ids(render(page["body"], {"root": root, "repo": cfg["repo"], "discord": cfg["discord"], **tables}))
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
            "jsonld": jsonld_for(page, cfg, canonical, base, modified, features, crumb_names).replace("</", "<\\/"),
            "content": body if home_page else guide(page, body, headings, root, labels, crumb_names),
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
