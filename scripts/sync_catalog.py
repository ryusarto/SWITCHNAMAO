#!/usr/bin/env python3
import json
import os
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request

ROOT_ID = "u743J0"
OUT_PATH = "catalog.json"
UA = "Mozilla/5.0 (Nintendo Switch; WifiWebAuthApplet) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36"
LANG = "en-US"


def http_json(url, method="GET", headers=None, data=None, timeout=25):
    req = urllib.request.Request(url, data=data, method=method, headers=headers or {})
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return json.loads(r.read().decode("utf-8"))


def fetch_wt_js():
    req = urllib.request.Request(
        "https://gofile.io/js/wt.obf.js",
        headers={"User-Agent": UA, "Referer": "https://gofile.io/"},
    )
    with urllib.request.urlopen(req, timeout=20) as r:
        return r.read().decode("utf-8")


def compute_wt(wt_js, token):
    with tempfile.NamedTemporaryFile("w", suffix=".js", delete=False) as tf:
        tf.write(
            f"var window=this,self=this,navigator={{userAgent:{json.dumps(UA)},"
            f"language:{json.dumps(LANG)},languages:[{json.dumps(LANG)}]}};{wt_js}\n"
            f"console.log(generateWT({json.dumps(token)}));\n"
        )
        tpath = tf.name
    try:
        out = subprocess.check_output(["node", tpath], timeout=15).decode("utf-8").strip()
        return out
    finally:
        if os.path.exists(tpath):
            os.unlink(tpath)


def create_guest_token():
    acc = http_json(
        "https://api.gofile.io/accounts",
        method="POST",
        data=b"",
        headers={
            "User-Agent": UA,
            "Origin": "https://gofile.io",
            "Referer": "https://gofile.io/",
            "Accept": "application/json",
        },
    )
    return acc["data"]["token"]


def fetch_folder(content_id, token, wt):
    url = f"https://api.gofile.io/contents/{content_id}?cache=true"
    headers = {
        "User-Agent": UA,
        "X-BL": LANG,
        "Authorization": f"Bearer {token}",
        "X-Website-Token": wt,
        "Origin": "https://gofile.io",
        "Referer": "https://gofile.io/",
        "Accept": "application/json",
    }
    for attempt in range(4):
        try:
            d = http_json(url, headers=headers)
            if d.get("status") == "ok":
                return d["data"]
            raise RuntimeError(f"Gofile status: {d.get('status')}")
        except urllib.error.HTTPError as e:
            if e.code == 429 and attempt < 3:
                wait_s = 3 * (attempt + 1)
                print(f"[429] Rate limited on {content_id}, waiting {wait_s}s...", flush=True)
                time.sleep(wait_s)
                continue
            raise
    raise RuntimeError(f"Failed to fetch {content_id}")


def walk_folder(content_id, token, wt, label, items, depth=0):
    if depth > 3:
        return None
    data = fetch_folder(content_id, token, wt)
    folder_name = data.get("name") or content_id
    children = data.get("children") or {}
    if not isinstance(children, dict):
        return folder_name

    subfolders = []
    for key, v in children.items():
        if not isinstance(v, dict):
            continue
        if v.get("type") == "folder":
            subfolders.append((v.get("id") or key, v.get("name") or key))
        else:
            items.append({
                "id": v.get("id") or key,
                "name": v.get("name") or key,
                "link": v.get("link") or "",
                "folder_label": label,
                "size": int(v.get("size") or 0),
                "create_time": int(v.get("createTime") or 0),
            })

    for sub_id, sub_name in subfolders:
        time.sleep(1.5)
        next_label = f"{label} / {sub_name}" if label else sub_name
        print(f"Scanning subfolder: {next_label} ({sub_id})", flush=True)
        try:
            walk_folder(sub_id, token, wt, next_label, items, depth + 1)
        except Exception as e:
            print(f"Warning: failed subfolder {next_label}: {e}", flush=True)

    return folder_name


def main():
    print("Fetching Gofile wt.obf.js...", flush=True)
    wt_js = fetch_wt_js()
    print("Creating guest session token...", flush=True)
    token = create_guest_token()
    wt = compute_wt(wt_js, token)
    print(f"Session ready (wt={wt[:12]}...). Indexing {ROOT_ID}...", flush=True)

    items = []
    root_name = walk_folder(ROOT_ID, token, wt, "", items, 0)
    if not items:
        print("Error: catalog is empty, refusing to overwrite catalog.json", file=sys.stderr)
        sys.exit(1)

    items.sort(key=lambda x: (-x["create_time"], x["name"].lower()))

    catalog = {
        "cached_at": int(time.time()),
        "folder_id": ROOT_ID,
        "folder_name": root_name or "Port",
        "guest_token": token,
        "count": len(items),
        "items": items,
    }
    with open(OUT_PATH, "w", encoding="utf-8") as f:
        json.dump(catalog, f, ensure_ascii=False, indent=2)
    print(f"Wrote {len(items)} items to {OUT_PATH}", flush=True)


if __name__ == "__main__":
    main()
