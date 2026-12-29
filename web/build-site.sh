#!/bin/sh
# Assemble the static web app from a checkout into an output folder.
#   web/build-site.sh <checkout> <out> [dev]
# "dev" marks the copy as a development build: a badge in the header, kept out
# of search engines, and its own browser storage so it cannot disturb the main site's.
set -eu
src=$1 out=$2 channel=${3:-}
mkdir -p "$out"
cp -r "$src/web/." "$out/"
rm -f "$out/build-site.sh"
cp -r "$src/samples" "$out/"
# Trees shown only by the viewer (view.html?file=name), not listed in any menu.
if [ -d "$src/trees" ]; then cp -r "$src/trees" "$out/"; fi
# List the samples for the web app's menu, so a sample committed to samples/
# appears without touching the code. Each is titled by its optional "title",
# else its root clade's name; files that do not parse are left out.
python3 - "$out/samples" <<'PY'
import json, os, sys
folder, found = sys.argv[1], []
for f in sorted(os.listdir(folder)):
    if not f.endswith('.json') or f == 'index.json':
        continue
    try:
        with open(os.path.join(folder, f), encoding='utf-8') as fh:
            top = json.load(fh)
        if 'people' in top:  # a family file, for family.html: the editor cannot open it
            continue
        title = top.get('title') if isinstance(top.get('title'), str) else ''
        if not title:
            root = next((n for n in top.get('nodes', []) if isinstance(n, dict) and n.get('id') == top.get('root')), top)
            title = root.get('name') or f[:-5]
    except Exception as e:
        print(f'build-site: leaving out samples/{f}: {e}', file=sys.stderr)
        continue
    found.append({'file': f, 'title': title})
found.sort(key=lambda s: (s['file'] != 'life.json', s['title'].lower()))  # the Tree of life first: it opens by default
with open(os.path.join(folder, 'index.json'), 'w', encoding='utf-8') as fh:
    json.dump(found, fh, ensure_ascii=False, indent=1)
PY
cp "$src/packaging/treefern.svg" "$out/"
[ -f "$src/docs/social-preview.png" ] && cp "$src/docs/social-preview.png" "$out/"
if [ "$channel" = dev ]; then
  sed -i 's|<head>|<head>\n<meta name="robots" content="noindex">\n<meta name="treefern-channel" content="dev">|' "$out/index.html"
  sed -i 's|<head>|<head>\n<meta name="robots" content="noindex">\n<meta name="treefern-channel" content="dev">|' "$out/view.html" "$out/family.html" "$out/beta.html"
  sed -i 's|<title>TreeFern|<title>TreeFern (development)|' "$out/index.html"
  sed -i 's|"name": "TreeFern"|"name": "TreeFern (development)"|; s|"short_name": "TreeFern"|"short_name": "TreeFern dev"|' "$out/manifest.webmanifest"
fi
# Stamp the build's version on the pages and on the address of every script and style,
# so that a reload never mixes new pages with older files kept by the browser.
version=$(git -C "$src" describe --always --dirty --abbrev=7 --exclude='*' 2>/dev/null || echo local)
sed -i "s|<head>|<head>\\n<meta name=\"treefern-version\" content=\"$version\">|; s#\\(href\\|src\\)=\"\\([a-z/]*\\.\\(css\\|js\\)\\)\"#\\1=\"\\2?v=$version\"#g" "$out"/*.html
sed -i "s#from '\\(\\./[a-z]*\\.js\\)'#from '\\1?v=$version'#" "$out"/js/*.js
# Families with an address of their own: copies of the family viewer that open one tree.
# family.html?file=name goes on working for each of them.
page() {  # <page> <tree> <title>
  sed "s/<body /<body data-family=\"$2\" /;s|<title>TreeFern family tree|<title>$3 · TreeFern|" "$out/family.html" > "$out/$1.html"
}
page vinovskis vinovskis-family 'Vinovskis and Ristvedt'
page janowiak janowiak-family 'Janowiak and Grams'
# Wagner charts stay separate until the missing generation is identified.
page wagner wagner-family 'David and Crystal Wagner'
sed -i '/<div class="search">/i\  <a href="wagner-notes.html" style="display:block;color:inherit;padding:10px 0;font-weight:600">Older Wagners →</a>' "$out/wagner.html"
page wagner-notes wagner-notes-family 'The older Wagners'
sed -i '/<div class="search">/i\  <a href="wagner.html" style="display:block;color:inherit;padding:10px 0;font-weight:600">← David and Crystal</a>' "$out/wagner-notes.html"
