#!/usr/bin/env python3
# Copyright 2026, Mehrab Kooner
# SPDX-License-Identifier: BSL-1.0
"""Check the built website (site/_site) and, with --markdown, the repository's Markdown docs.

Website checks: every internal link and image resolves to a built file; each page has a unique title and meta
description (description 70-170 characters), a canonical URL equal to its own URL, Open Graph and Twitter tags,
html lang, a viewport, exactly one h1 and no skipped heading levels, alt text, width and height on every image, parseable JSON-LD
with the three systems on the home page, balanced HTML tags; #anchors exist; every page is in the menu or the footer, and Linux, macOS and
Windows are in the menu; sitemap.xml parses and lists exactly the indexable pages; robots.txt names the sitemap.

Checks that the documentation keeps up with the project: every setting of the app (launcher-gui/src) is on the settings page; the files that
release.yml puts in a release are named on the downloads page, on their system's page, in README.md and in docs/psvr2-installation.md; the
feature tables in README.md and docs/compatibility.md are as site/features.json has them; README.md names Monado and the three systems at its
top; and the systems are always named in the order Linux, macOS, Windows.

A link to one of this repository's files counts as good only if git has the file, spelled exactly like that. That a file is on
this disk proves nothing about GitHub: it may not be added yet, and Windows finds it in upper and lower case.

--markdown: relative links (and #anchors, GitHub style) in README.md, CONTRIBUTING.md, SECURITY.md,
CODE_OF_CONDUCT.md and docs/*.md resolve.
--warn: say what is wrong, also as a warning in GitHub's run, but end with 0.
--external: also request every external http(s) link once (slow; needs network).

Exit status 1 on any problem. Python standard library only.
"""
import argparse
import glob
import html
import json
import os
import re
import subprocess
import sys
import urllib.request
import xml.etree.ElementTree as ET
from html.parser import HTMLParser
from urllib.parse import urljoin, urlparse, unquote

import build

HERE = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.dirname(HERE)
VOID = {"area", "base", "br", "col", "embed", "hr", "img", "input", "link", "meta", "source", "track", "wbr"}

problems = []


def problem(where, msg):
    problems.append(f"{where}: {msg}")


class Page(HTMLParser):
    def __init__(self):
        super().__init__(convert_charrefs=True)
        self.stack, self.links, self.imgs, self.headings, self.meta, self.jsonld = [], [], [], [], {}, []
        self.title, self.lang, self.canonical, self.ids = None, None, None, set()
        self._in = None
        self._buf = ""

    def handle_starttag(self, tag, attrs):
        a = dict(attrs)
        if tag not in VOID:
            self.stack.append((tag, self.getpos()[0]))
        if "id" in a:
            self.ids.add(a["id"])
        if tag == "html":
            self.lang = a.get("lang")
        elif tag == "a" and "href" in a:
            self.links.append(a["href"])
        elif tag == "link":
            if a.get("rel") == "canonical":
                self.canonical = a.get("href")
            elif "href" in a:
                self.links.append(a["href"])
        elif tag == "img":
            self.imgs.append(a)
            self.links.append(a.get("src", ""))
        elif tag == "meta":
            key = a.get("name") or a.get("property")
            if key:
                self.meta[key] = a.get("content", "")
        elif tag in ("h1", "h2", "h3", "h4", "h5", "h6"):
            self.headings.append(int(tag[1]))
        if tag in ("title", "script") and (tag == "title" or a.get("type") == "application/ld+json"):
            self._in, self._buf = tag, ""

    def handle_endtag(self, tag):
        if tag in VOID:
            return
        if not self.stack or self.stack[-1][0] != tag:
            opened = self.stack[-1] if self.stack else ("nothing", 0)
            problem("html", f"</{tag}> at line {self.getpos()[0]} closes <{opened[0]}> from line {opened[1]}")
            # Recover: pop to the matching tag if there is one.
            names = [t for t, _ in self.stack]
            if tag in names:
                while self.stack and self.stack.pop()[0] != tag:
                    pass
            return
        self.stack.pop()
        if tag == self._in:
            if tag == "title":
                self.title = self._buf.strip()
            else:
                self.jsonld.append(self._buf)
            self._in = None

    def handle_data(self, data):
        if self._in:
            self._buf += data


