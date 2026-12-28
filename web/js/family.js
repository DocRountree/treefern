// The beta's family data:
//   {"format": "treefern-family-beta", "title"?, "about"?, "focus": id,
//    "people": [{id, name, dates?, info, color?, images?, sources?: [{title, url}], group?}, ...],
//    "families": [{"parents": [one or two ids], "children": [ids], "kind"?: "Married",
//                  "step"?: true, "likely"?: {parent id: [children]}}, ...]}
// Everything else is worked out: siblings are the other children of a family.
// With "about", a note on the whole family, the page opens on that note and nobody is
// singled out; "focus" is then only where the chart is drawn from.
// "likely": that parent of those children is probable but not recorded. "group": true
// is a set of grandchildren whose own parents are not known; its children are its members.
import { IMAGE_URL } from './model.js';

const str = v => typeof v === 'string' ? v : '';
const ids = (v, has) => [...new Set(Array.isArray(v) ? v : [])].filter(x => has.has(x));

export class Family {
    constructor(top) {
        if (!top || !Array.isArray(top.people) || !Array.isArray(top.families)) throw new Error('it is not a family file');
        this.people = new Map();
        this.title = str(top.title);
        this.about = str(top.about);
        for (const o of top.people) {
            if (!o || !str(o.id) || this.people.has(o.id)) continue;
            this.people.set(o.id, { id: o.id, name: str(o.name) || 'Unnamed', info: str(o.info), dates: str(o.dates), group: o.group === true,
                                    color: /^#[0-9a-f]{6}$/i.test(o.color) ? o.color : '#8f96a3',
                                    images: Array.isArray(o.images) ? o.images.filter(s => typeof s === 'string' && IMAGE_URL.test(s)) : [],
                                    sources: (Array.isArray(o.sources) ? o.sources : []).filter(x => x && /^https?:\/\//.test(x.url)).map(x => ({ title: str(x.title) || x.url, url: x.url, note: str(x.note), image: Number.isInteger(x.image) ? x.image : -1 })),
                                    birth: [], own: [] });  // families they are a child of, and a parent in
        }
        if (!this.people.size) throw new Error('it has no people');
        this.families = [];
        for (const o of top.families) {
            const parents = ids(o?.parents, this.people).slice(0, 2), children = ids(o?.children, this.people).filter(c => !parents.includes(c));
            if (!parents.length || parents.length + children.length < 2) continue;
            const f = { parents, children, kind: str(o.kind), step: o.step === true, likely: o.likely && typeof o.likely === 'object' ? o.likely : {} };
            this.families.push(f);
            for (const p of parents) this.get(p).own.push(f);
            for (const c of children) this.get(c).birth.push(f);
        }
        this.focus = this.people.has(top.focus) ? top.focus : this.people.keys().next().value;
    }
    get(id) { return this.people.get(id); }

    // Their relatives, for the panel: [[heading, [{who, likely}]], ...]
    relatives(id) {
        const p = this.get(id), by = new Map(), seen = new Set([id]);
        const put = (h, list, likely = () => false) => {
            for (const x of list) if (!by.get(h)?.some(y => y.who.id === x)) by.set(h, [...(by.get(h) || []), { who: this.get(x), likely: likely(x) }]);
        };
        const likely = (f, parent, child) => !!f.likely[parent]?.includes?.(child), great = n => 'great-'.repeat(n);
        const cap = t => t[0].toUpperCase() + t.slice(1);
        for (const f of p.birth) {  // through a group, the first named people above
            let up = [f], n = 0;
            while (up.length && this.get(up[0].parents[0]).group) { up = this.get(up[0].parents[0]).birth; ++n; }
            for (const g of up) put(f.step ? 'Step-parents' : n ? cap(great(n - 1) + 'grandparents') : 'Parents', g.parents, x => !n && likely(g, x, id));
        }
        for (const f of p.own) put(f.kind || 'Partner', f.parents.filter(x => x !== id));
        const down = (list, n, f) => {
            put(p.group ? 'Names' : f?.step ? 'Stepchildren' : n ? cap(great(n - 1) + 'grandchildren') : 'Children', list.filter(c => !this.get(c).group), c => !!f && likely(f, id, c));
            for (const c of list) if (this.get(c).group) for (const g of this.get(c).own) down(g.children, n + 1);
        };
        for (const f of p.own) down(f.children, 0, f);
        for (const f of p.birth) {
            if (f.step || this.get(f.parents[0]).group) continue;
            const add = (h, g) => { const l = g.children.filter(c => !seen.has(c) && !this.get(c).group); l.forEach(c => seen.add(c)); put(h, l); };
            add('Siblings', f);
            for (const x of f.parents) for (const g of this.get(x).own) if (g !== f && !g.step) add('Half-siblings', g);
        }
        return [...by];
    }

    // Steps from one person to another: [{who, is}], where `is` is what they are to the next.
    path(from, to) {
        const prev = new Map([[from, null]]), todo = [from];
        for (const x of todo) {
            if (x === to) break;
            const p = this.get(x), go = (y, is) => { if (!prev.has(y)) { prev.set(y, [x, is]); todo.push(y); } };
            for (const f of p.birth) for (const y of f.parents) go(y, f.step ? 'stepchild' : 'child');
            for (const f of p.own) { for (const y of f.children) go(y, f.step ? 'step-parent' : 'parent'); }
            for (const f of p.own) for (const y of f.parents) go(y, 'partner');
        }
        if (!prev.has(to)) return [];
        const out = [{ who: this.get(to), is: '' }];
        for (let e = prev.get(to); e; e = prev.get(e[0])) out.unshift({ who: this.get(e[0]), is: e[1] });
        return out;
    }

    // What `id` is to `of`, by descent; '' when no shared ancestor is on record.
    kinship(of, id) {
        const up = start => {
            const d = new Map([[start, 0]]);
            for (const [x, n] of d) for (const f of this.get(x).birth) if (!f.step) for (const y of f.parents) if (!d.has(y)) d.set(y, n + 1);
            return d;
        };
        const A = up(of), B = up(id);
        let a = Infinity, b = Infinity;
        for (const [x, n] of A) {
            if (!B.has(x)) continue;
            if (n + B.get(x) < a + b) { a = n; b = B.get(x); }
        }
        if (a === Infinity || a + b === 0) return '';
        if (a && b && [A, B].some(m => [...m.keys()].some(x => x !== of && x !== id && this.get(x).group))) return 'relative';
        const great = (n, s) => n < 1 ? s : s.split(' or ').map(x => (n < 3 ? 'great-'.repeat(n) : `${n}× great-`) + x).join(' or ');
        if (!b) return a === 1 ? 'parent' : great(a - 2, 'grandparent');
        if (!a) return b === 1 ? 'child' : great(b - 2, 'grandchild');
        if (a === 1 && b === 1) return 'sibling';
        if (b === 1) return great(a - 2, 'aunt or uncle');
        if (a === 1) return great(b - 2, 'niece or nephew');
        const n = Math.min(a, b) - 1, r = Math.abs(a - b), nth = ['first', 'second', 'third', 'fourth', 'fifth'][n - 1] || `${n}th`;
        return `${nth} cousin` + (r ? `, ${r === 1 ? 'once' : r === 2 ? 'twice' : r + ' times'} removed` : '');
    }

    search(q) {
        const rank = n => { const i = n.toLowerCase().indexOf(q); return i < 0 ? 9 : i === 0 ? 0 : /[^\p{L}\p{N}]/u.test(n[i - 1]) ? 1 : 2; };
        return [...this.people.values()].map(p => [rank(p.name), p]).filter(x => x[0] < 9)
            .sort((a, b) => a[0] - b[0] || a[1].name.localeCompare(b[1].name)).map(x => x[1]);
    }
}
