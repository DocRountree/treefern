// The fractal tree of the graph beta. Everyone is a node of one TreeFern tree
// that grows from the person at the centre, so each has a single place; the
// relationships that tree cannot hold (a second parent, a couple) are drawn as
// thin curves across it. Dashed lines are links whose exact path is not known.
import { TreeView, FONT } from './view.js';
import { add, sub, scale, abs, clamp, Frame } from './geom.js';
import { STD_WIDTH, STD_CURVE, INSIDE_NODE } from './layout.js';
import { makeNode } from './model.js';

// Colours for the relatives of the selected person; dark text is readable on all.
export const ROLE_COLORS = { Parent: '#ffa06b', Sibling: '#63dcb8', Child: '#c9a6ff', Partner: '#ff94c4', Related: '#b4bccb' };
const CAPTION = 11;

// The tree of everyone who can be reached from `centre`: {root, via, extra}.
// via: person id -> the edge that joins them to the tree; extra: all other edges.
export function growTree(graph, centre) {
    const nodes = new Map(), via = new Map(), used = new Set();
    const touching = new Map([...graph.people.keys()].map(id => [id, []]));
    for (const e of graph.edges) { touching.get(e.from).push(e); touching.get(e.to).push(e); }
    const make = id => { const p = graph.get(id), n = makeNode(p.name, p.info, id, false, p.color, p.images); nodes.set(id, n); return n; };
    const queue = [make(centre).id];
    const join = (from, e) => {
        const to = e.from === from ? e.to : e.from;
        if (nodes.has(to)) return;
        const n = make(to), p = nodes.get(from);
        n.parent = p;
        p.kids.push(n);
        via.set(to, e);
        used.add(e);
        queue.push(to);
    };
    const RANK = { parent: 1, partner: 2 };
    for (let i = 0; ;) {
        for (; i < queue.length; ++i) {  // parents first, then children, then partners
            const id = queue[i], rank = e => e.type === 'parent' && e.to === id ? 0 : RANK[e.type];
            touching.get(id).filter(e => e.type !== 'link').sort((a, b) => rank(a) - rank(b)).forEach(e => join(id, e));
        }
        // Then a link, from anyone but the centre if possible: the branches of the
        // person in the centre should be their own family.
        let next = null;
        for (const id of [...queue.slice(1), centre]) {
            const e = touching.get(id).find(x => x.type === 'link' && !nodes.has(x.from === id ? x.to : x.from));
            if (e) { next = [id, e]; break; }
        }
        if (!next) break;
        join(...next);
    }
    return { root: nodes.get(centre), via, extra: graph.edges.filter(e => !used.has(e) && nodes.has(e.from) && nodes.has(e.to)) };
}

const firstName = s => s.split(' ')[0];

export class FamilyView extends TreeView {
    setTree({ via, extra }) { this.via = via; this.extra = extra; }
    // roles: person id -> 'Parent' | 'Sibling' | ... as seen from the selected person
    setRoles(roles) { this.roles = roles; }

    // Fly to the selected person, zoomed so that they and their close relatives fill the view.
    frameFamily() {
        if (this.anim) { this.anim = null; this.following = false; this.applyFrame(1); }  // measure the finished layout
        const n = this.doc.find(this.selId), f = n && this.screenFrame(n);
        if (!f) return;
        const r0 = abs(f.z) * this.lay.own(n), b = { x0: f.o.x - r0, y0: f.o.y - r0, x1: f.o.x + r0, y1: f.o.y + r0 };
        for (const [id, role] of this.roles) {
            const g = role !== 'Related' && this.screenFrame(this.doc.find(id));
            if (!g) continue;
            const r = abs(g.z) * INSIDE_NODE;
            b.x0 = Math.min(b.x0, g.o.x - r); b.x1 = Math.max(b.x1, g.o.x + r);
            b.y0 = Math.min(b.y0, g.o.y - r); b.y1 = Math.max(b.y1, g.o.y + r);
        }
        const w = this.width, h = this.height - this.insetBottom;
        const k = Math.min(w * 0.76 / (b.x1 - b.x0), h * 0.76 / (b.y1 - b.y0), Math.min(w, h) * 0.17 / r0);
        const mid = { x: (b.x0 + b.x1) / 2, y: (b.y0 + b.y1) / 2 };
        this.flyTo(n, Frame(add(this.centre(), scale(sub(f.o, mid), k)), scale(f.z, k)));
    }
    // Too small on screen, or too near the edge, to see who is around them.
    cramped() {
        const f = this.screenFrame(this.doc.find(this.selId));
        return !f || abs(f.z) * INSIDE_NODE < 24 || f.o.x < 0 || f.o.y < 0 || f.o.x > this.width || f.o.y > this.height - this.insetBottom;
    }

