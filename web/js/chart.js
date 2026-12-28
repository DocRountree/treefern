// Draws the relatives of one person as SVG: ancestors above, descendants below,
// siblings to the left, partners and other relationships to the right.
const NS = 'http://www.w3.org/2000/svg';
const W = 164, H = 54, GX = 16, GY = 58, LINE = 24, CARD = 210;
const MAX_UP = 6, MAX_DOWN = 2, MAX_LIST = 14;
const READABLE = 0.62;  // show as many generations as fit the window's width at this scale

const el = (tag, attrs, parent) => {
    const e = document.createElementNS(NS, tag);
    for (const k in attrs) e.setAttribute(k, attrs[k]);
    parent?.append(e);
    return e;
};
const great = (n, base) => n < 3 ? base : n === 3 ? 'Great-' + base.toLowerCase() : `${n - 2}× great-${base.toLowerCase()}`;
const upName = d => d === 1 ? 'Parent' : great(d, 'Grandparent');
const downName = d => d === 1 ? 'Child' : great(d, 'Grandchild');

function wrap(name, max) {  // onto at most two lines
    if (name.length <= max) return [name];
    const words = name.split(' ');
    let a = words.shift();
    while (words.length && (a + ' ' + words[0]).length <= max) a += ' ' + words.shift();
    const b = words.join(' ');
    return b ? [a, b.length > max ? b.slice(0, max - 1) + '…' : b] : [a.slice(0, max - 1) + '…'];
}

export class Chart {
    constructor(svg, onPick) {
        this.svg = svg;
        this.onPick = onPick;
        this.box = { x: 0, y: 0, w: 100, h: 100 };
        this.cam = { x: 0, y: 0, k: 1 };
        this.inset = 0;
        this.g = el('g', {}, svg);
        this.bindInput();
        let width = 0;
        new ResizeObserver(() => {
            const w = this.size().w, turned = Math.abs(w - width) > 40;
            width = w;
            if (this.graph?.get(this.id) && !this.touched) turned ? this.show(this.graph, this.id) : this.fit();
        }).observe(svg);
    }

