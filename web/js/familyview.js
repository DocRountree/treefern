// The fractal tree of the graph beta. The tree is made of the relationships
// themselves: every family is a small joint, and its parents and its children are
// the branches that meet there. So each relationship is one branch, siblings sit
// side by side, and nothing has to cross the tree to reach a second parent.
import { TreeView, FONT } from './view.js';
import { add, sub, scale, abs, clamp, Frame } from './geom.js';
import { INSIDE_NODE } from './layout.js';
import { makeNode } from './model.js';

// Branch and ring colours; dark text is readable on all.
export const ROLE_COLORS = { Parent: '#ffa06b', Sibling: '#63dcb8', Child: '#63dcb8', Partner: '#ff94c4' };
const LINK_COLORS = { parent: [235, 135, 75], child: [70, 185, 150], partner: [235, 115, 170] };
const CAPTION = 11, JOINT = 0.09;

// The families: [{id, parents, children, kind}], each child with their full set of
// parents; and couples without children. Step-parents make a family of their own.
export function families(graph) {
    const by = new Map(), sets = new Map(), couples = new Set();
    for (const e of graph.edges) {
        if (e.type !== 'parent') continue;
        const k = e.to + (e.label || '');
        if (!sets.has(k)) sets.set(k, { child: e.to, label: e.label || '', parents: [] });
        sets.get(k).parents.push(e.from);
    }
    for (const { child, label, parents } of sets.values()) {
        const id = 'family:' + [...parents].sort().join('+') + label;
        if (!by.has(id)) by.set(id, { id, parents, children: [], label });
        by.get(id).children.push(child);
        for (const a of parents) for (const b of parents) couples.add(a + '+' + b);
    }
    for (const e of graph.edges)
        if (e.type === 'partner' && !couples.has(e.from + '+' + e.to)) by.set(`couple:${e.from}+${e.to}`, { id: `couple:${e.from}+${e.to}`, parents: [e.from, e.to], children: [], label: '' });
    return [...by.values()];
}

// The tree of everyone who can be reached from `centre`: {root, kind, extra}.
// kind: node id -> what the branch into it is ('parent', 'child' or 'partner');
// extra: [person, family, kind] for branches that would close a loop, which only
// happens when relatives marry.
export function growTree(graph, centre) {
    const nodes = new Map(), kind = new Map(), extra = [], at = new Map([...graph.people.keys()].map(id => [id, []]));
    for (const f of families(graph)) {
        const role = f.children.length ? 'parent' : 'partner';
        for (const p of f.parents) at.get(p).push([f, role]);
        for (const c of f.children) at.get(c).push([f, 'child']);
    }
    const put = (id, p, parent, k) => {
        const n = p ? makeNode(p.name, p.info, id, false, p.color, p.images) : makeNode('', '', id);
        nodes.set(id, n);
        if (parent) { n.parent = parent; parent.kids.push(n); kind.set(id, k); }
        return n;
    };
    const root = put(centre, graph.get(centre)), queue = [centre];
    for (const id of queue)
        for (const [f, k] of at.get(id)) {
            if (kind.get(id) && nodes.get(id).parent.id === f.id) continue;
            if (nodes.has(f.id)) { if (!extra.some(x => x[0] === id && x[1] === f.id)) extra.push([id, f.id, k]); continue; }
            const joint = put(f.id, null, nodes.get(id), k);
            const join = (x, r) => { if (nodes.has(x)) { if (x !== id) extra.push([x, f.id, r]); } else { put(x, graph.get(x), joint, r); queue.push(x); } };
            for (const x of f.parents) join(x, f.children.length ? 'parent' : 'partner');
            for (const x of f.children) join(x, 'child');
        }
    return { root, kind, extra };
}
const isJoint = n => /^(family|couple):/.test(n.id);

export class FamilyView extends TreeView {
    constructor(...args) {
        super(...args);
        // Joints double the number of forks, so shrink less at each; and keep parents
        // and siblings of similar size, however many relatives each one leads to.
        Object.assign(this.lay, { shrink: 0.9, weightExp: 0.05, wedgeExp: 0.45, spread: 170 * Math.PI / 180, curl: 0 });
    }
    setTree({ kind, extra }) { this.kind = kind; this.extra = extra; }
    // roles: person id -> 'Parent' | 'Sibling' | ... as seen from the selected person
    setRoles(roles) { this.roles = roles; }

    // Fly to the selected person, zoomed so that they and their close relatives fill the view.
    frameFamily() {
        if (this.anim) { this.anim = null; this.following = false; this.applyFrame(1); }  // measure the finished layout
        const n = this.doc.find(this.selId), f = n && this.screenFrame(n);
        if (!f) return;
        const r0 = abs(f.z) * this.lay.own(n), b = { x0: f.o.x - r0, y0: f.o.y - r0, x1: f.o.x + r0, y1: f.o.y + r0 };
        for (const id of this.roles.keys()) {
            const g = this.screenFrame(this.doc.find(id));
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

    makeItem(n, f, d) {
        const v = super.makeItem(n, f, d);
        if (isJoint(n)) v.r = Math.max(1.5, abs(f.z) * JOINT);
        return v;
    }
    // Branches are coloured by what they mean, people by their side of the family.
    linkColor(n) { return LINK_COLORS[this.kind?.get(n.id)] || this.theme.dim; }
    nodeColor(n, d, bright) { return this.painting === 'branches' || isJoint(n) ? this.linkOrJoint(n, d, bright) : super.nodeColor(n, d, bright); }
    linkOrJoint(n, d, bright) { return isJoint(n) && this.painting !== 'branches' ? this.theme.fg : n.parent ? this.linkColor(n) : super.nodeColor(n, d, bright); }
    drawBranches() {
        const ctx = this.ctx;
        for (const [p, f, k] of this.extra || []) {
            const a = this.screenFrame(this.doc.find(p)), b = this.screenFrame(this.doc.find(f));
            if (!a || !b) continue;
            ctx.beginPath();
            ctx.moveTo(a.o.x, a.o.y);
            ctx.lineTo(b.o.x, b.o.y);
            ctx.strokeStyle = `rgb(${LINK_COLORS[k]})`;
            ctx.lineWidth = clamp(Math.min(abs(a.z), abs(b.z)) * 0.05, 1, 6);
            ctx.stroke();
        }
        this.painting = 'branches';
        const segs = super.drawBranches();
        this.painting = '';
        this.drawCaptions();
        return segs;
    }
    drawInsideLabels() {  // joints have no name
        const all = this.items;
        this.items = all.filter(v => !isJoint(v.n));
        super.drawInsideLabels();
        this.items = all;
    }
    hitTest(p, slop) {  // a joint, or the branch into it, stands for the person it grows from
        const n = super.hitTest(p, slop);
        return n && isJoint(n) ? n.parent : n;
    }

    // On each branch with room: whether that person is a parent or a child in the family.
    drawCaptions() {
        const ctx = this.ctx, font = `${CAPTION}px ${FONT}`;
        const radius = (n, f) => abs(f.z) * (isJoint(n) ? JOINT : INSIDE_NODE);
        ctx.textAlign = 'center';
        ctx.textBaseline = 'middle';
        for (const b of this.branches) {
            const text = this.kind?.get(b.child.id);
            if (!text) continue;
            const p = b.pf.o, q = b.cf.o, d = sub(q, p), len = abs(d), ra = radius(b.child.parent, b.pf), rb = radius(b.child, b.cf);
            const w = this.measure(font, text) + 8;
            if (len - ra - rb < w + 6) continue;
            const m = add(p, scale(d, (ra + (len - rb)) / 2 / len));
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
