// The side panel as a bottom sheet on phones, in three sizes: collapsed to its handle
// and the selected name, half the screen, and tall. A tap on the handle collapses it
// or brings it back, a swipe moves it one size, and a tap on the title makes it tall or
// half. Its height is published as the CSS variable --sheet, and onHeight(px) hears it
// (0 on wide windows).
export function setupSheet(panel, handle, title, onHeight) {
    const narrow = matchMedia('(max-width: 760px)'), has = c => panel.classList.contains(c);
    const size = () => has('collapsed') ? 0 : has('expanded') ? 2 : 1;
    const set = n => {
        if (!n) panel.scrollTop = 0;
        panel.classList.toggle('collapsed', n <= 0);
        panel.classList.toggle('expanded', n >= 2);
    };
    let y0 = null, swiped = false;
    handle.addEventListener('pointerdown', e => { y0 = e.clientY; swiped = false; handle.setPointerCapture(e.pointerId); });
    handle.addEventListener('pointerup', e => {
        const dy = y0 === null ? 0 : e.clientY - y0;
        y0 = null;
        if (Math.abs(dy) < 20) return;
        swiped = true;
        set(size() + (dy < 0 ? 1 : -1));
    });
    handle.addEventListener('click', () => { if (!swiped) set(size() ? 0 : 1); swiped = false; });
    title.addEventListener('click', () => { if (narrow.matches) set(size() === 2 ? 1 : 2); });
    // The handle carries the selected name, shown while collapsed.
    const label = () => {
        handle.dataset.name = title.closest('[hidden]') ? '' : title.textContent;
        handle.setAttribute('aria-expanded', !has('collapsed'));
    };
    new MutationObserver(label).observe(panel, { subtree: true, childList: true, characterData: true, attributes: true, attributeFilter: ['hidden', 'class'] });
    label();
    const report = () => {
        const h = narrow.matches ? panel.getBoundingClientRect().height : 0;
        document.documentElement.style.setProperty('--sheet', h + 'px');
        onHeight(h);
    };
    new ResizeObserver(report).observe(panel);
    narrow.addEventListener('change', report);
}
