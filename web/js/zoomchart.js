// A zoomable family chart in the arrangement of ZoomPast (zoompast.com), with discs:
//  - a couple is side by side, joined by a line, with an M where a marriage is recorded;
//  - a line drops from the middle of it to a bar, and their children hang from the bar;
//  - each person's parents are a smaller couple above them, and so on upwards;
//  - brothers and sisters hang from the same bar, in a grid on the outer side;
//  - anyone with more family than fits is a disc with their own chart inside, which
//    opens on zooming in.
// Lines are straight and never cross. As in TreeFern's fractal layouts every generation
// is the same fraction of the one before, and couples are as close as their families allow.
//
// A block is {items, rects}: rects are what it covers, for the spacing. Items are
//   {t: 'node', p, x, y, r}   {t: 'disc', p, x, y, r, title, sub: {b, x, y, k}}
//   {t: 'line', pts}  {t: 'mark', x, y}  {t: 'group', b, x, y, k}
import { FONT, THEMES, css, hsv, toHsv } from './view.js';
import { clamp } from './geom.js';

const R = 0.5;                    // a person's radius
const UP = 0.66, LEVELS = 3;      // size of parents to their child, and how many generations before they fold up
const MARK = 0.12, GAP = 0.16, DROP = 0.14, BAR = 0.26;

class Block {
    constructor() { this.items = []; this.rects = []; }
    node(p, x, y) { this.items.push({ t: 'node', p, x, y, r: R }); this.rects.push([x - R, y - R, x + R, y + R]); }
    line(...pts) {
        this.items.push({ t: 'line', pts });
        for (let i = 1; i < pts.length; ++i) { const [a, b] = [pts[i - 1], pts[i]]; this.rects.push([Math.min(a[0], b[0]), Math.min(a[1], b[1]), Math.max(a[0], b[0]), Math.max(a[1], b[1])]); }
    }
    mark(x, y) { this.items.push({ t: 'mark', x, y, r: MARK }); }
    add(b, x, y, k) { this.items.push({ t: 'group', b, x, y, k }); this.rects.push(...placed(b.rects, x, y, k)); }
}
const placed = (rs, x, y, k) => rs.map(r => [x + r[0] * k, y + r[1] * k, x + r[2] * k, y + r[3] * k]);
const meet = (A, B, c) => A.some(a => B.some(b => a[0] < b[2] + c && b[0] < a[2] + c && a[1] < b[3] + c && b[1] < a[3] + c));
const span = (rs, i) => rs.reduce((m, r) => i < 2 ? Math.min(m, r[i]) : Math.max(m, r[i]), i < 2 ? Infinity : -Infinity);

// A circle round everything in a block.
function enclose(items) {
    const cs = [], visit = (l, x, y, k) => { for (const i of l) {
        if (i.t === 'group') visit(i.b.items, x + i.x * k, y + i.y * k, k * i.k);
        else if (i.pts) for (const p of i.pts) cs.push([x + p[0] * k, y + p[1] * k, 0]);
        else cs.push([x + i.x * k, y + i.y * k, i.r * k]);
    } };
    visit(items, 0, 0, 1);
    let x = 0, y = 0;
    const far = () => cs.reduce((m, c) => { const d = Math.hypot(c[0] - x, c[1] - y) + c[2]; return d > m[0] ? [d, c] : m; }, [-1, null]);
    for (let i = 1; i < 400; ++i) { const [, c] = far(); x += (c[0] - x) / (i + 1); y += (c[1] - y) / (i + 1); }
    return { x, y, r: far()[0] };
}