def files_in_git():
    """Every file git has here and every folder they're in, or None without git."""
    try:
        out = subprocess.run(["git", "-C", REPO_ROOT, "ls-files", "-z"], capture_output=True, check=True).stdout
    except (OSError, subprocess.CalledProcessError):
        return None
    found = {""}
    for name in out.decode("utf-8", "surrogateescape").split("\0"):
        while name and name not in found:
            found.add(name)
            name = name.rpartition("/")[0]
    return found


IN_GIT = files_in_git()


def in_repo(path):
    """Whether GitHub has this file or folder of the repository."""
    if IN_GIT is None:
        return os.path.exists(path)
    rel = os.path.relpath(path, REPO_ROOT).replace(os.sep, "/")
    return ("" if rel == "." else rel) in IN_GIT


def own_repo_file(url, repo):
    """For a link to this repository's files on GitHub (blob/tree on main): the local path, else None."""
    for kind in ("/blob/main/", "/tree/main/"):
        if url.startswith(repo + kind):
            return os.path.join(REPO_ROOT, unquote(url[len(repo + kind):].split("#")[0]))
    return None


def check_site(out, external):
    with open(os.path.join(HERE, "site.json"), encoding="utf-8") as f:
        cfg = json.load(f)
    robots = open(os.path.join(out, "robots.txt"), encoding="utf-8").read()
    m = re.search(r"^Sitemap:\s*(\S+)", robots, re.M)
    if not m:
        problem("robots.txt", "no Sitemap line")
        return
    sitemap_url = m.group(1)
    base = sitemap_url[: -len("sitemap.xml")]
    root = urlparse(base).path
    if "Disallow: /\n" in robots:
        problem("robots.txt", "disallows everything")

    files = sorted(glob.glob(os.path.join(out, "**", "*.html"), recursive=True))
    titles, descs, indexable = {}, {}, []
    ids, anchors = {}, []
    ext_links = set()
    for path in files:
        rel = os.path.relpath(path, out).replace(os.sep, "/")
        url_path = "" if rel == "index.html" else rel[: -len("index.html")] if rel.endswith("/index.html") else rel
        url = base + url_path
        p = Page()
        global problems
        before = len(problems)
        p.feed(open(path, encoding="utf-8").read())
        for i in range(before, len(problems)):
            problems[i] = problems[i].replace("html:", f"{rel}:", 1)
        if p.stack:
            problem(rel, f"unclosed tags: {[t for t, _ in p.stack]}")
        is404 = rel == "404.html"
        if p.lang != "en":
            problem(rel, "html lang missing")
        if "viewport" not in p.meta:
            problem(rel, "no viewport meta")
        if not p.title:
            problem(rel, "no title")
        elif p.title in titles:
            problem(rel, f"title duplicates {titles[p.title]}")
        else:
            titles[p.title] = rel
            if len(p.title) > 70:
                problem(rel, f"title is {len(p.title)} characters: search results cut it off (want 70 or fewer)")
        ids[root + url_path] = p.ids
        d = p.meta.get("description", "")
        if not (70 <= len(d) <= 170):
            problem(rel, f"meta description is {len(d)} characters (want 70-170)")
        if d in descs:
            problem(rel, f"description duplicates {descs[d]}")
        descs[d] = rel
        if not is404:
            if p.canonical != url:
                problem(rel, f"canonical {p.canonical} != {url}")
            indexable.append(url)
        for key in ("og:title", "og:description", "og:url", "og:image", "og:type", "twitter:card", "twitter:image"):
            if not p.meta.get(key):
                problem(rel, f"missing {key}")
        if p.meta.get("og:image", "").startswith("http") and not p.meta["og:image"].startswith(base):
            problem(rel, "og:image outside the site")
        if p.headings.count(1) != 1:
            problem(rel, f"{p.headings.count(1)} h1 elements (want 1)")
        last = 0
        for h in p.headings:
            if h > last + 1:
                problem(rel, f"heading h{h} after h{last} skips a level")
            last = h
        for img in p.imgs:
            if "alt" not in img:
                problem(rel, f"image {img.get('src')} has no alt")
            if not (img.get("width") and img.get("height")):
                problem(rel, f"image {img.get('src')} has no width and height: the page jumps while it loads")
        for block in p.jsonld:
            try:
                data = json.loads(block.replace("<\\/", "</"))
                if data.get("@context") != "https://schema.org":
                    problem(rel, "JSON-LD without schema.org context")
                for thing in data.get("@graph", []):
                    if rel == "index.html" and thing.get("@type") == "SoftwareApplication":
                        for _, system in build.SYSTEMS:
                            if system not in thing.get("operatingSystem", ""):
                                problem(rel, f"the software's structured data doesn't name {system}")
            except json.JSONDecodeError as e:
                problem(rel, f"JSON-LD doesn't parse: {e}")
        if not p.jsonld:
            problem(rel, "no JSON-LD")
        for href in p.links:
            if href and "#" in href and not href.startswith("mailto:"):
                page, _, anchor = urljoin(base + url_path, href).partition("#")
                if page.startswith(base):
                    anchors.append((rel, root + page[len(base):], anchor))
            if not href or href.startswith(("mailto:", "#")):
                continue
            u = urlparse(href)
            if u.scheme in ("http", "https"):
                if u.scheme == "http" and not u.netloc.startswith("localhost"):
                    problem(rel, f"insecure http link {href}")
                if href.startswith(base):
                    href = root + href[len(base):]
                else:
                    local_file = own_repo_file(href, cfg["repo"])
                    if local_file is not None:
                        if not in_repo(local_file):
                            problem(rel, f"link to a repository file that git doesn't have: {href}")
                    else:
                        ext_links.add(href.split("#")[0])
                    continue
            target = urljoin(root + url_path, href).split("#")[0]
            if not target.startswith(root):
                problem(rel, f"link outside the site root: {href}")
                continue
            local = os.path.join(out, unquote(target[len(root):]))
            if target.endswith("/"):
                local = os.path.join(local, "index.html")
            if not os.path.exists(local):
                problem(rel, f"broken internal link {href}")

    for rel, page, anchor in anchors:
        if page in ids and anchor not in ids[page]:
            problem(rel, f"anchor #{anchor} isn't on {page}")
    menu = [href for _, href in cfg["nav"]]
    for needed in ("linux/", "macos/", "windows/"):
        if needed not in menu:
            problem("site.json", f"{needed} isn't in the menu")
    shown = {""} | set(menu) | {href for _, hrefs in cfg["footer"] for href in hrefs}
    for url in indexable:
        if url[len(base):] not in shown:
            problem("site.json", f"{url[len(base):]} is neither in the menu nor in the footer")

    try:
        tree = ET.parse(os.path.join(out, "sitemap.xml"))
    except ET.ParseError as e:
        problem("sitemap.xml", f"doesn't parse: {e}")
        return
    ns = {"s": "http://www.sitemaps.org/schemas/sitemap/0.9"}
    locs = [e.text for e in tree.getroot().findall("s:url/s:loc", ns)]
    if sorted(locs) != sorted(indexable):
        problem("sitemap.xml", f"lists {sorted(set(locs) ^ set(indexable))} differently from the built pages")
    for e in tree.getroot().findall("s:url/s:lastmod", ns):
        if not re.fullmatch(r"\d{4}-\d{2}-\d{2}", e.text or ""):
            problem("sitemap.xml", f"bad lastmod {e.text}")
    if cfg.get("cname") and not os.path.exists(os.path.join(out, "CNAME")):
        problem("CNAME", "site.json names a custom domain but no CNAME was written")
    print(f"site: {len(files)} pages, {len(locs)} in the sitemap, {len(ext_links)} external links")
    if external:
        check_external(ext_links, "site")