    render() {
        super.render();
        if (this.doc.root) this.drawRoles();
    }

    drawBranches() {
        this.drawExtra();
        const all = this.branches, isLink = b => this.via?.get(b.child.id)?.type === 'link';
        this.branches = all.filter(b => !isLink(b));
        const segs = super.drawBranches();
        this.branches = all;
        for (const b of all.filter(isLink)) {
            const p = b.pf.o, q = b.cf.o, ctrl = add(p, scale(b.pf.z, abs(sub(q, p)) * STD_CURVE / abs(b.pf.z)));
            this.curve(p, ctrl, q, this.nodeColor(b.child, b.depth, 0.8), clamp(abs(b.pf.z) * STD_WIDTH * 0.3, 0.8, 4), true);
            this.hitSegs.push({ a: p, b: q, hw: 2, n: b.child });
        }
        this.drawCaptions();
        return segs;
    }

    curve(p, ctrl, q, [r, g, b], width, dashed, alpha = 1) {
        const ctx = this.ctx;
        ctx.beginPath();
        ctx.moveTo(p.x, p.y);
        ctx.quadraticCurveTo(ctrl.x, ctrl.y, q.x, q.y);
        ctx.strokeStyle = `rgba(${r},${g},${b},${alpha})`;
        ctx.lineWidth = width;
        ctx.setLineDash(dashed ? [width * 3 + 2, width * 2 + 3] : []);
        ctx.stroke();
        ctx.setLineDash([]);
    }

    // Edges outside the tree. Those of the selected person stand out.
    drawExtra() {
        for (const e of this.extra || []) {
            const a = this.doc.find(e.from), b = this.doc.find(e.to), fa = this.screenFrame(a), fb = this.screenFrame(b);
            if (!fa || !fb) continue;
            const p = fa.o, q = fb.o, d = sub(q, p), len = abs(d), on = e.from === this.selId || e.to === this.selId;
            if (Math.max(p.x, q.x) < -len || Math.min(p.x, q.x) > this.width + len || Math.max(p.y, q.y) < -len || Math.min(p.y, q.y) > this.height + len) continue;
            const ctrl = add(scale(add(p, q), 0.5), { x: d.y * 0.18, y: -d.x * 0.18 });
            const width = clamp(Math.min(abs(fa.z), abs(fb.z)) * 0.035, 0.7, 5);
            this.curve(p, ctrl, q, on ? this.theme.accent : this.theme.dim, on ? width + 1 : width, e.type === 'link', on ? 0.95 : 0.4);
        }
    }

