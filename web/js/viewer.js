// The view-only page: shows one tree, named in the address, and never changes it.
//   view.html?file=life                   samples/life.json, or trees/life.json
//   view.html?file=life&layout=circular   start in another layout
// Collapsing and expanding affects only what is on screen. Nothing is stored.
import { Doc, fromJson, countDesc } from './model.js';
import { TreeView, THEMES } from './view.js';
import { STANDARD, STYLES, STYLE_NAMES } from './layout.js';
import { linkified, searchTree } from './text.js';
import { setupSheet } from './sheet.js';

const MAX_SEARCH = 200;
const $ = id => document.getElementById(id);
const params = new URLSearchParams(location.search);

const doc = new Doc();
const view = new TreeView($('tree'), doc, {
    select: id => select(id),
    edit: id => { select(id); const n = sel(); if (n?.collapsed) fold(n); else view.focusOn(n); },  // double-click
    menu: id => { if (id) select(id); },  // right-click, long-press
    viewChanged: () => {},
    hover: (id, x, y) => hover(id, x, y),
    focus: () => $('tree').focus({ preventScroll: true }),
});
const sel = () => doc.find(view.selId);

// ---------------------------------------------------------------- hover notes
function hover(id, x, y) {
    hideTip();
    const n = doc.find(id);
    if (n && n.info.trim() && !view.insetBottom) hover.timer = setTimeout(() => showTip(n, x, y), 450);
}
function showTip(n, x, y) {
    const t = $('tip'), b = document.createElement('b'), info = n.info.trim();
    b.textContent = n.name;
    t.replaceChildren(b, info.length > 600 ? info.slice(0, 600).trimEnd() + '…' : info);
    t.hidden = false;
    const r = t.getBoundingClientRect();
    t.style.left = Math.max(8, Math.min(x + 14, innerWidth - r.width - 8)) + 'px';
    t.style.top = (y + 18 + r.height > innerHeight - 8 ? Math.max(8, y - r.height - 10) : y + 18) + 'px';
}
function hideTip() { clearTimeout(hover.timer); $('tip').hidden = true; }
for (const ev of ['pointerdown', 'wheel']) $('tree').addEventListener(ev, hideTip, { passive: true });

// ---------------------------------------------------------------- selection and panel
function select(id) {
    if (id !== view.selId) $('panel').scrollTop = 0;
    view.selId = id || '';
    renderPanel();
    view.revealSelected();
    view.draw();
}
function goTo(n) {
    if (!n) return;
    select(n.id);
    view.ensureVisible(n);
}
function fold(n) {
    if (!n?.kids.length) return;
    n.collapsed = !n.collapsed;
    view.relayout(true);
    renderPanel();
}
function jumpTo(n) {  // from the search: open whatever hides it
    let opened = false;
    for (let a = n.parent; a; a = a.parent) if (a.collapsed) { a.collapsed = false; opened = true; }
    view.selId = n.id;
    if (opened) view.relayout(false);
    renderPanel();
    view.focusOn(n);
    view.draw();
}

function button(text, run) {
    const b = document.createElement('button');
    b.type = 'button';
    b.textContent = text;
    b.addEventListener('click', run);
    return b;
}

