#!/usr/bin/env python3
"""A bug report needs its logs. GitHub requires the upload only in the form on its website, so every issue is checked here,
however it was created: one without a log is closed, and opened again once its author adds one.

An idea from the feature request form is left alone (GitHub's form sets its label; a visitor can't). So are issues the
repository's owner opened, or labelled `logs-ok`. Run by .github/workflows/issue-logs.yml; nothing from an issue is
ever executed.
"""
import json
import os
import re
import sys
import urllib.error
import urllib.request

MARK = "<!-- issue-logs -->"
NEEDS, OK, IDEA = "needs-logs", "logs-ok", "enhancement"
FORM = "https://github.com/{repo}/issues/new?template=bug_report.yml"

ATTACHED = re.compile(
    r"https://github\.com/(?:user-attachments/files/\d+|[\w.-]+/[\w.-]+/files/\d+)/"
    r"[^\s()<>\[\]\"']+\.(?:log|txt|zip|gz)(?=$|[\s()<>\[\]\"',;])", re.I)
COMMENTED_OUT = re.compile(r"<!--.*?(?:-->|\Z)", re.S)

def has_log(text):
    """Whether a log file is attached to @text. Pasted text doesn't count."""
    return ATTACHED.search(COMMENTED_OUT.sub("", text or "")) is not None


def decide(issue, texts, owner, sender, comments=()):
    """What to do with an issue: "close", "open" or None. @texts: what its author wrote (the issue and their comments)."""
    labels = {label["name"] for label in issue.get("labels", [])}
    ours = NEEDS in labels or any(MARK in (c or "") for c in comments)
    if "pull_request" in issue or issue["user"]["login"] == owner:
        return None
    fine = OK in labels or IDEA in labels or any(has_log(t) for t in texts)
    if issue["state"] == "open":
        if fine:
            return "open" if NEEDS in labels else None  # takes the label off
        return None if sender == owner else "close"
    return "open" if fine and NEEDS in labels and ours else None


class Api:
    def __init__(self, repo, token):
        self.base, self.token = "https://api.github.com/repos/" + repo, token

    def call(self, method, path, data=None, missing_ok=False):
        req = urllib.request.Request(
            self.base + path, method=method, data=None if data is None else json.dumps(data).encode(),
            headers={"Authorization": "Bearer " + self.token, "Accept": "application/vnd.github+json",
                     "Content-Type": "application/json", "X-GitHub-Api-Version": "2022-11-28"})
        try:
            with urllib.request.urlopen(req, timeout=30) as r:
                body = r.read()
                return json.loads(body) if body else None
        except urllib.error.HTTPError as e:
            if missing_ok and e.code in (404, 422):
                return None
            raise

    def comments(self, number):
        out, page = [], 1
        while True:
            got = self.call("GET", f"/issues/{number}/comments?per_page=100&page={page}")
            out += got
            if len(got) < 100:
                return out
            page += 1


def run(event, repo, api):
    owner = repo.split("/")[0]
    # As it is now, not as it was when the event was sent.
    number = event["issue"]["number"]
    issue = api.call("GET", f"/issues/{number}")
    comments = api.comments(number)
    author = issue["user"]["login"]
    texts = [issue.get("body")] + [c["body"] for c in comments if c["user"]["login"] == author]
    said = [c["body"] for c in comments if c["user"]["login"] == "github-actions[bot]"]
    what = decide(issue, texts, owner, event["sender"]["login"], said)
    print(f"#{number}: {what or 'nothing to do'}")
    if what == "close":
        api.call("POST", "/labels", {"name": NEEDS, "color": "d93f0b", "description": "Closed until logs are attached"},
                 missing_ok=True)
        api.call("POST", f"/issues/{number}/labels", {"labels": [NEEDS]})
        if not any(MARK in (b or "") for b in said):
            api.call("POST", f"/issues/{number}/comments", {"body": MARK + "\n" + (
                "Closed automatically: **there is no log file in this report**, and without them we can't look into it.\n\n"
                "**Add one and it opens again by itself:** drag the log files (`.log`, `.txt`, or a `.zip` or `.tar.gz` of them) into "
                "a comment here. Pasted text doesn't count. "
                f"[The bug report form]({FORM.format(repo=repo)}) says which files to attach and where they are.\n\n"
                "Logs contain your user name, device serial numbers and addresses: edit out what you don't want to "
                f"share. A new idea goes in the [feature request form](https://github.com/{repo}/issues/new?template="
                "feature_request.yml).")})
        api.call("PATCH", f"/issues/{number}", {"state": "closed", "state_reason": "not_planned"})
    elif what == "open":
        api.call("DELETE", f"/issues/{number}/labels/{NEEDS}", missing_ok=True)
        if issue["state"] == "closed":
            api.call("PATCH", f"/issues/{number}", {"state": "open"})


if __name__ == "__main__":
    with open(os.environ["GITHUB_EVENT_PATH"], encoding="utf-8") as f:
        ev = json.load(f)
    run(ev, os.environ["GITHUB_REPOSITORY"], Api(os.environ["GITHUB_REPOSITORY"], os.environ["GH_TOKEN"]))
    sys.exit(0)
