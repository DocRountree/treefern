// TreeFern beta: fractal family trees in which a person can have several parents.
//   beta.html              edit, starting from the last tree kept in this browser
//   beta.html?file=name    view trees/name.json (or samples/); #id opens a person
import { Graph } from './graph.js';
import { FamilyView, growTree, ROLE_COLORS } from './familyview.js';
import { Doc } from './model.js';
import { THEMES } from './view.js';
import { linkified } from './text.js';
import { setupSheet } from './sheet.js';

const $ = id => document.getElementById(id);
const wanted = new URLSearchParams(location.search).get('file');
const editing = wanted === null;
const KEY = 'treefern.graph-beta' + (document.querySelector('meta[name="treefern-channel"]') ? '.dev' : '');
let graph = new Graph(), at = '', centre = '', fileName = 'family.json', undo = [];

const doc = new Doc();
const view = new FamilyView($('tree'), doc, {
    select: id => { if (id) go(id, { move: false }); },
    edit: id => { if (id) { go(id); } },
    menu: id => { if (id) go(id, { move: false }); },
    viewChanged: () => {}, hover: () => {},
    focus: () => $('tree').focus({ preventScroll: true }),
});
function grow(id, animate = true) {  // lay the tree out from this person
    centre = id;
    const t = growTree(graph, id);
    view.setTree(t);
    doc.load(t.root, fileName);
    view.relayout(animate);
}

function button(text, run) {
    const b = document.createElement('button');
    b.type = 'button';
    b.textContent = text;
    b.addEventListener('click', run);
    return b;
}

// ---------------------------------------------------------------- showing a person
function go(id, { push = true, move = true } = {}) {
    if (!graph.get(id)) return;
    at = id;
    if (!doc.find(id)) { grow(id, false); view.fitView(); }  // not connected to the rest
    if (push && location.hash.slice(1) !== id) history.pushState(null, '', '#' + id);
    render();
    $('panel').scrollTop = 0;
    if (move || view.cramped()) view.frameFamily();
    else view.revealSelected();
}
addEventListener('popstate', () => go(graph.get(location.hash.slice(1)) ? location.hash.slice(1) : graph.focus, { push: false }));

function render() {
    const p = graph.get(at);
    const roles = new Map();
    const mark = (role, people) => { for (const x of people) if (!roles.has(x.id)) roles.set(x.id, role); };
    mark('Parent', graph.parents(at));
    mark('Child', graph.children(at));
    mark('Sibling', graph.siblings(at).flatMap(s => s[1]));
    mark('Partner', graph.partners(at).map(x => x.who));
    view.selId = at;
    view.setRoles(roles);
    view.draw();
    const hub = graph.get(centre), kin = graph.kinship(centre, at);
    $('kin').textContent = kin ? `${hub.name}’s ${kin}` : '';
    $('centreBtn').hidden = at === centre;
    $('title').textContent = p.name;
    $('treeName').textContent = graph.title || graph.get(graph.focus).name;
    document.title = `${p.name} - TreeFern beta`;
    const partners = new Map();
    for (const { who, label } of graph.partners(at)) partners.set(label, [...(partners.get(label) || []), who]);
    const split = (people, edge, name) => {  // step and assumed relationships say so
        const by = new Map();
        for (const x of people) {
            const e = edge(x), label = e.label === 'Step' ? 'Step' + name.toLowerCase() : e.assumed ? `${name} (assumed)` : name;
            by.set(label, [...(by.get(label) || []), x]);
        }
        return by;
    };
    const groups = [...split(graph.parents(at), x => graph.parentEdge(x.id, at), 'Parents'), ...partners,
                    ...split(graph.children(at), x => graph.parentEdge(at, x.id), 'Children'), ...graph.siblings(at)];
    $('relations').replaceChildren(...groups.filter(g => g[1].length).flatMap(([label, people]) => {
        const dt = document.createElement('dt'), box = document.createElement('div');
        const dot = document.createElement('span');
        dot.className = 'dot';
        dot.style.background = ROLE_COLORS[roles.get(people[0].id)];
        dt.append(dot, label);
        box.append(...people.map(x => button(x.name, () => go(x.id))));
        return [dt, box];
    }));
    $('info').replaceChildren(...linkified(p.info));
    $('pics').replaceChildren(...p.images.map(src => { const i = document.createElement('img'); i.src = src; i.alt = 'Picture of ' + p.name; return i; }));
    $('undoBtn').disabled = !undo.length;
    $('removeBtn').disabled = graph.people.size < 2;
}
setupSheet($('panel'), $('sheetHandle'), $('title'), h => {
    view.insetBottom = h;
    if (at) view.revealSelected();
});