    // Along each branch that has room, how the person at its end is related.
    drawCaptions() {
        const ctx = this.ctx, font = `${CAPTION}px ${FONT}`;
        ctx.textAlign = 'center';
        ctx.textBaseline = 'middle';
        for (const b of this.branches) {
            const e = this.via?.get(b.child.id), near = b.child.parent;
            if (!e || !near) continue;
            const p = b.pf.o, q = b.cf.o, d = sub(q, p), len = abs(d), ra = abs(b.pf.z) * this.lay.own(near), rb = abs(b.cf.z) * this.lay.own(b.child);
            const room = len - ra - rb - 14;
            if (room < 24) continue;
            const kind = e.type === 'parent' ? (e.to === near.id ? 'parent' : 'child') : e.type === 'partner' ? 'partner' : 'indirect link';
            const text = [`${firstName(near.name)}’s ${kind}`, kind].find(s => (e.type !== 'link' || s === kind) && this.measure(font, s) <= room);
            if (!text) continue;
            const m = add(p, scale(d, (ra + (len - rb)) / 2 / len)), w = this.measure(font, text) + 8;
            let a = Math.atan2(d.y, d.x);
            if (Math.cos(a) < 0) a += Math.PI;
            ctx.save();
            ctx.translate(m.x, m.y);
            ctx.rotate(a);
            ctx.beginPath();
            ctx.roundRect(-w / 2, -8, w, 16, 5);
            ctx.fillStyle = this.theme.labelBgHover;
            ctx.fill();
            ctx.font = font;
            ctx.fillStyle = `rgb(${this.theme.fg})`;
            ctx.fillText(text, 0, 0.5);
            ctx.restore();
        }
    }

    // Ring and name the selected person's relatives.
    drawRoles() {
        if (!this.roles?.size) return;
        const ctx = this.ctx, px = 12, font = `600 ${px}px ${FONT}`, h = 18;
        const shown = this.items.filter(v => this.roles.has(v.n.id)).sort((a, b) => b.r - a.r);
        const sel = this.items.find(v => v.n.id === this.selId), boxes = [];
        const circles = [...shown, ...(sel ? [sel] : [])];
        for (const v of shown) {
            ctx.beginPath();
            ctx.arc(v.s.x, v.s.y, v.r + 3, 0, 2 * Math.PI);
            ctx.lineWidth = 3;
            ctx.strokeStyle = ROLE_COLORS[this.roles.get(v.n.id)];
            ctx.stroke();
        }
        ctx.textAlign = 'center';
        ctx.textBaseline = 'middle';
        for (const v of shown) {
            const role = this.roles.get(v.n.id), long = v.r < 26 ? `${role}: ${v.n.name}` : role;
            const place = text => {
                const w = this.measure(font, text) + 12, g = v.r + 7;
                for (const [cx, cy] of [[0, -g - h / 2], [0, g + h / 2], [g + w / 2, 0], [-g - w / 2, 0]]) {
                    const b = { x0: v.s.x + cx - w / 2, y0: v.s.y + cy - h / 2, x1: v.s.x + cx + w / 2, y1: v.s.y + cy + h / 2 };
                    if (b.x0 < 2 || b.y0 < 2 || b.x1 > this.width - 2 || b.y1 > this.height - this.insetBottom - 2) continue;
                    if (boxes.some(o => b.x0 < o.x1 + 2 && o.x0 < b.x1 + 2 && b.y0 < o.y1 + 2 && o.y0 < b.y1 + 2)) continue;
                    if (circles.some(c => c !== v && Math.hypot(clamp(c.s.x, b.x0, b.x1) - c.s.x, clamp(c.s.y, b.y0, b.y1) - c.s.y) < c.r + 3)) continue;
                    return { b, text, w };
                }
                return null;
            };
            const l = place(long) || (long !== role && place(role));
            if (!l) continue;
            boxes.push(l.b);
            ctx.beginPath();
            ctx.roundRect(l.b.x0, l.b.y0, l.w, h, 6);
            ctx.fillStyle = ROLE_COLORS[role];
            ctx.fill();
            ctx.font = font;
            ctx.fillStyle = '#10131e';
            ctx.fillText(l.text, (l.b.x0 + l.b.x1) / 2, (l.b.y0 + l.b.y1) / 2 + 0.5);
            this.labelHits.push([l.b, v.n.id]);
        }
    }
}
