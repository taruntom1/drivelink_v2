export interface ViewTransform {
  scale: number;
  x: number;
  y: number;
}

export interface Size2D {
  width: number;
  height: number;
}

export interface Point2D {
  x: number;
  y: number;
}

export const MIN_SCALE = 1;
export const MAX_SCALE = 3;
export const DOUBLE_CLICK_SCALE = 2;
export const ZOOM_STEP = 1.25;
export const KEYBOARD_PAN_STEP = 60;

export function clamp(value: number, min: number, max: number): number {
  if (!Number.isFinite(value)) return min;
  return Math.min(max, Math.max(min, value));
}

/**
 * Clamp pan offsets so the scaled media stays reachable inside the stage.
 * When scale <= 1, offsets always return to (0, 0).
 */
export function clampTransform(
  transform: ViewTransform,
  mediaSize: Size2D,
  stageSize: Size2D,
): ViewTransform {
  const scale = clamp(transform.scale, MIN_SCALE, MAX_SCALE);
  if (scale <= MIN_SCALE + 1e-4) {
    return { scale: MIN_SCALE, x: 0, y: 0 };
  }

  const scaledWidth = mediaSize.width * scale;
  const scaledHeight = mediaSize.height * scale;
  const maxX = Math.max(0, (scaledWidth - stageSize.width) / 2);
  const maxY = Math.max(0, (scaledHeight - stageSize.height) / 2);

  return {
    scale,
    x: clamp(transform.x, -maxX, maxX),
    y: clamp(transform.y, -maxY, maxY),
  };
}

/**
 * Compute a new transform zoomed to `nextScale` while keeping the point under
 * `anchorFromCenter` (pointer position relative to stage center) visually fixed.
 */
export function zoomAtPoint(
  current: ViewTransform,
  nextScale: number,
  anchorFromCenter: Point2D,
  mediaSize: Size2D,
  stageSize: Size2D,
): ViewTransform {
  const clampedScale = clamp(nextScale, MIN_SCALE, MAX_SCALE);
  if (clampedScale <= MIN_SCALE + 1e-4) {
    return { scale: MIN_SCALE, x: 0, y: 0 };
  }

  const ratio = clampedScale / current.scale;
  const nextX = anchorFromCenter.x - (anchorFromCenter.x - current.x) * ratio;
  const nextY = anchorFromCenter.y - (anchorFromCenter.y - current.y) * ratio;

  return clampTransform(
    { scale: clampedScale, x: nextX, y: nextY },
    mediaSize,
    stageSize,
  );
}

/**
 * Toggle between 1x fit and 2x zoomed view anchored at the clicked point.
 */
export function toggleDoubleClickZoom(
  current: ViewTransform,
  anchorFromCenter: Point2D,
  mediaSize: Size2D,
  stageSize: Size2D,
): ViewTransform {
  if (current.scale > MIN_SCALE + 0.05) {
    return { scale: MIN_SCALE, x: 0, y: 0 };
  }
  return zoomAtPoint(current, DOUBLE_CLICK_SCALE, anchorFromCenter, mediaSize, stageSize);
}

/**
 * Rewrite url(#id) references inside an attribute value for IDs present in `idMap`.
 */
export function rewriteUrlReferences(value: string, idMap: ReadonlyMap<string, string>): string {
  return value.replace(/url\(\s*(['"]?)#([^)'"\s]+)\1\s*\)/g, (match, quote: string, id: string) => {
    const mapped = idMap.get(id);
    return mapped ? `url(${quote}#${mapped}${quote})` : match;
  });
}

/**
 * Rewrite fragment href values (`#id`) for IDs present in `idMap`.
 */
export function rewriteFragmentHref(value: string, idMap: ReadonlyMap<string, string>): string {
  if (!value.startsWith('#')) return value;
  const mapped = idMap.get(value.slice(1));
  return mapped ? `#${mapped}` : value;
}

const SVG_URL_ATTRS = [
  'fill',
  'stroke',
  'marker-start',
  'marker-mid',
  'marker-end',
  'clip-path',
  'mask',
  'filter',
  'style',
] as const;

const SVG_HREF_ATTRS = ['href', 'xlink:href'] as const;

/**
 * Prefix every element `id` inside a cloned SVG element and update matching
 * `url(#...)` and `href="#..."` references so the clone never collides with
 * the in-page inline SVG's `<defs>` IDs while the modal is open.
 */
export function prefixSvgIds(svgRoot: Element, prefix = 'dl-lb-'): Map<string, string> {
  const idMap = new Map<string, string>();
  const allElements: Element[] = [svgRoot, ...Array.from(svgRoot.querySelectorAll('*'))];

  for (const el of allElements) {
    const oldId = el.getAttribute('id');
    if (oldId) {
      const newId = `${prefix}${oldId}`;
      idMap.set(oldId, newId);
      el.setAttribute('id', newId);
    }
  }

  if (idMap.size === 0) return idMap;

  for (const el of allElements) {
    for (const attr of SVG_URL_ATTRS) {
      const current = el.getAttribute(attr);
      if (current && current.includes('url(')) {
        const updated = rewriteUrlReferences(current, idMap);
        if (updated !== current) {
          el.setAttribute(attr, updated);
        }
      }
    }

    for (const attr of SVG_HREF_ATTRS) {
      const current = el.getAttribute(attr);
      if (current && current.startsWith('#')) {
        const updated = rewriteFragmentHref(current, idMap);
        if (updated !== current) {
          el.setAttribute(attr, updated);
        }
      }
    }
  }

  return idMap;
}

/**
 * Parse an SVG `viewBox` string ("minX minY width height") into positive dimensions.
 */
export function parseViewBoxSize(viewBox: string | null): Size2D | null {
  if (!viewBox) return null;
  const parts = viewBox
    .trim()
    .split(/[\s,]+/)
    .map((part) => Number.parseFloat(part));
  if (parts.length !== 4 || parts.some((n) => !Number.isFinite(n))) {
    return null;
  }
  const width = parts[2];
  const height = parts[3];
  if (width <= 0 || height <= 0) return null;
  return { width, height };
}