// ---------------------------------------------------------------- search
let hits = [], cur = 0;
function runSearch() {
    const q = $('search').value.trim().toLowerCase(), ul = $('results');
    hits = q ? graph.search(q).slice(0, 100) : [];
    cur = 0;
    ul.replaceChildren(...hits.map((p, i) => {
        const li = document.createElement('li'), par = graph.parents(p.id);
        li.textContent = p.name;
        li.classList.toggle('cur', !i);
        if (par.length) { const s = document.createElement('span'); s.className = 'in'; s.textContent = 'child of ' + par.map(x => x.name).join(' and '); li.append(s); }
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

// ---------------------------------------------------------------- editing
const keep = () => { try { localStorage.setItem(KEY, JSON.stringify({ fileName, json: graph.toJson() })); } catch { /* full or blocked: Download still works */ } };
function regrow() { grow(graph.get(centre) ? centre : graph.focus); render(); view.frameFamily(); }
function change(f) {  // f returns an error message, or nothing
    const before = JSON.stringify(graph.toJson()), err = f();
    if (err) { graph = Graph.from(JSON.parse(before)); return err; }
    undo.push(before);
    if (undo.length > 100) undo.shift();
    if (!graph.get(at)) at = graph.focus;
    keep();
    regrow();
    return '';
}
$('undoBtn').addEventListener('click', () => {
    if (!undo.length) return;
    graph = Graph.from(JSON.parse(undo.pop()));
    if (!graph.get(at)) at = graph.focus;
    keep();
    regrow();
});

const radio = (name, value, text, checked, type = 'radio') => {
    const l = document.createElement('label'), i = document.createElement('input');
    Object.assign(i, { type, name, value, checked });
    l.append(i, text);
    return l;
};
function relChoices() {  // someone new, or a person already in the tree
    const name = $('relName').value.trim(), same = name ? graph.search(name.toLowerCase()).filter(p => p.id !== at).slice(0, 8) : [];
    $('relWho').replaceChildren(...(same.length ? [radio('who', '', `Someone new: ${name}`, true), ...same.map(p => {
        const par = graph.parents(p.id);
        return radio('who', p.id, `Already in the tree: ${p.name}` + (par.length ? ` (child of ${par.map(x => x.name).join(' and ')})` : ''), false);
    })] : []));
}
function relKind() {
    const kind = $('relKind').value;
    $('relAlso').replaceChildren(...(kind === 'child' ? graph.partners(at).map(({ who }) => radio('also', who.id, `Also a child of ${who.name}`, false, 'checkbox')) : []));
}
$('relBtn').addEventListener('click', () => {
    $('relForm').reset();
    $('relTitle').textContent = 'Add a relative of ' + graph.get(at).name;
    $('relError').textContent = '';
    relChoices();
    relKind();
    $('relDlg').showModal();
});
$('relName').addEventListener('input', relChoices);
$('relKind').addEventListener('change', relKind);
$('relCancel').addEventListener('click', () => $('relDlg').close());
$('relForm').addEventListener('submit', e => {
    e.preventDefault();
    const name = $('relName').value.trim(), kind = $('relKind').value;
    if (!name) return;
    const old = document.querySelector('input[name="who"]:checked')?.value, also = [...document.querySelectorAll('input[name="also"]:checked')].map(i => i.value);
    $('relError').textContent = change(() => {
        const id = old || graph.add(name).id;
        if (kind === 'parent') return graph.connect('parent', id, at);
        if (kind === 'partner') return graph.connect('partner', at, id);
        return graph.connect('parent', at, id) || also.map(a => graph.connect('parent', a, id)).find(Boolean);
    });
    if (!$('relError').textContent) $('relDlg').close();
});
$('editBtn').addEventListener('click', () => {
    $('editName').value = graph.get(at).name;
    $('editInfo').value = graph.get(at).info;
    $('editDlg').showModal();
});
$('editCancel').addEventListener('click', () => $('editDlg').close());
$('editForm').addEventListener('submit', e => {
    e.preventDefault();
    const name = $('editName').value.trim();
    if (!name) return;
    change(() => { Object.assign(graph.get(at), { name, info: $('editInfo').value }); });
    $('editDlg').close();
});
$('removeBtn').addEventListener('click', () => change(() => { graph.remove(at); }));

function load(g, name) {
    graph = g;
    fileName = name;
    undo = [];
    const h = location.hash.slice(1);
    at = graph.get(h) ? h : graph.focus;
    grow(graph.focus, false);
    render();
    view.fitView();
    if (at !== graph.focus) view.frameFamily();
}
$('newBtn').addEventListener('click', () => {
    if (graph.people.size > 1 && !confirm('Start a new tree? Download this one first if you want to keep it.')) return;
    const g = new Graph();
    g.focus = g.add('First person').id;
    load(g, 'family.json');
    keep();
});
$('openBtn').addEventListener('click', () => $('fileInput').click());
$('fileInput').addEventListener('change', async e => {
    const f = e.target.files[0];
    e.target.value = '';
    if (!f) return;
    try { load(Graph.from(JSON.parse(await f.text())), f.name); keep(); }
    catch (err) { alert(`Cannot open ${f.name}: ${err.message}`); }
});
$('saveBtn').addEventListener('click', () => {
    const a = document.createElement('a');
    a.href = URL.createObjectURL(new Blob([JSON.stringify(graph.toJson(), null, 1) + '\n'], { type: 'application/json' }));
    a.download = fileName;
    a.click();
    setTimeout(() => URL.revokeObjectURL(a.href), 1000);
});

// ---------------------------------------------------------------- view
function setTheme(name) {
    document.documentElement.dataset.theme = name;
    document.querySelector('meta[name="theme-color"]').content = name === 'dark' ? '#0e111a' : '#f6f7fa';
    view.theme = THEMES[name];
    view.draw();
}
$('themeBtn').addEventListener('click', () => setTheme(document.documentElement.dataset.theme === 'dark' ? 'light' : 'dark'));
$('backBtn').addEventListener('click', () => { grow(graph.focus); go(graph.focus, { move: false }); view.fitView(); });
$('centreBtn').addEventListener('click', () => { grow(at, false); render(); view.fitView(); });
$('fitBtn').addEventListener('click', () => view.fitView());
$('zoomIn').addEventListener('click', () => view.zoomAt(1.6));
$('zoomOut').addEventListener('click', () => view.zoomAt(1 / 1.6));
addEventListener('keydown', e => {
    if (document.querySelector('dialog[open]') || e.target.closest('input, textarea') || e.altKey) return;
    if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === 'f') { e.preventDefault(); $('search').focus(); }
    else if (editing && (e.ctrlKey || e.metaKey) && e.key.toLowerCase() === 'z') { e.preventDefault(); $('undoBtn').click(); }
    else if (e.key === 'Home') view.fitView();
});

async function start() {
    setTheme(matchMedia('(prefers-color-scheme: light)').matches ? 'light' : 'dark');
    $('fileBtns').hidden = $('editBtns').hidden = !editing;
    if (editing) {
        try { const s = JSON.parse(localStorage.getItem(KEY)); if (s) return load(Graph.from(s.json), s.fileName); } catch { /* start afresh */ }
        const g = new Graph();
        g.focus = g.add('First person').id;
        return load(g, 'family.json');
    }
    const name = wanted.replace(/\.json$/i, '');
    try {
        if (!/^\w[\w .-]*$/.test(name)) throw new Error('there is no such tree here');
        let r = await fetch(`trees/${encodeURIComponent(name)}.json`, { cache: 'no-cache' });
        if (r.status === 404) r = await fetch(`samples/${encodeURIComponent(name)}.json`, { cache: 'no-cache' });
        if (!r.ok) throw new Error(r.status === 404 ? 'there is no such tree here' : `${r.status} ${r.statusText}`);
        load(Graph.from(await r.json()), name + '.json');
    } catch (e) {
        document.body.classList.add('empty-page');
        $('message').textContent = `Cannot open “${name}”: ${e.message}.`;
        $('message').hidden = false;
    }
}
start();
