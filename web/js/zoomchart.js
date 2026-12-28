// A zoomable family chart: ZoomPast's arrangement (zoompast.com) drawn with TreeFern's
// geometry. Parents are above, children below, brothers and sisters to the side, and
// nothing is ever rotated, so the direction always means the same. As in the fractal
// tree, every person is a disc, each generation is smaller by about the same ratio,
// brothers and sisters share out a wedge, and a bisection finds the largest scale at
// which no two discs touch. Anyone with a family of their own is a disc with that
// family's chart inside, like the Disks layout: zoom in and it opens.
//
// A block is {items, pieces}: pieces are its circles [x, y, r], for the spacing; items are
//   {t: 'node', p, x, y, r}                 a person
//   {t: 'disc', p, x, y, r, title, sub}     a disc holding the block `sub`
//   {t: 'group', b, x, y, k}
//   {t: 'branch', a: [x, y, scale], b: [x, y, scale], p}   coloured as the person p
import { FONT, THEMES, css, hsv, toHsv } from './view.js';
import { INSIDE_NODE, STD_WIDTH } from './layout.js';
import { clamp, DEG } from './geom.js';

const NODE = INSIDE_NODE;         // a person's radius, in their own units
const RATIO = 0.64;               // size of parents to their child, when there is room
const RISE = 0.78, LIFT = 0.42;   // from a person up to the joint, and on to their parents
const CLEAR = 0.05;               // least distance between two discs
const JOINT = 0.055, CHILD_R = 0.24, SIBLING_R = 0.17, FAMILY = 1.5;  // discs with a family inside are larger
const NEAR = 0.8, FAR = 1.9;      // nearest and farthest a brood is from its joint
const FILL = 0.94;                // part of its wedge, or of the disc round it, that something may fill

class Block {
    constructor() { this.items = []; this.pieces = []; this.lines = []; }  // lines: circles along its branches
    node(p, x, y) { this.items.push({ t: 'node', p, x, y, r: NODE }); this.pieces.push([x, y, NODE]); }
    joint(x, y) { this.pieces.push([x, y, JOINT]); }  // where branches meet: kept clear, but not drawn
    branch(a, b, p) { this.items.push({ t: 'branch', a, b, p }); }
    add(b, x, y, k) { this.items.push({ t: 'group', b, x, y, k }); this.pieces.push(...moved(b.pieces, x, y, k)); }
}
const moved = (ps, x, y, k) => ps.map(([a, b, r]) => [x + a * k, y + b * k, r * k]);
const touch = (A, B) => A.some(([x, y, r]) => B.some(([u, v, s]) => Math.hypot(x - u, y - v) < r + s + CLEAR));

// The largest common scale, up to `want`, at which the parts {b, x, y} touch neither
// each other nor `fixed`.
function largest(parts, fixed, want, lines = false) {
    const ok = k => {
        const m = parts.map(p => moved(lines ? [...p.b.pieces, ...p.b.lines] : p.b.pieces, p.x, p.y, k));
        return m.every((a, i) => !touch(a, fixed) && m.slice(i + 1).every(b => !touch(a, b)));
    };
    if (ok(want)) return want;
    let lo = 0, hi = want;
    for (let i = 0; i < 24; ++i) { const k = (lo + hi) / 2; if (ok(k)) lo = k; else hi = k; }
    return lo;
}
// A circle round all the pieces.
function enclose(ps) {
    let x = 0, y = 0;
    const far = () => ps.reduce((m, p) => { const d = Math.hypot(p[0] - x, p[1] - y) + p[2]; return d > m[0] ? [d, p] : m; }, [-1, null]);
    for (let i = 1; i < 400; ++i) { const [, p] = far(); x += (p[0] - x) / (i + 1); y += (p[1] - y) / (i + 1); }
    return { x, y, r: far()[0] };
}

