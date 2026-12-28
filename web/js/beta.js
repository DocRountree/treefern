// TreeFern beta: a family tree on one page that opens up as you zoom in.
//   family.html?file=name    shows trees/name.json; #id opens a person
import { Family } from './family.js';
import { ZoomChart, buildChart } from './zoomchart.js';
import { THEMES } from './view.js';
import { linkified } from './text.js';
import { setupSheet } from './sheet.js';

const $ = id => document.getElementById(id);
const DEFAULT = document.body.dataset.family || 'jakelski-family';
let fam = null, at = '', centre = '', hub = null;  // hub: whose tree it is, or null for a family's own overview
const chart = new ZoomChart($('tree'), { select: id => select(id), moved: () => { document.querySelector('.hint').hidden = true; } });

function button(text, run) {
    const b = document.createElement('button');
    b.type = 'button';
    b.textContent = text;
    b.addEventListener('click', run);
    return b;
}

function select(id, push = true) {
    if (!fam || !(id ? fam.get(id) : fam.about)) return;
    at = chart.sel = id;
    if (push && location.hash.slice(1) !== id) history.pushState(null, '', id ? '#' + id : location.pathname + location.search);
    render();
    chart.draw();
}
function go(id, push = true) { select(id, push); chart.goTo(id); }
function redraw(id, chosen = true) {
    centre = id;
    hub = chosen ? fam.get(id) : null;
    chart.setChart(buildChart(fam, id));
    chart.fit();
}
function home(push = true) { redraw(fam.focus, !fam.about); select(fam.about ? '' : fam.focus, push); }
addEventListener('popstate', () => {
    const id = location.hash.slice(1);
    if (!fam) return;
    if (fam.get(id)) go(id, false); else if (fam.about) home(false); else go(fam.focus, false);
});

function setZoom(large) {
    $('recordView').classList.toggle('large', large);
    $('recordZoom').textContent = large ? 'Fit' : 'Actual size';
}
$('recordClose').onclick = () => $('record').close();
$('recordZoom').onclick = () => setZoom(!$('recordView').classList.contains('large'));
$('recordImage').onclick = () => $('recordZoom').click();
function preview(src, title) {
    const img = document.createElement('img');
    img.alt = title;
    img.src = src;
    const b = button('', () => {
        $('recordName').textContent = title;
        $('recordImage').alt = title;
        $('recordImage').src = src;
        setZoom(false);
        $('record').showModal();
        $('recordView').scrollTo(0, 0);
    });
    b.setAttribute('aria-label', 'Enlarge ' + title);
    b.append(img);
    return b;
}

function render() {
    const p = fam.get(at) || { name: fam.title, dates: '', info: fam.about, sources: [], images: [] }, kin = at && hub ? fam.kinship(centre, at) : '';
    $('title').textContent = p.name;
    $('dates').textContent = p.dates;
    document.title = `${p.name} - TreeFern family tree`;
    $('kin').textContent = kin ? `${hub.name}’s ${kin}` : '';
    $('centreBtn').hidden = !at || at === hub?.id;
    $('relations').replaceChildren(...(at ? fam.relatives(at) : []).flatMap(([label, people]) => {
        const dt = document.createElement('dt'), box = document.createElement('div');
        dt.textContent = label;
        box.append(...people.map(({ who, likely }) => button(who.name + (likely ? ' (likely)' : ''), () => go(who.id))));
        return [dt, box];
    }));
    const steps = !at || !hub || at === centre ? [] : fam.path(at, centre);
    $('pathBox').hidden = steps.length < 3;
    $('pathTitle').textContent = hub ? `Path to ${hub.name}` : '';
    $('path').replaceChildren(...steps.map(({ who, is }) => {
        const li = document.createElement('li'), s = document.createElement('span');
        s.textContent = is ? `, ${is} of` : '';
        li.append(button(who.name, () => go(who.id)), s);
        return li;
    }));
    $('info').replaceChildren(...linkified(p.info));
    $('sources').hidden = !p.sources.length;
    const linked = new Set();
    $('sources').open = p.sources.some(s => s.note || s.image >= 0);
    $('sourceList').replaceChildren(...p.sources.map(({ title, url, note, image }) => {
        const li = document.createElement('li'), a = document.createElement('a');
        Object.assign(a, { href: url, textContent: title, target: '_blank', rel: 'noopener' });
        li.append(a);
        if (note) {
            const description = document.createElement('p');
            description.textContent = note;
            li.append(description);
        }
        if (p.images[image]) {
            linked.add(image);
            li.append(preview(p.images[image], title));
        }
        return li;
    }));
    $('pics').replaceChildren(...p.images.flatMap((src, i) =>
        linked.has(i) ? [] : [preview(src, p.name + ' · ' + (i + 1))]));
    $('panel').scrollTop = 0;
}
setupSheet($('panel'), $('sheetHandle'), $('title'), h => {
    const fresh = (h && !chart.inset) || !document.querySelector('.hint').hidden;  // not moved yet: keep the whole tree in view
    chart.inset = h;
    if (fam && fresh) chart.fit();
});

