// The beta's data: people joined by edges that are read from both ends.
//   {"format": "treefern-graph-beta", "title"?, "focus": id,
//    "people": [{id, name, info, color?, images?}, ...],
//    "edges": [{"type": "parent",  "from": parent, "to": child},
//              {"type": "partner", "from": a, "to": b, "label"?: "Married"}]}
// Every relationship is one of these two, stored once. A parent edge may carry
// "label": "Step", or "assumed": true when only a sibling's parents are recorded.
// Siblings are never stored: they are the other children of the same parents.
// A person with "group": true stands for one of several people the records do not
// tell apart, so their children are not taken for siblings. The file has no
// "nodes" or "root", so the desktop app and the editor refuse it instead of
// damaging it.
import { newId, IMAGE_URL, fromJson as treeFromJson, walk } from './model.js';

const str = v => typeof v === 'string' ? v : '';
export class Graph {
    constructor() { this.people = new Map(); this.edges = []; this.focus = ''; this.title = ''; }

    static from(top) {
        const g = new Graph();
        if (!top || typeof top !== 'object') throw new Error('top level must be an object');
        g.title = str(top.title);
        if (!Array.isArray(top.edges)) {  // an ordinary TreeFern file: mother clades become parents
            const root = treeFromJson(top);
            walk(root, n => {
                g.people.set(n.id, { id: n.id, name: n.name, info: n.info, color: n.color || (n.parent ? g.people.get(n.parent.id).color : ''), images: n.images });
                if (n.parent) g.edges.push({ type: 'parent', from: n.parent.id, to: n.id });
            });
            g.focus = root.id;
            return g;
        }
        for (const o of Array.isArray(top.people) ? top.people : []) {
            if (!o || !str(o.id) || g.people.has(o.id)) continue;
            g.people.set(o.id, { id: o.id, name: str(o.name) || 'Unnamed', info: str(o.info), group: o.group === true, color: /^#[0-9a-f]{6}$/i.test(o.color) ? o.color : '',
                                 images: Array.isArray(o.images) ? o.images.filter(s => typeof s === 'string' && IMAGE_URL.test(s)) : [] });
        }
        if (!g.people.size) throw new Error('it has no people');
        for (const e of top.edges)
            if (e && g.people.has(e.from) && g.people.has(e.to)) {
                if (e.type === 'link') {  // from the first beta: keep what it said, in the notes
                    g.get(e.from).info += `\n\n${str(e.label)}: ${g.get(e.to).name}`;
                    g.get(e.to).info += `\n\n${str(e.back)}: ${g.get(e.from).name}`;
                } else g.connect(e.type, e.from, e.to, str(e.label), e.assumed === true);
            }
        g.focus = g.people.has(top.focus) ? top.focus : g.people.keys().next().value;
        return g;
    }

    toJson() {
        return { format: 'treefern-graph-beta', ...(this.title ? { title: this.title } : {}), focus: this.focus,
                 people: [...this.people.values()].map(({ id, name, info, color, images, group }) =>
                     ({ id, name, info, ...(group ? { group } : {}), ...(color ? { color } : {}), ...(images.length ? { images } : {}) })),
                 edges: this.edges };
    }

