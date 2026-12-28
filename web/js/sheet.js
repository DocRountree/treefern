// The side panel as a bottom sheet on phones: a tap or swipe on its handle (or a
// tap on the title) makes it taller or shorter. Its height is published as the
// CSS variable --sheet, and onHeight(px) hears it (0 on wide windows).
export function setupSheet(panel, handle, title, onHeight) {
    const narrow = matchMedia('(max-width: 760px)');
    const toggle = () => panel.classList.toggle('expanded');
    let y0 = null, swiped = false;
    handle.addEventListener('pointerdown', e => { y0 = e.clientY; swiped = false; handle.setPointerCapture(e.pointerId); });
    handle.addEventListener('pointerup', e => {
        const dy = y0 === null ? 0 : e.clientY - y0;
        y0 = null;
        if (Math.abs(dy) < 20) return;
        swiped = true;
        panel.classList.toggle('expanded', dy < 0);
    });
    handle.addEventListener('click', () => { if (!swiped) toggle(); swiped = false; });
    title.addEventListener('click', () => { if (narrow.matches) toggle(); });
    const report = () => {
        const h = narrow.matches ? panel.getBoundingClientRect().height : 0;
        document.documentElement.style.setProperty('--sheet', h + 'px');
        onHeight(h);
    };
    new ResizeObserver(report).observe(panel);
    narrow.addEventListener('change', report);
}