def read(*path):
    with open(os.path.join(REPO_ROOT, *path), encoding="utf-8") as f:
        return f.read()


def check_kept_up():
    """What the project has and its documentation should have too."""
    # The app's settings: toggle(KEY, "Label", ...) and value(KEY, "Label", ...).
    labels = {}
    for source in ("main.rs", os.path.join("macos", "store.rs"), os.path.join("win", "texts.rs")):
        code = read("launcher-gui", "src", source)
        found = re.findall(r'\b(?:toggle|value)\(\s*[\w":]+,\s*"([^"]+)",', code)
        if not found:
            problem(f"launcher-gui/src/{source}", "no settings found: has the code changed? (site/check.py, check_kept_up)")
        labels.update((label, source) for label in found)
    page = html.unescape(re.sub(r"<[^>]+>", " ", read("site", "pages", "settings.html")))
    for label, source in labels.items():
        if label not in page:
            problem("site/pages/settings.html", f"doesn't have the setting \"{label}\" (launcher-gui/src/{source})")

    # The files of a release.
    files = re.findall(r'\[ -f "(PSVR2-DriverKit-[^"]+)" \]', read(".github", "workflows", "release.yml"))
    if not files:
        problem(".github/workflows/release.yml", "no file names found: has it changed? (site/check.py, check_kept_up)")
    pages = {"Linux": "installation.html", "AppImage": "installation.html", "macOS": "macos.html", "Windows": "windows.html"}
    for name in files:
        parts = [re.escape(x) for x in re.split(r"v?\$VERSION", name)]
        wanted = re.compile(r"(?:v?<version>|\*)".join(parts))
        own = next((p for key, p in pages.items() if key in name), None)
        if own is None:
            problem("site/check.py", f"{name}: a file for a system that has no page here")
            continue
        for doc in (("site", "pages", "downloads.html"), ("site", "pages", own), ("README.md",), ("docs", "psvr2-installation.md")):
            if not wanted.search(html.unescape(read(*doc))):
                problem("/".join(doc), f"doesn't name the download {name}")

    # The feature tables, and the README's top.
    features = build.load_features()
    for group in features["groups"]:
        for row in group["rows"]:
            here = {key: build.cell(row, key)[0] for key, _ in build.SYSTEMS}
            if "no" in here.values() and here["linux"] != "no":
                problem("site/features.json", f"{row['id']}: \"no\" is only for what Linux doesn't have either, else \"later\"")
    for name, docs in build.GENERATED:
        text = read(name)
        if build.with_tables(text, features, docs) != text:
            problem(name, "the feature table isn't as in site/features.json. Run: python3 site/build.py --docs")
    top = read("README.md").split("\n\n", 2)[1]
    for word in ("Monado", "Linux", "macOS", "Windows"):
        if word not in top:
            problem("README.md", f"the first paragraph doesn't name {word}")

    # The order of the systems.
    wrong = re.compile(r"\b(?:Windows(?: 11)?|macOS|Macs?)(?:,| and| or| /)(?: and| or)?(?: on)?(?: the)? Linux\b|\bWindows(?: 11)?(?:,| and| or| /)(?: and| or)?(?: on)?(?: the| a)? (?:macOS|Macs?)\b")
    texts = ["README.md", "CONTRIBUTING.md", os.path.join(".github", "RELEASE_TEMPLATE.md")]
    texts += [os.path.relpath(f, REPO_ROOT) for d, end in (("docs", "md"), (os.path.join("site", "pages"), "html"))
              for f in sorted(glob.glob(os.path.join(REPO_ROOT, d, "*." + end)))]
    for name in texts:
        for m in wrong.finditer(re.sub(r"\s+", " ", re.sub(r"<[^>]+>|\]\([^)]*\)|[\[\]*]", "", read(name)))):
            problem(name, f'"{m.group(0)}": the order is Linux, macOS, Windows')
    print(f"kept up: {len(labels)} settings, {len(files)} downloads, {sum(len(g['rows']) for g in features['groups'])} features")