function renderPanel() {
    const n = sel();
    $('empty').hidden = !!n;
    $('details').hidden = !n;
    if (!n) return;
    const path = [];
    for (let a = n.parent; a; a = a.parent) path.unshift(a);
    $('crumbs').replaceChildren(...path.flatMap((a, i) => {
        const b = button(a.name, () => goTo(a));
        if (!i) return [b];
        const s = document.createElement('span');
        s.className = 'sep';
        s.textContent = '›';
        return [s, b];
    }));
    $('title').textContent = n.name;
    $('foldBtn').hidden = !n.kids.length;
    $('foldBtn').textContent = n.collapsed ? `Expand (${countDesc(n)} inside)` : 'Collapse';
    $('info').replaceChildren(...linkified(n.info));
    $('pics').replaceChildren(...n.images.map((src, i) => {
        const img = document.createElement('img'), b = button('', () => { $('picBig').src = src; $('picDlg').showModal(); });
        img.src = src;
        img.alt = `Picture ${i + 1} of ${n.name}`;
        b.append(img);
        return b;
    }));
    $('kidsBox').hidden = !n.kids.length;
    $('kids').replaceChildren(...n.kids.map(k => {
        const li = document.createElement('li');
        li.append(button('› ' + k.name, () => { if (n.collapsed) jumpTo(k); else goTo(k); }));
        return li;
    }));
}
$('foldBtn').addEventListener('click', () => fold(sel()));
$('picClose').addEventListener('click', () => $('picDlg').close());
$('picDlg').addEventListener('click', e => { if (e.target === $('picDlg')) $('picDlg').close(); });

// Keep the tree centred in the part of the canvas the bottom sheet leaves free,
// and the selected clade out from under it.
setupSheet($('panel'), $('sheetHandle'), $('title'), h => {
    view.insetBottom = h;
    view.revealSelected();
});

function navigate(d) {
    const n = sel();
    if (!n) return goTo(doc.root);
    if (d === 'up') { if (!n.collapsed && n.kids.length) goTo(view.lay.ordered(n).at(-1)); }
    else if (d === 'down') goTo(n.parent);
    else if (n.parent) {
        const sis = view.lay.ordered(n.parent);
        goTo(sis[(sis.indexOf(n) + (d === 'right' ? 1 : -1) + sis.length) % sis.length]);
    }
}

// ---------------------------------------------------------------- search
let hits = [], cur = 0;
function runSearch() {
    const ul = $('results'), q = $('search').value.trim().toLowerCase();
    const all = q && doc.root ? searchTree(doc.root, q) : [];
    hits = all.slice(0, MAX_SEARCH);
    cur = 0;
    ul.replaceChildren(...hits.map(n => {
        const li = document.createElement('li');
        li.textContent = n.name;
        if (n.parent) {
            const s = document.createElement('span');
            s.className = 'in';
            s.textContent = 'in ' + n.parent.name;
            li.append(s);
        }
        li.addEventListener('click', () => choose(n));
        return li;
    }));
    const note = !all.length ? '(no matches)' : all.length > MAX_SEARCH ? `… ${all.length - MAX_SEARCH} more. Refine the search` : '';
    if (note) {
        const li = document.createElement('li');
        li.className = 'inert';
        li.textContent = note;
        ul.append(li);
    }
    ul.hidden = !q;
    markCur();
}
function markCur() {
    hits.forEach((_, i) => $('results').children[i].classList.toggle('cur', i === cur));
    if (hits.length) $('results').children[cur].scrollIntoView({ block: 'nearest' });
}
function choose(n) {
    $('results').hidden = true;
    $('search').blur();
    jumpTo(n);
}
$('search').addEventListener('input', runSearch);
$('search').addEventListener('focus', runSearch);
$('search').addEventListener('keydown', e => {
    if (e.key === 'ArrowDown') cur = Math.min(hits.length - 1, cur + 1);
    else if (e.key === 'ArrowUp') cur = Math.max(0, cur - 1);
    else if (e.key === 'Enter') { if (hits[cur]) choose(hits[cur]); return; }
    else if (e.key === 'Escape') { $('search').value = ''; runSearch(); $('tree').focus(); }
    else return;
    e.preventDefault();
    if (hits.length) markCur();
});

