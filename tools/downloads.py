#!/usr/bin/env python3
"""Counts t-code's downloads for the README's badge and writes a shields.io endpoint file.

Sources: the files of every GitHub release, every binary in the PPA (Launchpad's own counts) and the
Copr repository's downloads (each `dnf copr enable`; Copr publishes no count of the packages). The
Snap Store publishes no download numbers, so the Snap is not counted.

When a source cannot be read, the file published last time is kept, so the badge never shows a
smaller number because a site was down.

Usage: tools/downloads.py OUT.json
"""
import json
import os
import re
import sys
import urllib.request

REPO = "suacayipkisi/t-code"
PPA = "https://api.launchpad.net/1.0/~suacayipkisi/+archive/ubuntu/t-code-ide"
COPR = "https://copr.fedorainfracloud.org/coprs/suacayipkisi/t-code-ide/"
PUBLISHED = "https://suacayipkisi.github.io/t-code/downloads.json"


def get(url, headers=None):
    request = urllib.request.Request(url, headers={"User-Agent": "t-code-downloads", **(headers or {})})
    with urllib.request.urlopen(request, timeout=60) as answer:
        return answer.read().decode()


def github():
    headers = {"Accept": "application/vnd.github+json"}
    if os.environ.get("GITHUB_TOKEN"):
        headers["Authorization"] = "Bearer " + os.environ["GITHUB_TOKEN"]
    total, page = 0, 1
    while True:
        releases = json.loads(get(f"https://api.github.com/repos/{REPO}/releases?per_page=100&page={page}", headers))
        total += sum(asset["download_count"] for release in releases for asset in release["assets"])
        if len(releases) < 100:
            return total
        page += 1


def ppa():
    total, url = 0, PPA + "?ws.op=getPublishedBinaries&ws.size=300"
    while url:
        answer = json.loads(get(url))
        for binary in answer["entries"]:
            total += int(get(binary["self_link"] + "?ws.op=getDownloadCount"))
        url = answer.get("next_collection_link")
    return total


def copr():
    counts = re.findall(r"\((\d+) downloads\)", get(COPR))
    if not counts:
        raise ValueError("no download counts on the Copr page")
    return sum(map(int, counts))


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__.rsplit("Usage: ", 1)[1].strip())
    try:
        counts = {"GitHub": github(), "PPA": ppa(), "Copr": copr()}
    except Exception as error:  # a site down or changed: keep what was published
        print(f"downloads: {error}; keeping the published count", file=sys.stderr)
        badge = get(PUBLISHED)
        json.loads(badge)
    else:
        print(", ".join(f"{name} {count}" for name, count in counts.items()))
        badge = json.dumps(
            {
                "schemaVersion": 1,
                "label": "downloads",
                "message": f"{sum(counts.values()):,}",
                "color": "blue",
                "cacheSeconds": 3600,
            }
        )
    with open(sys.argv[1], "w") as out:
        out.write(badge + "\n")


if __name__ == "__main__":
    main()