def github_slug(heading):
    s = heading.strip().lower()
    s = re.sub(r"[`*_]", "", s)
    s = re.sub(r"\[([^\]]*)\]\([^)]*\)", r"\1", s)
    s = re.sub(r"[^\w\- ]", "", s)
    return s.replace(" ", "-")


def anchors_of(md_path):
    text = open(md_path, encoding="utf-8").read()
    text = re.sub(r"```.*?```", "", text, flags=re.S)
    slugs, seen = set(), {}
    for h in re.findall(r"^#{1,6}\s+(.+?)\s*#*\s*$", text, re.M):
        s = github_slug(h)
        n = seen.get(s, 0)
        slugs.add(s if n == 0 else f"{s}-{n}")
        seen[s] = n + 1
    return slugs


def check_markdown(external):
    files = [os.path.join(REPO_ROOT, f) for f in ("README.md", "CONTRIBUTING.md", "SECURITY.md", "CODE_OF_CONDUCT.md")]
    files += sorted(glob.glob(os.path.join(REPO_ROOT, "docs", "*.md")))
    ext_links = set()
    count = 0
    for md in files:
        if not os.path.exists(md):
            continue
        rel_md = os.path.relpath(md, REPO_ROOT)
        text = open(md, encoding="utf-8").read()
        text_nocode = re.sub(r"```.*?```", "", text, flags=re.S)
        # Balanced parentheses inside a URL are allowed (CommonMark), e.g. File:PSVR2_(Non-Stereoscopic).png.
        links = re.findall(r"\]\(((?:[^()\s]|\([^()\s]*\))+)(?:\s+\"[^\"]*\")?\)", text_nocode)
        links += re.findall(r"<(https?://[^>\s]+)>", text_nocode)
        for link in links:
            count += 1
            if link.startswith(("http://", "https://")):
                ext_links.add(link.split("#")[0])
                continue
            if link.startswith("mailto:"):
                continue
            path, _, anchor = link.partition("#")
            target = md if not path else os.path.normpath(os.path.join(os.path.dirname(md), unquote(path)))
            if not in_repo(target):
                problem(rel_md, f"broken link {link}: git doesn't have that file")
                continue
            if anchor and target.endswith(".md") and anchor not in anchors_of(target):
                problem(rel_md, f"anchor #{anchor} not found in {os.path.relpath(target, REPO_ROOT)}")
    print(f"markdown: {len(files)} files, {count} links, {len(ext_links)} external")
    if external:
        check_external(ext_links, "markdown")