// ---------------------------------------------------------------- view settings
function setLayout(style) {
    $('layout').value = view.lay.style = style;
    if (!doc.root) return;
    view.relayout(false);
    view.fitView();
}
function setTheme(name) {
    document.documentElement.dataset.theme = name;
    document.querySelector('meta[name="theme-color"]').content = name === 'dark' ? '#0e111a' : '#f6f7fa';
    view.theme = THEMES[name];
    view.draw();
}
for (const s of STYLES) $('layout').add(new Option(STYLE_NAMES[s], s));
$('layout').addEventListener('change', () => setLayout($('layout').value));
$('themeBtn').addEventListener('click', () => setTheme(document.documentElement.dataset.theme === 'dark' ? 'light' : 'dark'));
$('fitBtn').addEventListener('click', () => view.fitView());
$('zoomIn').addEventListener('click', () => view.zoomAt(1.6));
$('zoomOut').addEventListener('click', () => view.zoomAt(1 / 1.6));

addEventListener('keydown', e => {
    hideTip();
    if (!doc.root || $('picDlg').open || e.altKey) return;
    if (e.ctrlKey || e.metaKey) {
        if (e.key.toLowerCase() === 'f') { e.preventDefault(); $('search').focus(); $('search').select(); }
        return;
    }
    if (e.target.closest?.('input, select')) return;
    const run = {
        ArrowUp: () => navigate('up'), ArrowDown: () => navigate('down'),
        ArrowLeft: () => navigate('left'), ArrowRight: () => navigate('right'),
        Home: () => view.fitView(), Escape: () => select(''),
        f: () => { if (sel()) view.focusOn(sel()); }, c: () => fold(sel()),
        1: () => setLayout(STYLES[0]), 2: () => setLayout(STYLES[1]), 3: () => setLayout(STYLES[2]), 4: () => setLayout(STYLES[3]),
    }[e.key.length === 1 ? e.key.toLowerCase() : e.key];
    if (run) { e.preventDefault(); run(); }
});

// ---------------------------------------------------------------- opening the file
function showMessage(text, samples = []) {
    document.documentElement.classList.remove('loading');
    document.body.classList.add('empty-page');
    const p = document.createElement('p'), ul = document.createElement('ul');
    p.textContent = text;
    for (const s of samples) {
        const li = document.createElement('li'), a = document.createElement('a');
        a.href = '?file=' + encodeURIComponent(s.file.replace(/\.json$/, ''));
        a.textContent = s.title;
        li.append(a);
        ul.append(li);
    }
    $('message').replaceChildren(p, ul);
    $('message').hidden = false;
}

async function start() {
    setTheme(matchMedia('(prefers-color-scheme: light)').matches ? 'light' : 'dark');
    const layout = params.get('layout');
    setLayout(STYLES.includes(layout) ? layout : STANDARD);

    let samples = [];
    try {
        const r = await fetch('samples/index.json', { cache: 'no-cache' });
        if (r.ok) samples = await r.json();
    } catch { /* no list: the file is looked for in trees/ */ }

    const name = (params.get('file') || '').replace(/\.json$/i, '');
    if (!name) return showMessage('Choose a tree to view.', samples);
    // A plain file name only, so a link cannot reach outside the two folders.
    if (!/^[\w][\w .-]*$/.test(name)) return showMessage(`There is no tree called “${name}” here.`, samples);
    const folder = samples.some(s => s.file === name + '.json') ? 'samples' : 'trees';
    try {
        const r = await fetch(`${folder}/${encodeURIComponent(name)}.json`, { cache: 'no-cache' });
        if (r.status === 404) return showMessage(`There is no tree called “${name}” here.`, samples);
        if (!r.ok) throw new Error(`${r.status} ${r.statusText}`);
        const top = await r.json();
        if (Array.isArray(top.families)) return location.replace('family.html' + location.search);  // a family file has its own page
        const root = fromJson(top);
        const title = typeof top.title === 'string' && top.title ? top.title : root.name;
        doc.load(root, name);
        document.documentElement.classList.remove('loading');
        $('treeName').textContent = title;
        document.title = title + ' - TreeFern';
        view.relayout(false);
        view.fitView();
    } catch (e) { showMessage(`Cannot open “${name}”: ${e.message}`, samples); }
}
start();
