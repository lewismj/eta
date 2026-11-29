/**
 * Shared TSL building blocks for chart layers.
 *
 * All marks are drawn in pixel space (orthographic camera over the canvas in
 * CSS pixels, y up). Data -> pixel mapping uses the engine's animated domain.
 */

import * as THREE from 'three/webgpu';
import { Discard, If, mix, or, uniform, vec2 } from 'three/tsl';

// TSL node types are deeply generic; layers treat nodes structurally.
// eslint-disable-next-line @typescript-eslint/no-explicit-any
export type N = any;

/** Uniforms every layer reads. Owned by the engine. */
export interface FrameUniforms {
  /** Eased data-transition time (positions, opacity, selection). */
  uT: N;
  /** Eased domain-transition time (zoom/pan and rescaling). */
  uDomT: N;
  uDomFrom: N;
  uDomTo: N;
  /** Plot rectangle in pixels: (left, bottom, width, height). */
  uRect: N;
}

export function makeFrameUniforms(): FrameUniforms {
  return {
    uT: uniform(1),
    uDomT: uniform(1),
    uDomFrom: uniform(new THREE.Vector4(0, 1, 0, 1)),
    uDomTo: uniform(new THREE.Vector4(0, 1, 0, 1)),
    uRect: uniform(new THREE.Vector4(0, 0, 1, 1)),
  };
}

/** Map a data-space vec2 node to pixels with the current animated domain. */
export function dataToPixel(u: FrameUniforms, p: N): N {
  const dom = mix(u.uDomFrom, u.uDomTo, u.uDomT);
  const nx = p.x.sub(dom.x).div(dom.y.sub(dom.x));
  const ny = p.y.sub(dom.z).div(dom.w.sub(dom.z));
  return vec2(u.uRect.x.add(nx.mul(u.uRect.z)), u.uRect.y.add(ny.mul(u.uRect.w)));
}

/**
 * Discard fragments outside the plot rectangle (`pixel` is a varying holding
 * the fragment's pixel position). Used instead of the scissor test, whose y
 * origin differs between the WebGPU and WebGL backends.
 */
export function clipToRect(u: FrameUniforms, pixel: N, pad = 0): void {
  const r = u.uRect;
  If(
    or(
      or(pixel.x.lessThan(r.x.sub(pad)), pixel.x.greaterThan(r.x.add(r.z).add(pad))),
      or(pixel.y.lessThan(r.y.sub(pad)), pixel.y.greaterThan(r.y.add(r.w).add(pad))),
    ),
    () => {
      Discard();
    },
  );
}

/**
 * A colour passed through to the screen unchanged. Plot rendering outputs
 * without colour-space conversion (see PlotEngine), so blending happens on
 * display values exactly like CSS: an 18% fill looks like 18%, and a hex
 * from the palette appears as that hex.
 */
export function rawColor(hex: string): THREE.Color {
  const c = new THREE.Color();
  const h = hex.trim().replace('#', '');
  const full = h.length === 3 ? h.split('').map((x) => x + x).join('') : h;
  const n = parseInt(full.slice(0, 6), 16);
  if (Number.isNaN(n)) return c.setRGB(0, 0, 0, THREE.LinearSRGBColorSpace);
  return c.setRGB(((n >> 16) & 255) / 255, ((n >> 8) & 255) / 255, (n & 255) / 255, THREE.LinearSRGBColorSpace);
}

export function cssColor(name: string, fallback: string): THREE.Color {
  if (typeof document === 'undefined') return rawColor(fallback);
  const v = getComputedStyle(document.documentElement).getPropertyValue(name).trim();
  return rawColor(v.startsWith('#') ? v : fallback);
}

/**
 * A transparent, depth-free basic node material (2D overlay drawing).
 * Premultiplied alpha keeps translucent marks correct on the transparent
 * canvas (otherwise they brighten, e.g. a blue band turns cyan on light).
 * three only switches the blend function for this flag, so every layer's
 * colorNode must return colour * alpha itself.
 */
export function flatMaterial(): THREE.MeshBasicNodeMaterial {
  const m = new THREE.MeshBasicNodeMaterial();
  m.transparent = true;
  m.premultipliedAlpha = true;
  m.depthWrite = false;
  m.depthTest = false;
  return m;
}

/** Instanced unit quad (positions in [-0.5, 0.5], uv in [0, 1]). */
export function quadGeometry(): THREE.InstancedBufferGeometry {
  const quad = new THREE.PlaneGeometry(1, 1);
  const g = new THREE.InstancedBufferGeometry();
  g.setIndex(quad.getIndex());
  g.setAttribute('position', quad.getAttribute('position'));
  g.setAttribute('uv', quad.getAttribute('uv'));
  g.instanceCount = 0;
  return g;
}

/**
 * Grow every buffer to `count` instances. When any had to reallocate, move
 * `mesh` onto a fresh geometry with the same attributes and return it: the
 * renderer caches GPU buffers per geometry once drawn and does not pick up a
 * replaced attribute, so a mark that grows past its first capacity (e.g. a
 * line extended by a timer) would keep drawing from the old, smaller buffer.
 * Returns null when nothing grew.
 */
export function growInstances(
  mesh: THREE.Mesh,
  buffers: InstanceBuffer[],
  count: number,
): THREE.InstancedBufferGeometry | null {
  let grew = false;
  for (const b of buffers) grew = b.ensure(count) || grew;
  if (!grew) return null;
  const old = mesh.geometry as THREE.InstancedBufferGeometry;
  const g = new THREE.InstancedBufferGeometry();
  g.setIndex(old.getIndex());
  for (const name of Object.keys(old.attributes)) g.setAttribute(name, old.getAttribute(name));
  g.instanceCount = old.instanceCount;
  for (const b of buffers) b.geometry = g;
  mesh.geometry = g;
  old.dispose();
  return g;
}

/** Growable typed attribute storage for instanced layers. */
export class InstanceBuffer {
  data: Float32Array;
  constructor(
    public geometry: THREE.InstancedBufferGeometry,
    readonly name: string,
    readonly itemSize: number,
    capacity = 64,
  ) {
    this.data = new Float32Array(capacity * itemSize);
    this.attach();
  }

  /** Make room for `count` instances; true when the storage was reallocated. */
  ensure(count: number): boolean {
    if (count * this.itemSize <= this.data.length) return false;
    let cap = Math.max(64, this.data.length / this.itemSize);
    while (cap < count) cap *= 2;
    const next = new Float32Array(cap * this.itemSize);
    next.set(this.data);
    this.data = next;
    this.attach();
    return true;
  }

  dirty(): void {
    (this.geometry.getAttribute(this.name) as THREE.InstancedBufferAttribute).needsUpdate = true;
  }

  private attach(): void {
    this.geometry.setAttribute(this.name, new THREE.InstancedBufferAttribute(this.data, this.itemSize));
  }
}