export function buildChart(fam, focus) {
    const done = new Set();  // families already drawn, so a loop cannot recur
    const held = new Set();  // families kept for the partner, who is drawn next
    const free = f => !done.has(f) && !held.has(f);
    const take = f => free(f) && !!done.add(f);
    const more = p => [...p.own, ...p.birth].some(free);
    const lineage = (id, out = new Set()) => {
        for (const f of fam.get(id).birth) if (!out.has(f)) { out.add(f); f.parents.forEach(x => lineage(x, out)); }
        return out;
    };
    // Draw one partner, then the other. The second one's ancestors are kept for them, or
    // they would be drawn in the disc of a brother- or sister-in-law who shares them.
    const pair = (a, drawA, b, drawB) => {
        const mine = lineage(a), kept = [...lineage(b)].filter(f => free(f) && !mine.has(f));
        kept.forEach(f => held.add(f));
        const l = drawA();
        kept.forEach(f => held.delete(f));
        return [l, drawB()];
    };

    const disc = (p, title, sub, of) => {
        const c = enclose(sub.items), k = R * 0.93 / c.r, b = new Block();
        b.items.push({ t: 'disc', p, of, title, x: 0, y: 0, r: R, sub: { b: sub, k, x: -c.x * k, y: -c.y * k } });
        b.rects.push([-R, -R, R, R]);
        return b;
    };
    const cell = id => {
        const p = fam.get(id);
        if (more(p)) return disc(p, p.name, household(id));
        const b = new Block();
        b.node(p, 0, 0);
        return b;
    };
    const packed = ids => {  // people whose exact connection is not known: no lines
        const b = new Block(), cols = Math.ceil(Math.sqrt(ids.length));
        ids.map(cell).forEach((c, i) => {
            const row = Math.floor(i / cols), n = Math.min(cols, ids.length - row * cols);
            b.add(c, (i % cols - (n - 1) / 2) * 1.12, row * 1.12, 1);
        });
        return b;
    };
    // People hanging from a bar at y, in rows of `cols` from x outwards. Further rows
    // are fed by a line down the far side. The bar begins at `from`.
    const grid = (b, ids, size, cols, x, y, dir, from) => {
        const cells = ids.map(cell), at = j => x + dir * (size / 2 + j * (size + GAP)), rows = Math.ceil(cells.length / cols), step = size + DROP + GAP;
        const side = at(cols - 1) + dir * (size / 2 + GAP / 2), end = rows > 1 ? side : at(cells.length - 1);
        b.line([Math.min(from, end, at(0)), y], [Math.max(from, end, at(0)), y]);
        if (rows > 1) b.line([side, y], [side, y + (rows - 1) * step]);
        cells.forEach((c, i) => {
            const row = Math.floor(i / cols), n = Math.min(cols, cells.length - row * cols), cx = at(dir > 0 ? i % cols : n - 1 - i % cols), top = y + row * step;
            if (row && i % cols === 0) b.line([side, top], [at(0), top]);
            b.line([cx, top], [cx, top + DROP]);
            b.add(c, cx, top + DROP + size / 2, size);
        });
    };
    // Children centred below (0, 0), clear of what is there already.
    const below = (b, ids, start) => {
        const n = ids.length, cols = n < 6 ? n : n < 11 ? Math.ceil(n / 2) : Math.ceil(n / 3), size = n < 4 ? 0.92 : n < 6 ? 0.8 : 0.7;
        const wide = cols * size + (cols - 1) * GAP, kids = new Block(), rest = [...b.rects];
        grid(kids, ids, size, cols, -wide / 2, 0, 1, 0);
        let y = R + BAR;
        while (meet(placed(kids.rects, 0, y, 1), rest, GAP / 2) && y < 30) y += 0.05;
        b.line([0, start], [0, y]);
        b.add(kids, 0, y, 1);
    };
    // Two people joined by a line with its middle at (0, 0).
    const couple = (l, r, married) => {
        const b = new Block();
        let a = R + MARK + GAP;
        while (meet(placed(l.rects, -a, 0, 1), placed(r.rects, a, 0, 1), GAP) && a < 60) a += 0.05;
        b.line([-a + R, 0], [a - R, 0]);
        b.add(l, -a, 0, 1);
        b.add(r, a, 0, 1);
        if (married) b.mark(0, 0);
        return b;
    };

    // A person at (0, 0). Other partners are beside them on the outer side (-1 left, 1
    // right), brothers and sisters beyond those, and their parents above.
    const person = (id, side, level) => {
        const b = new Block(), p = fam.get(id);
        b.node(p, 0, 0);
        let edge = R;
        for (const f of p.own) {
            if (!take(f)) continue;
            const mate = f.parents.find(x => x !== id), inner = mate ? person(mate, 1, 0) : f.children.length ? packed(f.children) : null, q = 0.74;
            if (!inner) continue;
            if (mate && f.children.length) below(inner, f.children, R);
            const single = mate && inner.items.length === 1 && inner.items[0].t === 'node';
            b.line([side * edge, 0], [side * (edge + 0.2), 0]);
            b.add(single ? inner : disc(mate ? fam.get(mate) : null, mate ? fam.get(mate).name : f.step ? 'Stepchildren' : 'Other children', inner, id), side * (edge + 0.2 + q / 2), 0, q);
            edge += 0.2 + q;
        }
        const f = p.birth.find(take);
        if (!f) return b;
        const sibs = f.children.filter(c => c !== id), bar = -(R + BAR);
        const part = (x, s) => level + 1 < LEVELS ? person(x, s, level + 1) : cell(x);
        const [l, r] = f.parents.length > 1 ? pair(f.parents[0], () => part(f.parents[0], -1), f.parents[1], () => part(f.parents[1], 1)) : [part(f.parents[0], side), null];
        const over = r ? couple(l, r, f.kind === 'Married') : l;
        let x = 0;
        if (sibs.length) {
            const n = sibs.length, size = n < 2 ? 0.8 : n < 5 ? 0.66 : 0.54, start = side * (edge + GAP * 1.5);
            x = (start + side * size / 2) / 2;
            grid(b, sibs, size, n < 3 ? 1 : n < 7 ? 2 : 3, start, bar, side, 0);
        }
        // Nothing above may hang down to the line that joins this person to their partner.
        const rest = [...b.rects, side > 0 ? [-60, -MARK, 0, 60] : [0, -MARK, 60, 60]];
        let y = bar - BAR - R * UP;
        while (meet(placed(over.rects, x, y, UP), rest, GAP) && y > -30) y -= 0.05;
        b.line([0, -R], [0, bar]);
        b.line([x, bar], [x, y + (r ? (f.kind === 'Married' ? MARK : 0) : R) * UP]);
        b.add(over, x, y, UP);
        return b;
    };
    // A person with their partner beside them and their children below.
    const household = id => {
        const p = fam.get(id), open = p.own.filter(free);
        if (p.group && open.length && !p.birth.some(free)) { open.forEach(take); return packed(open.flatMap(f => f.children)); }
        const f = open.sort((x, y) => (y.children.length > 0) - (x.children.length > 0) || y.parents.length - x.parents.length || y.children.length - x.children.length)[0];
        if (!f) return person(id, -1, 0);
        take(f);
        const mate = f.parents.find(x => x !== id), [l, m] = mate ? pair(id, () => person(id, -1, 0), mate, () => person(mate, 1, 0)) : [person(id, -1, 0)];
        const b = mate ? couple(l, m, f.kind === 'Married') : l;
        if (f.children.length) below(b, f.children, mate ? (f.kind === 'Married' ? MARK : 0) : R);
        return b;
    };
    const out = household(focus);
    finish(out);
    return out;
}
// Every block's bounds, for culling and fitting.
function finish(b) {
    for (const i of b.items) { if (i.b?.items) finish(i.b); if (i.sub) finish(i.sub.b); }
    [b.x0, b.y0, b.x1, b.y1] = [0, 1, 2, 3].map(n => span(b.rects, n));
}

