// Text helpers shared by the editor (app.js) and the viewer (viewer.js).
import { walk } from './model.js';

// Text as nodes, its web addresses made links that open in a new tab: anything
// after http:// or https://, anything starting www., and bare names like
// abc.xyz when they end in a common web suffix (so "e.g." or "life.json" stay
// text; email addresses too). Trailing punctuation stays outside a link, so a
// sentence can end with one; a closing bracket stays in when the link opened it,
// as in Wikipedia's.
const URL_RE = /(?:https?:\/\/|www\.)[^\s<>"]+|(?<![@\w.-])(?:[a-z0-9](?:[a-z0-9-]*[a-z0-9])?\.)+(?:com|org|net|edu|gov|mil|int|info|biz|io|co|ai|app|dev|xyz|me|tv|ly|site|online|tech|wiki|blog|news|museum|science|bio|eco|earth|club|page|uk|us|ca|au|nz|ie|de|fr|es|it|nl|be|at|ch|se|no|fi|dk|is|pl|cz|pt|gr|ru|ua|eu|jp|cn|kr|in|br|mx|ar|za)(?![\w-])(?:[/?#][^\s<>"]*)?/gi;
function trimUrl(u) {
    for (;;) {
        const last = u.slice(-1);
        const open = { ')': '(', ']': '[', '}': '{' }[last];
        if (open ? u.split(open).length <= u.split(last).length - 1 : /[.,;:!?'"]/.test(last)) u = u.slice(0, -1);
        else return u;
    }
}
export function linkified(text) {
    const out = [];
    let at = 0;
    for (const m of text.matchAll(URL_RE)) {
        m[0] = trimUrl(m[0]);
        if (m.index > at) out.push(document.createTextNode(text.slice(at, m.index)));
        const a = document.createElement('a');
        a.href = /^https?:\/\//i.test(m[0]) ? m[0] : 'https://' + m[0];
        a.textContent = m[0];
        a.target = '_blank';
        a.rel = 'noopener noreferrer';
        out.push(a);
        at = m.index + m[0].length;
    }
    if (at < text.length) out.push(document.createTextNode(text.slice(at)));
    return out;
}

// Clades whose name contains q (lower case), best first: exact > prefix > word start > anywhere.
export function searchTree(root, q) {
    const hits = [];
    walk(root, n => {
        const name = n.name.toLowerCase(), i = name.indexOf(q);
        if (i < 0) return;
        hits.push({ rank: name === q ? 0 : i === 0 ? 1 : !/[\p{L}\p{N}]/u.test(name[i - 1]) ? 2 : 3, n });
    });
    hits.sort((a, b) => a.rank - b.rank || a.n.name.length - b.n.name.length || a.n.name.toLowerCase().localeCompare(b.n.name.toLowerCase()));
    return hits.map(h => h.n);
}
