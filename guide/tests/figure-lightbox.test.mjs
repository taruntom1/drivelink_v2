import assert from 'node:assert/strict';
import test from 'node:test';

import {
  DOUBLE_CLICK_SCALE,
  MAX_SCALE,
  MIN_SCALE,
  clampTransform,
  parseViewBoxSize,
  prefixSvgIds,
  rewriteFragmentHref,
  rewriteUrlReferences,
  toggleDoubleClickZoom,
  zoomAtPoint,
} from '../src/scripts/figure-lightbox-core.ts';

class MockElement {
  attrs = new Map();
  children = [];

  constructor(tag, attrs = {}, children = []) {
    this.tag = tag;
    for (const [k, v] of Object.entries(attrs)) {
      this.attrs.set(k, v);
    }
    this.children = children;
  }

  getAttribute(name) {
    return this.attrs.has(name) ? this.attrs.get(name) : null;
  }

  setAttribute(name, value) {
    this.attrs.set(name, String(value));
  }

  querySelectorAll() {
    const out = [];
    const walk = (nodes) => {
      for (const node of nodes) {
        out.push(node);
        walk(node.children);
      }
    };
    walk(this.children);
    return out;
  }
}

test('clampTransform resets offset at 1x and clamps pan bounds when zoomed', () => {
  const media = { width: 800, height: 400 };
  const stage = { width: 1000, height: 600 };

  assert.deepEqual(clampTransform({ scale: 1, x: 50, y: -30 }, media, stage), {
    scale: MIN_SCALE,
    x: 0,
    y: 0,
  });

  // At 2x, media is 1600x800 inside 1000x600 stage -> maxX = 300, maxY = 100
  assert.deepEqual(clampTransform({ scale: 2, x: 500, y: -250 }, media, stage), {
    scale: 2,
    x: 300,
    y: -100,
  });

  // Scale is capped at MAX_SCALE
  const capped = clampTransform({ scale: 10, x: 0, y: 0 }, media, stage);
  assert.equal(capped.scale, MAX_SCALE);
});

test('zoomAtPoint anchors zoom around pointer coordinates and clamps', () => {
  const media = { width: 1000, height: 600 };
  const stage = { width: 1000, height: 600 };

  // Zooming 1x -> 2x at point (+100, -50) shifts offset by (-100, +50)
  const zoomed = zoomAtPoint({ scale: 1, x: 0, y: 0 }, 2, { x: 100, y: -50 }, media, stage);
  assert.deepEqual(zoomed, { scale: 2, x: -100, y: 50 });

  // Zooming back down to 1x resets pan to (0, 0)
  const reset = zoomAtPoint(zoomed, 0.8, { x: 100, y: -50 }, media, stage);
  assert.deepEqual(reset, { scale: 1, x: 0, y: 0 });
});

test('toggleDoubleClickZoom toggles between 1x and 2x', () => {
  const media = { width: 1000, height: 600 };
  const stage = { width: 1000, height: 600 };

  const inView = toggleDoubleClickZoom({ scale: 1, x: 0, y: 0 }, { x: 120, y: 40 }, media, stage);
  assert.equal(inView.scale, DOUBLE_CLICK_SCALE);
  assert.deepEqual(inView, { scale: 2, x: -120, y: -40 });

  const outView = toggleDoubleClickZoom(inView, { x: 120, y: 40 }, media, stage);
  assert.deepEqual(outView, { scale: 1, x: 0, y: 0 });
});

test('rewriteUrlReferences and rewriteFragmentHref only rewrite mapped IDs', () => {
  const map = new Map([
    ['bw-dots', 'dl-lb-bw-dots'],
    ['bw-arr-cyan', 'dl-lb-bw-arr-cyan'],
  ]);

  assert.equal(rewriteUrlReferences('url(#bw-dots)', map), 'url(#dl-lb-bw-dots)');
  assert.equal(rewriteUrlReferences('url("#bw-arr-cyan")', map), 'url("#dl-lb-bw-arr-cyan")');
  assert.equal(rewriteUrlReferences('url(#unknown-id)', map), 'url(#unknown-id)');
  assert.equal(rewriteFragmentHref('#bw-dots', map), '#dl-lb-bw-dots');
  assert.equal(rewriteFragmentHref('#other', map), '#other');
  assert.equal(rewriteFragmentHref('https://example.com/#bw-dots', map), 'https://example.com/#bw-dots');
});

test('prefixSvgIds prefixes all SVG defs IDs and updates marker/fill/href references', () => {
  const pattern = new MockElement('pattern', { id: 'bw-dots' });
  const marker = new MockElement('marker', { id: 'bw-arr-cyan' });
  const defs = new MockElement('defs', {}, [pattern, marker]);
  const bg = new MockElement('rect', { fill: 'url(#bw-dots)' });
  const wire = new MockElement('path', {
    stroke: 'var(--dg-cyan-stroke)',
    'marker-end': 'url(#bw-arr-cyan)',
    'marker-start': 'url(#external-unchanged)',
  });
  const useEl = new MockElement('use', { href: '#bw-dots', 'xlink:href': '#bw-arr-cyan' });
  const svg = new MockElement('svg', { viewBox: '0 0 780 380' }, [defs, bg, wire, useEl]);

  const mapped = prefixSvgIds(svg, 'dl-lb-');
  assert.equal(mapped.get('bw-dots'), 'dl-lb-bw-dots');
  assert.equal(mapped.get('bw-arr-cyan'), 'dl-lb-bw-arr-cyan');
  assert.equal(pattern.getAttribute('id'), 'dl-lb-bw-dots');
  assert.equal(marker.getAttribute('id'), 'dl-lb-bw-arr-cyan');
  assert.equal(bg.getAttribute('fill'), 'url(#dl-lb-bw-dots)');
  assert.equal(wire.getAttribute('marker-end'), 'url(#dl-lb-bw-arr-cyan)');
  assert.equal(wire.getAttribute('marker-start'), 'url(#external-unchanged)');
  assert.equal(useEl.getAttribute('href'), '#dl-lb-bw-dots');
  assert.equal(useEl.getAttribute('xlink:href'), '#dl-lb-bw-arr-cyan');
});

test('parseViewBoxSize parses valid viewBox strings and rejects invalid ones', () => {
  assert.deepEqual(parseViewBoxSize('0 0 780 380'), { width: 780, height: 380 });
  assert.deepEqual(parseViewBoxSize('0, 0, 640.5, 320.25'), { width: 640.5, height: 320.25 });
  assert.equal(parseViewBoxSize(null), null);
  assert.equal(parseViewBoxSize('0 0 0 100'), null);
  assert.equal(parseViewBoxSize('bad'), null);
});