export class ZoomChart {
    constructor(canvas, handlers) {
        this.cv = canvas;
        this.ctx = canvas.getContext('2d');
        this.h = handlers;  // {select(person id), moved()}
        this.theme = THEMES.dark;
        this.cam = { x: 0, y: 0, k: 100 };
        this.inset = 0;
        this.sel = '';
        this.memo = new Map();
        this.bindInput();
        new ResizeObserver(() => this.resize()).observe(canvas);
        this.resize();
    }
    setChart(block) {
        this.block = block;
        this.where = new Map();  // person id -> absolute circle; the outer disc, for someone who has one
        const visit = (b, x, y, k) => {
            for (const i of b.items) {
                if (i.t === 'group') visit(i.b, x + i.x * k, y + i.y * k, k * i.k);
                else if (i.t === 'node' || i.t === 'disc') {
                    const r = { x: x + i.x * k, y: y + i.y * k, r: i.r * k, disc: i.t === 'disc' };
                    if (i.p && !this.where.has(i.p.id)) this.where.set(i.p.id, r);
                    if (i.sub) visit(i.sub.b, x + i.sub.x * k, y + i.sub.y * k, k * i.sub.k);
                }
            }
        };
        visit(block, 0, 0, 1);
    }

    // ---- camera
    resize() {
        const r = this.cv.getBoundingClientRect(), dpr = devicePixelRatio || 1, w = Math.max(1, r.width), h = Math.max(1, r.height);
        const first = !this.w;
        if (!first) { this.cam.x += (w - this.w) / 2; this.cam.y += (h - this.hgt) / 2; }
        Object.assign(this, { w, hgt: h, dpr });
        this.cv.width = Math.round(w * dpr);
        this.cv.height = Math.round(h * dpr);
        this.draw();
    }
    view(x0, y0, x1, y1, fill, most = Infinity) {  // the camera that shows this rectangle
        const h = this.hgt - this.inset, k = Math.min(most, this.w * fill / (x1 - x0), h * fill / (y1 - y0));
        return { k, x: this.w / 2 - k * (x0 + x1) / 2, y: h / 2 - k * (y0 + y1) / 2 };
    }
    fit() { const b = this.block; this.flyTo(this.view(b.x0, b.y0, b.x1, b.y1, 0.87), 0); }
    goTo(id) {  // their disc filling the view, or them with the people around
        const c = this.where.get(id);
        if (!c) return;
        const r = c.r * (c.disc ? 1.04 : 4.6);
        this.flyTo(this.view(c.x - r, c.y - r, c.x + r, c.y + r, 1));
    }
    flyTo(to, ms = 700) {
        if (ms) this.h.moved();
        cancelAnimationFrame(this.flight);
        if (!ms) { this.cam = to; return this.draw(); }
        // Zoom evenly, and move the point in the centre in step with the zoom.
        const a = this.cam, cx = this.w / 2, cy = (this.hgt - this.inset) / 2, t0 = performance.now();
        const pa = [(cx - a.x) / a.k, (cy - a.y) / a.k], pb = [(cx - to.x) / to.k, (cy - to.y) / to.k];
        const step = now => {
            const t = clamp((now - t0) / ms, 0, 1), e = t * t * (3 - 2 * t), k = a.k * Math.pow(to.k / a.k, e);
            const m = Math.abs(to.k / a.k - 1) < 0.01 ? e : (1 / a.k - 1 / k) / (1 / a.k - 1 / to.k);
            this.cam = t < 1 ? { k, x: cx - k * (pa[0] + (pb[0] - pa[0]) * m), y: cy - k * (pa[1] + (pb[1] - pa[1]) * m) } : to;
            this.draw();
            if (t < 1) this.flight = requestAnimationFrame(step);
        };
        this.flight = requestAnimationFrame(step);
    }
    zoom(f, x = this.w / 2, y = (this.hgt - this.inset) / 2) {
        this.h.moved();
        cancelAnimationFrame(this.flight);
        const c = this.cam, least = 0.5 * this.view(this.block.x0, this.block.y0, this.block.x1, this.block.y1, 1).k, k = clamp(c.k * f, least, 1e9);
        this.cam = { k, x: x - (x - c.x) * k / c.k, y: y - (y - c.y) * k / c.k };
        this.draw();
    }

