// The side panel as a bottom sheet on phones, in three sizes: collapsed to its handle
// and the selected name, half the screen, and tall. A tap on the handle collapses it
// or brings it back, a swipe moves it one size (a swipe down works anywhere on the panel
// when it is scrolled to its top), and a tap on the title makes it tall or half. Its height is published as the CSS variable --sheet, and onHeight(px) hears it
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
    let touch = null;
    panel.addEventListener('touchstart', e => {
        const t = e.touches[0];
        touch = narrow.matches && e.touches.length === 1 && panel.scrollTop <= 0 && !e.target.closest('.sheet-handle, input, .results, .kids') ? { x: t.clientX, y: t.clientY } : null;
    }, { passive: true });
    panel.addEventListener('touchend', e => {
        const t = e.changedTouches[0], dy = touch ? t.clientY - touch.y : 0;
        if (dy > 45 && dy > 1.5 * Math.abs(t.clientX - touch.x) && panel.scrollTop <= 0) set(size() - 1);
        touch = null;
    }, { passive: true });
    title.addEventListener('click', () => { if (narrow.matches) set(size() === 2 ? 1 : 2); });
    // The handle carries the selected name, shown while collapsed.
    const label = () => {
        handle.dataset.name = title.closest('[hidden]') ? '' : title.textContent;
        handle.setAttribute('aria-expanded', !has('collapsed'));
    };
    new MutationObserver(label).observe(panel, { subtree: true, childList: true, characterData: true, attributes: true, attributeFilter: ['hidden', 'class'] });
    label();
    // Which build this is, so that an old copy kept by the browser can be told apart.
    const version = document.querySelector('meta[name="treefern-version"]')?.content;
    if (version) {
        const p = document.createElement('p');
        p.className = 'version';
        p.textContent = 'Version ' + version;
        panel.append(p);
    }
    const report = () => {
        const h = narrow.matches ? panel.getBoundingClientRect().height : 0;
        document.documentElement.style.setProperty('--sheet', h + 'px');
        onHeight(h);
    };
    new ResizeObserver(report).observe(panel);
    narrow.addEventListener('change', report);
}