def check_external(links, where):
    for url in sorted(links):
        req = urllib.request.Request(url, method="GET", headers={"User-Agent": "Mozilla/5.0 (link check)"})
        try:
            with urllib.request.urlopen(req, timeout=20) as r:
                if r.status >= 400:
                    problem(where, f"{url} returned {r.status}")
        except urllib.error.HTTPError as e:
            # Some sites refuse automated requests (403/429); report them separately, they're not proof of a dead link.
            if e.code in (401, 403, 429, 503):
                print(f"  (not checkable, {e.code}): {url}")
            else:
                problem(where, f"{url} returned {e.code}")
        except Exception as e:  # noqa: BLE001 - network errors of any kind
            print(f"  (unreachable: {e.__class__.__name__}): {url}")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", default=os.path.join(HERE, "_site"))
    ap.add_argument("--markdown", action="store_true", help="also check the repository's Markdown links")
    ap.add_argument("--markdown-only", action="store_true", help="only check Markdown links")
    ap.add_argument("--external", action="store_true", help="also request external links (network)")
    ap.add_argument("--warn", action="store_true", help="only warn: end with 0 whatever is found")
    args = ap.parse_args()
    if not args.markdown_only:
        check_site(args.out, args.external)
    if args.markdown or args.markdown_only:
        check_markdown(args.external)
        check_kept_up()
    for p in problems:
        print("PROBLEM", p)
        if args.warn:
            print(f"::warning::{p}")
    print(f"{len(problems)} problems")
    sys.exit(1 if problems and not args.warn else 0)


if __name__ == "__main__":
    main()