    // ---- drawing
    draw() {
        if (this.req) return;
        this.req = requestAnimationFrame(() => { this.req = 0; this.render(); });
    }
    render() {
        const ctx = this.ctx, t = this.theme;
        ctx.setTransform(this.dpr, 0, 0, this.dpr, 0, 0);
        ctx.globalAlpha = 1;
        ctx.fillStyle = `rgb(${t.bg})`;
        ctx.fillRect(0, 0, this.w, this.hgt);
        this.hits = [];
        ctx.textAlign = 'center';
        ctx.textBaseline = 'middle';
        if (this.block) this.paint(this.block, this.cam.x, this.cam.y, this.cam.k, 1);
    }
    paint(b, x, y, k, alpha) {
        if (x + b.x1 * k < 0 || x + b.x0 * k > this.w || y + b.y1 * k < 0 || y + b.y0 * k > this.hgt || (b.x1 - b.x0) * k < 3) return;
        const ctx = this.ctx;
        ctx.globalAlpha = alpha;
        ctx.strokeStyle = css(this.theme.fg);
        ctx.lineWidth = clamp(k * 0.022, 0.6, 5);
        ctx.beginPath();
        for (const i of b.items) if (i.t === 'line') i.pts.forEach(([px, py], n) => n ? ctx.lineTo(x + px * k, y + py * k) : ctx.moveTo(x + px * k, y + py * k));
        ctx.stroke();
        for (const i of b.items) {
            const cx = x + i.x * k, cy = y + i.y * k;
            if (i.t === 'group') this.paint(i.b, cx, cy, k * i.k, alpha);
            else if (i.t === 'mark') this.mark(cx, cy, i.r * k, alpha);
            else if (i.t !== 'line') this.disc(i, cx, cy, x, y, k, alpha);
        }
    }
    mark(cx, cy, r, alpha) {  // M, for married
        const ctx = this.ctx;
        ctx.globalAlpha = alpha;
        ctx.beginPath();
        ctx.arc(cx, cy, r, 0, 2 * Math.PI);
        ctx.fillStyle = css(this.theme.bg);
        ctx.fill();
        ctx.lineWidth = clamp(r * 0.12, 0.6, 3);
        ctx.strokeStyle = ctx.fillStyle = css(this.theme.fg);
        ctx.stroke();
        if (r < 4) return;
        ctx.font = `${r * 1.15}px ${FONT}`;
        ctx.fillText('M', cx, cy + r * 0.06);
    }
    // As the fractal tree colours a clade: the chosen hue with the theme's brightness.
    color(p, bright = 1) {
        const [h, s] = toHsv(p?.color || '#8f96a3');
        return hsv(h, s, Math.min(1, this.theme.val * bright));
    }
    disc(i, cx, cy, x, y, k, alpha) {
        const r = i.r * k, ctx = this.ctx, t = this.theme;
        if (cx + r < 0 || cx - r > this.w || cy + r < 0 || cy - r > this.hgt || r < 0.4) return;
        const open = i.sub ? clamp((r - 120) / 50, 0, 1) : 0, on = i.p && i.p.id === this.sel, full = this.color(i.p);
        const fill = i.sub ? full.map((v, n) => Math.round(t.bg[n] + (v - t.bg[n]) * (0.3 - 0.2 * open))) : full;
        ctx.globalAlpha = alpha;
        ctx.beginPath();
        ctx.arc(cx, cy, r, 0, 2 * Math.PI);
        ctx.fillStyle = css(fill);
        ctx.fill();
        ctx.lineWidth = on ? clamp(r * 0.07, 2, 5) : clamp(r * (i.sub ? 0.035 : 0.06), 0.6, 3);
        ctx.strokeStyle = css(on ? t.accent : i.sub ? full : this.color(i.p, 0.65));
        ctx.stroke();
        if (alpha > 0.5) this.hits.push([cx, cy, r, i.p?.id || i.of, !!i.sub]);
        // The family inside: a faint miniature behind the name, then in full.
        if (i.sub && r > 30) this.paint(i.sub.b, x + i.x * k + i.sub.x * k, y + i.y * k + i.sub.y * k, k * i.sub.k, alpha * (open ? Math.max(0.1, open) : 0.1));
        if (open < 0.5) {
            const lum = 0.299 * fill[0] + 0.587 * fill[1] + 0.114 * fill[2];
            ctx.globalAlpha = alpha * (1 - 2 * open);
            this.label(i.title || i.p.name, i.p?.dates || '', cx, cy, r, lum > 140 ? '#10131e' : '#f4f6fb');
        }
    }
    // The name, with the dates below it, at the largest size that stays inside the disc.
    label(s, dates, cx, cy, r, color) {
        const ctx = this.ctx, key = s + '|' + dates;
        let fit = this.memo.get(key);
        if (!fit) {
            const words = s.split(' '), width = (l, w) => { ctx.font = `${w} 100px ${FONT}`; return ctx.measureText(l).width / 100; };
            for (let n = 1; n <= Math.min(5, words.length); ++n) {
                const lines = [], goal = s.length / n;
                let line = '';
                for (const q of words) {
                    if (line && lines.length < n - 1 && (line + ' ' + q).length > goal + q.length / 2) { lines.push(line); line = q; }
                    else line = line ? line + ' ' + q : q;
                }
                lines.push(line);
                const rows = lines.map(l => ({ l, w: 600, z: 1 }));
                if (dates) rows.push({ l: dates, w: 400, z: 0.78 });
                const tall = rows.reduce((m, q) => m + q.z * 1.2, 0);
                let y = -tall / 2, far = 0;
                for (const q of rows) { q.y = y + q.z * 0.6; y += q.z * 1.2; far = Math.max(far, Math.hypot(width(q.l, q.w) * q.z / 2, Math.abs(q.y) + q.z * 0.4)); }
                if (!fit || 0.9 / far > fit.size) fit = { rows, size: 0.9 / far };
            }
            this.memo.set(key, fit);
        }
        const px = Math.min(fit.size * r, 90);
        if (px < 5) return;
        ctx.fillStyle = color;
        for (const q of fit.rows) { ctx.font = `${q.w} ${px * q.z}px ${FONT}`; ctx.fillText(q.l, cx, cy + q.y * px); }
    }