    get(id) { return this.people.get(id); }
    parents(id) { return this.edges.filter(e => e.type === 'parent' && e.to === id).map(e => this.get(e.from)); }
    children(id) { return this.edges.filter(e => e.type === 'parent' && e.from === id).map(e => this.get(e.to)); }
    parentEdge(parent, child) { return this.edges.find(e => e.type === 'parent' && e.from === parent && e.to === child); }
    isStep(parent, child) { return this.parentEdge(parent, child)?.label === 'Step'; }
    partners(id) {
        return this.edges.filter(e => e.type === 'partner' && (e.from === id || e.to === id))
            .map(e => ({ who: this.get(e.from === id ? e.to : e.from), label: e.label || 'Partner' }));
    }
    // People with a parent in common, grouped by which parents: [[label, [people]], ...]
    siblings(id) {
        const mine = this.parents(id), by = new Map(), seen = new Set([id]);
        for (const p of mine)
            for (const s of p.group || this.isStep(p.id, id) ? [] : this.children(p.id)) {
                if (seen.has(s.id) || s.group || this.isStep(p.id, s.id)) continue;
                seen.add(s.id);
                const theirs = new Set(this.parents(s.id).map(x => x.id)), shared = mine.filter(x => theirs.has(x.id));
                const label = shared.length < Math.max(mine.length, theirs.size) ? `Siblings through ${shared[0].name}` : 'Siblings';
                if (!by.has(label)) by.set(label, []);
                by.get(label).push(s);
            }
        return [...by];
    }
    // What `id` is to `of`, by descent from a shared ancestor; '' if there is none on record.
    kinship(of, id) {
        const up = start => {
            const d = new Map([[start, 0]]);
            for (const [x, n] of d) for (const p of this.parents(x)) if (!d.has(p.id) && !this.isStep(p.id, x)) d.set(p.id, n + 1);
            return d;
        };
        const A = up(of), B = up(id);
        let a = Infinity, b = Infinity;
        for (const [x, n] of A) if (B.has(x) && n + B.get(x) < a + b) { a = n; b = B.get(x); }
        if ([...A.keys()].some(x => B.has(x) && this.get(x).group && x !== of && x !== id)) return 'close relative';
        if (a + b === 0 || a === Infinity) return '';
        const great = (n, s) => n < 1 ? s : s.split(' or ').map(x => (n < 3 ? 'great-'.repeat(n) : `${n}× great-`) + x).join(' or ');
        if (!b) return a === 1 ? 'parent' : great(a - 2, 'grandparent');
        if (!a) return b === 1 ? 'child' : great(b - 2, 'grandchild');
        if (a === 1 && b === 1) return 'sibling';
        if (b === 1) return great(a - 2, 'aunt or uncle');
        if (a === 1) return great(b - 2, 'niece or nephew');
        const n = Math.min(a, b) - 1, r = Math.abs(a - b), nth = ['first', 'second', 'third', 'fourth', 'fifth'][n - 1] || `${n}th`;
        return `${nth} cousin` + (r ? `, ${r === 1 ? 'once' : r === 2 ? 'twice' : r + ' times'} removed` : '');
    }
    isAncestor(a, id) {  // a is id, or one of id's ancestors
        const seen = new Set(), todo = [id];
        while (todo.length) {
            const x = todo.pop();
            if (x === a) return true;
            if (seen.has(x)) continue;
            seen.add(x);
            todo.push(...this.parents(x).map(p => p.id));
        }
        return false;
    }

    // Returns an error message, or ''.
    connect(type, from, to, label = '', assumed = false) {
        if (from === to) return 'A person cannot be linked to themselves';
        if (type === 'parent') {
            if (this.edges.some(e => e.type === type && e.from === from && e.to === to)) return 'They are already parent and child';
            if (this.isAncestor(to, from)) return `${this.get(to).name} is already an ancestor of ${this.get(from).name}`;
            this.edges.push({ type, from, to, ...(label ? { label } : {}), ...(assumed ? { assumed } : {}) });
        } else if (type === 'partner') {
            if (this.partners(from).some(p => p.who.id === to)) return 'They are already partners';
            this.edges.push({ type, from, to, ...(label ? { label } : {}) });
        } else return 'Unknown kind of relationship';
        return '';
    }
    add(name) {
        const p = { id: newId(), name, info: '', color: '', images: [] };
        this.people.set(p.id, p);
        return p;
    }
    remove(id) {
        this.people.delete(id);
        this.edges = this.edges.filter(e => e.from !== id && e.to !== id);
        if (this.focus === id) this.focus = this.people.keys().next().value;
    }
    search(q) {
        const rank = n => { const i = n.toLowerCase().indexOf(q); return i < 0 ? 9 : i === 0 ? 0 : /[^\p{L}\p{N}]/u.test(n[i - 1]) ? 1 : 2; };
        return [...this.people.values()].map(p => [rank(p.name), p]).filter(x => x[0] < 9)
            .sort((a, b) => a[0] - b[0] || a[1].name.localeCompare(b[1].name)).map(x => x[1]);
    }
}
