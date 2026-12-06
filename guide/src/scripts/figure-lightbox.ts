import {
  KEYBOARD_PAN_STEP,
  MIN_SCALE,
  ZOOM_STEP,
  clampTransform,
  parseViewBoxSize,
  prefixSvgIds,
  toggleDoubleClickZoom,
  zoomAtPoint,
  type Point2D,
  type Size2D,
  type ViewTransform,
} from './figure-lightbox-core';

type FigureKind = 'screenshot' | 'diagram' | 'photo' | 'inline';

interface TargetSpec {
  kind: FigureKind;
  figure: HTMLElement | null;
  mediaNodes: Element[];
  label: string;
}

const EXPAND_ICON_SVG = `<svg viewBox="0 0 16 16" width="15" height="15" fill="none" stroke="currentColor" stroke-width="1.7" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true" focusable="false"><path d="M9.5 2.5h4v4M13.5 2.5L9 7M6.5 13.5h-4v-4M2.5 13.5L7 9"/></svg>`;

function compactText(text: string | null | undefined): string {
  return (text ?? '').replace(/\s+/g, ' ').trim();
}

function buildAriaLabel(raw: string | null | undefined): string {
  const clean = compactText(raw);
  if (!clean) return 'Enlarge figure';
  const snippet = clean.length > 120 ? `${clean.slice(0, 117)}…` : clean;
  return `Enlarge figure: ${snippet}`;
}

function collectTargets(root: ParentNode): TargetSpec[] {
  const targets: TargetSpec[] = [];

  for (const figure of root.querySelectorAll<HTMLElement>('figure.dl-screenshot')) {
    if (figure.dataset.dlLightboxBound === 'true') continue;
    const imgs = Array.from(figure.querySelectorAll<HTMLImageElement>(':scope > img.dl-screenshot__img'));
    if (imgs.length === 0) continue;
    const caption = figure.querySelector<HTMLElement>(':scope > figcaption');
    const label = buildAriaLabel(caption?.textContent || imgs[0]?.alt);
    targets.push({ kind: 'screenshot', figure, mediaNodes: imgs, label });
  }

  for (const figure of root.querySelectorAll<HTMLElement>('figure.dl-diagram')) {
    if (figure.dataset.dlLightboxBound === 'true') continue;
    const svg = figure.querySelector<SVGSVGElement>(':scope > svg');
    if (!svg) continue;
    const caption = figure.querySelector<HTMLElement>(':scope > figcaption');
    const label = buildAriaLabel(
      caption?.querySelector('strong')?.textContent || svg.getAttribute('aria-label') || caption?.textContent,
    );
    targets.push({ kind: 'diagram', figure, mediaNodes: [svg], label });
  }

  for (const figure of root.querySelectorAll<HTMLElement>('figure.dl-photo-slot--filled')) {
    if (figure.dataset.dlLightboxBound === 'true') continue;
    const img = figure.querySelector<HTMLImageElement>(':scope > img.dl-photo-slot__image');
    if (!img) continue;
    const caption = figure.querySelector<HTMLElement>(':scope > figcaption');
    const label = buildAriaLabel(caption?.textContent || img.alt);
    targets.push({ kind: 'photo', figure, mediaNodes: [img], label });
  }

  for (const img of root.querySelectorAll<HTMLImageElement>('.sl-markdown-content img')) {
    if (img.dataset.dlLightboxBound === 'true') continue;
    if (
      img.closest(
        '.dl-screenshot, .dl-diagram, .dl-photo-slot, .hero, a, button, dialog, [data-no-lightbox]',
      )
    ) {
      continue;
    }
    const figure = img.closest<HTMLElement>('figure');
    const caption = figure?.querySelector<HTMLElement>(':scope > figcaption');
    const label = buildAriaLabel(caption?.textContent || img.alt);
    targets.push({ kind: 'inline', figure, mediaNodes: [img], label });
  }

  return targets;
}