// ---------------------------------------------------------------- search
let hits = [], cur = 0;
function runSearch() {
    const q = $('search').value.trim().toLowerCase(), ul = $('results');
    hits = q && fam ? fam.search(q).slice(0, 100) : [];
    cur = 0;
    ul.replaceChildren(...hits.map((p, i) => {
        const li = document.createElement('li'), par = p.birth.flatMap(f => f.parents.map(x => fam.get(x)));
        li.textContent = p.name;
        li.classList.toggle('cur', !i);
        if (par.length) { const s = document.createElement('span'); s.className = 'in'; s.textContent = par[0].group ? 'one of ' + par[0].name : 'child of ' + par.map(x => x.name).join(' and '); li.append(s); }
        li.addEventListener('click', () => choose(p));
        return li;
    }));
    if (q && !hits.length) { const li = document.createElement('li'); li.className = 'inert'; li.textContent = '(no matches)'; ul.append(li); }
    ul.hidden = !q;
}
function choose(p) { $('results').hidden = true; $('search').value = ''; $('search').blur(); go(p.id); }
$('search').addEventListener('input', runSearch);
$('search').addEventListener('keydown', e => {
    if (e.key === 'Enter') { if (hits[cur]) choose(hits[cur]); }
    else if (e.key === 'Escape') { $('search').value = ''; runSearch(); }
    else if (hits.length && (e.key === 'ArrowDown' || e.key === 'ArrowUp')) {
        cur = Math.max(0, Math.min(hits.length - 1, cur + (e.key === 'ArrowDown' ? 1 : -1)));
        [...$('results').children].forEach((li, i) => li.classList.toggle('cur', i === cur));
        $('results').children[cur].scrollIntoView({ block: 'nearest' });
        e.preventDefault();
    }
});

// ---------------------------------------------------------------- view
function setTheme(name) {
    document.documentElement.dataset.theme = name;
    document.querySelector('meta[name="theme-color"]').content = name === 'dark' ? '#0e111a' : '#f6f7fa';
    chart.theme = THEMES[name];
    chart.draw();
}
$('themeBtn').addEventListener('click', () => setTheme(document.documentElement.dataset.theme === 'dark' ? 'light' : 'dark'));
$('backBtn').addEventListener('click', () => { if (fam) home(); });
$('centreBtn').addEventListener('click', () => { redraw(at); render(); });
$('fitBtn').addEventListener('click', () => { if (fam) chart.fit(); });
$('zoomIn').addEventListener('click', () => { if (fam) chart.zoom(1.6); });
$('zoomOut').addEventListener('click', () => { if (fam) chart.zoom(1 / 1.6); });
addEventListener('keydown', e => {
    if ($('record').open || !fam || e.target.closest?.('input') || e.altKey) return;
    if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === 'f') { e.preventDefault(); $('search').focus(); }
    else if (e.key === 'Home') chart.fit();
});

async function start() {
    setTheme(matchMedia('(prefers-color-scheme: light)').matches ? 'light' : 'dark');
    const name = (new URLSearchParams(location.search).get('file') || DEFAULT).replace(/\.json$/i, '');
    try {
        if (!/^\w[\w .-]*$/.test(name)) throw new Error('there is no such family here');
        const load = async n => {
            const r = await fetch(`trees/${encodeURIComponent(n)}.json`, { cache: 'no-cache' });
            if (!r.ok) throw new Error(r.status === 404 ? 'there is no such family here' : `${r.status} ${r.statusText}`);
            return r.json();
        };
        let top = await load(name);
        if (!Array.isArray(top?.families)) top = await load(name + '-family').catch(() => top);  // an ordinary tree may have a family version
        fam = new Family(top);
        $('treeName').textContent = fam.title || fam.get(fam.focus).name;
        document.documentElement.classList.remove('loading');
        home(false);
        const h = location.hash.slice(1);
        if (fam.get(h)) go(h, false);
    } catch (e) {
        document.documentElement.classList.remove('loading');
        document.body.classList.add('empty-page');
        $('message').textContent = `Cannot open “${name}”: ${e.message}.`;
        $('message').hidden = false;
    }
}
start();
