import { h } from '../dom';

// Shows a photo over the whole screen. A click or tap enlarges it around that point, where it can
// be scrolled in both directions; another one fits it to the screen again.
export function openZoom(src: string): void {
  const image = h('img', { src, alt: 'Receipt photo, enlarged' });
  const pane = h('div', { class: 'zoom-pane', tabindex: 0 }, image);
  const dialog = h('dialog', { class: 'zoom', 'aria-label': 'Receipt photo' }, pane,
    h('button', { type: 'button', class: 'zoom-close', onclick: () => dialog.close() }, 'Close'));
  image.addEventListener('click', (event) => {
    const box = image.getBoundingClientRect();
    const across = (event.clientX - box.left) / box.width;
    const down = (event.clientY - box.top) / box.height;
    const enlarged = dialog.classList.toggle('enlarged');
    // Its full size, or at least 2.5 times the fitted one for a small photo.
    image.style.width = enlarged ? `${Math.max(image.naturalWidth, box.width * 2.5)}px` : '';
    pane.scrollTo(across * image.offsetWidth - pane.clientWidth / 2, down * image.offsetHeight - pane.clientHeight / 2);
  });
  pane.addEventListener('click', (event) => { if (event.target === pane) dialog.close(); });
  dialog.addEventListener('close', () => dialog.remove());
  document.body.append(dialog);
  dialog.showModal();
}