    show(graph, id) {
        this.graph = graph;
        this.id = id;
        this.g.replaceChildren();
        this.lines = el('g', { class: 'lines' }, this.g);
        const rows = [], used = r => rows[r] ||= { r, x0: Infinity, x1: -Infinity };
        // Tidy tree in one direction: each person is centred over the people they lead to.
        const place = (p, d, dir, seen, depth) => {
            const next = d < depth ? (dir < 0 ? graph.parents(p.id) : graph.children(p.id)).filter(x => !seen.has(x.id)) : [];
            const kids = next.map(x => place(x, d + 1, dir, new Set([...seen, x.id]), depth));
            let w = 0;
            for (const k of kids) { k.off = w; w += k.w + GX; }
            w = Math.max(W, w - GX);
            const used = kids.reduce((s, k) => s + k.w + GX, -GX), shift = kids.length ? (w - used) / 2 : 0;
            for (const k of kids) k.off += shift;
            const c = kids.length ? (kids[0].off + kids[0].c + kids.at(-1).off + kids.at(-1).c) / 2 : w / 2;
            return { p, d, w, c: Math.max(W / 2, Math.min(w - W / 2, c)), kids, off: 0 };
        };
        const draw = (t, left, dir) => {
            const x = left + t.c, y = dir * t.d * (H + GY);
            if (t.d) {
                this.person(t.p, x, y, dir < 0 ? upName(t.d) : downName(t.d));
                const r = used(dir * t.d);
                r.x0 = Math.min(r.x0, x - W / 2); r.x1 = Math.max(r.x1, x + W / 2);
                const hidden = (dir < 0 ? graph.parents(t.p.id) : graph.children(t.p.id)).length - t.kids.length;
                if (hidden > 0) this.more(t.p, x, y + dir * (H / 2 + 11), hidden);
            }
            for (const k of t.kids) {
                const kx = left + k.off + k.c, ky = dir * k.d * (H + GY), y1 = y + dir * H / 2, y2 = ky - dir * H / 2, m = (y1 + y2) / 2;
                this.edge(`M${x} ${y1}V${m}H${kx}V${y2}`, k.p.color);
                draw(k, left + k.off, dir);
            }
        };
        const me = graph.get(id);
        used(0).x0 = -W / 2; rows[0].x1 = W / 2;
        for (const dir of [-1, 1]) {
            let depth = dir < 0 ? MAX_UP : MAX_DOWN, t;
            do t = place(me, 0, dir, new Set([id]), depth); while (t.w * READABLE > this.size().w - 32 && --depth > 0);
            if (!depth) t = place(me, 0, dir, new Set([id]), 1);
            draw(t, -t.c, dir);
        }
        this.person(me, 0, 0, '', true);

        // Lists stand clear of every row they are level with.
        const clear = (y0, y1, side) => {
            let x = side < 0 ? Infinity : -Infinity;
            for (const r of Object.values(rows)) {
                // a row's lines reach back towards the centre as far as the row before it
                const near = Math.abs(r.r) * (H + GY) - H / 2 - (r.r ? GY : 0), far = near + H + (r.r ? GY : 0);
                const [top, bottom] = r.r < 0 ? [-far, -near] : [near, far];
                if (y0 < bottom - 12 && y1 > top + 12) x = side < 0 ? Math.min(x, r.x0) : Math.max(x, r.x1);
            }
            return x;
        };
        const lists = (groups, side) => {
            if (!groups.length) return;
            const size = g => 26 + Math.min(g.people.length, MAX_LIST + 1) * LINE + 6;
            const total = groups.reduce((s, g) => s + size(g) + 12, -12);
            // Hang into the free half when there are no parents above or no children below.
            let y = !rows[1] && rows[-1] ? -H / 2 : rows[1] && !rows[-1] ? H / 2 - total : -total / 2;
            const x = clear(y, y + total, side) + side * 44;
            for (const g of groups) {
                const h = size(g), x0 = side < 0 ? x - CARD : x;
                this.edge(`M${side * W / 2} 0H${x - side * 20}V${y + h / 2}H${x}`, '', g.sure ? '' : 'loose');
                this.list(g, x0, y, h);
                y += h + 12;
            }
        };
        const group = ([title, people], sure) => ({ title, people, sure });
        lists(graph.siblings(id).map(s => group(s, true)), -1);
        const partners = new Map();
        for (const { who, label } of graph.partners(id)) partners.set(label, [...(partners.get(label) || []), who]);
        lists([...[...partners].map(p => group(p, true)), ...graph.links(id).map(l => group(l, false))], 1);

        this.touched = false;
        this.box = this.g.getBBox();
        this.fit();
    }

    edge(d, color, cls = '') { el('path', { d, class: 'edge ' + cls, ...(color ? { style: `stroke:${color}` } : {}) }, this.lines); }