export function buildChart(fam, focus) {
    const done = new Set();  // families already drawn, so a loop cannot recur
    const take = f => !done.has(f) && !!done.add(f);
    const size = new Map();
    const weigh = (f, from) => {  // people reached through a family; used to pick the main one
        if (size.has(f)) return size.get(f);
        size.set(f, 0);
        let n = 0;
        for (const id of [...f.parents, ...f.children]) if (id !== from) { ++n; for (const g of [...fam.get(id).own, ...fam.get(id).birth]) if (g !== f) n += weigh(g, id); }
        size.set(f, n);
        return n;
    };
    const disc = (p, title, sub, of) => {  // radius 1
        const c = enclose(sub.pieces), k = FILL / c.r, b = new Block();
        b.items.push({ t: 'disc', p, of, title, x: 0, y: 0, r: 1, sub: { b: sub, k, x: -c.x * k, y: -c.y * k } });
        b.pieces.push([0, 0, 1]);
        return b;
    };
    // Children on an arc round (0, 0), each in a wedge in proportion to their size.
    const brood = (list, from, to, radius) => {
        const b = new Block(), cells = list.map(id => {
            const p = fam.get(id);
            if ([...p.own, ...p.birth].some(f => !done.has(f))) return { p, b: disc(p, p.name, household(id)), unit: 1, r: radius * FAMILY };
            const n = new Block();
            n.node(p, 0, 0);
            return { p, b: n, unit: NODE, r: radius };
        });
        const sum = cells.reduce((s, c) => s + c.r, 0), wedge = c => (to - from) * c.r / sum;
        const need = Math.max(NEAR, ...cells.map(c => (c.r + CLEAR / 2) / (FILL * Math.sin(Math.min(wedge(c), 180 * DEG) / 2)))), d = Math.min(need, FAR);
        let a = from;
        for (const c of cells) {
            const mid = a + wedge(c) / 2, r = c.r * d / need, x = d * Math.cos(mid), y = d * Math.sin(mid);
            b.branch([0, 0, 1], [x, y, r / NODE], c.p);
            for (let t = 0.3; t < 0.95; t += 0.05) b.lines.push([x * t, y * t, STD_WIDTH / 2]);
            b.add(c.b, x, y, r / c.unit);
            a += wedge(c);
        }
        return b;
    };
    // The children of the person or joint at (0, 0), below it; on a stem when they would
    // otherwise come too close to what is there already.
    const below = (b, list, rest, p) => {
        const kids = brood(list, 22 * DEG, 158 * DEG, CHILD_R);
        let best = null;
        for (const y of [0, 0.5, 0.7, 0.9]) {
            const k = largest([{ b: kids, x: 0, y }], rest, 1);
            if (!best || k > best.k + 0.05) best = { k, y };
            if (k > 0.6) break;
        }
        b.items.unshift({ t: 'group', b: kids, x: 0, y: best.y, k: best.k });
        b.pieces.push(...moved(kids.pieces, 0, best.y, best.k));
        if (best.y) { b.items.unshift({ t: 'branch', a: [0, 0, 1], b: [0, best.y, 0.8], p }); b.joint(0, best.y); }
    };

    // A person at (0, 0) with their parents above and their brothers and sisters on one
    // side (-1 left, 1 right). Their other families are beside them: on the other side
    // when brothers and sisters need this one and there is room (`free`).
    const person = (id, side, free = false) => {
        const b = new Block(), p = fam.get(id);
        b.node(p, 0, 0);
        const hand = free && p.birth.some(f => !done.has(f) && f.children.length > 1) ? -side : side;
        p.own.filter(take).forEach((f, i) => {
            const mate = f.parents.find(x => x !== id), inner = new Block();
            if (mate) inner.add(person(mate, 1), 0, 0, 1);
            if (f.children.length) below(inner, f.children, [...inner.pieces], mate ? fam.get(mate) : p);
            const what = f.step ? 'Stepchildren' : mate ? (f.children.length ? 'Family with ' : '') + fam.get(mate).name : 'Other children';
            const a = [0, -48, 180, 228][i % 4] * DEG, x = hand * 0.8 * Math.cos(a), y = 0.8 * Math.sin(a), q = mate ? fam.get(mate) : p;
            b.items.unshift({ t: 'branch', a: [0, 0, 0.7], b: [x, y, 0.7], p: q });
            b.add(disc(mate ? q : null, what, inner, id), x, y, 0.27);
        });
        const f = p.birth.find(take);
        if (!f) return b;
        const top = -RISE, sibs = f.children.filter(c => c !== id), under = [];
        under.push({ t: 'branch', a: [0, 0, 1], b: [0, top, 0.8], p });
        if (f.parents.length < 2) {
            const q = person(f.parents[0], side, true), y = top - LIFT - 0.1, k = largest([{ b: q, x: 0, y }], [...b.pieces, [0, top, JOINT]], RATIO);
            under.push({ t: 'branch', a: [0, top, 0.8], b: [0, y, k], p: fam.get(f.parents[0]) });
            b.add(q, 0, y, k);
        } else {
            const [l, r] = f.parents.map((x, i) => person(x, i ? 1 : -1, true)), y = top - LIFT;
            let best = null;  // move the parents apart until there is room for the usual ratio
            for (let a = 0.6; a < 1.7; a += 0.1) {
                const k = largest([{ b: l, x: -a, y }, { b: r, x: a, y }], [...b.pieces, [0, top, JOINT]], RATIO), score = k / (1 + 0.35 * a);
                if (!best || score > best.score) best = { a, k, score };
            }
            for (const [q, x, i] of [[l, -best.a, 0], [r, best.a, 1]]) {
                under.push({ t: 'branch', a: [0, top, 0.8], b: [x, y, best.k], p: fam.get(f.parents[i]) });
                b.add(q, x, y, best.k);
            }
        }
        b.joint(0, top);
        if (sibs.length) {
            const others = b.pieces.filter(q => !(q[0] === 0 && q[1] === top));
            const s = side < 0 ? brood(sibs, 112 * DEG, 186 * DEG, SIBLING_R) : brood(sibs.reverse(), -6 * DEG, 68 * DEG, SIBLING_R);
            const k = largest([{ b: s, x: 0, y: top }], others, 1, true);
            under.push({ t: 'group', b: s, x: 0, y: top, k });
            b.pieces.push(...moved(s.pieces, 0, top, k));
        }
        b.items.unshift(...under);
        return b;
    };
    // A person with their partner beside them and their children below.
    const household = id => {
        const b = new Block(), p = fam.get(id);
        const f = p.own.filter(g => !done.has(g)).sort((x, y) => (y.children.length > 0) - (x.children.length > 0) || (y.parents.length - x.parents.length) || weigh(y, id) - weigh(x, id))[0];
        if (!f) return person(id, -1);
        take(f);
        const mate = f.parents.find(x => x !== id), l = person(id, -1);
        if (mate) {
            const r = person(mate, 1);
            let a = 0.62;
            while (touch(moved(l.pieces, -a, 0, 1), moved(r.pieces, a, 0, 1)) && a < 6) a += 0.05;
            b.branch([-a, 0, 1], [0, 0, 0.8], p);
            b.branch([a, 0, 1], [0, 0, 0.8], fam.get(mate));
            b.add(l, -a, 0, 1);
            b.add(r, a, 0, 1);
            b.joint(0, 0);
        } else b.add(l, 0, 0, 1);
        if (f.children.length) below(b, f.children, mate ? b.pieces.slice(0, -1) : [...b.pieces], p);
        return b;
    };
    const out = household(focus);
    finish(out);
    return out;
}
// Every block's bounds, for culling and fitting.
function finish(b) {
    for (const i of b.items) { if (i.b?.items) finish(i.b); if (i.sub) finish(i.sub.b); }
    b.x0 = Math.min(...b.pieces.map(p => p[0] - p[2])); b.x1 = Math.max(...b.pieces.map(p => p[0] + p[2]));
    b.y0 = Math.min(...b.pieces.map(p => p[1] - p[2])); b.y1 = Math.max(...b.pieces.map(p => p[1] + p[2]));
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
        for (const i of b.items) if (i.t === 'branch') this.branch(i, x, y, k, alpha);
        for (const i of b.items) {
            const cx = x + i.x * k, cy = y + i.y * k;
            if (i.t === 'group') this.paint(i.b, cx, cy, k * i.k, alpha);
            else if (i.t !== 'branch') this.disc(i, cx, cy, x, y, k, alpha);
        }
    }
    // As the fractal tree colours a clade: the chosen hue with the theme's brightness.
    color(p, bright = 1) {
        const [h, s] = toHsv(p?.color || '#8f96a3');
        return hsv(h, s, Math.min(1, this.theme.val * bright));
    }
    // A tapering, slightly bowed branch.
    branch({ a, b, p }, x, y, k, alpha) {
        const ctx = this.ctx, ax = x + a[0] * k, ay = y + a[1] * k, bx = x + b[0] * k, by = y + b[1] * k, dx = bx - ax, dy = by - ay, len = Math.hypot(dx, dy);
        if (len < 1) return;
        const wa = Math.max(0.6, a[2] * k * STD_WIDTH) / 2, wb = Math.max(0.6, b[2] * k * STD_WIDTH) / 2, nx = -dy / len, ny = dx / len;
        const bow = Math.abs(dx) < 1e-6 * k || Math.abs(dy) < 1e-6 * k ? 0 : 0.06 * len * Math.sign(dx * dy), mx = (ax + bx) / 2 + nx * bow, my = (ay + by) / 2 + ny * bow, wm = (wa + wb) / 2;
        ctx.globalAlpha = alpha;
        ctx.beginPath();
        ctx.moveTo(ax + nx * wa, ay + ny * wa);
        ctx.quadraticCurveTo(mx + nx * wm, my + ny * wm, bx + nx * wb, by + ny * wb);
        ctx.lineTo(bx - nx * wb, by - ny * wb);
        ctx.quadraticCurveTo(mx - nx * wm, my - ny * wm, ax - nx * wa, ay - ny * wa);
        ctx.closePath();
        ctx.fillStyle = css(this.color(p, 0.7));
        ctx.fill();
        for (const [cx, cy, cr] of [[ax, ay, wa], [bx, by, wb]]) {  // round ends, so branches run into each other
            ctx.beginPath();
            ctx.arc(cx, cy, cr, 0, 2 * Math.PI);
            ctx.fill();
        }
    }
    disc(i, cx, cy, x, y, k, alpha) {
        const r = i.r * k, ctx = this.ctx, t = this.theme;
        if (cx + r < 0 || cx - r > this.w || cy + r < 0 || cy - r > this.hgt || r < 0.4) return;
        const open = i.sub ? clamp((r - 95) / 70, 0, 1) : 0, on = i.p && i.p.id === this.sel, full = this.color(i.p), back = full.map((v, n) => Math.round(t.bg[n] + (v - t.bg[n]) * 0.13));
        // A disc with a family inside fades from a solid person to a window on it.
        const fill = i.sub ? full.map((v, n) => Math.round(v + (back[n] - v) * open)) : full;
        ctx.globalAlpha = alpha;
        ctx.beginPath();
        ctx.arc(cx, cy, r, 0, 2 * Math.PI);
        ctx.fillStyle = css(fill);
        ctx.fill();
        ctx.lineWidth = clamp(r * (i.sub ? 0.06 : 0.12), 0.6, 3);
        ctx.strokeStyle = css(this.color(i.p, 0.65));
        ctx.stroke();
        if (i.sub && r > 14 && open < 1) {  // a second rim: there is more inside
            ctx.beginPath();
            ctx.arc(cx, cy, r + Math.max(2.5, r * 0.07), 0, 2 * Math.PI);
            ctx.lineWidth = clamp(r * 0.03, 1, 2);
            ctx.globalAlpha = alpha * (1 - open);
            ctx.stroke();
        }
        if (on) {
            ctx.globalAlpha = alpha;
            ctx.beginPath();
            ctx.arc(cx, cy, r + (i.sub && open < 1 ? Math.max(6, r * 0.11) : 4), 0, 2 * Math.PI);
            ctx.lineWidth = 2;
            ctx.strokeStyle = css(t.accent);
            ctx.stroke();
        }
        if (alpha > 0.5) this.hits.push([cx, cy, r, i.p?.id || i.of, !!i.sub]);
        if (open > 0) this.paint(i.sub.b, x + i.x * k + i.sub.x * r, y + i.y * k + i.sub.y * r, r * i.sub.k, alpha * open);
        if (open < 1) {
            ctx.globalAlpha = alpha * (1 - open);
            const lum = 0.299 * fill[0] + 0.587 * fill[1] + 0.114 * fill[2];
            this.label(i.title || i.p.name, cx, cy, r, lum > 140 ? '#10131e' : '#f4f6fb');
        }
    }
    // The name at the largest size whose lines stay inside the disc.
    label(s, cx, cy, r, color) {
        const ctx = this.ctx;
        let fit = this.memo.get(s);
        if (!fit) {
            ctx.font = `100px ${FONT}`;
            const words = s.split(' ');
            for (let n = 1; n <= Math.min(6, words.length); ++n) {
                const lines = [], goal = s.length / n;
                let line = '';
                for (const q of words) {
                    if (line && lines.length < n - 1 && (line + ' ' + q).length > goal + q.length / 2) { lines.push(line); line = q; }
                    else line = line ? line + ' ' + q : q;
                }
                lines.push(line);
                const wide = Math.max(...lines.map(l => ctx.measureText(l).width)) / 100, size = 0.88 / Math.hypot(wide / 2, lines.length * 0.6);
                if (!fit || size > fit.size) fit = { lines, size };
            }
            this.memo.set(s, fit);
        }
        const px = Math.min(fit.size * r, 90);
        if (px < 6) return;
        ctx.font = `${px}px ${FONT}`;
        ctx.fillStyle = color;
        fit.lines.forEach((l, i) => ctx.fillText(l, cx, cy + (i - (fit.lines.length - 1) / 2) * px * 1.2));
    }

    // ---- input
    tap(x, y) {
        for (let i = this.hits.length - 1; i >= 0; --i) {
            const [cx, cy, r, id, holds] = this.hits[i];
            if (Math.hypot(x - cx, y - cy) > Math.max(r, 9)) continue;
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