    // ---- input
    tap(x, y) {
        for (let i = this.hits.length - 1; i >= 0; --i) {
            const [cx, cy, r, id, holds] = this.hits[i];
            if (Math.hypot(x - cx, y - cy) > r + 6) continue;
            if (holds && r > 165) return;  // the background of a disc that is open
            this.h.select(id);
            if (holds) {
                const c = this.cam, R = r * 1.04;
                this.flyTo(this.view((cx - R - c.x) / c.k, (cy - R - c.y) / c.k, (cx + R - c.x) / c.k, (cy + R - c.y) / c.k, 1));
            } else if (r < 34) this.goTo(id);
            return;
        }
    }
    bindInput() {
        const pts = new Map(), cv = this.cv;
        const pos = e => { const r = cv.getBoundingClientRect(); return { x: e.clientX - r.left, y: e.clientY - r.top }; };
        const mid = () => { const [a, b] = [...pts.values()]; return b ? { x: (a.x + b.x) / 2, y: (a.y + b.y) / 2, d: Math.hypot(a.x - b.x, a.y - b.y) } : { ...a, d: 0 }; };
        let from = null, moved = false;
        cv.addEventListener('pointerdown', e => {
            try { cv.setPointerCapture(e.pointerId); } catch { /* already ended */ }
            if (!pts.size) { from = pos(e); moved = false; } else moved = true;
            pts.set(e.pointerId, pos(e));
            cv.focus({ preventScroll: true });
        });
        cv.addEventListener('pointermove', e => {
            if (!pts.has(e.pointerId)) { cv.style.cursor = this.hits?.some(([a, b, c, , holds]) => { const p = pos(e); return !(holds && c > 165) && Math.hypot(p.x - a, p.y - b) < c; }) ? 'pointer' : 'grab'; return; }
            const p = pos(e);
            if (!moved && Math.hypot(p.x - from.x, p.y - from.y) < 7) return;
            moved = true;
            this.h.moved();
            cancelAnimationFrame(this.flight);
            const a = mid();
            pts.set(e.pointerId, p);
            const b = mid();
            this.cam = { ...this.cam, x: this.cam.x + b.x - a.x, y: this.cam.y + b.y - a.y };
            if (a.d && b.d) this.zoom(b.d / a.d, b.x, b.y); else this.draw();
        });
        cv.addEventListener('pointerup', e => { if (pts.delete(e.pointerId) && !moved && e.button === 0) this.tap(from.x, from.y); });
        cv.addEventListener('pointercancel', e => pts.delete(e.pointerId));
        cv.addEventListener('wheel', e => {
            e.preventDefault();
            const p = pos(e), d = e.deltaY * (e.deltaMode === 1 ? 40 : 1);
            this.zoom(Math.exp(-d * (e.ctrlKey ? 0.01 : 0.002)), p.x, p.y);
        }, { passive: false });
    }
}