    pick(node, p) {
        node.setAttribute('role', 'button');
        node.setAttribute('tabindex', '0');
        node.setAttribute('aria-label', p.name);
        const go = () => this.onPick(p.id);
        node.addEventListener('click', () => { if (!this.dragged) go(); });
        node.addEventListener('keydown', e => { if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); go(); } });
    }
    person(p, x, y, role, me = false) {
        const g = el('g', { class: 'person' + (me ? ' me' : ''), transform: `translate(${x} ${y})` }, this.g);
        el('rect', { x: -W / 2, y: -H / 2, width: W, height: H, rx: 12, ...(p.color ? { style: `--c:${p.color}` } : {}) }, g);
        const lines = wrap(p.name, 21);
        if (role) el('text', { y: -13, class: 'role' }, g).textContent = role;
        const top = role ? (lines.length > 1 ? 3 : 9) : lines.length > 1 ? -4 : 5;
        lines.forEach((s, i) => { el('text', { y: top + i * 15 }, g).textContent = s; });
        this.pick(g, p);
    }
    more(p, x, y, n) {
        const g = el('g', { class: 'more-people', transform: `translate(${x} ${y})` }, this.g);
        el('rect', { x: -24, y: -9, width: 48, height: 18, rx: 9 }, g);
        el('text', { y: 4 }, g).textContent = `+${n}`;
        this.pick(g, p);
        g.setAttribute('aria-label', `${n} more relatives of ${p.name}`);
    }
    list(g, x, y, h) {
        const box = el('g', { class: 'list' + (g.sure ? '' : ' loose'), transform: `translate(${x} ${y})` }, this.g);
        el('rect', { width: CARD, height: h, rx: 10 }, box);
        const t = el('text', { x: 12, y: 18, class: 'role' }, box);
        t.textContent = g.title.length > 34 ? g.title.slice(0, 33) + '…' : g.title;
        el('title', {}, t).textContent = g.title;
        g.people.slice(0, MAX_LIST).forEach((p, i) => {
            const row = el('g', { class: 'row', transform: `translate(0 ${26 + i * LINE})` }, box);
            el('rect', { x: 4, width: CARD - 8, height: LINE, rx: 6 }, row);
            el('circle', { cx: 16, cy: LINE / 2, r: 4, style: `fill:${p.color || 'var(--dim)'}` }, row);
            el('text', { x: 27, y: 16 }, row).textContent = p.name.length > 26 ? p.name.slice(0, 25) + '…' : p.name;
            this.pick(row, p);
        });
        if (g.people.length > MAX_LIST) el('text', { x: 27, y: 26 + MAX_LIST * LINE + 16, class: 'role' }, box).textContent = `and ${g.people.length - MAX_LIST} more, in the panel`;
    }

    // ---- camera
    size() { const r = this.svg.getBoundingClientRect(); return { w: Math.max(50, r.width), h: Math.max(50, r.height - this.inset) }; }
    apply() { this.g.setAttribute('transform', `translate(${this.cam.x} ${this.cam.y}) scale(${this.cam.k})`); }
    // The whole chart when it stays readable; otherwise centred on the person.
    fit(whole = false) {
        const s = this.size(), b = this.box, k = Math.min(1.25, (s.w - 32) / b.width, (s.h - 32) / b.height);
        if (whole || k >= 0.55) this.cam = { k, x: s.w / 2 - (b.x + b.width / 2) * k, y: s.h / 2 - (b.y + b.height / 2) * k };
        else {
            const z = 0.8, clampTo = (at, lo, len, view) => len * z <= view - 32 ? view / 2 - (lo + len / 2) * z
                                                         : Math.min(16 - lo * z, Math.max(view - 16 - (lo + len) * z, at));
            this.cam = { k: z, x: s.w / 2, y: clampTo(s.h / 2, b.y, b.height, s.h) };
        }
        this.apply();
    }
    zoom(f, x = this.size().w / 2, y = this.size().h / 2) {
        const c = this.cam, k = Math.min(4, Math.max(0.08, c.k * f));
        c.x = x - (x - c.x) * k / c.k;
        c.y = y - (y - c.y) * k / c.k;
        c.k = k;
        this.touched = true;
        this.apply();
    }
    bindInput() {
        const pts = new Map(), svg = this.svg;
        const pos = e => { const r = svg.getBoundingClientRect(); return { x: e.clientX - r.left, y: e.clientY - r.top }; };
        const mid = () => { const [a, b] = [...pts.values()]; return b ? { x: (a.x + b.x) / 2, y: (a.y + b.y) / 2, d: Math.hypot(a.x - b.x, a.y - b.y) } : { ...a, d: 0 }; };
        let from = null;
        svg.addEventListener('pointerdown', e => {
            if (!pts.size) { this.dragged = false; from = pos(e); }
            pts.set(e.pointerId, pos(e));
        });
        addEventListener('pointermove', e => {
            if (!pts.has(e.pointerId)) return;
            const a = mid(), p = pos(e);
            if (!this.dragged && pts.size === 1 && Math.hypot(p.x - from.x, p.y - from.y) < 8) return;
            this.dragged = this.touched = true;
            pts.set(e.pointerId, p);
            const b = mid();
            this.cam.x += b.x - a.x;
            this.cam.y += b.y - a.y;
            if (a.d && b.d) this.zoom(b.d / a.d, b.x, b.y);
            else this.apply();
        });
        for (const ev of ['pointerup', 'pointercancel']) addEventListener(ev, e => pts.delete(e.pointerId));
        svg.addEventListener('wheel', e => {
            e.preventDefault();
            const p = pos(e), d = e.deltaY * (e.deltaMode === 1 ? 40 : 1);
            this.zoom(Math.exp(-d * (e.ctrlKey ? 0.01 : 0.0014)), p.x, p.y);
        }, { passive: false });
    }
}