function wrapTargetWithTrigger(spec: TargetSpec, onOpen: (spec: TargetSpec, trigger: HTMLButtonElement) => void): void {
  const firstNode = spec.mediaNodes[0];
  const parent = firstNode?.parentElement;
  if (!firstNode || !parent) return;

  const button = document.createElement('button');
  button.type = 'button';
  button.className = `dl-lightbox-trigger dl-lightbox-trigger--${spec.kind}`;
  button.setAttribute('aria-label', spec.label);
  button.setAttribute('aria-haspopup', 'dialog');

  parent.insertBefore(button, firstNode);
  for (const node of spec.mediaNodes) {
    button.appendChild(node);
  }

  const badge = document.createElement('span');
  badge.className = 'dl-lightbox-badge';
  badge.setAttribute('aria-hidden', 'true');
  badge.innerHTML = EXPAND_ICON_SVG;
  button.appendChild(badge);

  if (spec.figure) {
    spec.figure.dataset.dlLightboxBound = 'true';
  }
  for (const node of spec.mediaNodes) {
    if (node instanceof HTMLElement || node instanceof SVGElement) {
      node.dataset.dlLightboxBound = 'true';
    }
  }

  button.addEventListener('click', () => onOpen(spec, button));
}

function initFigureLightbox(): void {
  const dialog = document.querySelector<HTMLDialogElement>('dialog.dl-lightbox');
  if (!dialog || dialog.dataset.initialized === 'true') return;
  dialog.dataset.initialized = 'true';

  const closeBtn = dialog.querySelector<HTMLButtonElement>('.dl-lightbox__close');
  const stage = dialog.querySelector<HTMLElement>('.dl-lightbox__stage');
  const mediaHost = dialog.querySelector<HTMLElement>('.dl-lightbox__media');
  const captionHost = dialog.querySelector<HTMLElement>('.dl-lightbox__caption');
  if (!closeBtn || !stage || !mediaHost || !captionHost) return;

  let transform: ViewTransform = { scale: MIN_SCALE, x: 0, y: 0 };
  let lastTrigger: HTMLButtonElement | null = null;
  let didDrag = false;

  const activePointers = new Map<number, Point2D>();
  let dragStartPointer: Point2D | null = null;
  let dragStartOffset: Point2D | null = null;
  let pinchStartDistance = 0;
  let pinchStartScale = MIN_SCALE;
  let pinchLastMidpoint: Point2D | null = null;
  let lastTapTime = 0;
  let lastTapPoint: Point2D | null = null;

  const prefersReducedMotion = () =>
    window.matchMedia('(prefers-reduced-motion: reduce)').matches;

  function getStageSize(): Size2D {
    const rect = stage!.getBoundingClientRect();
    return { width: rect.width, height: rect.height };
  }

  function getUnscaledMediaSize(): Size2D {
    const rect = mediaHost!.getBoundingClientRect();
    const scale = transform.scale || 1;
    return {
      width: rect.width / scale,
      height: rect.height / scale,
    };
  }

  function pointerRelativeToStageCenter(clientX: number, clientY: number): Point2D {
    const rect = stage!.getBoundingClientRect();
    return {
      x: clientX - (rect.left + rect.width / 2),
      y: clientY - (rect.top + rect.height / 2),
    };
  }

  function applyTransform(next: ViewTransform, animate = false): void {
    transform = next;
    const isZoomed = transform.scale > MIN_SCALE + 0.01;
    mediaHost!.classList.toggle('dl-lightbox__media--animate', animate && !prefersReducedMotion());
    mediaHost!.style.transform = `translate3d(${transform.x.toFixed(2)}px, ${transform.y.toFixed(2)}px, 0) scale(${transform.scale.toFixed(4)})`;
    stage!.dataset.zoomed = isZoomed ? 'true' : 'false';
  }

  function resetTransform(animate = false): void {
    applyTransform({ scale: MIN_SCALE, x: 0, y: 0 }, animate);
  }

  function populateMedia(spec: TargetSpec): void {
    mediaHost!.innerHTML = '';
    mediaHost!.dataset.kind = spec.kind;
    mediaHost!.style.removeProperty('--dl-lb-aspect');
    mediaHost!.style.removeProperty('--dl-lb-aspect-num');

    if (spec.kind === 'diagram') {
      const sourceSvg = spec.mediaNodes[0];
      if (sourceSvg) {
        const clone = sourceSvg.cloneNode(true) as SVGSVGElement;
        prefixSvgIds(clone, 'dl-lb-');
        clone.removeAttribute('width');
        clone.removeAttribute('height');
        clone.classList.add('dl-lightbox__svg');
        const vb = parseViewBoxSize(clone.getAttribute('viewBox'));
        if (vb) {
          mediaHost!.style.setProperty('--dl-lb-aspect', `${vb.width} / ${vb.height}`);
          mediaHost!.style.setProperty('--dl-lb-aspect-num', `${(vb.width / vb.height).toFixed(4)}`);
        }
        mediaHost!.appendChild(clone);
      }
    } else {
      for (const node of spec.mediaNodes) {
        if (!(node instanceof HTMLImageElement)) continue;
        const clone = node.cloneNode(true) as HTMLImageElement;
        clone.removeAttribute('loading');
        clone.removeAttribute('data-dl-lightbox-bound');
        clone.draggable = false;
        clone.classList.add('dl-lightbox__img');
        mediaHost!.appendChild(clone);
      }
    }

    captionHost!.innerHTML = '';
    const sourceCaption = spec.figure?.querySelector<HTMLElement>(':scope > figcaption');
    if (sourceCaption && compactText(sourceCaption.textContent)) {
      for (const child of Array.from(sourceCaption.childNodes)) {
        captionHost!.appendChild(child.cloneNode(true));
      }
      captionHost!.hidden = false;
    } else {
      captionHost!.hidden = true;
    }
  }

  function openLightbox(spec: TargetSpec, trigger: HTMLButtonElement): void {
    lastTrigger = trigger;
    activePointers.clear();
    dragStartPointer = null;
    dragStartOffset = null;
    pinchLastMidpoint = null;
    didDrag = false;
    stage!.dataset.dragging = 'false';

    populateMedia(spec);
    resetTransform(false);

    document.documentElement.classList.add('dl-lightbox-open');
    dialog!.showModal();
    closeBtn!.focus({ preventScroll: true });
  }

  function cleanupAfterClose(): void {
    document.documentElement.classList.remove('dl-lightbox-open');
    activePointers.clear();
    dragStartPointer = null;
    dragStartOffset = null;
    pinchLastMidpoint = null;
    didDrag = false;
    stage!.dataset.dragging = 'false';
    stage!.dataset.zoomed = 'false';
    mediaHost!.innerHTML = '';
    captionHost!.innerHTML = '';
    captionHost!.hidden = true;
    resetTransform(false);

    const triggerToFocus = lastTrigger;
    lastTrigger = null;
    if (triggerToFocus && triggerToFocus.isConnected) {
      triggerToFocus.focus({ preventScroll: true });
    }
  }

  function closeLightbox(): void {
    if (dialog!.open) {
      dialog!.close();
    }
  }

  // Close controls & lifecycle
  closeBtn.addEventListener('click', closeLightbox);
  dialog.addEventListener('close', cleanupAfterClose);

  // Backdrop click closes dialog (ignoring drags and clicks on media/caption/close button)
  dialog.addEventListener('click', (event) => {
    if (didDrag) {
      didDrag = false;
      return;
    }
    const target = event.target as Node | null;
    if (!target) return;
    if (target === dialog || target === stage) {
      closeLightbox();
    }
  });

  // Mouse wheel / trackpad pinch zoom toward cursor
  stage.addEventListener(
    'wheel',
    (event) => {
      if (!dialog.open) return;
      event.preventDefault();
      const intensity = event.ctrlKey ? 0.008 : 0.0022;
      const factor = Math.exp(-event.deltaY * intensity);
      const anchor = pointerRelativeToStageCenter(event.clientX, event.clientY);
      const next = zoomAtPoint(
        transform,
        transform.scale * factor,
        anchor,
        getUnscaledMediaSize(),
        getStageSize(),
      );
      applyTransform(next, false);
    },
    { passive: false },
  );

  // Double-click toggles 1x <-> 2x anchored at cursor
  mediaHost.addEventListener('dblclick', (event) => {
    if (!dialog.open) return;
    event.preventDefault();
    const anchor = pointerRelativeToStageCenter(event.clientX, event.clientY);
    const next = toggleDoubleClickZoom(
      transform,
      anchor,
      getUnscaledMediaSize(),
      getStageSize(),
    );
    applyTransform(next, true);
  });

  // Pointer drag-pan (single pointer when zoomed) and two-finger pinch zoom
  stage.addEventListener('pointerdown', (event) => {
    if (!dialog.open) return;
    if (event.button !== 0 && event.pointerType === 'mouse') return;

    const pt: Point2D = { x: event.clientX, y: event.clientY };
    activePointers.set(event.pointerId, pt);
    didDrag = false;

    if (activePointers.size === 1) {
      if (event.pointerType === 'touch') {
        const now = Date.now();
        if (
          lastTapPoint &&
          now - lastTapTime < 300 &&
          Math.hypot(pt.x - lastTapPoint.x, pt.y - lastTapPoint.y) < 28
        ) {
          lastTapTime = 0;
          lastTapPoint = null;
          const anchor = pointerRelativeToStageCenter(pt.x, pt.y);
          const next = toggleDoubleClickZoom(
            transform,
            anchor,
            getUnscaledMediaSize(),
            getStageSize(),
          );
          applyTransform(next, true);
          return;
        }
        lastTapTime = now;
        lastTapPoint = pt;
      }

      if (transform.scale > MIN_SCALE + 0.01) {
        dragStartPointer = pt;
        dragStartOffset = { x: transform.x, y: transform.y };
        stage.dataset.dragging = 'true';
        stage.setPointerCapture(event.pointerId);
      }
    } else if (activePointers.size === 2) {
      dragStartPointer = null;
      dragStartOffset = null;
      stage.dataset.dragging = 'false';
      const [p1, p2] = Array.from(activePointers.values());
      pinchStartDistance = Math.max(1, Math.hypot(p2.x - p1.x, p2.y - p1.y));
      pinchStartScale = transform.scale;
      pinchLastMidpoint = { x: (p1.x + p2.x) / 2, y: (p1.y + p2.y) / 2 };
    }
  });

  stage.addEventListener('pointermove', (event) => {
    if (!activePointers.has(event.pointerId)) return;
    const pt: Point2D = { x: event.clientX, y: event.clientY };
    activePointers.set(event.pointerId, pt);

    if (activePointers.size === 2) {
      const [p1, p2] = Array.from(activePointers.values());
      const dist = Math.max(1, Math.hypot(p2.x - p1.x, p2.y - p1.y));
      const mid: Point2D = { x: (p1.x + p2.x) / 2, y: (p1.y + p2.y) / 2 };
      const targetScale = pinchStartScale * (dist / pinchStartDistance);
      const anchor = pointerRelativeToStageCenter(mid.x, mid.y);

      const dx = pinchLastMidpoint ? mid.x - pinchLastMidpoint.x : 0;
      const dy = pinchLastMidpoint ? mid.y - pinchLastMidpoint.y : 0;
      pinchLastMidpoint = mid;

      const shifted: ViewTransform = {
        scale: transform.scale,
        x: transform.x + dx,
        y: transform.y + dy,
      };
      const next = zoomAtPoint(
        shifted,
        targetScale,
        anchor,
        getUnscaledMediaSize(),
        getStageSize(),
      );
      didDrag = true;
      applyTransform(next, false);
      return;
    }

    if (activePointers.size === 1 && dragStartPointer && dragStartOffset) {
      const dx = pt.x - dragStartPointer.x;
      const dy = pt.y - dragStartPointer.y;
      if (Math.hypot(dx, dy) > 4) {
        didDrag = true;
      }
      const next = clampTransform(
        { scale: transform.scale, x: dragStartOffset.x + dx, y: dragStartOffset.y + dy },
        getUnscaledMediaSize(),
        getStageSize(),
      );
      applyTransform(next, false);
    }
  });

  function endPointer(event: PointerEvent): void {
    activePointers.delete(event.pointerId);
    if (stage!.hasPointerCapture(event.pointerId)) {
      stage!.releasePointerCapture(event.pointerId);
    }
    if (activePointers.size < 2) {
      pinchLastMidpoint = null;
    }
    if (activePointers.size === 1 && transform.scale > MIN_SCALE + 0.01) {
      const remaining = Array.from(activePointers.values())[0];
      dragStartPointer = remaining;
      dragStartOffset = { x: transform.x, y: transform.y };
    } else if (activePointers.size === 0) {
      dragStartPointer = null;
      dragStartOffset = null;
      stage!.dataset.dragging = 'false';
    }
  }

  stage.addEventListener('pointerup', endPointer);
  stage.addEventListener('pointercancel', endPointer);

  // Keyboard shortcuts while open: + / - / 0 / Arrow keys
  dialog.addEventListener('keydown', (event) => {
    if (!dialog.open) return;
    const key = event.key;
    const center: Point2D = { x: 0, y: 0 };

    if (key === '+' || key === '=') {
      event.preventDefault();
      applyTransform(
        zoomAtPoint(
          transform,
          transform.scale * ZOOM_STEP,
          center,
          getUnscaledMediaSize(),
          getStageSize(),
        ),
        true,
      );
    } else if (key === '-' || key === '_') {
      event.preventDefault();
      applyTransform(
        zoomAtPoint(
          transform,
          transform.scale / ZOOM_STEP,
          center,
          getUnscaledMediaSize(),
          getStageSize(),
        ),
        true,
      );
    } else if (key === '0') {
      event.preventDefault();
      resetTransform(true);
    } else if (transform.scale > MIN_SCALE + 0.01) {
      let dx = 0;
      let dy = 0;
      if (key === 'ArrowLeft') dx = KEYBOARD_PAN_STEP;
      else if (key === 'ArrowRight') dx = -KEYBOARD_PAN_STEP;
      else if (key === 'ArrowUp') dy = KEYBOARD_PAN_STEP;
      else if (key === 'ArrowDown') dy = -KEYBOARD_PAN_STEP;
      if (dx !== 0 || dy !== 0) {
        event.preventDefault();
        applyTransform(
          clampTransform(
            { scale: transform.scale, x: transform.x + dx, y: transform.y + dy },
            getUnscaledMediaSize(),
            getStageSize(),
          ),
          true,
        );
      }
    }
  });

  // Keep zoomed pan clamped if viewport resizes
  window.addEventListener('resize', () => {
    if (!dialog.open) return;
    applyTransform(
      clampTransform(transform, getUnscaledMediaSize(), getStageSize()),
      false,
    );
  });

  // Enhance all matching figures and images on the page
  for (const spec of collectTargets(document)) {
    wrapTargetWithTrigger(spec, openLightbox);
  }
}

if (document.readyState === 'loading') {
  document.addEventListener('DOMContentLoaded', initFigureLightbox, { once: true });
} else {
  initFigureLightbox();
}
