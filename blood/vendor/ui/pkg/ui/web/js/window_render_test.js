// Zero-dependency regression suite for `window.js`, `render.js`, `trap.js`, `editor.js`, and `host.js`.
// Run directly with `bun pkg/ui/web/js/window_render_test.js` or `node pkg/ui/web/js/window_render_test.js`
// (also imported by `tools/ui-preview/replay.js`).
import assert from 'node:assert/strict'
import {
  ABI_VERSION, FLAG_RING, FLAG_ANIMATING, FLAG_HAS_DEADLINE, FLAG_QUIT, FLAG_HAS_FOCUS_VALUE, FLAG_MODAL, SURFACE_VISIBLE, SURFACE_OVERLAY,
  CTRL_OVERLAY, ROLE, EV, A11Y, A11Y_FLAG, A11Y_ACT, SURFACE, HEADER, STRIDE, QUAD, QUAD_KIND, QUAD_OVERLAY,
  QUAD_CLIP_INDEX, QUAD_FIELD_MARK, QUAD_OVERLAY_BAND_SHIFT, STROKE, STROKE_KIND, CAP_ROUND, CAP_DASH,
  RUN, RUN_BANDED, RUN_CLIP_INDEX, RUN_OVERLAY, NO_CLIP, CLIP, EDIT_OP,
} from './abi.js'
import { openWindow } from './window.js'
import { decodeHalf, drawQuads2d, hasOverlayQuads, isSuppressedQuad, labels, readRuns, partitionQuads, renderer } from './render.js'
import { decodeTrap, formatTrap } from './trap.js'
import { bindEditor } from './editor.js'
import { MAX_TIMEOUT_MS, clampTimeoutMs, ensureOverlayCanvases, ensureHostStyle, ensureLiveRegions, createAnnouncer, semantics, start } from './host.js'

function makeFakeWasm(overrides = {}) {
  const memory = new WebAssembly.Memory({ initial: 4 })
  let bump = 256
  const calls = { ctors: 0, allocs: [], frees: [], steps: [], edits: [] }
  let failNextAlloc = false
  const headerState = {
    abi: ABI_VERSION,
    flags: 0,
    quads: 0,
    textBytes: 0,
    surfaces: 0,
    deadlineNs: 0n,
    focus: 0n,
    focusRev: 0n,
    focusValueAt: 0,
    focusValueLen: 0,
  }
  const exports = {
    memory,
    __wasm_call_ctors() { calls.ctors++ },
    open_surface() { return 1n },
    close_surface() { return 1 },
    blood_alloc(len) {
      calls.allocs.push(len)
      if (failNextAlloc) { failNextAlloc = false; return 0 }
      const ptr = (bump + 15) & ~15
      if (ptr + len > memory.buffer.byteLength) return 0
      bump = ptr + len
      return ptr
    },
    blood_free(ptr, len) { calls.frees.push([ptr, len]) },
    step_surface(handle, nowNs, kind, mods, a, b, headerPtr) {
      calls.steps.push({ handle, nowNs, kind, mods, a, b })
      const dv = new DataView(memory.buffer, headerPtr, 128)
      new Uint8Array(memory.buffer, headerPtr, 128).fill(0)
      dv.setUint32(HEADER.abi, headerState.abi, true)
      dv.setUint32(HEADER.flags, headerState.flags, true)
      dv.setUint32(HEADER.quads, headerState.quads, true)
      dv.setUint32(HEADER.textBytes, headerState.textBytes, true)
      dv.setUint32(HEADER.surfaces, headerState.surfaces, true)
      dv.setBigUint64(HEADER.deadlineNs, headerState.deadlineNs, true)
      dv.setBigUint64(HEADER.focus, headerState.focus, true)
      dv.setBigUint64(HEADER.focusRev, headerState.focusRev, true)
      dv.setUint32(HEADER.focusValueAt, headerState.focusValueAt, true)
      dv.setUint32(HEADER.focusValueLen, headerState.focusValueLen, true)
      return 1
    },
    edit_surface(handle, id, nowNs, basis, cmd, anchor, caret, ptr, len) {
      const text = new TextDecoder().decode(new Uint8Array(memory.buffer, ptr, len))
      calls.edits.push({ handle, id, nowNs, basis, cmd, anchor, caret, text })
      return 1
    },
    read_surface_quads(_h, ptr, cap) {
      new Uint8Array(memory.buffer, ptr, headerState.quads * STRIDE.quad).fill(0x5a)
      return Math.min(headerState.quads, cap)
    },
    read_surface_tris: () => 0,
    read_surface_icons: () => 0,
    read_surface_runs: () => 0,
    read_surface_glyphs: () => 0,
    read_surface_strokes: () => 0,
    read_surface_images: () => 0,
    read_surface_clips: () => 0,
    read_surface_text: () => 0,
    read_surface_controls: () => 0,
    read_surface_names: () => 0,
    read_surface_surfaces: () => 0,
    ...overrides,
  }
  return {
    memory,
    exports,
    calls,
    headerState,
    setFailNextAlloc() { failNextAlloc = true },
  }
}

async function withMockWasm(exports, fn) {
  const origInst = WebAssembly.instantiate
  const origImports = WebAssembly.Module.imports
  WebAssembly.instantiate = async () => ({ module: {}, instance: { exports } })
  WebAssembly.Module.imports = () => []
  try {
    return await fn()
  } finally {
    WebAssembly.instantiate = origInst
    WebAssembly.Module.imports = origImports
  }
}

async function withGpuTextureUsage(fn) {
  const orig = globalThis.GPUTextureUsage
  globalThis.GPUTextureUsage = { TEXTURE_BINDING: 4, RENDER_ATTACHMENT: 16 }
  try {
    return await fn()
  } finally {
    if (orig === undefined) delete globalThis.GPUTextureUsage
    else globalThis.GPUTextureUsage = orig
  }
}

// 1. Optional __wasm_call_ctors, now clamping, dead semantics, FLAG_QUIT, focusRev, basis.
{
  const fake = makeFakeWasm()
  delete fake.exports.__wasm_call_ctors
  await withMockWasm(fake.exports, async () => {
    const win = await openWindow(new Uint8Array(0), 200, 100, true)
    assert.equal(fake.calls.ctors, 0)
    assert.equal(win.dead, false)

    for (const bad of [NaN, Infinity, -Infinity, -1, -1e9, 0]) {
      const f = win.step(bad)
      assert.equal(f.quit, false)
      assert.equal(win.dead, false)
    }
    assert.deepEqual(fake.calls.steps.map(s => s.nowNs), [0n, 0n, 0n, 0n, 0n, 0n])

    // Finite timestamps convert accurately; huge finite values saturate at u64::MAX.
    win.step(12.5)
    assert.equal(fake.calls.steps.at(-1).nowNs, 12_500_000n)
    win.step(1e20)
    assert.equal(fake.calls.steps.at(-1).nowNs, 0xffffffffffffffffn)

    // Invalid edit basis throws RangeError without poisoning `dead = true`.
    assert.throws(() => win.edit(1, 7n, EDIT_OP.type, 0, 0, 'x', -1n), RangeError)
    assert.equal(win.dead, false)

    // focusRev flows from header and defaults into edit basis.
    fake.headerState.focus = 7n
    fake.headerState.focusRev = 42n
    const focused = win.step(20)
    assert.equal(focused.focus, 7n)
    assert.equal(focused.focusRev, 42n)
    assert.equal(win.edit(NaN, 7n, EDIT_OP.commit, 0, 0, 'ok'), true)
    assert.deepEqual(fake.calls.edits.at(-1), {
      handle: 1n, id: 7n, nowNs: 0n, basis: 42n, cmd: EDIT_OP.commit, anchor: 0, caret: 0, text: 'ok',
    })

    // FLAG_QUIT propagates as frame.quit = true and idle wakeup without poisoning dead.
    fake.headerState.flags = FLAG_QUIT
    const q = win.step(30)
    assert.equal(q.quit, true)
    assert.deepEqual(q.wakeup, { kind: 'idle' })
    assert.equal(win.dead, false)
    win.close()
    assert.equal(win.dead, true)
  })
}

// 2. ensurePlane 32-bit overflow throws RangeError without calling blood_alloc or setting dead.
{
  const fake = makeFakeWasm()
  await withMockWasm(fake.exports, async () => {
    const win = await openWindow(new Uint8Array(0), 200, 100, true)
    const allocsBefore = fake.calls.allocs.length
    fake.headerState.quads = 0x10000000 // 268M * 80 > 0x7fffffff
    assert.throws(() => win.step(1), RangeError)
    assert.equal(fake.calls.allocs.length, allocsBefore)
    assert.equal(win.dead, false)

    // Failed blood_alloc (returns 0) leaves cap unset (0) and does not poison dead.
    fake.headerState.quads = 2
    fake.setFailNextAlloc()
    assert.throws(() => win.step(2), /Wasm allocation failed/)
    assert.equal(win.dead, false)
    // Subsequent step succeeds by allocating fresh plane (proving cap stayed 0).
    const allocsAfterFail = fake.calls.allocs.length
    const f = win.step(3)
    assert.equal(f.count, 2)
    assert.equal(fake.calls.allocs.length, allocsAfterFail + 1)
    win.close()
  })
}

// 3. pull validates readFn returned count (short copy, 0, and > cap never expose stale heap).
{
  let mode = 'short'
  const fake = makeFakeWasm({
    read_surface_quads(_h, ptr, cap) {
      new Uint8Array(fake.memory.buffer, ptr, cap * STRIDE.quad).fill(0xee)
      if (mode === 'short') {
        new Uint8Array(fake.memory.buffer, ptr, 2 * STRIDE.quad).fill(0x11)
        return 2
      }
      if (mode === 'zero') return 0
      if (mode === 'overcap') return cap + 10
      return 4
    },
  })
  await withMockWasm(fake.exports, async () => {
    const win = await openWindow(new Uint8Array(0), 200, 100, true)
    fake.headerState.quads = 5
    const fShort = win.step(1)
    assert.equal(fShort.count, 2)
    assert.equal(fShort.quads.byteLength, 2 * STRIDE.quad)
    assert.ok(fShort.quads.every(b => b === 0x11))

    mode = 'zero'
    const fZero = win.step(2)
    assert.equal(fZero.count, 0)
    assert.equal(fZero.quads.byteLength, 0)

    mode = 'overcap'
    const fOver = win.step(3)
    assert.equal(fOver.count, 0)
    assert.equal(fOver.quads.byteLength, 0)

    // Actual Wasm RuntimeError DOES mark dead = true.
    fake.exports.step_surface = () => { throw new WebAssembly.RuntimeError('unreachable') }
    assert.throws(() => win.step(4), /unreachable/)
    assert.equal(win.dead, true)
  })
}

// 4. host.js setTimeout clamp.
assert.equal(clampTimeoutMs(-50), 0)
assert.equal(clampTimeoutMs(0), 0)
assert.equal(clampTimeoutMs(NaN), 0)
assert.equal(clampTimeoutMs(1.2), 2)
assert.equal(clampTimeoutMs(MAX_TIMEOUT_MS), MAX_TIMEOUT_MS)
assert.equal(clampTimeoutMs(MAX_TIMEOUT_MS + 99999), MAX_TIMEOUT_MS)
assert.equal(clampTimeoutMs(Infinity), MAX_TIMEOUT_MS)
assert.equal(clampTimeoutMs(-Infinity), 0)

// 5. decodeHalf IEEE 754 binary16 including subnormals, ±Inf, and NaN.
assert.equal(decodeHalf(0x0000), 0)
assert.equal(decodeHalf(0x3c00), 1)
assert.equal(decodeHalf(0xbc00), -1)
assert.equal(decodeHalf(0x3800), 0.5)
assert.equal(decodeHalf(0x7bff), 65504)
assert.equal(decodeHalf(0x0001), 2 ** -24)
assert.equal(decodeHalf(0x7c00), Infinity)
assert.equal(decodeHalf(0xfc00), -Infinity)
assert.ok(Number.isNaN(decodeHalf(0x7e00)))
assert.ok(Number.isNaN(decodeHalf(0xffff)))

// 6. Canvas 2D fallback: overlay draw order, horizontal gradient, no glass/glow drop shadows,
//    clear-fill and border shadow isolation, and safe clamped f16 Inf/NaN colors.
function encodeHalf(v) {
  if (Number.isNaN(v)) return 0x7e00
  if (v === Infinity) return 0x7c00
  if (v === -Infinity) return 0xfc00
  if (v === 0) return Object.is(v, -0) ? 0x8000 : 0
  const sign = v < 0 ? 0x8000 : 0
  v = Math.abs(v)
  const exp = Math.floor(Math.log2(v))
  if (exp < -14) return sign | Math.round(v * 2 ** 24)
  if (exp > 15) return sign | 0x7c00
  return sign | ((exp + 15) << 10) | (Math.round(v * 2 ** (10 - exp)) - 1024)
}

function writeQuad(buf, idx, opts) {
  const p = idx * STRIDE.quad
  const dv = new DataView(buf, p, STRIDE.quad)
  const [x, y, w, h] = opts.rect
  dv.setFloat32(QUAD.rect, x, true)
  dv.setFloat32(QUAD.rect + 4, y, true)
  dv.setFloat32(QUAD.rect + 8, w, true)
  dv.setFloat32(QUAD.rect + 12, h, true)
  if (opts.clip) {
    for (let i = 0; i < 4; i++) dv.setFloat32(QUAD.clip + i * 4, opts.clip[i], true)
  }
  dv.setUint32(QUAD.kind, opts.kind ?? QUAD_KIND.rect, true)
  dv.setUint32(QUAD.flags, opts.flags ?? 0, true)
  const put4 = (off, arr) => {
    for (let i = 0; i < 4; i++) dv.setUint16(off + i * 2, typeof arr[i] === 'number' && opts.rawHalf ? arr[i] : encodeHalf(arr[i] ?? 0), true)
  }
  put4(QUAD.radii, opts.radii ?? [0, 0, 0, 0])
  put4(QUAD.border, opts.border ?? [0, 0, 0, 0])
  put4(QUAD.fill, opts.fill ?? [1, 1, 1, 1])
  put4(QUAD.secondInk, opts.secondInk ?? [0, 0, 0, 0])
  put4(QUAD.shadow, opts.shadow ?? [0, 0, 0, 0])
}

function makeFakeCtx() {
  const ops = []
  const clips = []
  const clears = []
  const transforms = []
  const stack = []
  let ctm = [1, 0, 0, 1, 0, 0]
  let activeClips = []
  let saves = 0
  let restores = 0
  const ctx = {
    fillStyle: '',
    strokeStyle: '',
    lineWidth: 0,
    globalAlpha: 1,
    globalCompositeOperation: 'source-over',
    shadowColor: 'transparent',
    shadowBlur: 0,
    shadowOffsetX: 0,
    shadowOffsetY: 0,
    filter: 'none',
    lineDash: [],
    textBaseline: '',
    textAlign: '',
    font: '',
    setLineDash(dash) { ctx.lineDash = [...dash] },
    setTransform(a = 1, b = 0, c = 0, d = 1, e = 0, f = 0) {
      ctm = [a, b, c, d, e, f]
    },
    translate(x, y) {
      transforms.push(['translate', x, y])
      ctm = [
        ctm[0], ctm[1], ctm[2], ctm[3],
        ctm[4] + x * ctm[0] + y * ctm[2],
        ctm[5] + x * ctm[1] + y * ctm[3],
      ]
    },
    scale(sx, sy) {
      transforms.push(['scale', sx, sy])
      ctm = [ctm[0] * sx, ctm[1] * sx, ctm[2] * sy, ctm[3] * sy, ctm[4], ctm[5]]
    },
    clearRect(x, y, w, h) { clears.push([x, y, w, h]) },
    beginPath() { ctx._path = null },
    rect(x, y, w, h) { ctx._path = { kind: 'rect', rect: [x, y, w, h], radii: null } },
    clip() {
      if (ctx._path) {
        clips.push(ctx._path)
        activeClips.push(ctx._path)
      }
    },
    save() {
      saves++
      stack.push({
        state: {
          globalAlpha: ctx.globalAlpha,
          globalCompositeOperation: ctx.globalCompositeOperation,
          shadowColor: ctx.shadowColor,
          shadowBlur: ctx.shadowBlur,
          shadowOffsetX: ctx.shadowOffsetX,
          shadowOffsetY: ctx.shadowOffsetY,
          filter: ctx.filter,
          lineDash: [...ctx.lineDash],
        },
        ctm: [...ctm],
        activeClips: [...activeClips],
      })
    },
    restore() {
      restores++
      const top = stack.pop()
      if (top) {
        Object.assign(ctx, top.state)
        ctm = top.ctm
        activeClips = top.activeClips
      }
    },
    createLinearGradient(x0, y0, x1, y1) {
      const stops = []
      return { x0, y0, x1, y1, stops, addColorStop(t, c) { stops.push([t, c]) } }
    },
    roundRect(x, y, w, h, radii) {
      ctx._lastRect = [x, y, w, h]
      ctx._path = { kind: 'roundRect', rect: [x, y, w, h], radii: radii ? [...radii] : null }
    },
    fill() {
      ops.push({
        op: 'fill',
        x: ctx._lastRect[0],
        fillStyle: ctx.fillStyle,
        globalAlpha: ctx.globalAlpha,
        globalCompositeOperation: ctx.globalCompositeOperation,
        shadowBlur: ctx.shadowBlur,
        shadowColor: ctx.shadowColor,
        shadowOffsetX: ctx.shadowOffsetX,
        shadowOffsetY: ctx.shadowOffsetY,
        filter: ctx.filter,
        lineDash: [...ctx.lineDash],
      })
    },
    stroke() {
      ops.push({
        op: 'stroke',
        x: ctx._lastRect[0],
        strokeStyle: ctx.strokeStyle,
        globalAlpha: ctx.globalAlpha,
        globalCompositeOperation: ctx.globalCompositeOperation,
        shadowBlur: ctx.shadowBlur,
        shadowColor: ctx.shadowColor,
        shadowOffsetX: ctx.shadowOffsetX,
        shadowOffsetY: ctx.shadowOffsetY,
        filter: ctx.filter,
        lineDash: [...ctx.lineDash],
      })
    },
    fillText(...args) {
      const [text, x, y] = args
      ops.push({
        op: 'text', text, x, y,
        argCount: args.length,
        ctm: [...ctm],
        activeClips: [...activeClips],
        globalAlpha: ctx.globalAlpha,
        globalCompositeOperation: ctx.globalCompositeOperation,
        shadowBlur: ctx.shadowBlur,
        shadowColor: ctx.shadowColor,
        shadowOffsetX: ctx.shadowOffsetX,
        shadowOffsetY: ctx.shadowOffsetY,
        filter: ctx.filter,
        lineDash: [...ctx.lineDash],
      })
    },
  }
  return {
    ctx, ops, clips, clears, transforms,
    get ctm() { return [...ctm] },
    get activeClips() { return [...activeClips] },
    get saves() { return saves },
    get restores() { return restores },
  }
}

const RESET_PAINT_STATE = {
  globalAlpha: 1,
  globalCompositeOperation: 'source-over',
  shadowColor: 'rgba(0,0,0,0)',
  shadowBlur: 0,
  shadowOffsetX: 0,
  shadowOffsetY: 0,
  filter: 'none',
  lineDash: [],
}

function dirtyPaintState(ctx) {
  ctx.globalAlpha = 0.1
  ctx.globalCompositeOperation = 'destination-out'
  ctx.shadowColor = 'rgba(255,0,0,1)'
  ctx.shadowBlur = 7
  ctx.shadowOffsetX = 2
  ctx.shadowOffsetY = 3
  ctx.filter = 'blur(4px)'
  ctx.setLineDash([3, 1])
}

function assertResetPaint(state) {
  assert.equal(state.globalAlpha, RESET_PAINT_STATE.globalAlpha)
  assert.equal(state.globalCompositeOperation, RESET_PAINT_STATE.globalCompositeOperation)
  assert.equal(state.shadowColor, RESET_PAINT_STATE.shadowColor)
  assert.equal(state.shadowBlur, RESET_PAINT_STATE.shadowBlur)
  assert.equal(state.shadowOffsetX, RESET_PAINT_STATE.shadowOffsetX)
  assert.equal(state.shadowOffsetY, RESET_PAINT_STATE.shadowOffsetY)
  assert.equal(state.filter, RESET_PAINT_STATE.filter)
  assert.deepEqual(state.lineDash, RESET_PAINT_STATE.lineDash)
}

function assertRestoredPaint(ctx) {
  assert.equal(ctx.globalAlpha, 0.1)
  assert.equal(ctx.globalCompositeOperation, 'destination-out')
  assert.equal(ctx.shadowColor, 'rgba(255,0,0,1)')
  assert.equal(ctx.shadowBlur, 7)
  assert.equal(ctx.shadowOffsetX, 2)
  assert.equal(ctx.shadowOffsetY, 3)
  assert.equal(ctx.filter, 'blur(4px)')
  assert.deepEqual(ctx.lineDash, [3, 1])
}

{
  // Interleaved quads: overlay(x=10), base(x=20), overlay(x=30), base(x=40)
  const buf = new ArrayBuffer(4 * STRIDE.quad)
  writeQuad(buf, 0, { rect: [10, 0, 10, 10], flags: QUAD_OVERLAY })
  writeQuad(buf, 1, { rect: [20, 0, 10, 10], flags: 0 })
  writeQuad(buf, 2, { rect: [30, 0, 10, 10], flags: QUAD_OVERLAY })
  writeQuad(buf, 3, { rect: [40, 0, 10, 10], flags: 0 })
  const quads = new Uint8Array(buf)
  assert.deepEqual(partitionQuads(quads, 4), { baseCount: 2, overlayCount: 2, ordered: false })

  const { ctx, ops } = makeFakeCtx()
  drawQuads2d(ctx, { quads, count: 4, clips: null, clipCount: 0 }, 100, 100, 1)
  assert.deepEqual(ops.map(o => o.x), [20, 40, 10, 30])

  // Unordered multi-band base/overlay quads follow the shared scanQuads/buildQuadBuckets stable
  // ascending-band order, and an out-of-range indexed clip quad is dropped like WebGPU.
  const bandShift = QUAD_OVERLAY_BAND_SHIFT
  const multiBuf = new ArrayBuffer(8 * STRIDE.quad)
  writeQuad(multiBuf, 0, { rect: [20, 0, 10, 10], flags: 2 << bandShift })
  writeQuad(multiBuf, 1, { rect: [60, 0, 10, 10], flags: QUAD_OVERLAY | (1 << bandShift) | QUAD_CLIP_INDEX })
  writeQuad(multiBuf, 2, { rect: [10, 0, 10, 10], flags: 1 << bandShift })
  writeQuad(multiBuf, 3, { rect: [30, 0, 10, 10], flags: 2 << bandShift })
  writeQuad(multiBuf, 4, { rect: [70, 0, 10, 10], flags: QUAD_OVERLAY | (1 << bandShift) })
  writeQuad(multiBuf, 5, { rect: [40, 0, 10, 10], flags: (1 << bandShift) | QUAD_CLIP_INDEX | (1 << 16) })
  writeQuad(multiBuf, 6, { rect: [80, 0, 10, 10], flags: QUAD_OVERLAY | (2 << bandShift) })
  writeQuad(multiBuf, 7, { rect: [5, 0, 10, 10], flags: 0 })
  const multi = new Uint8Array(multiBuf)
  const clipBuf = new ArrayBuffer(STRIDE.clip)
  const cdv = new DataView(clipBuf)
  cdv.setFloat32(CLIP.rect, 1, true)
  cdv.setFloat32(CLIP.rect + 4, 2, true)
  cdv.setFloat32(CLIP.rect + 8, 100, true)
  cdv.setFloat32(CLIP.rect + 12, 100, true)
  const multiClips = new Uint8Array(clipBuf)
  {
    const q = makeFakeCtx()
    drawQuads2d(q.ctx, { quads: multi, count: 8, clips: multiClips, clipCount: 1 }, 200, 100, 1)
    assert.deepEqual(q.ops.map(o => o.x), [5, 10, 20, 30, 60, 70, 80])
    assert.deepEqual(q.clips, [{ kind: 'rect', rect: [1, 2, 100, 100], radii: null }])
  }
  {
    const q = makeFakeCtx()
    drawQuads2d(q.ctx, { quads: multi, count: 8, clips: multiClips, clipCount: 1 }, 200, 100, 1, 'all', true, 2)
    assert.deepEqual(q.ops.map(o => o.x), [20, 30, 80])
    assert.deepEqual(q.clips, [])
  }
  {
    const q = makeFakeCtx()
    drawQuads2d(q.ctx, { quads: multi, count: 8, clips: multiClips, clipCount: 1 }, 200, 100, 1, 'overlay', true, 1)
    assert.deepEqual(q.ops.map(o => o.x), [60, 70])
  }
  {
    const q = makeFakeCtx()
    drawQuads2d(q.ctx, { quads: multi, count: 8, clips: multiClips, clipCount: 1 }, 200, 100, 1, 'all', true, 1)
    assert.deepEqual(q.ops.map(o => o.x), [10, 60, 70])
    assert.ok(!q.ops.some(o => o.x === 40), 'out-of-range indexed clip quad in base band 1 is dropped')
  }
}

{
  // Horizontal gradient, glass/glow shadow suppression, and rect shadow isolation from stroke.
  const buf = new ArrayBuffer(4 * STRIDE.quad)
  writeQuad(buf, 0, {
    rect: [0, 0, 80, 20],
    kind: QUAD_KIND.gradient,
    fill: [1, 0, 0, 1],
    secondInk: [0, 0, 1, 1],
    shadow: [0, 0, 0, 0], // vertical = 0 -> horizontal
    border: [1, 0, 0, 0],
  })
  writeQuad(buf, 1, {
    rect: [100, 0, 20, 20],
    kind: QUAD_KIND.glass,
    shadow: [1, 0.5, 0.5, 1], // sheen/corner/wash must NOT become drop shadow
  })
  writeQuad(buf, 2, {
    rect: [130, 0, 20, 20],
    kind: QUAD_KIND.glow,
    shadow: [0.45, 0, 0, 1], // sigma must NOT become drop shadow
  })
  writeQuad(buf, 3, {
    rect: [160, 0, 40, 20],
    kind: QUAD_KIND.rect,
    border: [2, 0, 0, 0],
    secondInk: [0, 1, 0, 1],
    shadow: [8, 4, 0, 0.5],
  })
  const { ctx, ops } = makeFakeCtx()
  drawQuads2d(ctx, { quads: new Uint8Array(buf), count: 4, clips: null, clipCount: 0 }, 220, 40, 2)
  assert.equal(ops[0].fillStyle.x0, 0)
  assert.equal(ops[0].fillStyle.x1, 80)
  assert.equal(ops[0].fillStyle.y0, 0)
  assert.equal(ops[0].fillStyle.y1, 0)
  assert.equal(ops[1].shadowBlur, 0) // glass
  assert.equal(ops[2].shadowBlur, 0) // glow
  assert.equal(ops[3].op, 'fill')
  assert.equal(ops[3].shadowBlur, 16) // rect shadow scaled by 2
  assert.equal(ops[4].op, 'stroke')
  assert.equal(ops[4].shadowBlur, 0) // stroke must NOT inherit rect shadow
  assert.equal(ops[4].shadowColor, 'rgba(0,0,0,0)')
  assert.equal(ops[4].shadowOffsetY, 0)
}

{
  // Transparent Canvas 2D gradient stops inherit the sibling stop's straight sRGB so
  // non-premultiplied interpolation does not fade through black/grey.
  const cases = [
    // [fill, secondInk, vertical, expectedStops]
    [[1, 1, 1, 1], [0, 0, 0, 0], 0, [[0, 'rgba(255,255,255,1)'], [1, 'rgba(255,255,255,0)']]],
    [[0, 0, 0, 0], [1, 0, 0, 1], 1, [[0, 'rgba(255,0,0,0)'], [1, 'rgba(255,0,0,1)']]],
    // Premultiplied linear semi-transparent stop unpremultiplies before copying RGB.
    [[0.5, 0, 0, 0.5], [0, 0, 0, 0], 0, [[0, 'rgba(255,0,0,0.5)'], [1, 'rgba(255,0,0,0)']]],
    // Non-positive and non-finite alphas (-0, negative, NaN, +Infinity) count as transparent.
    [[0, 1, 0, 1], [0, 0, 0, -0], 0, [[0, 'rgba(0,255,0,1)'], [1, 'rgba(0,255,0,0)']]],
    [[0, 0, 0, -0.5], [0, 0, 1, 1], 0, [[0, 'rgba(0,0,255,0)'], [1, 'rgba(0,0,255,1)']]],
    [[1, 1, 0, 1], [0, 0, 0, NaN], 0, [[0, 'rgba(255,255,0,1)'], [1, 'rgba(255,255,0,0)']]],
    [[0, 0, 0, Infinity], [0, 1, 1, 1], 0, [[0, 'rgba(0,255,255,0)'], [1, 'rgba(0,255,255,1)']]],
    // Both transparent stays transparent; both visible stay distinct.
    [[0, 0, 0, 0], [0, 0, 0, 0], 0, [[0, 'transparent'], [1, 'transparent']]],
    [[1, 0, 0, 1], [0, 0, 1, 1], 0, [[0, 'rgba(255,0,0,1)'], [1, 'rgba(0,0,255,1)']]],
  ]
  const buf = new ArrayBuffer((cases.length + 1) * STRIDE.quad)
  cases.forEach(([fill, secondInk, vertical], i) => {
    writeQuad(buf, i, {
      rect: [0, i * 10, 40, 10],
      kind: QUAD_KIND.gradient,
      fill,
      secondInk,
      shadow: [vertical, 0, 0, 0],
    })
  })
  // Solid transparent rect fill and border still emit 'transparent'.
  writeQuad(buf, cases.length, {
    rect: [0, cases.length * 10, 40, 10],
    kind: QUAD_KIND.rect,
    fill: [0, 0, 0, 0],
    secondInk: [0, 0, 0, 0],
    border: [1, 0, 0, 0],
  })
  const { ctx, ops } = makeFakeCtx()
  const frame = { quads: new Uint8Array(buf), count: cases.length + 1, clips: null, clipCount: 0 }
  drawQuads2d(ctx, frame, 40, 120, 1)
  cases.forEach(([, , , expected], i) => {
    assert.deepEqual(ops[i].fillStyle.stops, expected, `gradient case ${i}`)
  })
  assert.equal(ops[cases.length].fillStyle, 'transparent')
  assert.equal(ops[cases.length + 1].strokeStyle, 'transparent')
}

{
  // A clear fill casts its shadow offscreen without moving the visible stroke at fractional DPRs.
  const buf = new ArrayBuffer(STRIDE.quad)
  writeQuad(buf, 0, {
    rect: [20, 10, 40, 24],
    clip: [0, 0, 100, 80],
    radii: [4, 6, 8, 10],
    border: [1, 0, 0, 0],
    fill: [0, 0, 0, 0],
    secondInk: [0, 1, 0, 1],
    shadow: [8, 4, 0, 0.5],
  })
  for (const scale of [1.5, 2.25]) {
    const q = makeFakeCtx()
    drawQuads2d(q.ctx, { quads: new Uint8Array(buf), count: 1, clips: null, clipCount: 0 }, 100, 80, scale)
    assert.equal(q.ops.length, 2)
    assert.equal(q.ops[0].op, 'fill')
    const rx = q.ops[0].x
    assert.ok(rx + 40 < 0)
    assert.equal(rx + q.ops[0].shadowOffsetX / scale, 20)
    assert.equal(q.ops[0].fillStyle, '#000')
    assert.equal(q.ops[0].shadowColor, 'rgba(0,0,0,0.5)')
    assert.equal(q.ops[0].shadowBlur, 8 * scale)
    assert.equal(q.ops[0].shadowOffsetY, 4 * scale)
    assert.equal(q.ops[1].op, 'stroke')
    assert.equal(q.ops[1].x, 20)
    assert.equal(q.ops[1].shadowBlur, 0)
    assert.deepEqual(q.clips, [
      { kind: 'rect', rect: [0, 0, 100, 80], radii: null },
      { kind: 'roundRect', rect: [20, 10, 40, 24], radii: [4, 6, 8, 10] },
    ])
  }
}

{
  // Clear-shadow detection matches color(): exact zero, NaN, and Infinity are transparent.
  for (const [alpha, clear] of [[0, true], [0.0009, false], [0.0011, false], [NaN, true], [Infinity, true]]) {
    const buf = new ArrayBuffer(STRIDE.quad)
    writeQuad(buf, 0, {
      rect: [20, 10, 40, 24],
      fill: [0, 0, 0, alpha],
      shadow: [8, 4, 0, 0.5],
    })
    const q = makeFakeCtx()
    drawQuads2d(q.ctx, { quads: new Uint8Array(buf), count: 1, clips: null, clipCount: 0 }, 100, 80, 2)
    assert.equal(q.ops.length, 1)
    const fill = q.ops[0]
    assert.equal(fill.fillStyle, clear ? '#000' : `rgba(0,0,0,${decodeHalf(encodeHalf(alpha))})`)
    if (clear) {
      assert.ok(fill.x + 40 < 0)
      assert.equal(fill.x + fill.shadowOffsetX / 2, 20)
    } else {
      assert.equal(fill.x, 20)
      assert.equal(fill.shadowOffsetX, 0)
    }
  }
}

{
  // A clear-shadow caster that rounds back onscreen is skipped without moving its stroke.
  const buf = new ArrayBuffer(STRIDE.quad)
  writeQuad(buf, 0, {
    rect: [1e20, 10, 40, 24],
    border: [1, 0, 0, 0],
    fill: [0, 0, 0, 0],
    secondInk: [0, 1, 0, 1],
    shadow: [8, 4, 0, 0.5],
  })
  const q = makeFakeCtx()
  drawQuads2d(q.ctx, { quads: new Uint8Array(buf), count: 1, clips: null, clipCount: 0 }, 100, 80, 1.5)
  assert.equal(q.ops.length, 1)
  assert.equal(q.ops[0].op, 'stroke')
  assert.equal(q.ops[0].x, Math.fround(1e20))
  assert.equal(q.ops[0].shadowBlur, 0)
}

{
  // Dirty caller paint state never leaks into unshadowed drawQuads2d fill or labels fillText.
  const buf = new ArrayBuffer(STRIDE.quad)
  writeQuad(buf, 0, { rect: [0, 0, 10, 10], flags: 0 })
  const qc = makeFakeCtx()
  dirtyPaintState(qc.ctx)
  drawQuads2d(qc.ctx, { quads: new Uint8Array(buf), count: 1, clips: null, clipCount: 0 }, 20, 20, 1)
  assert.equal(qc.ops[0].op, 'fill')
  assertResetPaint(qc.ops[0])
  assertRestoredPaint(qc.ctx)

  const lc = makeFakeCtx()
  dirtyPaintState(lc.ctx)
  labels(lc.ctx, [{ text: 'A', face: 0, size: 12, align: 0, overlay: false, ink: '#fff', x: 0, y: 0, w: 20, h: 12, bounds: [0, 0, 20, 12], radii: null, band: 0 }], 20, 20, 1)
  assert.equal(lc.ops[0].op, 'text')
  assertResetPaint(lc.ops[0])
  assertRestoredPaint(lc.ctx)

  // Dirty paint state resets before stroke() on a bordered quad and is restored after.
  const bbuf = new ArrayBuffer(STRIDE.quad)
  writeQuad(bbuf, 0, {
    rect: [0, 0, 20, 20],
    border: [1, 0, 0, 0],
    fill: [0.2, 0.2, 0.2, 1],
    secondInk: [1, 1, 1, 0.8],
  })
  const bc = makeFakeCtx()
  dirtyPaintState(bc.ctx)
  drawQuads2d(bc.ctx, { quads: new Uint8Array(bbuf), count: 1, clips: null, clipCount: 0 }, 40, 40, 1)
  const stroke = bc.ops.find(o => o.op === 'stroke')
  assert.ok(stroke)
  assertResetPaint(stroke)
  assertRestoredPaint(bc.ctx)
}

{
  // f16 Inf/NaN/out-of-gamut colors never emit NaN/Infinity or out-of-range RGB.
  const buf = new ArrayBuffer(2 * STRIDE.quad)
  writeQuad(buf, 0, {
    rect: [0, 0, 10, 10],
    rawHalf: true,
    fill: [0x7c00, 0x7e00, 0xfc00, 0x3c00], // +Inf, NaN, -Inf, 1.0
    shadow: [0x7c00, 0x7e00, 0, 0x3c00],
  })
  writeQuad(buf, 1, {
    rect: [10, 0, 10, 10],
    rawHalf: true,
    fill: [0x3c00, 0x3c00, 0x3c00, 0x7e00], // NaN alpha
  })
  const { ctx, ops } = makeFakeCtx()
  drawQuads2d(ctx, { quads: new Uint8Array(buf), count: 2, clips: null, clipCount: 0 }, 50, 50, 1)
  assert.equal(ops[0].fillStyle, 'rgba(255,0,0,1)')
  assert.equal(ops[0].shadowBlur, 0)
  assert.equal(ops[1].fillStyle, 'transparent')
}

// 7. TextRun overlay bit decoded and painted after base runs.
{
  const enc = new TextEncoder().encode('ov1base1ov2base2')
  const buf = new ArrayBuffer(256 + 4 * STRIDE.run)
  new Uint8Array(buf, 0, enc.length).set(enc)
  const items = [
    ['ov1', 0, 3, RUN_OVERLAY | 1],
    ['base1', 3, 5, 0],
    ['ov2', 8, 3, RUN_OVERLAY | 2],
    ['base2', 11, 5, 0],
  ]
  const dv = new DataView(buf)
  for (let i = 0; i < items.length; i++) {
    const p = 256 + i * STRIDE.run
    dv.setFloat32(p + RUN.rect + 8, 50, true)
    dv.setFloat32(p + RUN.rect + 12, 16, true)
    dv.setUint32(p + RUN.byteOff, items[i][1], true)
    dv.setUint32(p + RUN.byteLen, items[i][2], true)
    dv.setUint16(p + RUN.sizeMilli, 14 * 64, true)
    dv.setUint8(p + RUN.align, items[i][3])
  }
  const runs = readRuns(buf, 256, 4, 0, enc.length)
  assert.deepEqual(runs.map(r => [r.text, r.align, r.overlay]), [
    ['ov1', 1, true],
    ['base1', 0, false],
    ['ov2', 2, true],
    ['base2', 0, false],
  ])
  const { ctx, ops } = makeFakeCtx()
  labels(ctx, runs, 100, 100, 1)
  assert.deepEqual(ops.map(o => o.text), ['base1', 'base2', 'ov1', 'ov2'])
}

// 8. bindEditor preserves pre-composition basis revision and uses EDIT_OP.commit on compositionend.
{
  const input = {
    value: '',
    selectionStart: 0,
    selectionEnd: 0,
    selectionDirection: 'forward',
    setSelectionRange(a, z, d) { this.selectionStart = a; this.selectionEnd = z; this.selectionDirection = d },
  }
  const commits = []
  const sync = bindEditor(input, 9n, (...args) => commits.push(args))
  sync({ value: 'hello' }, { focus: 9n, focusRev: 3n, selection: [2, 2] })
  assert.equal(sync.rev(), 3n)
  input.oncompositionstart()
  // App updates field to rev 4 during composition; editor ignores sync until compositionend.
  sync({ value: 'world!' }, { focus: 9n, focusRev: 4n, selection: [6, 6] })
  input.value = 'heあllo'
  input.oncompositionend()
  assert.deepEqual(commits, [[9n, EDIT_OP.commit, 2, 2, 'あ', 3n]])
  // After commit is rejected and frame resyncs, rev advances to 4n.
  sync({ value: 'world!' }, { focus: 9n, focusRev: 4n, selection: [6, 6] })
  assert.equal(input.value, 'world!')
  assert.equal(sync.rev(), 4n)
}

// 9. renderer() calls device.destroy() on WebGPU init fallback (and ignores post-destroy lost).
{
  const origGpu = Object.getOwnPropertyDescriptor(globalThis.navigator ?? {}, 'gpu')
  const origFetch = globalThis.fetch
  const origWarn = console.warn
  let destroyed = 0
  let failed = 0
  const makeCanvas = () => ({
    cloneNode() { return makeCanvas() },
    replaceWith() {},
    getContext(kind) { return kind === '2d' ? makeFakeCtx().ctx : null },
  })
  Object.defineProperty(globalThis.navigator, 'gpu', {
    configurable: true,
    value: {
      async requestAdapter() {
        return {
          async requestDevice() {
            return {
              destroy() { destroyed++ },
              lost: new Promise(() => {}),
            }
          },
        }
      },
      getPreferredCanvasFormat() { return 'bgra8unorm' },
    },
  })
  globalThis.fetch = async () => ({ ok: false, status: 500 })
  console.warn = () => {}
  try {
    const [kind, _draw, destroy] = await renderer(makeCanvas(), () => { failed++ }, makeCanvas())
    assert.equal(kind, 'Canvas 2D')
    assert.equal(destroyed, 1)
    assert.equal(failed, 0)
    destroy()
  } finally {
    if (origGpu) Object.defineProperty(globalThis.navigator, 'gpu', origGpu)
    else delete globalThis.navigator.gpu
    globalThis.fetch = origFetch
    console.warn = origWarn
  }
}

// 10. Grapheme-boundary diff preserves base scalar and emoji under combining marks and skin tones.
{
  const makeInput = () => ({
    value: '',
    selectionStart: 0,
    selectionEnd: 0,
    selectionDirection: 'forward',
    setSelectionRange(a, z, d) { this.selectionStart = a; this.selectionEnd = z; this.selectionDirection = d },
  })
  const cases = [
    ['a\u0301', 'a\u0300', 0, 3, 'a\u0300'],
    ['👍🏻', '👍🏽', 0, 8, '👍🏽'],
    ['a\u0301x', 'a\u0300x', 0, 3, 'a\u0300'],
    ['hello', 'heXlo', 2, 3, 'X'],
    ['👨‍👩‍👧‍👦a', '👨‍👩‍👧‍👦b', 25, 26, 'b'],
  ]
  for (const [before, after, start, end, repl] of cases) {
    const input = makeInput()
    const commits = []
    const sync = bindEditor(input, 11n, (...args) => commits.push(args))
    sync({ value: before }, { focus: 11n, focusRev: 5n, selection: [0, 0] })
    input.oncompositionstart()
    input.value = after
    input.oncompositionend()
    assert.deepEqual(commits, [[11n, EDIT_OP.commit, start, end, repl, 5n]], `${before} -> ${after}`)
  }
}

// 11. Canceled IME composition and mid-composition blur flush the latest skipped host snapshot.
{
  const input = {
    value: '',
    selectionStart: 0,
    selectionEnd: 0,
    selectionDirection: 'forward',
    focusCalls: 0,
    selCalls: 0,
    focus() { this.focusCalls++ },
    setSelectionRange(a, z, d) { this.selCalls++; this.selectionStart = a; this.selectionEnd = z; this.selectionDirection = d },
  }
  const commits = []
  const sync = bindEditor(input, 12n, (...args) => commits.push(args))
  sync({ value: 'hello' }, { focus: 12n, focusRev: 3n, selection: [2, 2] })
  input.oncompositionstart()
  sync({ value: 'world' }, { focus: 12n, focusRev: 4n, selection: [5, 5] })
  // User cancels back to 'hello' without any subsequent sync() call.
  input.value = 'hello'
  input.oncompositionend()
  assert.deepEqual(commits, [])
  assert.equal(input.value, 'world')
  assert.equal(sync.rev(), 4n)
  // Next keystroke submits against rev 4, not stale rev 3.
  let prevented = false
  input.onbeforeinput({ inputType: 'insertText', data: '!', cancelable: true, isComposing: false, preventDefault() { prevented = true } })
  assert.equal(prevented, true)
  assert.deepEqual(commits, [[12n, EDIT_OP.type, 5, 5, '!', 4n]])

  // Mid-composition blur flushes pendingSync without calling focus() or setSelectionRange().
  commits.length = 0
  input.oncompositionstart()
  sync({ value: 'blurred' }, { focus: 12n, focusRev: 6n, selection: [7, 7] })
  const selBefore = input.selCalls
  input.onblur()
  assert.equal(input.value, 'blurred')
  assert.equal(sync.rev(), 6n)
  assert.equal(input.focusCalls, 0)
  assert.equal(input.selCalls, selBefore)
  input.onbeforeinput({ inputType: 'insertText', data: '?', cancelable: true, isComposing: false, preventDefault() {} })
  assert.equal(commits.length, 1)
  assert.equal(commits[0][5], 6n)

  // Mid-composition blur with no pendingSync discards uncommitted preedit back to `current`.
  commits.length = 0
  input.oncompositionstart()
  input.value = 'blurred-preedit'
  const selBefore2 = input.selCalls
  input.onblur()
  assert.deepEqual(commits, [])
  assert.equal(input.value, 'blurred')
  assert.equal(sync.rev(), 6n)
  assert.equal(input.focusCalls, 0)
  assert.equal(input.selCalls, selBefore2)
}

// 12. Mixed ABI v1 header is rejected without poisoning dead = true.
assert.equal(ABI_VERSION, 2)
{
  const fake = makeFakeWasm()
  fake.headerState.abi = 1
  await withMockWasm(fake.exports, async () => {
    const win = await openWindow(new Uint8Array(0), 100, 100, true)
    assert.throws(() => win.step(1), /Unsupported ui_web ABI version 1/)
    assert.equal(win.dead, false)
    fake.headerState.abi = ABI_VERSION
    assert.equal(win.step(2).abi, ABI_VERSION)
    win.close()
  })
}

// 13. Non-number clampTimeoutMs inputs clamp to 0.
assert.equal(clampTimeoutMs(undefined), 0)
assert.equal(clampTimeoutMs(null), 0)
assert.equal(clampTimeoutMs('10'), 0)

function makeMockDom({ moveBefore = false, getContext = null } = {}) {
  const byId = new Map()
  const doc = {
    activeElement: null,
    getElementById(id) { return byId.get(id) ?? null },
    createElement(tag) { return makeEl(tag, '') },
  }
  function unregister(node) {
    if (node.id && byId.get(node.id) === node) byId.delete(node.id)
    for (const c of node.children) unregister(c)
  }
  function register(node) {
    if (node.id) byId.set(node.id, node)
    for (const c of node.children) register(c)
  }
  function bubble(start, type, event) {
    for (let cur = start; cur; cur = cur.parentNode) {
      const fns = cur.listeners.get(type)
      if (fns) for (const fn of [...fns]) fn(event)
    }
  }
  function makeEl(tag, id = '') {
    let _id = id
    const children = []
    const classes = new Set()
    const listeners = new Map()
    const node = {
      tagName: tag.toUpperCase(),
      get id() { return _id },
      set id(v) {
        if (_id && byId.get(_id) === node) byId.delete(_id)
        _id = v
        if (_id && node._inDoc) byId.set(_id, node)
      },
      _inDoc: false,
      get isConnected() { return node._inDoc },
      getRootNode() { let cur = node; while (cur.parentNode) cur = cur.parentNode; return cur },
      parentNode: null,
      children,
      dataset: {},
      attrs: {},
      style: {},
      value: '',
      hidden: false,
      textContent: '',
      disabled: false,
      readOnly: false,
      selectionStart: 0,
      selectionEnd: 0,
      selectionDirection: 'forward',
      scrollLeft: 0,
      focusCalls: 0,
      blurCalls: 0,
      moveBeforeCalls: 0,
      clientWidth: 200,
      clientHeight: 120,
      width: 0,
      height: 0,
      listeners,
      classList: {
        add(c) { classes.add(c) },
        remove(c) { classes.delete(c) },
        contains(c) { return classes.has(c) },
        toggle(c, on) { if (on === undefined) { if (classes.has(c)) classes.delete(c); else classes.add(c) } else if (on) classes.add(c); else classes.delete(c) },
      },
      get firstChild() { return children[0] ?? null },
      get nextSibling() {
        if (!node.parentNode) return null
        const i = node.parentNode.children.indexOf(node)
        return i >= 0 && i + 1 < node.parentNode.children.length ? node.parentNode.children[i + 1] : null
      },
      getAttribute(k) { return Object.prototype.hasOwnProperty.call(node.attrs, k) ? node.attrs[k] : null },
      setAttribute(k, v) { node.attrs[k] = v },
      removeAttribute(k) { delete node.attrs[k] },
      listenerOpts: new Map(),
      addEventListener(type, fn, opts) {
        if (!listeners.has(type)) listeners.set(type, new Set())
        listeners.get(type).add(fn)
        node.listenerOpts.set(fn, opts)
      },
      removeEventListener(type, fn) { listeners.get(type)?.delete(fn) },
      contains(target) {
        let cur = target
        while (cur) {
          if (cur === node) return true
          cur = cur.parentNode
        }
        return false
      },
      insertBefore(child, ref) {
        if (ref !== null && ref.parentNode !== node) throw new Error('NotFoundError: ref is not a child')
        if (ref === child) return child
        const prevParent = child.parentNode
        const wasActive = !!prevParent && doc.activeElement === child
        if (prevParent) {
          const old = prevParent.children.indexOf(child)
          if (old >= 0) prevParent.children.splice(old, 1)
          child.parentNode = null
        }
        if (wasActive) {
          doc.activeElement = null
          child.selectionStart = 0
          child.selectionEnd = 0
          child.scrollLeft = 0
          child.blurCalls++
          child.onblur?.({ target: child })
          bubble(prevParent, 'focusout', { target: child, relatedTarget: null })
        }
        child.parentNode = node
        const i = ref ? children.indexOf(ref) : children.length
        children.splice(i, 0, child)
        if (node._inDoc) {
          const mark = n => { n._inDoc = true; for (const c of n.children) mark(c) }
          mark(child)
          register(child)
        }
        return child
      },
      appendChild(child) { return node.insertBefore(child, null) },
      remove() {
        if (node.parentNode) {
          const i = node.parentNode.children.indexOf(node)
          if (i >= 0) node.parentNode.children.splice(i, 1)
          node.parentNode = null
        }
        if (node._inDoc) {
          unregister(node)
          const unmark = n => { n._inDoc = false; for (const c of n.children) unmark(c) }
          unmark(node)
        }
      },
      cloneNode() {
        const copy = makeEl(tag, _id)
        copy.attrs = { ...node.attrs }
        copy.style = { ...node.style }
        return copy
      },
      replaceWith(other) {
        const p = node.parentNode
        if (!p) return
        const i = p.children.indexOf(node)
        if (i < 0) return
        node.remove()
        p.insertBefore(other, p.children[i] ?? null)
      },
      querySelectorAll(sel) {
        const want = sel.toUpperCase()
        const out = []
        const walk = n => { for (const c of n.children) { if (c.tagName === want) out.push(c); walk(c) } }
        walk(node)
        return out
      },
      focus() {
        node.focusCalls++
        const prev = doc.activeElement
        doc.activeElement = node
        if (prev && prev !== node) {
          prev.blurCalls++
          prev.onblur?.({ target: prev })
          bubble(prev.parentNode, 'focusout', { target: prev, relatedTarget: node })
        }
        node.onfocus?.({ target: node })
        node.onselectionchange?.({ target: node })
      },
      setSelectionRange(a, z, d) { node.selectionStart = a; node.selectionEnd = z; node.selectionDirection = d },
      getContext(kind) {
        if (getContext) return getContext(node, kind)
        assert.equal(kind, '2d')
        return {
          setTransform() {}, clearRect() {}, save() {}, restore() {},
          beginPath() {}, rect() {}, roundRect() {}, clip() {}, fill() {}, stroke() {}, fillText() {},
        }
      },
    }
    if (moveBefore) {
      node.moveBefore = (child, ref) => {
        if (!child.parentNode) throw new Error('NotFoundError: child has no parent')
        if (ref !== null && ref.parentNode !== node) throw new Error('NotFoundError: ref is not a child')
        if (ref === child) return child
        node.moveBeforeCalls++
        const old = child.parentNode.children.indexOf(child)
        if (old >= 0) child.parentNode.children.splice(old, 1)
        child.parentNode = node
        const i = ref ? children.indexOf(ref) : children.length
        children.splice(i, 0, child)
        return child
      }
    }
    return node
  }
  const root = makeEl('div', 'root')
  root._inDoc = true
  register(root)
  return { doc, root, makeEl }
}

function emitEvent(target, type, event) {
  const fns = target.listeners.get(type)
  if (fns) for (const fn of [...fns]) fn(event)
}

function makeMockWindow() {
  const listeners = new Map()
  const captureListeners = new Map()
  const bubbleListeners = new Map()
  const isCapture = opts => typeof opts === 'boolean' ? opts : !!(opts && opts.capture)
  const syncMerged = type => {
    const merged = new Set([...(captureListeners.get(type) ?? []), ...(bubbleListeners.get(type) ?? [])])
    if (merged.size || listeners.has(type)) listeners.set(type, merged)
  }
  return {
    listeners,
    captureListeners,
    bubbleListeners,
    addEventListener(type, fn, opts) {
      const bucket = isCapture(opts) ? captureListeners : bubbleListeners
      if (!bucket.has(type)) bucket.set(type, new Set())
      bucket.get(type).add(fn)
      syncMerged(type)
    },
    removeEventListener(type, fn, opts) {
      const bucket = isCapture(opts) ? captureListeners : bubbleListeners
      bucket.get(type)?.delete(fn)
      syncMerged(type)
    },
    emitCapture(type, event) { emitEvent({ listeners: captureListeners }, type, event) },
    emitBubble(type, event) { emitEvent({ listeners: bubbleListeners }, type, event) },
    emit(type, event) {
      emitEvent({ listeners: captureListeners }, type, event)
      emitEvent({ listeners: bubbleListeners }, type, event)
    },
  }
}

// 14. ensureOverlayCanvases ordering, detached-parent guard, and semantics() base/overlay split.
{
  const { doc, root, makeEl } = makeMockDom()
  const surface = makeEl('div', 'surface')
  const back = makeEl('canvas', 'back')
  const lbl = makeEl('canvas', 'labels')
  const access = makeEl('div', 'access')
  surface.appendChild(back)
  surface.appendChild(lbl)
  surface.appendChild(access)
  root.appendChild(surface)
  const origDoc = globalThis.document
  globalThis.document = doc
  try {
    const { overlayBack, overlayLabels, accessOverlay, createdIds } = ensureOverlayCanvases(surface, access)
    assert.deepEqual(surface.children.map(c => c.id), ['back', 'labels', 'access', 'overlay', 'overlay-labels', 'access-overlay'])
    assert.deepEqual(createdIds, ['overlay', 'overlay-labels', 'access-overlay'])
    assert.equal(overlayBack.tagName, 'CANVAS')
    assert.equal(overlayLabels.tagName, 'CANVAS')
    assert.equal(accessOverlay.tagName, 'DIV')
    assert.equal(overlayBack.attrs['aria-hidden'], 'true')
    assert.equal(overlayLabels.attrs['aria-hidden'], 'true')
    assert.equal(accessOverlay.attrs['aria-hidden'], undefined)
    for (const c of [overlayBack, overlayLabels, accessOverlay]) {
      assert.equal(c.style.position, 'absolute')
      assert.equal(c.style.inset, '0')
      assert.equal(c.style.width, '100%')
      assert.equal(c.style.height, '100%')
      assert.equal(c.style.pointerEvents, 'none')
    }
    // Self-insert and repeated ensureOverlayCanvases are no-ops.
    surface.insertBefore(back, back)
    ensureOverlayCanvases(surface, access)
    assert.deepEqual(surface.children.map(c => c.id), ['back', 'labels', 'access', 'overlay', 'overlay-labels', 'access-overlay'])

    // Anchor parented under another element with a non-null nextSibling does not throw NotFoundError.
    const otherSurface = makeEl('div', 'surface2')
    const wrapper = makeEl('div', 'wrapper')
    const foreignAnchor = makeEl('div', 'foreign-anchor')
    const foreignSibling = makeEl('div', 'foreign-sibling')
    wrapper.appendChild(foreignAnchor)
    wrapper.appendChild(foreignSibling)
    root.appendChild(otherSurface)
    root.appendChild(wrapper)
    assert.equal(foreignAnchor.nextSibling, foreignSibling)
    assert.doesNotThrow(() => ensureOverlayCanvases(otherSurface, foreignAnchor))
    assert.deepEqual(otherSurface.children.map(c => c.id), ['overlay', 'overlay-labels', 'access-overlay'])

    // Restore original order on `surface` and test semantics().
    ensureOverlayCanvases(surface, access)
    const sent = []
    const commits = []
    const sync = semantics(access, accessOverlay, (...a) => sent.push(a), (...a) => commits.push(a))
    const mkCtrl = (id, flags, val) => ({ id, role: ROLE.textField, flags, value: val, name: val, rect: [0, 0, 100, 24] })
    const mkFrame = controls => ({ ring: false, focus: 0n, focusRev: 0n, selection: [0, 0], controls })

    sync(mkFrame([mkCtrl(1n, 0, 'base'), mkCtrl(2n, CTRL_OVERLAY, 'modal')]), false)
    assert.equal(access.children.length, 1)
    assert.equal(accessOverlay.children.length, 1)
    const baseInput = access.children[0]
    const modalInput = accessOverlay.children[0]
    assert.equal(baseInput.value, 'base')
    assert.equal(modalInput.value, 'modal')

    // Focus transfer between #access and #access-overlay does not emit focus(0n).
    const [focusOutFn] = [...access.listeners.get('focusout')]
    focusOutFn({ relatedTarget: modalInput })
    assert.deepEqual(sent, [])
    // Leaving both containers emits focus(0n).
    focusOutFn({ relatedTarget: null })
    assert.equal(sent.length, 1)
    assert.equal(sent[0][2], 0)
    assert.equal(sent[0][3], 0)

    // Fallback insertBefore when focused and NOT composing suppresses blur/focusout/selectionchange
    // (with non-zero synced selection [5, 2] so select() would otherwise emit EDIT_OP.select(0, 0))
    // and preserves selectionStart/selectionEnd/selectionDirection/scrollLeft without stealing focus.
    sync({ ring: false, focus: 2n, focusRev: 0n, selection: [5, 2], controls: [mkCtrl(1n, 0, 'base'), mkCtrl(2n, CTRL_OVERLAY, 'modal')] }, false)
    modalInput.focus()
    modalInput.setSelectionRange(2, 5, 'backward')
    modalInput.scrollLeft = 27
    sent.length = 0
    commits.length = 0
    const modalFocusBefore = modalInput.focusCalls
    const baseFocusBefore = baseInput.focusCalls
    sync({ ring: false, focus: 2n, focusRev: 0n, selection: [5, 2], controls: [mkCtrl(1n, CTRL_OVERLAY, 'base'), mkCtrl(2n, 0, 'modal')] }, false)
    assert.deepEqual(access.children, [modalInput])
    assert.deepEqual(accessOverlay.children, [baseInput])
    assert.equal(doc.activeElement, modalInput)
    assert.equal(modalInput.focusCalls, modalFocusBefore + 1)
    assert.equal(baseInput.focusCalls, baseFocusBefore)
    assert.equal(modalInput.selectionStart, 2)
    assert.equal(modalInput.selectionEnd, 5)
    assert.equal(modalInput.selectionDirection, 'backward')
    assert.equal(modalInput.scrollLeft, 27)
    assert.deepEqual(sent, [])
    assert.deepEqual(commits, [])
    // Confirm the reparenting guard itself was what suppressed selectionchange(0, 0).
    modalInput.setSelectionRange(0, 0, 'forward')
    modalInput.onselectionchange()
    assert.deepEqual(commits, [[2n, EDIT_OP.select, 0, 0, '', 0n]])
    commits.length = 0

    // Reparenting flag resets cleanly: a genuine mid-composition blur still discards preedit.
    modalInput.oncompositionstart()
    modalInput.value = 'modal-pre'
    modalInput.onblur()
    assert.equal(modalInput.isComposing(), false)
    assert.equal(modalInput.value, 'modal')

    // Throwing inside sync() resets syncing = false so subsequent focusout still fires.
    assert.throws(() => sync(mkFrame([{ id: 3n, role: ROLE.textField, flags: 0, value: '', name: '', rect: null }]), false))
    sent.length = 0
    focusOutFn({ relatedTarget: null })
    assert.equal(sent.length, 1)

    sync.destroy()
    assert.equal(access.listeners.get('focusout').size, 0)
    assert.equal(accessOverlay.listeners.get('focusout').size, 0)
    assert.equal(access.onkeydown, null)
    assert.equal(accessOverlay.onkeydown, null)
  } finally {
    if (origDoc === undefined) delete globalThis.document
    else globalThis.document = origDoc
  }
}

// 15. Post-destroy WebGPU device.lost resolution is suppressed and destroy() is idempotent.
await withGpuTextureUsage(async () => {
  const origGpu = Object.getOwnPropertyDescriptor(globalThis.navigator ?? {}, 'gpu')
  const origFetch = globalThis.fetch
  const origUsage = globalThis.GPUBufferUsage
  let destroyed = 0
  let unconfigured = 0
  let failed = 0
  let resolveLost
  const makeWebGpuCanvas = () => ({
    width: 100, height: 100,
    getContext(kind) {
      assert.equal(kind, 'webgpu')
      return {
        configure() {},
        unconfigure() { unconfigured++ },
        getCurrentTexture() { return { createView() { return {} } } },
      }
    },
  })
  globalThis.GPUBufferUsage = { UNIFORM: 1, STORAGE: 2, COPY_DST: 4 }
  Object.defineProperty(globalThis.navigator, 'gpu', {
    configurable: true,
    value: {
      async requestAdapter() {
        return {
          async requestDevice() {
            return {
              createShaderModule() { return {} },
              async createRenderPipelineAsync() { return { getBindGroupLayout() { return {} } } },
              createBuffer() { return { destroy() {} } },
              createBindGroup() { return {} },
              queue: { writeBuffer() {}, submit() {} },
              destroy() { destroyed++ },
              lost: new Promise(r => { resolveLost = r }),
            }
          },
        }
      },
      getPreferredCanvasFormat() { return 'bgra8unorm' },
    },
  })
  globalThis.fetch = async () => ({ ok: true, async text() { return '' } })
  try {
    const [kind, _draw, destroy] = await renderer(makeWebGpuCanvas(), () => { failed++ }, makeWebGpuCanvas())
    assert.equal(kind, 'WebGPU')
    destroy()
    destroy()
    assert.equal(destroyed, 1)
    assert.equal(unconfigured, 2)
    resolveLost({ reason: 'destroyed' })
    await Promise.resolve()
    await Promise.resolve()
    assert.equal(failed, 0)
  } finally {
    if (origGpu) Object.defineProperty(globalThis.navigator, 'gpu', origGpu)
    else delete globalThis.navigator.gpu
    globalThis.fetch = origFetch
    if (origUsage === undefined) delete globalThis.GPUBufferUsage
    else globalThis.GPUBufferUsage = origUsage
  }
})

// 16. host.js start() mounts base/overlay controls from wasm and tears down on pagehide or first-step failure.
{
  const runHostScenario = async (abiVersion, fn) => {
    const { doc, root, makeEl } = makeMockDom()
    const surface = makeEl('div', 'surface')
    const back = makeEl('canvas', 'back')
    const lbl = makeEl('canvas', 'labels')
    const access = makeEl('div', 'access')
    surface.appendChild(back)
    surface.appendChild(lbl)
    surface.appendChild(access)
    root.appendChild(surface)
    for (const id of ['status', 'renderer', 'counter', 'stats', 'error', 'back-toggle', 'labels-toggle', 'inspect']) {
      root.appendChild(makeEl('div', id))
    }
    let closed = 0, disconnected = 0
    const writeControl = (buf, ptr, id, flags) => {
      const dv = new DataView(buf, ptr, STRIDE.control)
      dv.setBigUint64(A11Y.id, id, true)
      dv.setUint8(A11Y.role, ROLE.textField)
      dv.setUint8(A11Y.flags, flags)
    }
    const fake = makeFakeWasm({
      close_surface() { closed++; return 1 },
      step_surface(handle, nowNs, kind, mods, a, b, headerPtr) {
        fake.calls.steps.push({ handle, nowNs, kind, mods, a, b })
        const dv = new DataView(fake.memory.buffer, headerPtr, 128)
        new Uint8Array(fake.memory.buffer, headerPtr, 128).fill(0)
        dv.setUint32(HEADER.abi, abiVersion, true)
        dv.setUint32(HEADER.controls, 2, true)
        return 1
      },
      read_surface_controls(_h, ptr, cap) {
        assert.ok(cap >= 2)
        writeControl(fake.memory.buffer, ptr, 10n, 0)
        writeControl(fake.memory.buffer, ptr + STRIDE.control, 20n, CTRL_OVERLAY)
        return 2
      },
    })
    const orig = {
      doc: globalThis.document,
      win: globalThis.window,
      mm: globalThis.matchMedia,
      ro: globalThis.ResizeObserver,
      dpr: globalThis.devicePixelRatio,
      fetch: globalThis.fetch,
      gpu: Object.getOwnPropertyDescriptor(globalThis.navigator ?? {}, 'gpu'),
    }
    const winObj = makeMockWindow()
    globalThis.document = doc
    globalThis.window = winObj
    globalThis.matchMedia = () => ({ matches: true })
    globalThis.devicePixelRatio = 1
    globalThis.ResizeObserver = class { observe() {} disconnect() { disconnected++ } }
    globalThis.fetch = async () => ({ ok: true, async arrayBuffer() { return new Uint8Array(0).buffer } })
    Object.defineProperty(globalThis.navigator, 'gpu', { configurable: true, value: undefined })
    try {
      await withMockWasm(fake.exports, async () => {
        const stop = await start()
        assert.equal(typeof stop, 'function')
        await fn({ doc, surface, access, winObj, stop, getClosed: () => closed, getDisconnected: () => disconnected })
      })
    } finally {
      if (orig.doc === undefined) delete globalThis.document; else globalThis.document = orig.doc
      if (orig.win === undefined) delete globalThis.window; else globalThis.window = orig.win
      if (orig.mm === undefined) delete globalThis.matchMedia; else globalThis.matchMedia = orig.mm
      if (orig.ro === undefined) delete globalThis.ResizeObserver; else globalThis.ResizeObserver = orig.ro
      if (orig.dpr === undefined) delete globalThis.devicePixelRatio; else globalThis.devicePixelRatio = orig.dpr
      globalThis.fetch = orig.fetch
      if (orig.gpu) Object.defineProperty(globalThis.navigator, 'gpu', orig.gpu)
      else delete globalThis.navigator.gpu
    }
  }

  await runHostScenario(ABI_VERSION, async ({ doc, surface, access, winObj, getClosed, getDisconnected }) => {
    const accessOverlay = doc.getElementById('access-overlay')
    assert.ok(accessOverlay)
    assert.deepEqual(surface.children.map(c => c.id), ['back', 'labels', 'access', 'overlay', 'overlay-labels', 'access-overlay'])
    assert.equal(access.children.length, 1)
    assert.equal(accessOverlay.children.length, 1)
    // Verify openWindow decodes control.overlay boolean from CTRL_OVERLAY.
    const probe = await openWindow(new Uint8Array(0), 100, 100, true)
    const pf = probe.step(1)
    assert.deepEqual(pf.controls.map(c => c.overlay), [false, true])
    probe.close()
    assert.equal(getClosed(), 1)
    // Persisted pagehide (bfcache) does not tear down.
    winObj.emit('pagehide', { persisted: true })
    assert.equal(getClosed(), 1)
    assert.equal(doc.getElementById('access-overlay'), accessOverlay)
    // Non-persisted pagehide clears handlers, empties/removes overlays, and closes once.
    winObj.emit('pagehide', { persisted: false })
    winObj.emit('pagehide', { persisted: false })
    assert.equal(getClosed(), 2)
    assert.equal(getDisconnected(), 1)
    for (const ev of ['pointerdown', 'pointermove', 'pointerup', 'pointerleave', 'lostpointercapture', 'pointercancel', 'wheel']) {
      assert.equal(surface.listeners.get(ev)?.size ?? 0, 0)
    }
    for (const ev of ['blur', 'resize', 'pagehide', 'keydown', 'pointerdown']) {
      assert.equal(winObj.listeners.get(ev)?.size ?? 0, 0)
    }
    for (const id of ['back-toggle', 'labels-toggle', 'inspect']) {
      assert.equal(doc.getElementById(id).listeners.get('change')?.size ?? 0, 0)
    }
    assert.equal(access.listeners.get('focusout').size, 0)
    assert.equal(accessOverlay.listeners.get('focusout').size, 0)
    assert.equal(access.children.length, 0)
    assert.equal(accessOverlay.children.length, 0)
    assert.deepEqual(surface.children.map(c => c.id), ['back', 'labels', 'access'])
  })

  // First-step ABI v1 rejection tears down cleanly and surfaces error.
  await runHostScenario(1, async ({ doc, surface, access, winObj, getClosed, getDisconnected }) => {
    assert.equal(getClosed(), 1)
    assert.equal(getDisconnected(), 1)
    assert.equal(surface.listeners.get('pointerdown')?.size ?? 0, 0)
    assert.equal(winObj.listeners.get('pagehide')?.size ?? 0, 0)
    assert.equal(access.children.length, 0)
    assert.deepEqual(surface.children.map(c => c.id), ['back', 'labels', 'access'])
    assert.match(doc.getElementById('error').textContent, /Unsupported ui_web ABI version 1/)
  })
}

// 17. IME-safe reparenting: atomic moveBefore, deferred insertBefore during composition, and re-entrancy guard.
{
  const mkCtrl = (id, flags, val) => ({ id, role: ROLE.textField, flags, value: val, name: val, rect: [0, 0, 100, 24] })
  const origDoc = globalThis.document

  // 17a. moveBefore preserves focus, IME state, preedit, selection, and scrollLeft with zero blurs/commits.
  {
    const { doc, root, makeEl } = makeMockDom({ moveBefore: true })
    const access = makeEl('div', 'access')
    const accessOverlay = makeEl('div', 'access-overlay')
    root.appendChild(access)
    root.appendChild(accessOverlay)
    globalThis.document = doc
    try {
      const sent = [], commits = []
      const sync = semantics(access, accessOverlay, (...a) => sent.push(a), (...a) => commits.push(a))
      sync({ ring: false, focus: 1n, focusRev: 1n, selection: [0, 0], controls: [mkCtrl(1n, 0, 'hi')] }, false)
      const inp = access.children[0]
      inp.focus()
      inp.oncompositionstart()
      inp.value = 'preedit'
      inp.setSelectionRange(2, 5, 'backward')
      inp.scrollLeft = 33
      sent.length = 0
      commits.length = 0
      inp.blurCalls = 0
      sync({ ring: false, focus: 1n, focusRev: 2n, selection: [0, 0], controls: [mkCtrl(1n, CTRL_OVERLAY, 'host')] }, false)
      assert.equal(accessOverlay.moveBeforeCalls, 1)
      assert.equal(inp.parentNode, accessOverlay)
      assert.equal(doc.activeElement, inp)
      assert.equal(inp.isComposing(), true)
      assert.equal(inp.value, 'preedit')
      assert.equal(inp.selectionStart, 2)
      assert.equal(inp.selectionEnd, 5)
      assert.equal(inp.selectionDirection, 'backward')
      assert.equal(inp.scrollLeft, 33)
      assert.equal(inp.blurCalls, 0)
      assert.deepEqual(sent, [])
      assert.deepEqual(commits, [])

      // Synchronous compositionend fired mid-reparenting defers reconcile(true) to a microtask (no re-entrancy).
      const origMove = access.moveBefore
      access.moveBefore = (child, ref) => {
        origMove(child, ref)
        child.value = 'hi-done'
        child.oncompositionend()
        assert.deepEqual(commits, [])
      }
      sync({ ring: false, focus: 1n, focusRev: 2n, selection: [0, 0], controls: [mkCtrl(1n, 0, 'host')] }, false)
      assert.equal(inp.isComposing(), false)
      assert.deepEqual(commits, [])
      await Promise.resolve()
      assert.equal(commits.length, 1)
      assert.deepEqual(commits[0], [1n, EDIT_OP.commit, 2, 2, '-done', 1n])
      sync.destroy()
    } finally {
      if (origDoc === undefined) delete globalThis.document
      else globalThis.document = origDoc
    }
  }

  // 17b. Without moveBefore, insertBefore is deferred while composing and flushes on compositionend (commit & cancel).
  {
    const { doc, root, makeEl } = makeMockDom({ moveBefore: false })
    const access = makeEl('div', 'access')
    const accessOverlay = makeEl('div', 'access-overlay')
    root.appendChild(access)
    root.appendChild(accessOverlay)
    globalThis.document = doc
    try {
      const sent = [], commits = []
      const sync = semantics(access, accessOverlay, (...a) => sent.push(a), (...a) => commits.push(a))
      sync({ ring: false, focus: 1n, focusRev: 1n, selection: [0, 0], controls: [mkCtrl(1n, 0, 'hi')] }, false)
      const inp = access.children[0]
      inp.focus()
      inp.oncompositionstart()
      inp.value = 'hi-ime'
      sent.length = 0
      commits.length = 0
      inp.blurCalls = 0
      sync({ ring: false, focus: 1n, focusRev: 2n, selection: [0, 0], controls: [mkCtrl(1n, CTRL_OVERLAY, 'server')] }, false)
      assert.equal(inp.parentNode, access)
      assert.equal(inp.isComposing(), true)
      assert.equal(inp.value, 'hi-ime')
      assert.equal(inp.blurCalls, 0)
      assert.deepEqual(sent, [])
      assert.deepEqual(commits, [])
      // Ending composition emits exactly one commit and moves the input into #access-overlay.
      inp.oncompositionend()
      assert.equal(commits.length, 1)
      assert.deepEqual(commits[0], [1n, EDIT_OP.commit, 2, 2, '-ime', 1n])
      assert.equal(inp.isComposing(), false)
      assert.equal(inp.parentNode, accessOverlay)
      assert.equal(doc.activeElement, inp)
      assert.deepEqual(sent, [])

      // Cancel branch: pendingSync survives deferral and applies alongside the deferred move back to #access.
      commits.length = 0
      inp.oncompositionstart()
      inp.value = 'hi-tmp'
      sync({ ring: false, focus: 1n, focusRev: 3n, selection: [0, 0], controls: [mkCtrl(1n, 0, 'server2')] }, false)
      assert.equal(inp.parentNode, accessOverlay)
      inp.value = 'hi'
      inp.oncompositionend()
      assert.deepEqual(commits, [])
      assert.equal(inp.value, 'server2')
      assert.equal(inp.syncEditor.rev(), 3n)
      assert.equal(inp.parentNode, access)
      sync.destroy()
    } finally {
      if (origDoc === undefined) delete globalThis.document
      else globalThis.document = origDoc
    }
  }

  // 17c. Nested sync() triggered synchronously by compositionend during pointerDown focus keeps syncing true
  // until the outer sync() returns (no duplicate focus, no EDIT_OP.select, pointer-focus preserved).
  {
    const { doc, root, makeEl } = makeMockDom()
    const access = makeEl('div', 'access')
    const accessOverlay = makeEl('div', 'access-overlay')
    root.appendChild(access)
    root.appendChild(accessOverlay)
    globalThis.document = doc
    try {
      const sent = [], commits = []
      let nestedSyncs = 0
      const sync = semantics(access, accessOverlay, (...a) => sent.push(a), (...args) => {
        commits.push(args)
        if (args[0] === 1n && args[1] === EDIT_OP.commit) {
          nestedSyncs++
          sync({
            ring: false, focus: 2n, focusRev: 1n, selection: [2, 2],
            controls: [mkCtrl(1n, 0, 'hi!'), mkCtrl(2n, 0, 'hello')],
          }, false)
        }
      })
      sync({ ring: false, focus: 1n, focusRev: 1n, selection: [2, 2], controls: [mkCtrl(1n, 0, 'hi'), mkCtrl(2n, 0, 'hello')] }, false)
      const [inputA, inputB] = access.children
      inputA.focus()
      inputA.oncompositionstart()
      inputA.value = 'hi!'
      const origBlur = inputA.onblur
      inputA.onblur = e => { inputA.oncompositionend(); origBlur?.(e) }
      sent.length = 0
      commits.length = 0
      sync({ ring: false, focus: 2n, focusRev: 1n, selection: [2, 2], controls: [mkCtrl(1n, 0, 'hi'), mkCtrl(2n, 0, 'hello')] }, true)
      assert.equal(nestedSyncs, 1)
      assert.equal(doc.activeElement, inputB)
      assert.deepEqual(sent, [])
      assert.deepEqual(commits, [[1n, EDIT_OP.commit, 2, 2, '!', 1n]])
      assert.equal(access.classList.contains('pointer-focus'), true)
      // syncing returned to false once the outer sync() exited.
      const [focusOutFn] = [...access.listeners.get('focusout')]
      focusOutFn({ relatedTarget: null })
      assert.equal(sent.length, 1)
      sync.destroy()
    } finally {
      if (origDoc === undefined) delete globalThis.document
      else globalThis.document = origDoc
    }
  }

  // 17d. Detached containers with moveBefore fall back safely to insertBefore.
  {
    const { doc, makeEl } = makeMockDom({ moveBefore: true })
    const detachedA = makeEl('div', 'det-a')
    const detachedB = makeEl('div', 'det-b')
    globalThis.document = doc
    try {
      const sync = semantics(detachedA, detachedB, () => {}, () => {})
      sync({ ring: false, focus: 0n, focusRev: 0n, selection: [0, 0], controls: [mkCtrl(1n, 0, 'x')] }, false)
      sync({ ring: false, focus: 0n, focusRev: 0n, selection: [0, 0], controls: [mkCtrl(1n, CTRL_OVERLAY, 'x')] }, false)
      assert.equal(detachedB.moveBeforeCalls, 0)
      assert.equal(detachedB.children.length, 1)
      sync.destroy()
    } finally {
      if (origDoc === undefined) delete globalThis.document
      else globalThis.document = origDoc
    }
  }
}

// 18. openWindow closes handle if header allocation fails (and skips close_surface after a trap).
{
  // 18a. blood_alloc returning 0 closes handle and leaves live handle table empty.
  {
    const live = new Set()
    const closed = []
    const fake = makeFakeWasm({
      open_surface() { live.add(42n); return 42n },
      close_surface(h) { live.delete(h); closed.push(h); return 1 },
      blood_alloc() { return 0 },
    })
    await withMockWasm(fake.exports, async () => {
      await assert.rejects(() => openWindow(new Uint8Array(0), 100, 100, false), /Wasm allocation failed/)
    })
    assert.deepEqual(closed, [42n])
    assert.equal(live.size, 0)
    assert.deepEqual(fake.calls.frees, [])
  }

  // 18b. blood_alloc returning an out-of-bounds pointer closes handle without freeing it.
  {
    const live = new Set()
    const closed = []
    const fake = makeFakeWasm({
      open_surface() { live.add(43n); return 43n },
      close_surface(h) { live.delete(h); closed.push(h); return 1 },
      blood_alloc() { return fake.memory.buffer.byteLength - 64 },
    })
    await withMockWasm(fake.exports, async () => {
      await assert.rejects(() => openWindow(new Uint8Array(0), 100, 100, false), RangeError)
    })
    assert.deepEqual(closed, [43n])
    assert.equal(live.size, 0)
    assert.deepEqual(fake.calls.frees, [])
  }

  // 18c. Throwing close_surface during cleanup does not mask the original allocation error.
  {
    const live = new Set()
    let closeCalls = 0
    const fake = makeFakeWasm({
      open_surface() { live.add(44n); return 44n },
      close_surface(h) { closeCalls++; live.delete(h); throw Error('close boom') },
      blood_alloc() { return 0 },
    })
    await withMockWasm(fake.exports, async () => {
      await assert.rejects(() => openWindow(new Uint8Array(0), 100, 100, false), /Wasm allocation failed/)
    })
    assert.equal(closeCalls, 1)
    assert.equal(live.size, 0)
  }

  // 18d. Wasm trap (RuntimeError) during header alloc does not re-enter close_surface.
  {
    let closeCalls = 0
    const fake = makeFakeWasm({
      open_surface() { return 45n },
      close_surface() { closeCalls++; return 1 },
      __blood_last_trap_ptr() { return 64 },
      blood_alloc() {
        const dv = new DataView(fake.memory.buffer)
        const name = new TextEncoder().encode('alloc_hdr')
        new Uint8Array(fake.memory.buffer, 128, name.length).set(name)
        dv.setUint32(64, 5, true)
        dv.setUint32(68, 11, true)
        dv.setUint32(72, 128, true)
        dv.setUint32(76, name.length, true)
        throw new WebAssembly.RuntimeError('unreachable')
      },
    })
    await withMockWasm(fake.exports, async () => {
      await assert.rejects(
        () => openWindow(new Uint8Array(0), 100, 100, false),
        /Blood Wasm trap kind=5 expr=11 in alloc_hdr/,
      )
    })
    assert.equal(closeCalls, 0)
  }

  // 18e. Failed open_surface (0n) throws without calling blood_alloc or close_surface.
  {
    let closeCalls = 0
    const fake = makeFakeWasm({
      open_surface() { return 0n },
      close_surface() { closeCalls++; return 1 },
    })
    await withMockWasm(fake.exports, async () => {
      await assert.rejects(() => openWindow(new Uint8Array(0), 100, 100, false), /Failed to open window/)
    })
    assert.equal(closeCalls, 0)
    assert.deepEqual(fake.calls.allocs, [])
  }
}

// 19. render.js QUAD_CLIP_INDEX, RUN_CLIP_INDEX, and readClipSlot/clip finiteNonNeg guards.
{
  const writeClip = (buf, idx, rect, radii = [0, 0, 0, 0], byteOffset = 0) => {
    const dv = new DataView(buf, byteOffset + idx * STRIDE.clip, STRIDE.clip)
    for (let i = 0; i < 4; i++) {
      dv.setFloat32(CLIP.rect + i * 4, rect[i], true)
      dv.setFloat32(CLIP.radii + i * 4, radii[i], true)
    }
  }
  const slotSpecs = [
    [[10, 20, 100, 50], [4, 6, 8, 10]],
    [[-5, -10, 40, 30], [8, -2, NaN, Infinity]],
    [[0, 0, 0, 0], [5, 5, 5, 5]],
    [[0, 0, NaN, 0], [0, 0, 0, 0]],
    [[0, 0, -5, 10], [0, 0, 0, 0]],
    [[10, 20, Infinity, 30], [0, 0, 0, 0]],
    [[10, 20, 30, -Infinity], [0, 0, 0, 0]],
    [[NaN, 20, 30, 40], [0, 0, 0, 0]],
    [[10, Infinity, 30, 40], [0, 0, 0, 0]],
    [[10, 20, 30, 40], [-1, NaN, Infinity, -Infinity]],
    [[10, 20, 0, 40], [2, 2, 2, 2]],
  ]
  const clipBuf = new ArrayBuffer(slotSpecs.length * STRIDE.clip)
  slotSpecs.forEach(([rect, radii], i) => writeClip(clipBuf, i, rect, radii))
  const clipBytes = new Uint8Array(clipBuf)

  const quadSlots = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 0xffff]
  const quadBuf = new ArrayBuffer(quadSlots.length * STRIDE.quad)
  quadSlots.forEach((slot, i) => {
    writeQuad(quadBuf, i, { rect: [i * 10, 0, 10, 10], flags: QUAD_CLIP_INDEX | (slot << 16) })
  })
  const q1 = makeFakeCtx()
  drawQuads2d(q1.ctx, { quads: new Uint8Array(quadBuf), count: quadSlots.length, clips: clipBytes, clipCount: slotSpecs.length }, 200, 200, 1)
  const hidden = { kind: 'rect', rect: [-1, -1, 0, 0], radii: null }
  assert.deepEqual(q1.clips, [
    { kind: 'roundRect', rect: [10, 20, 100, 50], radii: [4, 6, 8, 10] },
    { kind: 'roundRect', rect: [-5, -10, 40, 30], radii: [8, 0, 0, 0] },
    // slot 2 is all-zero -> unclipped (no clip call); OOB slots 11 and 0xffff are dropped
    hidden, hidden, hidden, hidden, hidden, hidden,
    { kind: 'rect', rect: [10, 20, 30, 40], radii: null },
    hidden,
  ])
  assert.deepEqual(q1.ops.map(o => o.x), [0, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100])

  // Null clips, truncated clip buffer, and unaligned clip slice.
  const oneQuad = new ArrayBuffer(STRIDE.quad)
  writeQuad(oneQuad, 0, { rect: [0, 0, 10, 10], flags: QUAD_CLIP_INDEX })
  const qNull = makeFakeCtx()
  drawQuads2d(qNull.ctx, { quads: new Uint8Array(oneQuad), count: 1, clips: null, clipCount: 1 }, 50, 50, 1)
  assert.deepEqual(qNull.clips, [])
  assert.deepEqual(qNull.ops, [])

  const qTrunc = makeFakeCtx()
  drawQuads2d(qTrunc.ctx, { quads: new Uint8Array(oneQuad), count: 1, clips: new Uint8Array(STRIDE.clip - 4), clipCount: 1 }, 50, 50, 1)
  assert.deepEqual(qTrunc.clips, [])
  assert.deepEqual(qTrunc.ops, [])

  const unalignedRaw = new ArrayBuffer(STRIDE.clip + 1)
  writeClip(unalignedRaw, 0, [3, 4, 20, 15], [2, -1, 0, 0], 1)
  const qUnaligned = makeFakeCtx()
  drawQuads2d(qUnaligned.ctx, { quads: new Uint8Array(oneQuad), count: 1, clips: new Uint8Array(unalignedRaw, 1, STRIDE.clip), clipCount: 1 }, 50, 50, 1)
  assert.deepEqual(qUnaligned.clips, [{ kind: 'roundRect', rect: [3, 4, 20, 15], radii: [2, 0, 0, 0] }])

  // Inline quad clips with NaN/Infinity fail closed; all-zero stays unclipped.
  const inlineBuf = new ArrayBuffer(3 * STRIDE.quad)
  const inlineClips = [[0, 0, 0, 0], [0, 0, NaN, 0], [10, 20, Infinity, 30]]
  inlineClips.forEach((c, i) => {
    writeQuad(inlineBuf, i, { rect: [0, 0, 10, 10], flags: 0 })
    const dv = new DataView(inlineBuf, i * STRIDE.quad, STRIDE.quad)
    for (let k = 0; k < 4; k++) dv.setFloat32(QUAD.clip + k * 4, c[k], true)
  })
  const qInline = makeFakeCtx()
  drawQuads2d(qInline.ctx, { quads: new Uint8Array(inlineBuf), count: 3, clips: null, clipCount: 0 }, 50, 50, 1)
  assert.deepEqual(qInline.clips, [hidden, hidden])

  // RUN_CLIP_INDEX via readRuns + labels().
  const runSlots = [0, 1, 2, 3, 4, 5, 7, 9, 11, 0xffffffff]
  const textBytes = new TextEncoder().encode('ab')
  const runBuf = new ArrayBuffer(256 + runSlots.length * STRIDE.run)
  new Uint8Array(runBuf, 0, textBytes.length).set(textBytes)
  const rdv = new DataView(runBuf)
  runSlots.forEach((slot, i) => {
    const p = 256 + i * STRIDE.run
    rdv.setFloat32(p + RUN.rect + 8, 20, true)
    rdv.setFloat32(p + RUN.rect + 12, 12, true)
    rdv.setUint32(p + RUN.clip, slot, true)
    rdv.setUint32(p + RUN.byteOff, 0, true)
    rdv.setUint32(p + RUN.byteLen, 2, true)
    rdv.setUint16(p + RUN.sizeMilli, 12 * 64, true)
    rdv.setUint8(p + RUN.align, RUN_CLIP_INDEX)
  })
  const runs = readRuns(runBuf, 256, runSlots.length, 0, textBytes.length, clipBytes, slotSpecs.length)
  assert.deepEqual(runs.map(r => [r.bounds, r.radii]), [
    [[10, 20, 100, 50], [4, 6, 8, 10]],
    [[-5, -10, 40, 30], [8, 0, 0, 0]],
    [[0, 0, 0, 0], null],
    [[-1, -1, 0, 0], null],
    [[-1, -1, 0, 0], null],
    [[-1, -1, 0, 0], null],
    [[-1, -1, 0, 0], null],
    [[10, 20, 30, 40], null],
    [[-1, -1, 0, 0], null],
    [[-1, -1, 0, 0], null],
  ])
  const runBox = { kind: 'rect', rect: [0, 0, 20, 12], radii: null }
  const lblCtx = makeFakeCtx()
  labels(lblCtx.ctx, runs, 200, 200, 1)
  assert.deepEqual(lblCtx.clips, [
    { kind: 'roundRect', rect: [10, 20, 100, 50], radii: [4, 6, 8, 10] }, runBox,
    { kind: 'roundRect', rect: [-5, -10, 40, 30], radii: [8, 0, 0, 0] }, runBox,
    runBox,
    hidden, hidden, hidden, hidden,
    { kind: 'rect', rect: [10, 20, 30, 40], radii: null }, runBox,
    hidden, hidden,
  ])
  assert.equal(lblCtx.ops.length, 4)
  assert.ok(lblCtx.ops.every(o => o.argCount === 3))
  assert.equal(lblCtx.saves, lblCtx.restores)
  const runsNoClips = readRuns(runBuf, 256, 1, 0, textBytes.length, null, 1)
  assert.deepEqual([runsNoClips[0].bounds, runsNoClips[0].radii], [[-1, -1, 0, 0], null])
  const runsTrunc = readRuns(runBuf, 256, 1, 0, textBytes.length, new Uint8Array(8), 1)
  assert.deepEqual([runsTrunc[0].bounds, runsTrunc[0].radii], [[-1, -1, 0, 0], null])

  // Banded runs: lane 0 is clip slot or NO_CLIP (unclipped), lane 1 is the uint32 band.
  const bandedBuf = new ArrayBuffer(256 + 2 * STRIDE.run)
  new Uint8Array(bandedBuf, 0, textBytes.length).set(textBytes)
  const bdv = new DataView(bandedBuf)
  const bandedSpecs = [
    { slot: NO_CLIP, band: 0x103 },
    { slot: 0, band: 5 },
  ]
  bandedSpecs.forEach((spec, i) => {
    const p = 256 + i * STRIDE.run
    bdv.setFloat32(p + RUN.rect + 8, 20, true)
    bdv.setFloat32(p + RUN.rect + 12, 12, true)
    bdv.setUint32(p + RUN.clip, spec.slot, true)
    bdv.setUint32(p + RUN.clip + 4, spec.band, true)
    bdv.setUint32(p + RUN.byteOff, 0, true)
    bdv.setUint32(p + RUN.byteLen, 2, true)
    bdv.setUint16(p + RUN.sizeMilli, 12 * 64, true)
    bdv.setUint8(p + RUN.align, RUN_CLIP_INDEX | RUN_BANDED)
  })
  const bandedRuns = readRuns(bandedBuf, 256, bandedSpecs.length, 0, textBytes.length, clipBytes, slotSpecs.length)
  assert.deepEqual(bandedRuns.map(r => r.band), [3, 5])
  assert.deepEqual(bandedRuns.map(r => [Array.from(r.bounds), r.radii]), [
    [[0, 0, 0, 0], null],
    [[10, 20, 100, 50], [4, 6, 8, 10]],
  ])
  const bandedCtx = makeFakeCtx()
  labels(bandedCtx.ctx, bandedRuns, 200, 200, 1)
  assert.deepEqual(bandedCtx.clips, [
    runBox,
    { kind: 'roundRect', rect: [10, 20, 100, 50], radii: [4, 6, 8, 10] },
    runBox,
  ])

  // Banded indexed runs carry presentation scale in clip lane 2 (matching ui_run_scale in
  // pkg/ui/ui_clips.h); rect, shift, and clip bounds remain in screen space.
  const scaleCases = [
    { align: RUN_CLIP_INDEX | RUN_BANDED, slot: NO_CLIP, lane2: 0, wantSize: 16 },
    { align: RUN_CLIP_INDEX | RUN_BANDED, slot: NO_CLIP, lane2: -0, wantSize: 16 },
    { align: RUN_CLIP_INDEX | RUN_BANDED, slot: NO_CLIP, lane2: 1, wantSize: 16 },
    { align: RUN_CLIP_INDEX | RUN_BANDED, slot: NO_CLIP, lane2: 0.5, wantSize: 8 },
    { align: RUN_CLIP_INDEX | RUN_BANDED | RUN_OVERLAY | 1, slot: 0, band: 2, lane2: 1.5, wantSize: 24 },
    { align: RUN_CLIP_INDEX | RUN_BANDED | 2, slot: NO_CLIP, lane2: 0.97, wantSize: 16 * Math.fround(0.97) },
    { align: RUN_CLIP_INDEX | RUN_BANDED, slot: NO_CLIP, lane2: -2, wantSize: 16 },
    { align: RUN_CLIP_INDEX | RUN_BANDED, slot: NO_CLIP, lane2: NaN, wantSize: 16 },
    { align: RUN_CLIP_INDEX | RUN_BANDED, slot: NO_CLIP, lane2: Infinity, wantSize: 16 },
    { align: RUN_CLIP_INDEX | RUN_BANDED, slot: NO_CLIP, lane2: -Infinity, wantSize: 16 },
    { align: RUN_CLIP_INDEX, slot: 0, lane2: 2.5, wantSize: 16 },
    { align: RUN_BANDED, inlineClip: [1, 2, 2.5, 9], wantSize: 16 },
    { align: 0, inlineClip: [10, 20, 80, 30], wantSize: 16 },
  ]
  const scaleBuf = new ArrayBuffer(256 + scaleCases.length * STRIDE.run)
  new Uint8Array(scaleBuf, 0, textBytes.length).set(textBytes)
  const sdv = new DataView(scaleBuf)
  scaleCases.forEach((spec, i) => {
    const p = 256 + i * STRIDE.run
    sdv.setFloat32(p + RUN.rect, 12, true)
    sdv.setFloat32(p + RUN.rect + 4, 20, true)
    sdv.setFloat32(p + RUN.rect + 8, 4, true)
    sdv.setFloat32(p + RUN.rect + 12, 10, true)
    sdv.setFloat32(p + RUN.shift, 3, true)
    sdv.setFloat32(p + RUN.shift + 4, -2, true)
    if (spec.inlineClip) {
      spec.inlineClip.forEach((v, k) => sdv.setFloat32(p + RUN.clip + k * 4, v, true))
    } else {
      sdv.setUint32(p + RUN.clip, spec.slot, true)
      sdv.setUint32(p + RUN.clip + 4, spec.band ?? 0, true)
      sdv.setFloat32(p + RUN.clip + 8, spec.lane2, true)
    }
    sdv.setUint32(p + RUN.byteOff, 0, true)
    sdv.setUint32(p + RUN.byteLen, 2, true)
    sdv.setUint16(p + RUN.sizeMilli, 16 * 64, true)
    sdv.setUint8(p + RUN.align, spec.align)
  })
  const scaledRuns = readRuns(scaleBuf, 256, scaleCases.length, 0, textBytes.length, clipBytes, slotSpecs.length)
  assert.deepEqual(scaledRuns.map(r => r.size), scaleCases.map(c => c.wantSize))
  assert.ok(scaledRuns.every(r => r.scaleY === 1))
  // Screen-space rect, shift, and clip bounds are not rescaled by readRuns.
  assert.deepEqual([scaledRuns[3].x, scaledRuns[3].y, scaledRuns[3].w, scaledRuns[3].h], [15, 18, 4, 10])
  assert.deepEqual([scaledRuns[4].x, scaledRuns[4].y, scaledRuns[4].w, scaledRuns[4].h], [15, 18, 4, 10])
  assert.deepEqual([Array.from(scaledRuns[4].bounds), scaledRuns[4].radii, scaledRuns[4].band], [
    [10, 20, 100, 50], [4, 6, 8, 10], 2,
  ])
  assert.deepEqual(Array.from(scaledRuns[11].bounds), [1, 2, 2.5, 9])
  assert.deepEqual(Array.from(scaledRuns[12].bounds), [10, 20, 80, 30])

  // labels() applies the decoded presentation-scaled font size while preserving alignment and
  // screen-space anchors.
  const scaleCtx = makeFakeCtx()
  const fillCalls = []
  const origFill = scaleCtx.ctx.fillText
  scaleCtx.ctx.fillText = (...args) => {
    fillCalls.push({ x: args[1], y: args[2], font: scaleCtx.ctx.font, textAlign: scaleCtx.ctx.textAlign })
    return origFill(...args)
  }
  labels(scaleCtx.ctx, [scaledRuns[3], scaledRuns[4], scaledRuns[5]], 200, 200, 1)
  assert.deepEqual(fillCalls.map(c => [c.x, c.y, c.textAlign, c.font]), [
    [15, 23, 'left', '400 8px system-ui,sans-serif'],
    [19, 23, 'right', `400 ${16 * Math.fround(0.97)}px system-ui,sans-serif`],
    [17, 23, 'center', '400 24px system-ui,sans-serif'],
  ])
  assert.deepEqual(scaleCtx.ops.map(o => o.argCount), [3, 3, 3])
  assert.deepEqual(scaleCtx.transforms, [])
  const scaledRunBox = { kind: 'rect', rect: [15, 18, 4, 10], radii: null }
  assert.deepEqual(scaleCtx.clips, [
    scaledRunBox,
    scaledRunBox,
    { kind: 'roundRect', rect: [10, 20, 100, 50], radii: [4, 6, 8, 10] },
    scaledRunBox,
  ])

  // Banded indexed runs carry total vertical presentation scale in clip lane 3 (RUN.clip + 12),
  // matching ui_run_scale_y in pkg/ui/ui_clips.h; zero, negative, and non-finite inherit lane 2.
  const bandedFlag = RUN_CLIP_INDEX | RUN_BANDED
  const f32MinSub = 2 ** -149
  const f32Max = (2 - 2 ** -23) * 2 ** 127
  const scaleYCases = [
    { align: bandedFlag, slot: NO_CLIP, lane2: 0.5, lane3: 2, wantSize: 8, wantScaleY: 4 },
    { align: bandedFlag | 1, slot: 0, lane2: 2, lane3: 1, wantSize: 32, wantScaleY: 0.5 },
    { align: bandedFlag | 2, slot: NO_CLIP, lane2: 0, lane3: 1.25, wantSize: 16, wantScaleY: 1.25 },
    {
      align: bandedFlag, slot: NO_CLIP, lane2: 0.9, lane3: 1.2,
      wantSize: 16 * Math.fround(0.9), wantScaleY: Math.fround(1.2) / Math.fround(0.9),
    },
    { align: bandedFlag, slot: NO_CLIP, lane2: NaN, lane3: 1.5, wantSize: 16, wantScaleY: 1.5 },
    { align: bandedFlag, slot: NO_CLIP, lane2: 1.5, lane3: 1.5, wantSize: 24, wantScaleY: 1 },
    { align: bandedFlag, slot: NO_CLIP, lane2: 1.5, lane3: 0, wantSize: 24, wantScaleY: 1 },
    { align: bandedFlag, slot: NO_CLIP, lane2: 1.5, lane3: -0, wantSize: 24, wantScaleY: 1 },
    { align: bandedFlag, slot: NO_CLIP, lane2: 1.5, lane3: -2, wantSize: 24, wantScaleY: 1 },
    { align: bandedFlag, slot: NO_CLIP, lane2: 1.5, lane3: NaN, wantSize: 24, wantScaleY: 1 },
    { align: bandedFlag, slot: NO_CLIP, lane2: 1.5, lane3: Infinity, wantSize: 24, wantScaleY: 1 },
    { align: bandedFlag, slot: NO_CLIP, lane2: 1.5, lane3: -Infinity, wantSize: 24, wantScaleY: 1 },
    {
      align: bandedFlag, slot: NO_CLIP, lane2: f32MinSub, lane3: f32Max,
      wantSize: 16 * f32MinSub, wantScaleY: f32Max / f32MinSub,
    },
    {
      align: bandedFlag, slot: NO_CLIP, lane2: f32Max, lane3: f32MinSub,
      wantSize: 16 * f32Max, wantScaleY: f32MinSub / f32Max,
    },
    { align: RUN_CLIP_INDEX, slot: 0, lane2: 2, lane3: 3, wantSize: 16, wantScaleY: 1 },
    { align: RUN_BANDED, inlineClip: [1, 2, 2.5, 9], wantSize: 16, wantScaleY: 1 },
    { align: 0, inlineClip: [10, 20, 80, 30], wantSize: 16, wantScaleY: 1 },
  ]
  const syBuf = new ArrayBuffer(256 + scaleYCases.length * STRIDE.run)
  new Uint8Array(syBuf, 0, textBytes.length).set(textBytes)
  const sydv = new DataView(syBuf)
  scaleYCases.forEach((spec, i) => {
    const p = 256 + i * STRIDE.run
    sydv.setFloat32(p + RUN.rect, 12, true)
    sydv.setFloat32(p + RUN.rect + 4, 20.25, true)
    sydv.setFloat32(p + RUN.rect + 8, 40, true)
    sydv.setFloat32(p + RUN.rect + 12, 10, true)
    if (spec.inlineClip) {
      spec.inlineClip.forEach((v, k) => sydv.setFloat32(p + RUN.clip + k * 4, v, true))
    } else {
      sydv.setUint32(p + RUN.clip, spec.slot, true)
      sydv.setUint32(p + RUN.clip + 4, 0, true)
      sydv.setFloat32(p + RUN.clip + 8, spec.lane2, true)
      sydv.setFloat32(p + RUN.clip + 12, spec.lane3, true)
    }
    sydv.setUint32(p + RUN.byteOff, 0, true)
    sydv.setUint32(p + RUN.byteLen, 2, true)
    sydv.setUint16(p + RUN.sizeMilli, 16 * 64, true)
    sydv.setUint8(p + RUN.align, spec.align)
  })
  const syRuns = readRuns(
    syBuf, 256, scaleYCases.length, 0, textBytes.length, clipBytes, slotSpecs.length,
  )
  assert.deepEqual(syRuns.map(r => r.size), scaleYCases.map(c => c.wantSize))
  assert.deepEqual(syRuns.map(r => r.scaleY), scaleYCases.map(c => c.wantScaleY))

  // Distinct lane 3 translates to pixel-snapped cy, scales Y, calls 3-arg fillText at y = 0,
  // clips in screen space beforehand, and restores before the next run.
  const syCtx = makeFakeCtx()
  const clipCtms = []
  const origSyClip = syCtx.ctx.clip
  syCtx.ctx.clip = () => {
    clipCtms.push(syCtx.ctm)
    return origSyClip()
  }
  const syDrawn = [
    syRuns[0], syRuns[5], syRuns[1], syRuns[2],
    syRuns[6], syRuns[8], syRuns[9], syRuns[10], syRuns[11],
  ]
  const dpr = 2
  const wantCy = Math.round((20.25 + 10 / 2) * dpr) / dpr
  labels(syCtx.ctx, syDrawn, 200, 200, dpr)
  assert.deepEqual(syCtx.transforms, [
    ['translate', 0, wantCy], ['scale', 1, 4],
    ['translate', 0, wantCy], ['scale', 1, 0.5],
    ['translate', 0, wantCy], ['scale', 1, 1.25],
  ])
  const baseCtm = [dpr, 0, 0, dpr, 0, 0]
  assert.ok(clipCtms.length > 0 && clipCtms.every(m => m.join(',') === baseCtm.join(',')))
  assert.deepEqual(syCtx.ops.map(o => [o.argCount, o.x, o.y, o.ctm]), [
    [3, 12, 0, [dpr, 0, 0, dpr * 4, 0, dpr * wantCy]],
    [3, 12, wantCy, baseCtm],
    [3, 32, 0, [dpr, 0, 0, dpr * 0.5, 0, dpr * wantCy]],
    [3, 52, 0, [dpr, 0, 0, dpr * 1.25, 0, dpr * wantCy]],
    [3, 12, wantCy, baseCtm],
    [3, 12, wantCy, baseCtm],
    [3, 12, wantCy, baseCtm],
    [3, 12, wantCy, baseCtm],
    [3, 12, wantCy, baseCtm],
  ])
  const syBox = { kind: 'rect', rect: [12, 20.25, 40, 10], radii: null }
  assert.deepEqual(syCtx.ops[0].activeClips, [syBox])
  assert.deepEqual(syCtx.ops[2].activeClips, [
    { kind: 'roundRect', rect: [10, 20, 100, 50], radii: [4, 6, 8, 10] },
    syBox,
  ])
  assert.deepEqual(syCtx.ctm, baseCtm)
  assert.deepEqual(syCtx.activeClips, [])
  assert.equal(syCtx.saves, syDrawn.length)
  assert.equal(syCtx.restores, syDrawn.length)

  // Run-box clipping: NO_CLIP, wider, rounded, partial, narrower/equal (no redundant clip),
  // f64 right-edge overflow, cancellation, and rounded-endpoint ties all clip cleanly.
  const mkClipRun = (overrides = {}) => ({
    text: 'overflowing label', face: 0, size: 12, align: 0, overlay: false, ink: '#fff',
    x: 10, y: 20, w: 30, h: 12, bounds: [0, 0, 0, 0], radii: null, band: 0, ...overrides,
  })
  const box = { kind: 'rect', rect: [10, 20, 30, 12], radii: null }
  const clipRuns = [
    mkClipRun({ bounds: [0, 0, 0, 0] }),
    mkClipRun({ bounds: [0, 0, 100, 100] }),
    mkClipRun({ bounds: [0, 0, 100, 100], radii: [8, 6, 4, 2] }),
    mkClipRun({ bounds: [10, 20, 30, 12] }),
    mkClipRun({ bounds: [12, 22, 20, 8] }),
    mkClipRun({ bounds: [12, 22, 20, 8], radii: [3, 3, 3, 3] }),
    mkClipRun({ bounds: [12, 22, 29, 8] }),
    mkClipRun({ bounds: [12, 22, 20, 11] }),
    mkClipRun({ bounds: [9, 22, 20, 8] }),
    mkClipRun({ bounds: [12, 19, 20, 8] }),
    mkClipRun({ x: 1e308, y: 0, w: 1e308, h: 10, bounds: [1.5e308, 0, 1e308, 10] }),
    // Exact f32 cancellation: run ends at 0, parent ends at 48, yet w - (b0 - x) rounds to 128.
    mkClipRun({ x: -(2 ** 60), y: 0, w: 2 ** 60, h: 10, bounds: [-80, 0, 128, 10] }),
    // Exact f32 endpoint tie: both sums round to 2**60, yet parent extends 1 past the run.
    mkClipRun({ x: 2 ** 60, y: 0, w: 1, h: 10, bounds: [2 ** 60, 0, 2, 10] }),
    // Same tie with parent strictly narrower skips the extra clip.
    mkClipRun({ x: 2 ** 60, y: 0, w: 2, h: 10, bounds: [2 ** 60, 0, 1, 10] }),
    // Vertical cancellation check (same rule on Y).
    mkClipRun({ x: 0, y: -(2 ** 60), w: 10, h: 2 ** 60, bounds: [0, -80, 10, 128] }),
  ]
  const rcCtx = makeFakeCtx()
  labels(rcCtx.ctx, clipRuns, 200, 200, 1)
  assert.ok(rcCtx.ops.every(o => o.argCount === 3))
  assert.deepEqual(rcCtx.ops.map(o => o.activeClips), [
    [box],
    [{ kind: 'rect', rect: [0, 0, 100, 100], radii: null }, box],
    [{ kind: 'roundRect', rect: [0, 0, 100, 100], radii: [8, 6, 4, 2] }, box],
    [{ kind: 'rect', rect: [10, 20, 30, 12], radii: null }],
    [{ kind: 'rect', rect: [12, 22, 20, 8], radii: null }],
    [{ kind: 'roundRect', rect: [12, 22, 20, 8], radii: [3, 3, 3, 3] }],
    [{ kind: 'rect', rect: [12, 22, 29, 8], radii: null }, box],
    [{ kind: 'rect', rect: [12, 22, 20, 11], radii: null }, box],
    [{ kind: 'rect', rect: [9, 22, 20, 8], radii: null }, box],
    [{ kind: 'rect', rect: [12, 19, 20, 8], radii: null }, box],
    [
      { kind: 'rect', rect: [1.5e308, 0, 1e308, 10], radii: null },
      { kind: 'rect', rect: [1e308, 0, 1e308, 10], radii: null },
    ],
    [
      { kind: 'rect', rect: [-80, 0, 128, 10], radii: null },
      { kind: 'rect', rect: [-(2 ** 60), 0, 2 ** 60, 10], radii: null },
    ],
    [
      { kind: 'rect', rect: [2 ** 60, 0, 2, 10], radii: null },
      { kind: 'rect', rect: [2 ** 60, 0, 1, 10], radii: null },
    ],
    [{ kind: 'rect', rect: [2 ** 60, 0, 1, 10], radii: null }],
    [
      { kind: 'rect', rect: [0, -80, 10, 128], radii: null },
      { kind: 'rect', rect: [0, -(2 ** 60), 10, 2 ** 60], radii: null },
    ],
  ])
  assert.deepEqual(rcCtx.activeClips, [])

  // Empty, non-positive, and non-finite run boxes never save, clip, or paint.
  const badBoxes = [
    { w: 0 }, { h: 0 }, { w: -5 }, { h: -1 }, { w: NaN }, { h: NaN },
    { w: Infinity }, { h: Infinity }, { w: -Infinity }, { h: -Infinity },
    { x: NaN }, { x: Infinity }, { x: -Infinity },
    { y: NaN }, { y: Infinity }, { y: -Infinity },
  ]
  const badRuns = badBoxes.map((b, i) => mkClipRun({ ...b, band: i % 2 === 0 ? 1 : 0 }))
  for (const band of [-1, 0, 1]) {
    const bc = makeFakeCtx()
    labels(bc.ctx, badRuns, 200, 200, 1, 'all', true, band)
    assert.deepEqual([bc.ops.length, bc.clips.length, bc.saves, bc.restores], [0, 0, 0, 0])
  }
  // Ordered path: scanRuns ignores badRuns' alternating bands, so info.ordered stays true.
  const orderedCtx = makeFakeCtx()
  labels(orderedCtx.ctx, [
    mkClipRun({ text: 'b0', band: 0 }),
    ...badRuns,
    mkClipRun({ text: 'b2', band: 2 }),
  ], 200, 200, 1)
  assert.deepEqual(orderedCtx.ops.map(o => o.text), ['b0', 'b2'])
  assert.deepEqual([orderedCtx.saves, orderedCtx.restores], [2, 2])
  // Bucketed path: descending valid bands force bucketRunsByBand.
  const mixedCtx = makeFakeCtx()
  labels(mixedCtx.ctx, [
    mkClipRun({ text: 'b2', band: 2 }),
    ...badRuns,
    mkClipRun({ text: 'b0', band: 0 }),
  ], 200, 200, 1)
  assert.deepEqual(mixedCtx.ops.map(o => o.text), ['b0', 'b2'])
  assert.deepEqual([mixedCtx.saves, mixedCtx.restores], [2, 2])

  // Shifted runs decoded via readRuns clip to [rect.x + shift.x, rect.y + shift.y, w, h].
  // Scrolled fields widen rect.w to cover the viewport clip; non-finite shift is dropped today
  // (native hosts coerce it to 0; left for follow-up).
  const shiftSpecs = [
    { rect: [10, 4, 120, 16], shift: [-40, 0], clip: [10, 4, 50, 16] },
    { rect: [10, 4, 50, 16], shift: [-20, 2], clip: [0, 0, 100, 40] },
    { rect: [10, 4, 50, 16], shift: [NaN, 0], clip: [0, 0, 0, 0] },
    { rect: [10, 4, 50, 16], shift: [0, Infinity], clip: [0, 0, 0, 0] },
  ]
  const shBuf = new ArrayBuffer(256 + shiftSpecs.length * STRIDE.run)
  new Uint8Array(shBuf, 0, textBytes.length).set(textBytes)
  const shdv = new DataView(shBuf)
  shiftSpecs.forEach((spec, i) => {
    const p = 256 + i * STRIDE.run
    spec.rect.forEach((v, k) => shdv.setFloat32(p + RUN.rect + k * 4, v, true))
    spec.clip.forEach((v, k) => shdv.setFloat32(p + RUN.clip + k * 4, v, true))
    shdv.setFloat32(p + RUN.shift, spec.shift[0], true)
    shdv.setFloat32(p + RUN.shift + 4, spec.shift[1], true)
    shdv.setUint32(p + RUN.byteOff, 0, true)
    shdv.setUint32(p + RUN.byteLen, 2, true)
    shdv.setUint16(p + RUN.sizeMilli, 12 * 64, true)
  })
  const shRuns = readRuns(shBuf, 256, shiftSpecs.length, 0, textBytes.length)
  const shCtx = makeFakeCtx()
  labels(shCtx.ctx, shRuns, 200, 200, 1)
  assert.deepEqual(shCtx.ops.map(o => [o.argCount, o.x, o.y, o.activeClips]), [
    [3, -30, 12, [{ kind: 'rect', rect: [10, 4, 50, 16], radii: null }]],
    [3, -10, 14, [
      { kind: 'rect', rect: [0, 0, 100, 40], radii: null },
      { kind: 'rect', rect: [-10, 6, 50, 16], radii: null },
    ]],
  ])
  assert.deepEqual([shCtx.saves, shCtx.restores], [2, 2])
}

function makeMockWebGpu(format = 'bgra8unorm') {
  const buffers = [], bindGroups = [], writes = [], submits = []
  const pipelines = [], configs = [], viewArgs = [], textures = []
  const destroyedAtSubmit = [], acquired = [], scopes = []
  let baseTex = 0, ovTex = 0, failNextScope = null
  const device = {
    pushErrorScope(filter) { scopes.push(filter) },
    async popErrorScope() {
      const filter = scopes.pop()
      if (failNextScope === filter) { failNextScope = null; return { message: filter } }
      return null
    },
    createShaderModule(desc) { return { kind: 'shader', code: desc?.code } },
    async createRenderPipelineAsync(desc) {
      const p = {
        kind: 'pipe', desc,
        getBindGroupLayout(i) { return { layout: i, entry: desc?.vertex?.entryPoint } },
      }
      pipelines.push(p)
      return p
    },
    createBuffer({ size, usage }) {
      const b = { id: buffers.length, size, usage, destroyed: 0, destroy() { this.destroyed++ } }
      buffers.push(b)
      return b
    },
    createTexture(desc) {
      const t = {
        id: textures.length, desc, destroyed: 0,
        createView() { return { off: t.id } },
        destroy() { t.destroyed++ },
      }
      textures.push(t)
      return t
    },
    createBindGroup(desc) {
      bindGroups.push(desc)
      return { id: bindGroups.length - 1, desc }
    },
    createCommandEncoder() {
      const passes = []
      return {
        beginRenderPass(desc) {
          const pass = {
            view: desc.colorAttachments[0].view,
            loadOp: desc.colorAttachments[0].loadOp,
            draws: [],
            ended: false,
            setPipeline(p) { pass.pipeline = p },
            setBindGroup(slot, g) { pass.bindGroup = [slot, g.id] },
            draw(v, inst, fv, fi) { pass.draws.push([v, inst, fv, fi]) },
            end() { pass.ended = true },
          }
          passes.push(pass)
          return pass
        },
        finish() { return { passes } },
      }
    },
    queue: {
      writeBuffer(buffer, dstOff, src, srcOff = 0, size = src.byteLength - srcOff) {
        const copy = new Uint8Array(src, srcOff, size).slice()
        writes.push({ bufferId: buffer.id, dstOff, src, srcOff, size, copy })
      },
      submit(cmds) {
        destroyedAtSubmit.push(textures.map(t => t.destroyed))
        submits.push(cmds)
      },
    },
    destroy() {},
    lost: new Promise(() => {}),
  }
  const makeCanvas = (tag, width = 640, height = 400) => {
    const c = {
      width, height,
      getContext(kind) {
        assert.equal(kind, 'webgpu')
        return {
          configure(cfg) { configs.push({ tag, cfg }) },
          unconfigure() {},
          getCurrentTexture() {
            assert.ok(c.width >= 1 && c.height >= 1, `acquired ${c.width}x${c.height} ${tag}`)
            acquired.push(tag)
            const n = tag === 'base' ? ++baseTex : ++ovTex
            return {
              width: c.width, height: c.height,
              createView(arg) { viewArgs.push(arg); return `${tag}#${n}` },
            }
          },
        }
      },
    }
    return c
  }
  return {
    buffers, bindGroups, writes, submits, pipelines, configs, viewArgs, textures,
    destroyedAtSubmit, acquired, scopes,
    setFailNextScope(filter) { failNextScope = filter },
    getBaseTex: () => baseTex, getOvTex: () => ovTex,
    makeCanvas,
    gpu: {
      async requestAdapter() { return { async requestDevice() { return device } } },
      getPreferredCanvasFormat() { return format },
    },
  }
}

// 20. render.js WebGPU shapePass (staging, growth, destroy) and overlayDirty transitions
//     (WebGPU + Canvas 2D).
await withGpuTextureUsage(async () => {
  const origGpu = Object.getOwnPropertyDescriptor(globalThis.navigator ?? {}, 'gpu')
  const origFetch = globalThis.fetch
  const origUsage = globalThis.GPUBufferUsage
  const origWarn = console.warn
  const mkQuads = specs => {
    const buf = new ArrayBuffer(specs.length * STRIDE.quad)
    specs.forEach(([x, flags], i) => writeQuad(buf, i, { rect: [x, 0, 10, 10], flags }))
    return new Uint8Array(buf)
  }

  globalThis.GPUBufferUsage = { UNIFORM: 1, STORAGE: 2, COPY_DST: 4 }
  globalThis.fetch = async () => ({ ok: true, async text() { return '' } })
  try {
    // 20a. WebGPU with overlay canvas.
    const env = makeMockWebGpu()
    Object.defineProperty(globalThis.navigator, 'gpu', { configurable: true, value: env.gpu })
    const [kind, draw, destroy] = await renderer(env.makeCanvas('base'), () => assert.fail('unexpected fail'), env.makeCanvas('ov'))
    assert.equal(kind, 'WebGPU')
    assert.equal(env.bindGroups.length, 1)

    // Frame 0: empty, clean -> clean (overlay texture not acquired).
    draw({ quads: new Uint8Array(0), count: 0, clips: new Uint8Array(0), clipCount: 0 }, 320, 200, 2)
    assert.equal(env.getOvTex(), 0)
    assert.equal(env.submits[0][0].passes.length, 1)
    assert.deepEqual(env.submits[0][0].passes[0].draws, [])
    assert.equal(env.submits[0][0].passes[0].ended, true)
    const u0 = new DataView(env.writes[0].copy.buffer)
    assert.deepEqual([u0.getFloat32(0, true), u0.getFloat32(4, true), u0.getFloat32(8, true), u0.getUint32(12, true)], [320, 200, 2, 0])

    // Frame 1: base-only ordered -> direct upload, overlay skipped.
    const baseOnly = mkQuads([[12, 0]])
    env.writes.length = 0
    draw({ quads: baseOnly, count: 1, clips: new Uint8Array(0), clipCount: 0 }, 320, 200, 2)
    assert.equal(env.getOvTex(), 0)
    assert.equal(env.writes.find(w => w.bufferId === 1).src, baseOnly.buffer)
    assert.deepEqual(env.submits[1][0].passes[0].draws, [[6, 1, 0, 0]])

    // Frame 2: interleaved -> staged base-then-overlay upload, overlay clean -> dirty.
    const interleaved = mkQuads([[10, QUAD_OVERLAY], [20, 0], [30, QUAD_OVERLAY], [40, 0]])
    env.writes.length = 0
    draw({ quads: interleaved, count: 4, clips: new Uint8Array(0), clipCount: 0 }, 320, 200, 2)
    const stagedWrite = env.writes.find(w => w.bufferId === 1)
    assert.notEqual(stagedWrite.src, interleaved.buffer)
    const stagedXs = [0, 1, 2, 3].map(i => new DataView(stagedWrite.copy.buffer).getFloat32(i * STRIDE.quad, true))
    assert.deepEqual(stagedXs, [20, 40, 10, 30])
    assert.equal(env.getOvTex(), 1)
    assert.equal(env.submits[2][0].passes.length, 4)
    assert.deepEqual(env.submits[2][0].passes[0].draws, [[6, 2, 0, 0]])
    assert.deepEqual(env.submits[2][0].passes[1].draws, [[3, undefined, undefined, undefined]])
    assert.deepEqual(env.submits[2][0].passes[2].draws, [[6, 2, 0, 2]])
    assert.equal(env.submits[2][0].passes[2].loadOp, 'clear')
    assert.deepEqual(env.submits[2][0].passes[3].draws, [[3, undefined, undefined, undefined]])

    // Frame 3: base-only -> dirty -> cleared (overlay cleared with 0 draws).
    draw({ quads: baseOnly, count: 1, clips: new Uint8Array(0), clipCount: 0 }, 320, 200, 2)
    assert.equal(env.getOvTex(), 2)
    assert.equal(env.submits[3][0].passes.length, 3)
    assert.deepEqual(env.submits[3][0].passes[2].draws, [])

    // Frame 4: base-only -> cleared -> clean (overlay skipped again).
    draw({ quads: baseOnly, count: 1, clips: new Uint8Array(0), clipCount: 0 }, 320, 200, 2)
    assert.equal(env.getOvTex(), 2)
    assert.equal(env.submits[4][0].passes.length, 2)

    // Frame 5: grow storage (>128) and clip (>16) buffers and rebind (plus 1 present bind group).
    const bigQuads = new Uint8Array(130 * STRIDE.quad)
    const bigClips = new Uint8Array(17 * STRIDE.clip)
    env.writes.length = 0
    draw({ quads: bigQuads, count: 130, clips: bigClips, clipCount: 17 }, 320, 200, 2)
    assert.equal(env.buffers[1].destroyed, 1)
    assert.equal(env.buffers[2].destroyed, 1)
    assert.equal(env.buffers[4].size, 256 * STRIDE.quad)
    assert.equal(env.buffers[5].size, 32 * STRIDE.clip)
    assert.equal(env.bindGroups.length, 3)
    assert.equal(env.writes.find(w => w.bufferId === 5).size, 17 * STRIDE.clip)
    assert.equal(new DataView(env.writes[0].copy.buffer).getUint32(12, true), 5)
    const tp = env.writes.find(w => w.bufferId === 3)
    assert.deepEqual([...new Float32Array(tp.copy.buffer)], [640, 400])

    // Post-destroy draw is a no-op and active GPU buffers are destroyed.
    destroy()
    assert.equal(env.buffers[0].destroyed, 1)
    assert.equal(env.buffers[3].destroyed, 1)
    assert.equal(env.buffers[4].destroyed, 1)
    assert.equal(env.buffers[5].destroyed, 1)
    const submitsBefore = env.submits.length
    draw({ quads: baseOnly, count: 1, clips: new Uint8Array(0), clipCount: 0 }, 320, 200, 2)
    assert.equal(env.submits.length, submitsBefore)

    // 20b. WebGPU without overlay canvas draws all quads in the single base pass.
    const single = makeMockWebGpu()
    Object.defineProperty(globalThis.navigator, 'gpu', { configurable: true, value: single.gpu })
    const [, drawSingle, destroySingle] = await renderer(single.makeCanvas('base', 100, 100), () => assert.fail('unexpected fail'), null)
    drawSingle({ quads: mkQuads([[1, 0], [2, QUAD_OVERLAY], [3, 0]]), count: 3, clips: new Uint8Array(0), clipCount: 0 }, 100, 100, 1)
    assert.equal(single.submits[0][0].passes.length, 2)
    assert.deepEqual(single.submits[0][0].passes[0].draws, [[6, 3, 0, 0]])
    assert.deepEqual(single.submits[0][0].passes[1].draws, [[3, undefined, undefined, undefined]])
    destroySingle()

    // 20c. Canvas 2D overlayDirty transitions (clean -> dirty -> cleared -> clean).
    Object.defineProperty(globalThis.navigator, 'gpu', { configurable: true, value: undefined })
    console.warn = () => {}
    const baseCtx = makeFakeCtx()
    const ovCtx = makeFakeCtx()
    const mk2dCanvas = ctx => ({
      cloneNode() { return mk2dCanvas(ctx) },
      replaceWith() {},
      getContext() { return ctx },
    })
    const [kind2d, draw2d] = await renderer(mk2dCanvas(baseCtx.ctx), () => {}, mk2dCanvas(ovCtx.ctx))
    assert.equal(kind2d, 'Canvas 2D')
    draw2d({ quads: baseOnly, count: 1, clips: null, clipCount: 0 }, 100, 100, 1)
    assert.deepEqual([baseCtx.clears.length, ovCtx.clears.length, ovCtx.ops.length], [1, 0, 0])
    draw2d({ quads: interleaved, count: 4, clips: null, clipCount: 0 }, 100, 100, 1)
    assert.deepEqual([baseCtx.clears.length, ovCtx.clears.length, ovCtx.ops.length], [2, 1, 2])
    draw2d({ quads: baseOnly, count: 1, clips: null, clipCount: 0 }, 100, 100, 1)
    assert.deepEqual([baseCtx.clears.length, ovCtx.clears.length, ovCtx.ops.length], [3, 2, 2])
    draw2d({ quads: baseOnly, count: 1, clips: null, clipCount: 0 }, 100, 100, 1)
    assert.deepEqual([baseCtx.clears.length, ovCtx.clears.length, ovCtx.ops.length], [4, 2, 2])
  } finally {
    if (origGpu) Object.defineProperty(globalThis.navigator, 'gpu', origGpu)
    else delete globalThis.navigator.gpu
    globalThis.fetch = origFetch
    console.warn = origWarn
    if (origUsage === undefined) delete globalThis.GPUBufferUsage
    else globalThis.GPUBufferUsage = origUsage
  }
})

// 21. trap.js decodeTrap and formatTrap handle empty, OOB, overflow, zero, and valid records.
{
  const emptyMem = new WebAssembly.Memory({ initial: 0 })
  const mem = new WebAssembly.Memory({ initial: 1 })
  const size = mem.buffer.byteLength
  const dv = new DataView(mem.buffer)
  const writeTrap = (ptr, kind, exprId, fnWord, fnLen) => {
    dv.setUint32(ptr, kind, true)
    dv.setUint32(ptr + 4, exprId, true)
    dv.setUint32(ptr + 8, fnWord, true)
    dv.setUint32(ptr + 12, fnLen, true)
  }

  for (const bad of [
    null,
    undefined,
    {},
    { memory: mem },
    { __blood_last_trap_ptr: () => 16 },
    { memory: mem, __blood_last_trap_ptr: 'not-a-fn' },
    { memory: emptyMem, __blood_last_trap_ptr: () => 0 },
    { memory: emptyMem, __blood_last_trap_ptr: () => 4 },
    { memory: mem, __blood_last_trap_ptr: () => 0 },
    { memory: mem, __blood_last_trap_ptr: () => -1 },
    { memory: mem, __blood_last_trap_ptr: () => -16 },
    { memory: mem, __blood_last_trap_ptr: () => NaN },
    { memory: mem, __blood_last_trap_ptr: () => size - 15 },
    { memory: mem, __blood_last_trap_ptr: () => size },
    { memory: mem, __blood_last_trap_ptr: () => 0xffffffff },
  ]) {
    assert.equal(decodeTrap(bad), null)
  }

  // All-zero record leaves original error intact and wraps non-Error values.
  writeTrap(32, 0, 0, 0, 0)
  const zeroExp = { memory: mem, __blood_last_trap_ptr: () => 32 }
  assert.deepEqual(decodeTrap(zeroExp), { kind: 0, exprId: 0, fnWord: 0, fnLen: 0, fn: '' })
  const origErr = Error('unreachable')
  assert.equal(formatTrap(zeroExp, origErr), origErr)
  assert.equal(formatTrap(null, origErr), origErr)
  const wrapped = formatTrap(zeroExp, 'raw failure')
  assert.ok(wrapped instanceof Error)
  assert.equal(wrapped.message, 'raw failure')

  // fnLen = 0 (numeric fnWord and zero fnWord).
  writeTrap(64, 3, 9, 77, 0)
  assert.equal(formatTrap({ memory: mem, __blood_last_trap_ptr: () => 64 }, origErr).message, 'Blood Wasm trap kind=3 expr=9 (fn #77)')
  writeTrap(64, 3, 9, 0, 0)
  assert.equal(formatTrap({ memory: mem, __blood_last_trap_ptr: () => 64 }, origErr).message, 'Blood Wasm trap kind=3 expr=9')

  // fnWord + fnLen overflow / OOB yields empty fn without throwing.
  for (const [fw, fl] of [[size - 2, 4], [size, 1], [0xffffffff, 1], [0xffffffff, 0xffffffff]]) {
    writeTrap(64, 2, 8, fw, fl)
    assert.deepEqual(decodeTrap({ memory: mem, __blood_last_trap_ptr: () => 64 }), { kind: 2, exprId: 8, fnWord: fw, fnLen: fl, fn: '' })
  }

  // Exact end-of-memory record and valid UTF-8 function name.
  const nameBytes = new TextEncoder().encode('ui_web.step_α')
  new Uint8Array(mem.buffer, 256, nameBytes.length).set(nameBytes)
  writeTrap(size - 16, 7, 42, 256, nameBytes.length)
  const validExp = { memory: mem, __blood_last_trap_ptr: () => size - 16 }
  assert.deepEqual(decodeTrap(validExp), { kind: 7, exprId: 42, fnWord: 256, fnLen: nameBytes.length, fn: 'ui_web.step_α' })
  assert.equal(formatTrap(validExp, origErr).message, 'Blood Wasm trap kind=7 expr=42 in ui_web.step_α')
}

// 22. host.js start() guards missing optional preview chrome IDs and rejects missing required IDs.
{
  const withMinimalEnv = async (ids, fakeOverrides, fn) => {
    const { doc, root, makeEl } = makeMockDom()
    const surface = ids.includes('surface') ? makeEl('div', 'surface') : null
    if (surface) {
      for (const [id, tag] of [['back', 'canvas'], ['labels', 'canvas'], ['access', 'div']]) {
        if (ids.includes(id)) surface.appendChild(makeEl(tag, id))
      }
      root.appendChild(surface)
    }
    const fake = makeFakeWasm(fakeOverrides)
    const orig = {
      doc: globalThis.document,
      win: globalThis.window,
      mm: globalThis.matchMedia,
      ro: globalThis.ResizeObserver,
      dpr: globalThis.devicePixelRatio,
      fetch: globalThis.fetch,
      gpu: Object.getOwnPropertyDescriptor(globalThis.navigator ?? {}, 'gpu'),
    }
    const winObj = makeMockWindow()
    globalThis.document = doc
    globalThis.window = winObj
    globalThis.matchMedia = () => ({ matches: true })
    globalThis.devicePixelRatio = 1
    globalThis.ResizeObserver = class { observe() {} disconnect() {} }
    globalThis.fetch = async () => ({ ok: true, async arrayBuffer() { return new Uint8Array(0).buffer } })
    Object.defineProperty(globalThis.navigator, 'gpu', { configurable: true, value: undefined })
    try {
      await withMockWasm(fake.exports, () => fn({ doc, root, surface, winObj, fake, makeEl }))
    } finally {
      if (orig.doc === undefined) delete globalThis.document; else globalThis.document = orig.doc
      if (orig.win === undefined) delete globalThis.window; else globalThis.window = orig.win
      if (orig.mm === undefined) delete globalThis.matchMedia; else globalThis.matchMedia = orig.mm
      if (orig.ro === undefined) delete globalThis.ResizeObserver; else globalThis.ResizeObserver = orig.ro
      if (orig.dpr === undefined) delete globalThis.devicePixelRatio; else globalThis.devicePixelRatio = orig.dpr
      globalThis.fetch = orig.fetch
      if (orig.gpu) Object.defineProperty(globalThis.navigator, 'gpu', orig.gpu)
      else delete globalThis.navigator.gpu
    }
  }

  // Only the 4 required elements present: mount, step, and returned teardown succeed.
  await withMinimalEnv(['surface', 'back', 'labels', 'access'], {}, async ({ surface, winObj }) => {
    const stop = await start()
    assert.deepEqual(surface.children.map(c => c.id), ['back', 'labels', 'access', 'overlay', 'overlay-labels', 'access-overlay'])
    winObj.emit('pagehide', { persisted: false })
    assert.deepEqual(surface.children.map(c => c.id), ['back', 'labels', 'access'])
    stop()
  })

  // FLAG_QUIT without #status or #counter tears down cleanly, and leaves #error alone hidden.
  let closedOnQuit = 0
  await withMinimalEnv(['surface', 'back', 'labels', 'access'], {
    close_surface() { closedOnQuit++; return 1 },
  }, async ({ root, fake, surface, makeEl }) => {
    const errEl = makeEl('p', 'error')
    errEl.hidden = true
    root.appendChild(errEl)
    fake.headerState.flags = FLAG_QUIT
    await start()
    assert.equal(closedOnQuit, 1)
    assert.equal(errEl.hidden, true)
    assert.equal(errEl.textContent, '')
    assert.deepEqual(surface.children.map(c => c.id), ['back', 'labels', 'access'])
  })

  // First-step failure without #status or #error still calls fail() cleanly and tears down;
  // with #error alone present, fail() reveals and populates it.
  let closedOnFail = 0
  await withMinimalEnv(['surface', 'back', 'labels', 'access'], {
    close_surface() { closedOnFail++; return 1 },
  }, async ({ fake, surface }) => {
    fake.headerState.abi = 1
    await start()
    assert.equal(closedOnFail, 1)
    assert.deepEqual(surface.children.map(c => c.id), ['back', 'labels', 'access'])
  })
  await withMinimalEnv(['surface', 'back', 'labels', 'access'], {}, async ({ root, fake, makeEl }) => {
    const errEl = makeEl('p', 'error')
    errEl.hidden = true
    root.appendChild(errEl)
    fake.headerState.abi = 1
    await start()
    assert.equal(errEl.hidden, false)
    assert.match(errEl.textContent, /Unsupported ui_web ABI version 1/)
  })

  // Missing required element rejects with an Error naming the exact missing ID(s).
  for (const drop of ['surface', 'back', 'labels', 'access']) {
    const keep = ['surface', 'back', 'labels', 'access'].filter(id => id !== drop)
    await withMinimalEnv(keep, {}, async () => {
      await assert.rejects(() => start(), new RegExp(`Missing required surface element: .*#${drop}`))
    })
  }
  await withMinimalEnv(['surface', 'access'], {}, async () => {
    await assert.rejects(() => start(), /Missing required surface element: #back, #labels/)
  })
}

// 23. render.js WebGPU shapePass and hasOverlayQuads drop OOB QUAD_CLIP_INDEX quads and preserve the fast path.
await withGpuTextureUsage(async () => {
  const origGpu = Object.getOwnPropertyDescriptor(globalThis.navigator ?? {}, 'gpu')
  const origFetch = globalThis.fetch
  const origUsage = globalThis.GPUBufferUsage
  const origWarn = console.warn
  const makeMockWebGpu = () => {
    const buffers = []
    const writes = []
    const submits = []
    let baseTex = 0, ovTex = 0
    const device = {
      createShaderModule() { return { kind: 'shader' } },
      async createRenderPipelineAsync() { return { kind: 'pipe', getBindGroupLayout(i) { return { layout: i } } } },
      createBuffer({ size, usage }) {
        const b = { id: buffers.length, size, usage, destroyed: 0, destroy() { this.destroyed++ } }
        buffers.push(b)
        return b
      },
      createTexture() { return { createView() { return 'offscreen' }, destroy() {} } },
      createBindGroup(desc) { return { desc } },
      createCommandEncoder() {
        const passes = []
        return {
          beginRenderPass(desc) {
            const pass = {
              view: desc.colorAttachments[0].view,
              loadOp: desc.colorAttachments[0].loadOp,
              draws: [],
              ended: false,
              setPipeline(p) { pass.pipeline = p },
              setBindGroup(slot, g) { pass.bindGroup = [slot, g] },
              draw(v, inst, fv, fi) { pass.draws.push([v, inst, fv, fi]) },
              end() { pass.ended = true },
            }
            passes.push(pass)
            return pass
          },
          finish() { return { passes } },
        }
      },
      queue: {
        writeBuffer(buffer, dstOff, src, srcOff = 0, size = src.byteLength - srcOff) {
          writes.push({ bufferId: buffer.id, dstOff, src, srcOff, size, copy: new Uint8Array(src, srcOff, size).slice() })
        },
        submit(cmds) { submits.push(cmds) },
      },
      destroy() {},
      lost: new Promise(() => {}),
    }
    const makeCanvas = (tag, width = 200, height = 100) => ({
      width, height,
      getContext(kind) {
        assert.equal(kind, 'webgpu')
        return {
          configure() {},
          unconfigure() {},
          getCurrentTexture() {
            const n = tag === 'base' ? ++baseTex : ++ovTex
            return { createView() { return `${tag}#${n}` } }
          },
        }
      },
    })
    return {
      buffers, writes, submits,
      getBaseTex: () => baseTex, getOvTex: () => ovTex,
      makeCanvas,
      gpu: {
        async requestAdapter() { return { async requestDevice() { return device } } },
        getPreferredCanvasFormat() { return 'bgra8unorm' },
      },
    }
  }
  const mkQuads = specs => {
    const buf = new ArrayBuffer(specs.length * STRIDE.quad)
    specs.forEach(([x, flags], i) => writeQuad(buf, i, { rect: [x, 0, 10, 10], flags }))
    return new Uint8Array(buf)
  }
  const readXs = write => {
    const n = write.size / STRIDE.quad
    const dv = new DataView(write.copy.buffer)
    return Array.from({ length: n }, (_, i) => dv.getFloat32(i * STRIDE.quad, true))
  }
  const mkClips = count => {
    const buf = new ArrayBuffer(count * STRIDE.clip)
    const dv = new DataView(buf)
    for (let i = 0; i < count; i++) {
      dv.setFloat32(i * STRIDE.clip + CLIP.rect, i * 10, true)
      dv.setFloat32(i * STRIDE.clip + CLIP.rect + 4, 0, true)
      dv.setFloat32(i * STRIDE.clip + CLIP.rect + 8, 50, true)
      dv.setFloat32(i * STRIDE.clip + CLIP.rect + 12, 50, true)
    }
    return new Uint8Array(buf)
  }

  globalThis.GPUBufferUsage = { UNIFORM: 1, STORAGE: 2, COPY_DST: 4 }
  globalThis.fetch = async () => ({ ok: true, async text() { return '' } })
  try {
    const env = makeMockWebGpu()
    Object.defineProperty(globalThis.navigator, 'gpu', { configurable: true, value: env.gpu })
    const [kind, draw, destroy] = await renderer(env.makeCanvas('base'), () => assert.fail('unexpected fail'), env.makeCanvas('ov'))
    assert.equal(kind, 'WebGPU')

    // Frame A: 2 valid indexed clips, ordered base-then-overlay -> zero-copy direct upload.
    const clips2 = mkClips(2)
    const validOrdered = mkQuads([
      [10, QUAD_CLIP_INDEX | (0 << 16)],
      [20, QUAD_OVERLAY | QUAD_CLIP_INDEX | (1 << 16)],
    ])
    draw({ quads: validOrdered, count: 2, clips: clips2, clipCount: 2 }, 200, 100, 1)
    assert.equal(env.writes.find(w => w.bufferId === 1).src, validOrdered.buffer)
    assert.equal(env.writes.find(w => w.bufferId === 2).size, 2 * STRIDE.clip)
    assert.deepEqual(env.submits[0][0].passes[0].draws, [[6, 1, 0, 0]])
    assert.deepEqual(env.submits[0][0].passes[2].draws, [[6, 1, 0, 1]])

    // Frame B: clipCount shrinks to 1 (slot 1 is stale in clipCap=16 buffer, slot 5 is zero).
    // OOB indexed quads are dropped while valid indexed and inline quads compact into staging.
    const mixed = mkQuads([
      [10, QUAD_CLIP_INDEX | (0 << 16)],
      [20, QUAD_CLIP_INDEX | (1 << 16)],
      [30, 0],
      [40, QUAD_OVERLAY | QUAD_CLIP_INDEX | (5 << 16)],
      [50, QUAD_OVERLAY | QUAD_CLIP_INDEX | (0 << 16)],
    ])
    env.writes.length = 0
    draw({ quads: mixed, count: 5, clips: clips2.subarray(0, STRIDE.clip), clipCount: 1 }, 200, 100, 1)
    const wB = env.writes.find(w => w.bufferId === 1)
    assert.notEqual(wB.src, mixed.buffer)
    assert.equal(wB.size, 3 * STRIDE.quad)
    assert.deepEqual(readXs(wB), [10, 30, 50])
    assert.equal(env.writes.find(w => w.bufferId === 2).size, STRIDE.clip)
    assert.deepEqual(env.submits[1][0].passes[0].draws, [[6, 2, 0, 0]])
    assert.deepEqual(env.submits[1][0].passes[2].draws, [[6, 1, 0, 2]])

    // Frame C: clipCount === 0 (e.g. window.js short copy) drops all indexed quads;
    // storage/clip writes and draws are skipped while both passes still clear (overlay dirty -> clean).
    const allOob = mkQuads([
      [1, QUAD_CLIP_INDEX | (0 << 16)],
      [2, QUAD_OVERLAY | QUAD_CLIP_INDEX | (1 << 16)],
      [3, QUAD_CLIP_INDEX | (0xffff << 16)],
    ])
    env.writes.length = 0
    draw({ quads: allOob, count: 3, clips: new Uint8Array(0), clipCount: 0 }, 200, 100, 1)
    assert.equal(env.writes.find(w => w.bufferId === 1), undefined)
    assert.equal(env.writes.find(w => w.bufferId === 2), undefined)
    assert.equal(env.submits[2][0].passes.length, 2)
    assert.equal(env.submits[2][0].passes[0].loadOp, 'clear')
    assert.deepEqual(env.submits[2][0].passes[0].draws, [])
    assert.equal(env.submits[2][0].passes[1].loadOp, 'clear')
    assert.deepEqual(env.submits[2][0].passes[1].draws, [])

    // Frame D: only an OOB overlay quad while overlay is clean -> overlay texture not acquired.
    const ovTexBefore = env.getOvTex()
    const oobOvOnly = mkQuads([[9, QUAD_OVERLAY | QUAD_CLIP_INDEX | (0 << 16)]])
    env.writes.length = 0
    draw({ quads: oobOvOnly, count: 1, clips: new Uint8Array(0), clipCount: 0 }, 200, 100, 1)
    assert.equal(env.getOvTex(), ovTexBefore)
    assert.equal(env.submits[3][0].passes.length, 1)
    assert.deepEqual(env.submits[3][0].passes[0].draws, [])

    // Frame E: clips view shorter than clipCount * STRIDE.clip (only 1 whole slot fits).
    const shortClips = new Uint8Array(STRIDE.clip + 12)
    shortClips.set(clips2.subarray(0, STRIDE.clip))
    const threeIdx = mkQuads([
      [7, QUAD_CLIP_INDEX | (0 << 16)],
      [8, QUAD_CLIP_INDEX | (1 << 16)],
      [9, QUAD_CLIP_INDEX | (2 << 16)],
    ])
    env.writes.length = 0
    draw({ quads: threeIdx, count: 3, clips: shortClips, clipCount: 3 }, 200, 100, 1)
    assert.deepEqual(readXs(env.writes.find(w => w.bufferId === 1)), [7])
    assert.equal(env.writes.find(w => w.bufferId === 2).size, STRIDE.clip)
    assert.deepEqual(env.submits[4][0].passes[0].draws, [[6, 1, 0, 0]])

    // Frame F: null or non-ArrayBufferView clips drops indexed quads and keeps inline quads.
    const idxAndInline = mkQuads([[11, QUAD_CLIP_INDEX], [99, 0]])
    for (const badClips of [null, { byteLength: 64 }, new ArrayBuffer(64)]) {
      env.writes.length = 0
      draw({ quads: idxAndInline, count: 2, clips: badClips, clipCount: 2 }, 200, 100, 1)
      assert.deepEqual(readXs(env.writes.find(w => w.bufferId === 1)), [99])
      assert.equal(env.writes.find(w => w.bufferId === 2), undefined)
    }

    // Frame G: non-zero byteOffset on frame.quads works on both direct and compacted paths.
    const padded = mkQuads([
      [111, 0],
      [222, QUAD_CLIP_INDEX | (0 << 16)],
      [333, QUAD_CLIP_INDEX | (1 << 16)],
      [444, 0],
    ])
    const sub = padded.subarray(STRIDE.quad)
    env.writes.length = 0
    draw({ quads: sub, count: 3, clips: clips2.subarray(0, STRIDE.clip), clipCount: 1 }, 200, 100, 1)
    assert.deepEqual(readXs(env.writes.find(w => w.bufferId === 1)), [222, 444])
    const subDirect = padded.subarray(STRIDE.quad, 3 * STRIDE.quad)
    env.writes.length = 0
    draw({ quads: subDirect, count: 2, clips: clips2, clipCount: 2 }, 200, 100, 1)
    const wDir = env.writes.find(w => w.bufferId === 1)
    assert.equal(wDir.src, padded.buffer)
    assert.equal(wDir.srcOff, STRIDE.quad)
    assert.deepEqual(readXs(wDir), [222, 333])
    destroy()

    // Single-pass WebGPU (no overlay canvas) draws compacted validCount (base then overlay).
    const single = makeMockWebGpu()
    Object.defineProperty(globalThis.navigator, 'gpu', { configurable: true, value: single.gpu })
    const [, drawSingle, destroySingle] = await renderer(single.makeCanvas('base', 100, 100), () => assert.fail('unexpected fail'), null)
    const sQuads = mkQuads([
      [1, QUAD_OVERLAY | QUAD_CLIP_INDEX | (0 << 16)],
      [2, QUAD_CLIP_INDEX | (4 << 16)],
      [3, 0],
    ])
    drawSingle({ quads: sQuads, count: 3, clips: clips2.subarray(0, STRIDE.clip), clipCount: 1 }, 100, 100, 1)
    assert.deepEqual(readXs(single.writes.find(w => w.bufferId === 1)), [3, 1])
    assert.deepEqual(single.submits[0][0].passes[0].draws, [[6, 2, 0, 0]])
    destroySingle()

    // hasOverlayQuads ignores OOB indexed overlay quads and keeps valid indexed or inline ones.
    assert.equal(hasOverlayQuads({ quads: oobOvOnly, count: 1, clips: new Uint8Array(0), clipCount: 0 }), false)
    assert.equal(hasOverlayQuads({ quads: oobOvOnly, count: 1, clips: clips2, clipCount: 1 }), true)
    assert.equal(hasOverlayQuads({ quads: mkQuads([[1, QUAD_OVERLAY]]), count: 1, clips: null, clipCount: 0 }), true)
    assert.equal(hasOverlayQuads({ quads: null, count: 2, clips: null, clipCount: 0 }), false)
    // partitionQuads retains its 2-argument contract.
    assert.deepEqual(partitionQuads(oobOvOnly, 1), { baseCount: 0, overlayCount: 1, ordered: true })
  } finally {
    if (origGpu) Object.defineProperty(globalThis.navigator, 'gpu', origGpu)
    else delete globalThis.navigator.gpu
    globalThis.fetch = origFetch
    console.warn = origWarn
    if (origUsage === undefined) delete globalThis.GPUBufferUsage
    else globalThis.GPUBufferUsage = origUsage
  }

  // drawQuads2d and readRuns normalize clips via validCount: non-ArrayBufferView clips drop indexed quads and fail closed to emptyClip() on runs.
  const oneQuad = new ArrayBuffer(STRIDE.quad)
  writeQuad(oneQuad, 0, { rect: [0, 0, 10, 10], flags: QUAD_CLIP_INDEX })
  const oneRun = new ArrayBuffer(256 + STRIDE.run)
  new Uint8Array(oneRun, 0, 1)[0] = 97
  const orv = new DataView(oneRun)
  orv.setFloat32(256 + RUN.rect + 8, 20, true)
  orv.setFloat32(256 + RUN.rect + 12, 12, true)
  orv.setUint32(256 + RUN.clip, 0, true)
  orv.setUint32(256 + RUN.byteOff, 0, true)
  orv.setUint32(256 + RUN.byteLen, 1, true)
  orv.setUint16(256 + RUN.sizeMilli, 12 * 64, true)
  orv.setUint8(256 + RUN.align, RUN_CLIP_INDEX)
  for (const bad of [{ byteLength: 32 }, new ArrayBuffer(32), 'bad']) {
    const c = makeFakeCtx()
    drawQuads2d(c.ctx, { quads: new Uint8Array(oneQuad), count: 1, clips: bad, clipCount: 1 }, 40, 40, 1)
    assert.deepEqual(c.clips, [])
    assert.deepEqual(c.ops, [])
    const badRuns = readRuns(oneRun, 256, 1, 0, 1, bad, 1)
    assert.deepEqual([badRuns[0].bounds, badRuns[0].radii], [[-1, -1, 0, 0], null])
  }
  const writeClip = (buf, idx, rect, radii = [0, 0, 0, 0], byteOffset = 0) => {
    const dv = new DataView(buf, byteOffset + idx * STRIDE.clip, STRIDE.clip)
    for (let i = 0; i < 4; i++) {
      dv.setFloat32(CLIP.rect + i * 4, rect[i], true)
      dv.setFloat32(CLIP.radii + i * 4, radii[i], true)
    }
  }
  const oneClip = new ArrayBuffer(STRIDE.clip)
  writeClip(oneClip, 0, [2, 3, 20, 10], [0, 0, 0, 0])
  assert.deepEqual(readRuns(oneRun, 256, 1, 0, 1, new Uint8Array(oneClip), 1)[0].bounds, [2, 3, 20, 10])
  for (const clipCount of [Infinity, NaN, -1, '1']) {
    const c = readRuns(oneRun, 256, 1, 0, 1, new Uint8Array(oneClip), clipCount)
    assert.deepEqual([c[0].bounds, c[0].radii], [[-1, -1, 0, 0], null])
  }
  const lc = makeFakeCtx()
  labels(lc.ctx, [
    { text: 'a', face: 0, size: 12, align: 0, overlay: false, ink: '#fff', x: 0, y: 0, w: 20, h: 12, bounds: [1, 2, 30, 20], radii: [4, -2, NaN, Infinity] },
    { text: 'b', face: 0, size: 12, align: 0, overlay: false, ink: '#fff', x: 0, y: 0, w: 20, h: 12, bounds: [1, 2, 30, 20], radii: [-1, NaN, 0, Infinity] },
  ], 100, 100, 1)
  assert.deepEqual(lc.clips, [
    { kind: 'roundRect', rect: [1, 2, 30, 20], radii: [4, 0, 0, 0] },
    { kind: 'rect', rect: [0, 0, 20, 12], radii: null },
    { kind: 'rect', rect: [1, 2, 30, 20], radii: null },
    { kind: 'rect', rect: [0, 0, 20, 12], radii: null },
  ])
})

// 24. host.js data-height clamping, point() guard, pointer capture latch, window.on* preservation, and teardown.
{
  const withHostEnv = async ({ dataHeight, clientWidth = 200, clientHeight = 120, fakeOverrides = {}, getContext = null, gpu = undefined, fetch: fetchOverride = null }, fn) => {
    const { doc, root, makeEl } = makeMockDom({ getContext })
    const surface = makeEl('div', 'surface')
    surface.clientWidth = clientWidth
    surface.clientHeight = clientHeight
    if (dataHeight !== undefined) surface.dataset.height = dataHeight
    const back = makeEl('canvas', 'back')
    const lbl = makeEl('canvas', 'labels')
    const access = makeEl('div', 'access')
    surface.appendChild(back)
    surface.appendChild(lbl)
    surface.appendChild(access)
    root.appendChild(surface)
    for (const id of ['status', 'renderer', 'counter', 'stats', 'error', 'back-toggle', 'labels-toggle', 'inspect']) {
      const n = makeEl('div', id)
      if (id === 'error') n.hidden = true
      root.appendChild(n)
    }
    let rect = { left: 10, top: 20, width: 200, height: 100 }
    surface.getBoundingClientRect = () => rect
    const opened = []
    let closed = 0, disconnected = 0, resizeCb = null
    const fake = makeFakeWasm({
      open_surface(w, h, r) { opened.push([w, h, r]); return 1n },
      close_surface() { closed++; return 1 },
      ...fakeOverrides,
    })
    const winObj = makeMockWindow()
    const rafs = new Map(), timers = new Map()
    const cancelledRafs = [], cancelledTimers = []
    let nextRaf = 1, nextTimer = 1, nowMs = 1000
    const orig = {
      doc: globalThis.document,
      win: globalThis.window,
      mm: globalThis.matchMedia,
      ro: globalThis.ResizeObserver,
      dpr: globalThis.devicePixelRatio,
      fetch: globalThis.fetch,
      raf: globalThis.requestAnimationFrame,
      caf: globalThis.cancelAnimationFrame,
      st: globalThis.setTimeout,
      ct: globalThis.clearTimeout,
      perfNow: performance.now,
      gpu: Object.getOwnPropertyDescriptor(globalThis.navigator ?? {}, 'gpu'),
    }
    globalThis.document = doc
    globalThis.window = winObj
    globalThis.matchMedia = () => ({ matches: true })
    globalThis.devicePixelRatio = 1
    globalThis.ResizeObserver = class {
      constructor(cb) { resizeCb = cb }
      observe() {}
      disconnect() { disconnected++ }
    }
    globalThis.fetch = fetchOverride ?? (async () => ({ ok: true, async arrayBuffer() { return new Uint8Array(0).buffer } }))
    globalThis.requestAnimationFrame = cb => { const id = nextRaf++; rafs.set(id, cb); return id }
    globalThis.cancelAnimationFrame = id => { cancelledRafs.push(id); rafs.delete(id) }
    globalThis.setTimeout = (cb, ms) => { const id = nextTimer++; timers.set(id, { cb, ms }); return id }
    globalThis.clearTimeout = id => { cancelledTimers.push(id); timers.delete(id) }
    performance.now = () => nowMs
    Object.defineProperty(globalThis.navigator, 'gpu', { configurable: true, value: gpu })
    try {
      await withMockWasm(fake.exports, () => fn({
        doc, surface, access, winObj, fake, makeEl,
        opened, getClosed: () => closed, getDisconnected: () => disconnected,
        setRect: r => { rect = r },
        triggerResize: () => resizeCb?.(),
        rafs, timers, cancelledRafs, cancelledTimers,
        setNow: t => { nowMs = t },
      }))
    } finally {
      if (orig.doc === undefined) delete globalThis.document; else globalThis.document = orig.doc
      if (orig.win === undefined) delete globalThis.window; else globalThis.window = orig.win
      if (orig.mm === undefined) delete globalThis.matchMedia; else globalThis.matchMedia = orig.mm
      if (orig.ro === undefined) delete globalThis.ResizeObserver; else globalThis.ResizeObserver = orig.ro
      if (orig.dpr === undefined) delete globalThis.devicePixelRatio; else globalThis.devicePixelRatio = orig.dpr
      globalThis.fetch = orig.fetch
      if (orig.raf === undefined) delete globalThis.requestAnimationFrame; else globalThis.requestAnimationFrame = orig.raf
      if (orig.caf === undefined) delete globalThis.cancelAnimationFrame; else globalThis.cancelAnimationFrame = orig.caf
      globalThis.setTimeout = orig.st
      globalThis.clearTimeout = orig.ct
      performance.now = orig.perfNow
      if (orig.gpu) Object.defineProperty(globalThis.navigator, 'gpu', orig.gpu)
      else delete globalThis.navigator.gpu
    }
  }

  // Negative, zero, NaN, and non-finite data-height clamp to 0 (fall back to clientHeight or 134).
  for (const bad of ['-50', '0', '-0', 'NaN', 'abc', 'Infinity', '-Infinity', 'auto']) {
    await withHostEnv({ dataHeight: bad, clientHeight: 120 }, async ({ surface, opened, fake }) => {
      const stop = await start()
      assert.equal(surface.style.height, undefined)
      assert.deepEqual(opened, [[200, 120, 1]])
      assert.equal(fake.calls.steps[0].kind, EV.resize)
      assert.equal(fake.calls.steps[0].b, 120 * 16)
      stop()
    })
  }
  await withHostEnv({ dataHeight: '-20', clientHeight: 0 }, async ({ opened, fake }) => {
    const stop = await start()
    assert.deepEqual(opened, [[200, 134, 1]])
    assert.equal(fake.calls.steps.length, 0)
    stop()
  })
  await withHostEnv({ dataHeight: '220', clientHeight: 120 }, async ({ surface, opened, fake }) => {
    const stop = await start()
    assert.equal(surface.style.height, '220px')
    assert.deepEqual(opened, [[200, 220, 1]])
    assert.equal(fake.calls.steps[0].b, 220 * 16)
    stop()
  })

  // Pre-existing window.on* / surface.onpointerdown / toggle.onchange are preserved; teardown is idempotent.
  await withHostEnv({}, async ({ doc, surface, winObj, getClosed, getDisconnected }) => {
    const origBlur = () => {}
    const origResize = () => {}
    const origPageHide = () => {}
    const origDown = () => {}
    const origToggle = () => {}
    winObj.onblur = origBlur
    winObj.onresize = origResize
    winObj.onpagehide = origPageHide
    surface.onpointerdown = origDown
    doc.getElementById('back-toggle').onchange = origToggle
    let callerResize = 0
    winObj.addEventListener('resize', () => { callerResize++ })
    const stop = await start()
    assert.equal(typeof stop, 'function')
    assert.equal(winObj.onblur, origBlur)
    assert.equal(winObj.onresize, origResize)
    assert.equal(winObj.onpagehide, origPageHide)
    assert.equal(surface.onpointerdown, origDown)
    assert.equal(doc.getElementById('back-toggle').onchange, origToggle)
    assert.equal(winObj.listeners.get('blur').size, 1)
    assert.equal(winObj.listeners.get('resize').size, 2)
    assert.equal(winObj.listeners.get('pagehide').size, 1)
    stop()
    stop()
    assert.equal(getClosed(), 1)
    assert.equal(getDisconnected(), 1)
    assert.equal(winObj.onblur, origBlur)
    assert.equal(winObj.onresize, origResize)
    assert.equal(winObj.onpagehide, origPageHide)
    assert.equal(surface.onpointerdown, origDown)
    assert.equal(doc.getElementById('back-toggle').onchange, origToggle)
    assert.equal(winObj.listeners.get('blur').size, 0)
    assert.equal(winObj.listeners.get('resize').size, 1)
    assert.equal(winObj.listeners.get('pagehide').size, 0)
    winObj.emit('resize', {})
    assert.equal(callerResize, 1)
  })

  // point() zero-size guard, setPointerCapture throw/cancel/lost/blur/teardown latch release, and input bypass.
  await withHostEnv({}, async ({ surface, winObj, fake, setRect, makeEl }) => {
    const captures = [], releases = []
    let throwCapture = false, throwRelease = false
    const held = new Set()
    surface.setPointerCapture = id => {
      captures.push(id)
      if (throwCapture) throw new Error('NotFoundError')
      held.add(id)
    }
    surface.hasPointerCapture = id => held.has(id)
    surface.releasePointerCapture = id => {
      releases.push(id)
      held.delete(id)
      if (throwRelease) throw new Error('NotFoundError')
    }
    const stop = await start()
    fake.calls.steps.length = 0
    const pe = extra => ({ button: 0, isPrimary: true, pointerId: 1, clientX: 110, clientY: 70, target: surface, preventDefault() {}, ...extra })

    // Zero, negative, and NaN bounding boxes never emit steps or capture pointers.
    for (const badRect of [
      { left: 0, top: 0, width: 0, height: 100 },
      { left: 0, top: 0, width: 100, height: 0 },
      { left: 0, top: 0, width: -10, height: 100 },
      { left: 0, top: 0, width: NaN, height: 100 },
      null,
    ]) {
      setRect(badRect)
      emitEvent(surface, 'pointermove', pe())
      emitEvent(surface, 'pointerdown', pe())
    }
    assert.equal(fake.calls.steps.length, 0)
    assert.equal(captures.length, 0)

    // Throwing setPointerCapture falls back to capture-phase window pointerup/cancel listeners.
    setRect({ left: 10, top: 20, width: 200, height: 100 })
    throwCapture = true
    emitEvent(surface, 'pointerdown', pe({ pointerId: 3, clientX: 110, clientY: 70 }))
    assert.equal(winObj.captureListeners.get('pointerup')?.size ?? 0, 1)
    assert.equal(winObj.captureListeners.get('pointercancel')?.size ?? 0, 1)
    assert.equal(winObj.bubbleListeners.get('pointerup')?.size ?? 0, 0)
    assert.equal(winObj.bubbleListeners.get('pointercancel')?.size ?? 0, 0)
    emitEvent(surface, 'pointermove', pe({ pointerId: 3, clientX: 110, clientY: 45 }))
    const up3 = pe({ pointerId: 3, clientX: 110, clientY: 45 })
    // On #surface, window capture fires before #surface target; coordinates match and EV.up fires once.
    winObj.emitCapture('pointerup', up3)
    emitEvent(surface, 'pointerup', up3)
    assert.equal(winObj.listeners.get('pointerup')?.size ?? 0, 0)
    assert.equal(winObj.listeners.get('pointercancel')?.size ?? 0, 0)
    assert.equal(winObj.captureListeners.get('pointerup')?.size ?? 0, 0)
    assert.equal(winObj.captureListeners.get('pointercancel')?.size ?? 0, 0)
    assert.deepEqual(captures, [3])
    assert.deepEqual(releases, [])
    assert.deepEqual(fake.calls.steps.map(s => [s.kind, s.a, s.b]), [
      [EV.down, 1600, 960],
      [EV.move, 1600, 480],
      [EV.up, 1600, 480],
    ])

    // External element calling stopPropagation() on pointerup/pointercancel cannot block capture cleanup.
    fake.calls.steps.length = 0
    const extTarget = makeEl('div')
    const dispatchToExternal = (type, ev) => {
      let stopped = false
      const wrapped = { ...ev, target: extTarget, stopPropagation() { stopped = true } }
      winObj.emitCapture(type, wrapped)
      wrapped.stopPropagation()
      if (!stopped) winObj.emitBubble(type, wrapped)
    }
    emitEvent(surface, 'pointerdown', pe({ pointerId: 31, clientX: 110, clientY: 70 }))
    dispatchToExternal('pointerup', pe({ pointerId: 31, clientX: 160, clientY: 95 }))
    assert.equal(winObj.listeners.get('pointerup')?.size ?? 0, 0)
    assert.equal(winObj.listeners.get('pointercancel')?.size ?? 0, 0)
    emitEvent(surface, 'pointerdown', pe({ pointerId: 32, clientX: 60, clientY: 45 }))
    dispatchToExternal('pointercancel', pe({ pointerId: 32 }))
    assert.equal(winObj.listeners.get('pointerup')?.size ?? 0, 0)
    assert.equal(winObj.listeners.get('pointercancel')?.size ?? 0, 0)
    assert.deepEqual(fake.calls.steps.map(s => [s.kind, s.a, s.b]), [
      [EV.down, 1600, 960],
      [EV.up, 2400, 1440],
      [EV.down, 800, 480],
      [EV.blur, 0, 0],
    ])

    // Release outside #surface (window pointerup only) clears latch and removes window listeners.
    fake.calls.steps.length = 0
    emitEvent(surface, 'pointerdown', pe({ pointerId: 4, clientX: 110, clientY: 70 }))
    winObj.emit('pointerup', pe({ pointerId: 99, clientX: 10, clientY: 20 })) // wrong pointerId ignored
    assert.equal(winObj.listeners.get('pointerup')?.size ?? 0, 1)
    winObj.emit('pointerup', pe({ pointerId: 4, clientX: 260, clientY: 170 }))
    assert.equal(winObj.listeners.get('pointerup')?.size ?? 0, 0)
    assert.equal(winObj.listeners.get('pointercancel')?.size ?? 0, 0)
    // Subsequent pointerdown succeeds; window pointercancel also clears latch and removes listeners.
    emitEvent(surface, 'pointerdown', pe({ pointerId: 13, clientX: 60, clientY: 45 }))
    winObj.emit('pointercancel', pe({ pointerId: 13 }))
    assert.equal(winObj.listeners.get('pointerup')?.size ?? 0, 0)
    assert.equal(winObj.listeners.get('pointercancel')?.size ?? 0, 0)
    assert.deepEqual(fake.calls.steps.map(s => [s.kind, s.a, s.b]), [
      [EV.down, 1600, 960],
      [EV.up, 4000, 2880],
      [EV.down, 800, 480],
      [EV.blur, 0, 0],
    ])
    fake.calls.steps.length = 0
    captures.length = 0
    throwCapture = false

    // Normal down -> move -> up (with throwing releasePointerCapture guarded; no window fallback listeners).
    throwRelease = true
    emitEvent(surface, 'pointerdown', pe({ pointerId: 5, clientX: 110, clientY: 70 }))
    assert.equal(winObj.listeners.get('pointerup')?.size ?? 0, 0)
    assert.equal(winObj.listeners.get('pointercancel')?.size ?? 0, 0)
    // Non-primary / secondary pointer events ignored while captured.
    emitEvent(surface, 'pointerdown', pe({ pointerId: 6 }))
    emitEvent(surface, 'pointermove', pe({ pointerId: 6, clientX: 150, clientY: 70 }))
    emitEvent(surface, 'pointermove', pe({ pointerId: 5, clientX: 110, clientY: 45 }))
    emitEvent(surface, 'pointerleave', pe({ pointerId: 5 })) // ignored while captured
    emitEvent(surface, 'pointerup', pe({ pointerId: 5, clientX: 60, clientY: 70 }))
    assert.deepEqual(fake.calls.steps.map(s => [s.kind, s.a, s.b]), [
      [EV.down, 1600, 960],
      [EV.move, 1600, 480],
      [EV.up, 800, 960],
    ])
    assert.deepEqual(releases, [5])
    throwRelease = false

    // pointerleave emits (-16, -16) when uncaptured; secondary button / non-primary ignored.
    fake.calls.steps.length = 0
    emitEvent(surface, 'pointerleave', {})
    emitEvent(surface, 'pointerdown', pe({ button: 2 }))
    emitEvent(surface, 'pointerdown', pe({ isPrimary: false }))
    assert.deepEqual(fake.calls.steps.map(s => [s.kind, s.a, s.b]), [[EV.move, -16, -16]])

    // pointercancel, lostpointercapture, and window blur each clear the capture latch.
    for (const [evName, pid] of [['pointercancel', 7], ['lostpointercapture', 8], ['blur', 9]]) {
      fake.calls.steps.length = 0
      emitEvent(surface, 'pointerdown', pe({ pointerId: pid }))
      if (evName === 'blur') winObj.emit('blur', {})
      else {
        emitEvent(surface, evName, pe({ pointerId: pid + 100 })) // wrong pointerId ignored
        assert.equal(fake.calls.steps.length, 1)
        emitEvent(surface, evName, pe({ pointerId: pid }))
      }
      assert.deepEqual(fake.calls.steps.map(s => s.kind), [EV.down, EV.blur])
    }

    // pointerup after box collapses mid-drag releases latch and sends EV.blur instead of NaN.
    fake.calls.steps.length = 0
    emitEvent(surface, 'pointerdown', pe({ pointerId: 10 }))
    setRect({ left: 0, top: 0, width: 0, height: 0 })
    emitEvent(surface, 'pointerup', pe({ pointerId: 10 }))
    assert.deepEqual(fake.calls.steps.map(s => s.kind), [EV.down, EV.blur])

    // Input target bypasses capture latch and ignores pointermove.
    setRect({ left: 10, top: 20, width: 200, height: 100 })
    const inp = makeEl('input')
    fake.calls.steps.length = 0
    emitEvent(surface, 'pointerdown', pe({ pointerId: 11, target: inp }))
    emitEvent(surface, 'pointermove', pe({ pointerId: 11, target: inp }))
    assert.deepEqual(fake.calls.steps.map(s => s.kind), [EV.down, EV.blur])
    assert.equal(held.size, 0)

    // teardown releases any active pointer capture and uncaptured window fallback listeners.
    emitEvent(surface, 'pointerdown', pe({ pointerId: 12 }))
    assert.equal(held.has(12), true)
    stop()
    assert.equal(held.has(12), false)
    assert.equal(winObj.listeners.get('pointerup')?.size ?? 0, 0)
    assert.equal(winObj.listeners.get('pointercancel')?.size ?? 0, 0)
    fake.calls.steps.length = 0
    emitEvent(surface, 'pointermove', pe({ pointerId: 12 }))
    assert.equal(fake.calls.steps.length, 0)
  })

  // teardown while an uncaptured pointer is active removes window fallback listeners.
  await withHostEnv({}, async ({ surface, winObj }) => {
    surface.setPointerCapture = () => { throw new Error('NotFoundError') }
    const stop = await start()
    emitEvent(surface, 'pointerdown', { button: 0, isPrimary: true, pointerId: 1, clientX: 50, clientY: 50, target: surface, preventDefault() {} })
    assert.equal(winObj.listeners.get('pointerup')?.size ?? 0, 1)
    assert.equal(winObj.listeners.get('pointercancel')?.size ?? 0, 1)
    stop()
    assert.equal(winObj.listeners.get('pointerup')?.size ?? 0, 0)
    assert.equal(winObj.listeners.get('pointercancel')?.size ?? 0, 0)
  })

  // 25. host.js keyboard handling, layer toggles, wakeup scheduler, and non-fatal vs trap errors.
  await withHostEnv({}, async ({ doc, surface, access, winObj, fake, rafs, timers, cancelledRafs, cancelledTimers, setNow, getClosed, getDisconnected, makeEl }) => {
    let stepCalls = 0
    let failStep = null
    const origStep = fake.exports.step_surface
    fake.headerState.flags = FLAG_ANIMATING
    fake.exports.step_surface = (...args) => {
      stepCalls++
      if (failStep) {
        const mode = failStep
        failStep = null
        if (mode === 'trap') throw new WebAssembly.RuntimeError('unreachable')
        fake.headerState.abi = 1
      } else {
        fake.headerState.abi = ABI_VERSION
      }
      return origStep(...args)
    }

    const stop = await start()
    // Initial resize stepped with FLAG_ANIMATING -> schedules rAF.
    assert.equal(rafs.size, 1)
    assert.equal(doc.getElementById('counter').textContent, '1 · moving')
    const [rafId1, rafCb1] = [...rafs.entries()][0]

    // Next step returns FLAG_HAS_DEADLINE (250 ms out) -> schedules timer; then huge deadline clamps.
    fake.headerState.flags = FLAG_HAS_DEADLINE
    fake.headerState.deadlineNs = 1_250_000_000n
    rafs.delete(rafId1)
    rafCb1()
    assert.equal(timers.size, 1)
    const [tId1, t1] = [...timers.entries()][0]
    assert.equal(t1.ms, 250)
    assert.equal(doc.getElementById('counter').textContent, '2 · waiting')

    // Re-stepping while timer is pending cancels it and clamps past/overflow deadlines.
    setNow(1000)
    fake.headerState.deadlineNs = BigInt(MAX_TIMEOUT_MS + 5000) * 1_000_000n
    const keyEv = extra => ({ key: 'r', shiftKey: false, metaKey: false, altKey: false, ctrlKey: false, isComposing: false, repeat: false, target: access, prevented: false, preventDefault() { this.prevented = true }, ...extra })
    fake.calls.steps.length = 0
    const eR = keyEv({ key: 'r' })
    access.onkeydown(eR)
    assert.equal(eR.prevented, true)
    assert.deepEqual(cancelledTimers, [tId1])
    const [tId2, t2] = [...timers.entries()][0]
    assert.equal(t2.ms, MAX_TIMEOUT_MS)

    // Keyboard edge cases: Enter, Shift+R, repeat (prevents without send), Tab, modifiers, input target.
    fake.headerState.flags = 0
    const eEnter = keyEv({ key: 'Enter' })
    const eShift = keyEv({ key: 'R', shiftKey: true })
    const eRep = keyEv({ key: 'a', repeat: true })
    const eTab = keyEv({ key: 'Tab' })
    const eMeta = keyEv({ key: 'r', metaKey: true })
    const eCtrl = keyEv({ key: 'r', ctrlKey: true })
    const eAlt = keyEv({ key: 'r', altKey: true })
    const eComp = keyEv({ key: 'r', isComposing: true })
    const eInp = keyEv({ key: 'r', target: makeEl('input') })
    for (const ev of [eEnter, eShift, eRep, eTab, eMeta, eCtrl, eAlt, eComp, eInp]) access.onkeydown(ev)
    assert.equal(eEnter.prevented, true)
    assert.equal(eShift.prevented, true)
    assert.equal(eRep.prevented, true)
    assert.equal(eTab.prevented, false)
    assert.equal(eMeta.prevented, false)
    assert.equal(eCtrl.prevented, false)
    assert.equal(eAlt.prevented, false)
    assert.equal(eComp.prevented, false)
    assert.equal(eInp.prevented, false)
    assert.deepEqual(fake.calls.steps.map(s => [s.kind, s.mods, s.a]), [
      [EV.key, 0, 114],
      [EV.key, 0, 13],
      [EV.key, 2, 82],
    ])
    assert.ok(cancelledTimers.includes(tId2))
    assert.equal(doc.getElementById('counter').textContent.endsWith('at rest'), true)

    // Layer toggles update visibility and CSS classes.
    const accessOv = doc.getElementById('access-overlay')
    emitEvent(doc.getElementById('back-toggle'), 'change', { target: { checked: false } })
    assert.equal(doc.getElementById('back').style.visibility, 'hidden')
    assert.equal(doc.getElementById('overlay').style.visibility, 'hidden')
    assert.equal(access.classList.contains('no-shapes'), true)
    assert.equal(accessOv.classList.contains('no-shapes'), true)
    emitEvent(doc.getElementById('labels-toggle'), 'change', { target: { checked: false } })
    assert.equal(doc.getElementById('labels').style.visibility, 'hidden')
    assert.equal(doc.getElementById('overlay-labels').style.visibility, 'hidden')
    emitEvent(doc.getElementById('inspect'), 'change', { target: { checked: true } })
    assert.equal(access.classList.contains('inspect'), true)
    assert.equal(accessOv.classList.contains('inspect'), true)

    // Past deadline clamps to 0; teardown cancels pending rAF and stale callback is a no-op.
    fake.headerState.flags = FLAG_HAS_DEADLINE
    fake.headerState.deadlineNs = 500_000_000n
    access.onkeydown(keyEv({ key: 'x' }))
    assert.equal([...timers.values()][0].ms, 0)

    // Non-first-step non-trap failure clears pending schedule without closing Wasm.
    failStep = 'abi'
    access.onkeydown(keyEv({ key: 'y' }))
    assert.equal(timers.size, 0)
    assert.equal(getClosed(), 0)
    assert.equal(doc.getElementById('error').hidden, false)

    // Schedule rAF then trap on next step -> tears down host (skips close_surface on dead Wasm) and cancels rAF.
    fake.headerState.flags = FLAG_ANIMATING
    access.onkeydown(keyEv({ key: 'z' }))
    const staleRaf = [...rafs.entries()][0]
    failStep = 'trap'
    access.onkeydown(keyEv({ key: 'q' }))
    assert.ok(cancelledRafs.includes(staleRaf[0]))
    assert.equal(getDisconnected(), 1)
    assert.equal(getClosed(), 0)
    assert.equal(winObj.listeners.get('pagehide')?.size ?? 0, 0)
    assert.deepEqual(surface.children.map(c => c.id), ['back', 'labels', 'access'])
    const callsAfterTrap = stepCalls
    staleRaf[1]()
    assert.equal(stepCalls, callsAfterTrap)
    stop()
  })

  // Edit callback from start() forwards edits to edit_surface and tears down on trap.
  await withHostEnv({}, async ({ doc, access, fake, getClosed, getDisconnected }) => {
    const origStep = fake.exports.step_surface
    fake.exports.step_surface = (h, nowNs, kind, mods, a, b, headerPtr) => {
      const r = origStep(h, nowNs, kind, mods, a, b, headerPtr)
      new DataView(fake.memory.buffer, headerPtr, 128).setUint32(HEADER.controls, 1, true)
      return r
    }
    fake.exports.read_surface_controls = (_h, ptr) => {
      const dv = new DataView(fake.memory.buffer, ptr, STRIDE.control)
      dv.setBigUint64(A11Y.id, 77n, true)
      dv.setUint8(A11Y.role, ROLE.textField)
      return 1
    }
    const stop = await start()
    const inp = access.children[0]
    assert.equal(inp.tagName, 'INPUT')
    inp.onbeforeinput({ inputType: 'insertText', data: 'a', cancelable: true, isComposing: false, preventDefault() {} })
    assert.equal(fake.calls.edits.length, 1)
    assert.deepEqual([fake.calls.edits[0].id, fake.calls.edits[0].cmd, fake.calls.edits[0].text], [77n, EDIT_OP.type, 'a'])
    fake.exports.edit_surface = () => { throw new WebAssembly.RuntimeError('edit trap') }
    inp.onbeforeinput({ inputType: 'insertText', data: 'b', cancelable: true, isComposing: false, preventDefault() {} })
    assert.equal(getDisconnected(), 1)
    assert.equal(getClosed(), 0)
    assert.equal(doc.getElementById('error').hidden, false)
    stop()
  })

  // Non-trap edit failure (blood_alloc returns 0 -> Error, ui.dead stays false) clears the pending
  // rAF/timer without tearing down the live host, reports the error once, and never steps again.
  for (const mode of ['raf', 'timer']) {
    await withHostEnv({}, async ({ doc, surface, access, winObj, fake, rafs, timers, cancelledRafs, cancelledTimers, getClosed, getDisconnected }) => {
      const origStep = fake.exports.step_surface
      fake.exports.step_surface = (h, nowNs, kind, mods, a, b, headerPtr) => {
        const r = origStep(h, nowNs, kind, mods, a, b, headerPtr)
        new DataView(fake.memory.buffer, headerPtr, 128).setUint32(HEADER.controls, 1, true)
        return r
      }
      fake.exports.read_surface_controls = (_h, ptr) => {
        const dv = new DataView(fake.memory.buffer, ptr, STRIDE.control)
        dv.setBigUint64(A11Y.id, 77n, true)
        dv.setUint8(A11Y.role, ROLE.textField)
        return 1
      }
      if (mode === 'raf') {
        fake.headerState.flags = FLAG_ANIMATING
      } else {
        fake.headerState.flags = FLAG_HAS_DEADLINE
        fake.headerState.deadlineNs = 5_000_000_000n
      }
      const stop = await start()
      const errEl = doc.getElementById('error')
      let errText = errEl.textContent, failCalls = 0
      Object.defineProperty(errEl, 'textContent', {
        configurable: true,
        get: () => errText,
        set: v => { errText = v; failCalls++ },
      })
      const inp = access.children[0]
      assert.equal(inp.tagName, 'INPUT')
      const stepsBefore = fake.calls.steps.length
      if (mode === 'raf') {
        assert.equal(rafs.size, 1)
        const id = [...rafs.keys()][0]
        fake.setFailNextAlloc()
        inp.onbeforeinput({ inputType: 'insertText', data: 'b', cancelable: true, isComposing: false, preventDefault() {} })
        assert.ok(cancelledRafs.includes(id))
        assert.equal(rafs.size, 0)
      } else {
        assert.equal(timers.size, 1)
        const id = [...timers.keys()][0]
        fake.setFailNextAlloc()
        inp.onbeforeinput({ inputType: 'insertText', data: 'b', cancelable: true, isComposing: false, preventDefault() {} })
        assert.ok(cancelledTimers.includes(id))
        assert.equal(timers.size, 0)
      }
      assert.equal(getClosed(), 0)
      assert.equal(getDisconnected(), 0)
      assert.equal(winObj.listeners.get('pagehide')?.size ?? 0, 1)
      assert.equal(errEl.hidden, false)
      assert.equal(errEl.textContent, 'Wasm allocation failed (16 bytes)')
      assert.equal(failCalls, 1)
      assert.equal(fake.calls.steps.length, stepsBefore)
      assert.deepEqual(surface.children.map(c => c.id), ['back', 'labels', 'access', 'overlay', 'overlay-labels', 'access-overlay'])
      stop()
    })
  }

  // Stale rAF callback after explicit teardown is a no-op.
  await withHostEnv({}, async ({ fake, rafs, cancelledRafs, getClosed }) => {
    fake.headerState.flags = FLAG_ANIMATING
    const stop = await start()
    const [id, cb] = [...rafs.entries()][0]
    const before = fake.calls.steps.length
    stop()
    assert.deepEqual(cancelledRafs, [id])
    assert.equal(getClosed(), 1)
    cb()
    assert.equal(fake.calls.steps.length, before)
  })

  // repaintIfInterleaved() throwing clears pending rAF/timer and surfaces the error without closing Wasm.
  {
    const text = new TextEncoder().encode('Under')
    const quadBuf = new ArrayBuffer(2 * STRIDE.quad)
    writeQuad(quadBuf, 0, { rect: [0, 0, 60, 40], flags: 0, fill: [0, 0, 0, 1] })
    writeQuad(quadBuf, 1, { rect: [0, 0, 50, 32], flags: 1 << QUAD_OVERLAY_BAND_SHIFT, fill: [0, 0, 1, 1] })
    const combined = new ArrayBuffer(256 + STRIDE.run)
    new Uint8Array(combined, 0, text.length).set(text)
    const dv = new DataView(combined)
    dv.setFloat32(256 + RUN.rect, 4, true)
    dv.setFloat32(256 + RUN.rect + 4, 4, true)
    dv.setFloat32(256 + RUN.rect + 8, 40, true)
    dv.setFloat32(256 + RUN.rect + 12, 16, true)
    dv.setUint32(256 + RUN.byteOff, 0, true)
    dv.setUint32(256 + RUN.byteLen, text.length, true)
    dv.setUint16(256 + RUN.sizeMilli, 16 * 64, true)
    dv.setUint8(256 + RUN.face, 0)
    dv.setUint8(256 + RUN.align, RUN_CLIP_INDEX | RUN_BANDED)
    dv.setUint32(256 + RUN.clip, NO_CLIP, true)
    dv.setUint32(256 + RUN.clip + 4, 0, true)
    new Uint8Array(combined, 256 + RUN.rgba, 4).set([255, 0, 0, 255])
    const hostFrame = {
      quads: new Uint8Array(quadBuf),
      runsOnly: new Uint8Array(combined).slice(256, 256 + STRIDE.run),
      textBytes: new Uint8Array(text),
    }
    const installHostFrame = fake => {
      const origStep = fake.exports.step_surface
      fake.exports.step_surface = (h, nowNs, kind, mods, a, b, headerPtr) => {
        const r = origStep(h, nowNs, kind, mods, a, b, headerPtr)
        const hv = new DataView(fake.memory.buffer, headerPtr, 128)
        hv.setUint32(HEADER.abi, ABI_VERSION, true)
        hv.setUint32(HEADER.quads, hostFrame.quads.length / STRIDE.quad, true)
        hv.setUint32(HEADER.runs, hostFrame.runsOnly.length / STRIDE.run, true)
        hv.setUint32(HEADER.textBytes, hostFrame.textBytes.length, true)
        hv.setUint32(HEADER.clips, 0, true)
        return r
      }
      fake.exports.read_surface_quads = (_h, ptr, cap) => {
        const count = hostFrame.quads.length / STRIDE.quad
        if (cap < count) return 0
        new Uint8Array(fake.memory.buffer, ptr, hostFrame.quads.length).set(hostFrame.quads)
        return count
      }
      fake.exports.read_surface_runs = (_h, ptr, cap) => {
        const count = hostFrame.runsOnly.length / STRIDE.run
        if (cap < count) return 0
        new Uint8Array(fake.memory.buffer, ptr, hostFrame.runsOnly.length).set(hostFrame.runsOnly)
        return count
      }
      fake.exports.read_surface_text = (_h, ptr, cap) => {
        if (cap < hostFrame.textBytes.length) return 0
        new Uint8Array(fake.memory.buffer, ptr, hostFrame.textBytes.length).set(hostFrame.textBytes)
        return hostFrame.textBytes.length
      }
    }
    for (const mode of ['raf', 'timer']) {
      let throwPaint = false
      const getContext = () => {
        const { ctx } = makeFakeCtx()
        const orig = ctx.setTransform
        ctx.setTransform = (...args) => {
          if (throwPaint) throw new Error('paint boom')
          return orig(...args)
        }
        return ctx
      }
      await withHostEnv({ getContext }, async ({ fake, doc, rafs, timers, cancelledRafs, cancelledTimers, setNow, getClosed }) => {
        installHostFrame(fake)
        if (mode === 'raf') {
          fake.headerState.flags = FLAG_ANIMATING
        } else {
          fake.headerState.flags = FLAG_HAS_DEADLINE
          fake.headerState.deadlineNs = 5_000_000_000n
          setNow(1000)
        }
        const stop = await start()
        if (mode === 'raf') {
          assert.equal(rafs.size, 1)
          const id = [...rafs.keys()][0]
          throwPaint = true
          emitEvent(doc.getElementById('back-toggle'), 'change', { target: { checked: false } })
          assert.ok(cancelledRafs.includes(id))
          assert.equal(rafs.size, 0)
        } else {
          assert.equal(timers.size, 1)
          const id = [...timers.keys()][0]
          throwPaint = true
          emitEvent(doc.getElementById('labels-toggle'), 'change', { target: { checked: false } })
          assert.ok(cancelledTimers.includes(id))
          assert.equal(timers.size, 0)
        }
        assert.equal(doc.getElementById('error').hidden, false)
        assert.equal(doc.getElementById('error').textContent, 'paint boom')
        assert.equal(getClosed(), 0)
        stop()
      })
    }
  }

  // Device loss routes through failRuntime(err, true): active rAF/timer is cancelled, lastFrame is
  // cleared (no repaint on toggle), error is surfaced, and the host tears down once.
  const makeHostWebGpu = ({ resolveLostRef, onLostHandler } = {}) => {
    let destroyed = 0, textures = 0, resolveLost
    const lost = new Promise(r => { resolveLost = r })
    const device = {
      createShaderModule() { return {} },
      async createRenderPipelineAsync() { return { getBindGroupLayout() { return {} } } },
      createBuffer() { return { destroy() {} } },
      createTexture() { return { createView() { return {} }, destroy() {} } },
      createBindGroup() { return {} },
      createCommandEncoder() {
        return {
          beginRenderPass() { return { setPipeline() {}, setBindGroup() {}, draw() {}, end() {} } },
          finish() { return {} },
        }
      },
      queue: { writeBuffer() {}, submit() {} },
      destroy() { destroyed++ },
      lost: onLostHandler ? {
        then(fn) {
          lost.then(() => {
            try { fn() } catch (err) { onLostHandler.err = err }
            onLostHandler.done = true
          })
        },
      } : lost,
    }
    if (resolveLostRef) resolveLostRef.get = () => resolveLost
    const gpu = {
      async requestAdapter() { return { async requestDevice() { return device } } },
      getPreferredCanvasFormat() { return 'bgra8unorm' },
    }
    const getContext = (_node, kind) => {
      if (kind === '2d') {
        return {
          globalAlpha: 1, globalCompositeOperation: 'source-over',
          shadowColor: 'rgba(0,0,0,0)', shadowBlur: 0, shadowOffsetX: 0, shadowOffsetY: 0, filter: 'none',
          setLineDash() {}, setTransform() {}, clearRect() {}, save() {}, restore() {},
          beginPath() {}, rect() {}, roundRect() {}, clip() {}, fill() {}, stroke() {}, fillText() {},
        }
      }
      assert.equal(kind, 'webgpu')
      return {
        configure() {},
        unconfigure() {},
        getCurrentTexture() { textures++; return { createView() { return {} } } },
      }
    }
    return {
      gpu, getContext, resolveLost: reason => resolveLost(reason),
      getDestroyed: () => destroyed,
      getTextures: () => textures,
    }
  }
  const webGpuFetch = async () => ({
    ok: true,
    async arrayBuffer() { return new Uint8Array(0).buffer },
    async text() { return '' },
  })
  for (const mode of ['raf', 'timer']) await withGpuTextureUsage(async () => {
    const origUsage = globalThis.GPUBufferUsage
    globalThis.GPUBufferUsage = { UNIFORM: 1, STORAGE: 2, COPY_DST: 4 }
    try {
      const env = makeHostWebGpu()
      await withHostEnv({ getContext: env.getContext, gpu: env.gpu, fetch: webGpuFetch }, async ({
        doc, surface, fake, rafs, timers, cancelledRafs, cancelledTimers, setNow, getClosed, getDisconnected,
      }) => {
        if (mode === 'raf') {
          fake.headerState.flags = FLAG_ANIMATING
        } else {
          fake.headerState.flags = FLAG_HAS_DEADLINE
          fake.headerState.deadlineNs = 5_000_000_000n
          setNow(1000)
        }
        const stop = await start()
        const errEl = doc.getElementById('error')
        let errText = errEl.textContent, failCalls = 0
        Object.defineProperty(errEl, 'textContent', {
          configurable: true,
          get: () => errText,
          set: v => { errText = v; failCalls++ },
        })
        let activeId, activeCb
        if (mode === 'raf') {
          assert.equal(rafs.size, 1)
          const entry = [...rafs.entries()][0]
          activeId = entry[0]
          activeCb = entry[1]
        } else {
          assert.equal(timers.size, 1)
          const entry = [...timers.entries()][0]
          activeId = entry[0]
          activeCb = entry[1].cb
        }
        const stepsBefore = fake.calls.steps.length
        const texturesBefore = env.getTextures()
        env.resolveLost({ reason: 'destroyed' })
        for (let i = 0; i < 8; i++) await Promise.resolve()
        if (mode === 'raf') {
          assert.ok(cancelledRafs.includes(activeId))
          assert.equal(rafs.size, 0)
        } else {
          assert.ok(cancelledTimers.includes(activeId))
          assert.equal(timers.size, 0)
        }
        assert.equal(errEl.hidden, false)
        assert.equal(errEl.textContent, 'Graphics device lost. Reload to reconnect.')
        assert.equal(failCalls, 1)
        assert.equal(env.getDestroyed(), 1)
        assert.equal(getDisconnected(), 1)
        assert.equal(getClosed(), 1)
        assert.deepEqual(surface.children.map(c => c.id), ['back', 'labels', 'access'])
        activeCb()
        emitEvent(doc.getElementById('back-toggle'), 'change', { target: { checked: false } })
        emitEvent(doc.getElementById('labels-toggle'), 'change', { target: { checked: false } })
        assert.equal(fake.calls.steps.length, stepsBefore)
        assert.equal(env.getTextures(), texturesBefore)
        stop()
        assert.equal(fake.calls.steps.length, stepsBefore)
        assert.equal(env.getTextures(), texturesBefore)
        assert.equal(rafs.size, 0)
        assert.equal(timers.size, 0)
        assert.equal(failCalls, 1)
        assert.equal(getClosed(), 1)
        assert.equal(env.getDestroyed(), 1)
      })
    } finally {
      if (origUsage === undefined) delete globalThis.GPUBufferUsage
      else globalThis.GPUBufferUsage = origUsage
    }
  })

  // Device loss before openWindow resolves rejects start(), destroys the renderer, and removes overlays.
  await withGpuTextureUsage(async () => {
    const origUsage = globalThis.GPUBufferUsage
    globalThis.GPUBufferUsage = { UNIFORM: 1, STORAGE: 2, COPY_DST: 4 }
    try {
      const ref = {}
      const env = makeHostWebGpu({ resolveLostRef: ref })
      let releaseWasm
      const wasmGate = new Promise(r => { releaseWasm = r })
      const fetch = async url => {
        if (String(url).includes('surface.wasm')) await wasmGate
        return {
          ok: true,
          async arrayBuffer() { return new Uint8Array(0).buffer },
          async text() { return '' },
        }
      }
      await withHostEnv({ getContext: env.getContext, gpu: env.gpu, fetch }, async ({
        doc, surface, fake, rafs, timers,
      }) => {
        const startPromise = start()
        const rejected = assert.rejects(() => startPromise, /Graphics device lost. Reload to reconnect./)
        for (let i = 0; i < 100 && !ref.get?.(); i++) await Promise.resolve()
        assert.ok(ref.get?.(), 'renderer device lost handler should be installed')
        env.resolveLost({ reason: 'startup' })
        for (let i = 0; i < 8; i++) await Promise.resolve()
        releaseWasm()
        await rejected
        assert.equal(env.getDestroyed(), 1)
        assert.deepEqual(surface.children.map(c => c.id), ['back', 'labels', 'access'])
        assert.equal(rafs.size, 0)
        assert.equal(timers.size, 0)
        assert.equal(fake.calls.steps.length, 0)
        assert.equal(doc.getElementById('error').hidden, true)
      })
    } finally {
      if (origUsage === undefined) delete globalThis.GPUBufferUsage
      else globalThis.GPUBufferUsage = origUsage
    }
  })

  // Device loss while WebAssembly.instantiate is pending resolves openWindow and hits the
  // post-openWindow startup-loss branch: start() rejects with the device-loss error, close runs
  // once, the renderer is destroyed, and created overlays are removed.
  await withGpuTextureUsage(async () => {
    const origUsage = globalThis.GPUBufferUsage
    globalThis.GPUBufferUsage = { UNIFORM: 1, STORAGE: 2, COPY_DST: 4 }
    try {
      const ref = {}
      const env = makeHostWebGpu({ resolveLostRef: ref })
      await withHostEnv({ getContext: env.getContext, gpu: env.gpu, fetch: webGpuFetch }, async ({
        doc, surface, fake, rafs, timers, getClosed,
      }) => {
        const instantiate = WebAssembly.instantiate
        let releaseInstantiate, instantiateReached
        const reached = new Promise(r => { instantiateReached = r })
        WebAssembly.instantiate = (...args) => new Promise(resolve => {
          releaseInstantiate = () => resolve(instantiate(...args))
          instantiateReached()
        })
        try {
          const startPromise = start()
          const rejected = assert.rejects(() => startPromise, /Graphics device lost. Reload to reconnect./)
          await reached
          assert.ok(ref.get?.(), 'renderer device lost handler should be installed')
          env.resolveLost({ reason: 'startup' })
          for (let i = 0; i < 8; i++) await Promise.resolve()
          releaseInstantiate()
          await rejected
          assert.equal(env.getDestroyed(), 1)
          assert.equal(getClosed(), 1)
          assert.deepEqual(surface.children.map(c => c.id), ['back', 'labels', 'access'])
          assert.equal(rafs.size, 0)
          assert.equal(timers.size, 0)
          assert.equal(fake.calls.steps.length, 0)
          assert.equal(doc.getElementById('error').hidden, true)
        } finally {
          WebAssembly.instantiate = instantiate
        }
      })
    } finally {
      if (origUsage === undefined) delete globalThis.GPUBufferUsage
      else globalThis.GPUBufferUsage = origUsage
    }
  })

  // Post-openWindow startup device loss with a throwing close_surface still destroys the
  // renderer, removes created overlays, and rejects start() with the original device-loss error.
  await withGpuTextureUsage(async () => {
    const origUsage = globalThis.GPUBufferUsage
    globalThis.GPUBufferUsage = { UNIFORM: 1, STORAGE: 2, COPY_DST: 4 }
    try {
      const ref = {}
      const env = makeHostWebGpu({ resolveLostRef: ref })
      let closeCalls = 0
      await withHostEnv({
        getContext: env.getContext, gpu: env.gpu, fetch: webGpuFetch,
        fakeOverrides: { close_surface() { closeCalls++; throw new Error('close boom') } },
      }, async ({
        doc, surface, fake, rafs, timers,
      }) => {
        const instantiate = WebAssembly.instantiate
        let releaseInstantiate, instantiateReached
        const reached = new Promise(r => { instantiateReached = r })
        WebAssembly.instantiate = (...args) => new Promise(resolve => {
          releaseInstantiate = () => resolve(instantiate(...args))
          instantiateReached()
        })
        try {
          const startPromise = start()
          const rejected = assert.rejects(() => startPromise, err => {
            assert.equal(err.message, 'Graphics device lost. Reload to reconnect.')
            return true
          })
          await reached
          assert.ok(ref.get?.(), 'renderer device lost handler should be installed')
          env.resolveLost({ reason: 'startup' })
          for (let i = 0; i < 8; i++) await Promise.resolve()
          releaseInstantiate()
          await rejected
          assert.equal(env.getDestroyed(), 1)
          assert.equal(closeCalls, 1)
          assert.deepEqual(surface.children.map(c => c.id), ['back', 'labels', 'access'])
          assert.equal(rafs.size, 0)
          assert.equal(timers.size, 0)
          assert.equal(fake.calls.steps.length, 0)
          assert.equal(doc.getElementById('error').hidden, true)
        } finally {
          WebAssembly.instantiate = instantiate
        }
      })
    } finally {
      if (origUsage === undefined) delete globalThis.GPUBufferUsage
      else globalThis.GPUBufferUsage = origUsage
    }
  })

  // Runtime device loss with a throwing close_surface still cancels scheduling, destroys the
  // renderer, surfaces the original device-loss error, and does not reject the lost handler.
  await withGpuTextureUsage(async () => {
    const origUsage = globalThis.GPUBufferUsage
    globalThis.GPUBufferUsage = { UNIFORM: 1, STORAGE: 2, COPY_DST: 4 }
    try {
      const outcome = { done: false, err: null }
      const env = makeHostWebGpu({ onLostHandler: outcome })
      let closeCalls = 0
      await withHostEnv({
        getContext: env.getContext, gpu: env.gpu, fetch: webGpuFetch,
        fakeOverrides: { close_surface() { closeCalls++; throw new Error('close boom') } },
      }, async ({
        doc, surface, fake, rafs, cancelledRafs,
      }) => {
        fake.headerState.flags = FLAG_ANIMATING
        const stop = await start()
        const errEl = doc.getElementById('error')
        let errText = errEl.textContent, failCalls = 0
        Object.defineProperty(errEl, 'textContent', {
          configurable: true,
          get: () => errText,
          set: v => { errText = v; failCalls++ },
        })
        assert.equal(rafs.size, 1)
        const activeId = [...rafs.keys()][0]
        env.resolveLost({ reason: 'destroyed' })
        for (let i = 0; i < 8; i++) await Promise.resolve()
        assert.ok(outcome.done, 'device.lost handler settled')
        assert.equal(outcome.err, null, 'device.lost handler must not reject')
        assert.ok(cancelledRafs.includes(activeId))
        assert.equal(rafs.size, 0)
        assert.equal(errEl.hidden, false)
        assert.equal(errEl.textContent, 'Graphics device lost. Reload to reconnect.')
        assert.equal(failCalls, 1)
        assert.equal(env.getDestroyed(), 1)
        assert.equal(closeCalls, 1)
        assert.deepEqual(surface.children.map(c => c.id), ['back', 'labels', 'access'])
        stop()
        assert.equal(closeCalls, 1)
        assert.equal(env.getDestroyed(), 1)
        assert.equal(failCalls, 1)
      })
    } finally {
      if (origUsage === undefined) delete globalThis.GPUBufferUsage
      else globalThis.GPUBufferUsage = origUsage
    }
  })
}

// 26. editor.js onkeydown (undo/redo), onbeforeinput, and onpaste (UTF-8 forward/backward offsets).
{
  const input = {
    value: '',
    selectionStart: 0,
    selectionEnd: 0,
    selectionDirection: 'forward',
    setSelectionRange(a, z, d) { this.selectionStart = a; this.selectionEnd = z; this.selectionDirection = d },
  }
  const commits = []
  const sync = bindEditor(input, 5n, (...args) => commits.push(args))
  sync({ value: 'a👍b' }, { focus: 5n, focusRev: 2n, selection: [1, 5] })
  assert.deepEqual([input.selectionStart, input.selectionEnd, input.selectionDirection], [1, 3, 'forward'])

  const kd = extra => {
    const e = { key: 'z', ctrlKey: false, metaKey: false, shiftKey: false, altKey: false, isComposing: false, prevented: false, preventDefault() { this.prevented = true }, ...extra }
    input.onkeydown(e)
    return e
  }
  assert.equal(kd({ ctrlKey: true, key: 'z' }).prevented, true)
  assert.equal(kd({ metaKey: true, key: 'Z' }).prevented, true)
  assert.equal(kd({ ctrlKey: true, shiftKey: true, key: 'z' }).prevented, true)
  assert.equal(kd({ metaKey: true, shiftKey: true, key: 'Z' }).prevented, true)
  assert.equal(kd({ ctrlKey: true, key: 'y' }).prevented, true)
  assert.equal(kd({ metaKey: true, key: 'Y' }).prevented, true)
  // Ignored keystrokes.
  assert.equal(kd({ key: 'z' }).prevented, false)
  assert.equal(kd({ ctrlKey: true, altKey: true, key: 'z' }).prevented, false)
  assert.equal(kd({ ctrlKey: true, isComposing: true, key: 'z' }).prevented, false)
  assert.equal(kd({ ctrlKey: true, key: 'a' }).prevented, false)
  assert.deepEqual(commits.map(c => c[1]), [
    EDIT_OP.undo, EDIT_OP.undo, EDIT_OP.redo, EDIT_OP.redo, EDIT_OP.redo, EDIT_OP.redo,
  ])

  commits.length = 0
  const bi = extra => {
    const e = { inputType: 'insertText', data: 'ok', cancelable: true, isComposing: false, prevented: false, preventDefault() { this.prevented = true }, ...extra }
    input.onbeforeinput(e)
    return e
  }
  assert.equal(bi({ inputType: 'insertText', data: 'ok' }).prevented, true)
  assert.equal(bi({ inputType: 'insertText', data: '' }).prevented, false)
  assert.equal(bi({ inputType: 'insertText', data: null }).prevented, false)
  assert.equal(bi({ inputType: 'deleteContentBackward' }).prevented, true)
  assert.equal(bi({ inputType: 'deleteContentForward' }).prevented, true)
  assert.equal(bi({ inputType: 'deleteByCut' }).prevented, true)
  assert.equal(bi({ inputType: 'historyUndo' }).prevented, true)
  assert.equal(bi({ inputType: 'historyRedo' }).prevented, true)
  assert.equal(bi({ inputType: 'unknownOp' }).prevented, false)
  assert.equal(bi({ inputType: 'insertText', data: 'x', cancelable: false }).prevented, false)
  assert.equal(bi({ inputType: 'insertText', data: 'x', isComposing: true }).prevented, false)
  assert.deepEqual(commits.map(c => [c[1], c[2], c[3], c[4]]), [
    [EDIT_OP.type, 1, 5, 'ok'],
    [EDIT_OP.backspace, 1, 5, 'ok'],
    [EDIT_OP.forwardDelete, 1, 5, 'ok'],
    [EDIT_OP.cut, 1, 5, 'ok'],
    [EDIT_OP.undo, 1, 5, 'ok'],
    [EDIT_OP.redo, 1, 5, 'ok'],
  ])

  // Paste across multi-byte UTF-8 with forward and backward selections, plus missing clipboardData and composing guard.
  commits.length = 0
  const paste = extra => {
    const e = { clipboardData: { getData: t => t === 'text/plain' ? 'β' : '' }, prevented: false, preventDefault() { this.prevented = true }, ...extra }
    input.onpaste(e)
    return e
  }
  assert.equal(paste().prevented, true)
  input.selectionDirection = 'backward'
  assert.equal(paste().prevented, true)
  assert.equal(paste({ clipboardData: null }).prevented, false)
  input.oncompositionstart()
  assert.equal(paste().prevented, false)
  assert.equal(kd({ ctrlKey: true, key: 'z' }).prevented, false)
  assert.equal(bi({ inputType: 'insertText', data: 'z' }).prevented, false)
  assert.deepEqual(commits, [
    [5n, EDIT_OP.paste, 1, 5, 'β', 2n],
    [5n, EDIT_OP.paste, 5, 1, 'β', 2n],
  ])
}

// 27. window.js readSurfaces decodes SurfaceWire fields/flags and handles empty, short, and overflow copies.
{
  let mode = 'empty'
  const writeSurf = (buf, off, { slotId, flags, rect, radii, clip }) => {
    const dv = new DataView(buf, off, STRIDE.surface)
    dv.setUint32(SURFACE.slotId, slotId, true)
    dv.setUint32(SURFACE.flags, flags, true)
    dv.setFloat32(SURFACE.x, rect[0], true)
    dv.setFloat32(SURFACE.y, rect[1], true)
    dv.setFloat32(SURFACE.w, rect[2], true)
    dv.setFloat32(SURFACE.h, rect[3], true)
    dv.setFloat32(SURFACE.tl, radii[0], true)
    dv.setFloat32(SURFACE.tr, radii[1], true)
    dv.setFloat32(SURFACE.br, radii[2], true)
    dv.setFloat32(SURFACE.bl, radii[3], true)
    dv.setFloat32(SURFACE.clipX, clip[0], true)
    dv.setFloat32(SURFACE.clipY, clip[1], true)
    dv.setFloat32(SURFACE.clipW, clip[2], true)
    dv.setFloat32(SURFACE.clipH, clip[3], true)
  }
  const fake = makeFakeWasm({
    read_surface_surfaces(_h, ptr, cap) {
      if (mode === 'full') {
        writeSurf(fake.memory.buffer, ptr, {
          slotId: 7, flags: SURFACE_VISIBLE,
          rect: [10, 20, 300, 150], radii: [4, 6, 8, 10], clip: [0, 0, 400, 200],
        })
        writeSurf(fake.memory.buffer, ptr + STRIDE.surface, {
          slotId: 42, flags: SURFACE_OVERLAY,
          rect: [5, 15, 80, 40], radii: [0, 0, 0, 0], clip: [1, 2, 3, 4],
        })
        writeSurf(fake.memory.buffer, ptr + 2 * STRIDE.surface, {
          slotId: 99, flags: SURFACE_VISIBLE | SURFACE_OVERLAY,
          rect: [1, 2, 3, 4], radii: [5, 6, 7, 8], clip: [9, 10, 11, 12],
        })
        return 3
      }
      if (mode === 'short') {
        writeSurf(fake.memory.buffer, ptr, {
          slotId: 12, flags: SURFACE_VISIBLE,
          rect: [1, 2, 3, 4], radii: [0, 0, 0, 0], clip: [0, 0, 0, 0],
        })
        return 1
      }
      if (mode === 'overflow') return cap + 1
      return 0
    },
  })
  await withMockWasm(fake.exports, async () => {
    const win = await openWindow(new Uint8Array(0), 400, 200, true)
    assert.deepEqual(win.step(1).surfaces, [])

    mode = 'full'
    fake.headerState.surfaces = 3
    assert.deepEqual(win.step(2).surfaces, [
      { slotId: 7, visible: true, overlay: false, rect: [10, 20, 300, 150], radii: [4, 6, 8, 10], clip: [0, 0, 400, 200] },
      { slotId: 42, visible: false, overlay: true, rect: [5, 15, 80, 40], radii: [0, 0, 0, 0], clip: [1, 2, 3, 4] },
      { slotId: 99, visible: true, overlay: true, rect: [1, 2, 3, 4], radii: [5, 6, 7, 8], clip: [9, 10, 11, 12] },
    ])

    // Short copy hides stale slots 1..2.
    mode = 'short'
    fake.headerState.surfaces = 3
    assert.deepEqual(win.step(3).surfaces, [
      { slotId: 12, visible: true, overlay: false, rect: [1, 2, 3, 4], radii: [0, 0, 0, 0], clip: [0, 0, 0, 0] },
    ])

    // got > cap hides stale heap.
    mode = 'overflow'
    fake.headerState.surfaces = 2
    assert.deepEqual(win.step(4).surfaces, [])
    win.close()
  })
}

// 28. render.js isSuppressedQuad matches own_clip/layer/style for focused textField marks and
//     exact gpu_encode.blood focus-ring geometry across Canvas 2D, WebGPU shapePass, and hasOverlayQuads.
await withGpuTextureUsage(async () => {
  const QUAD_SQUIRCLE = 1
  const QUAD_FROST = 16
  const writeClip = (buf, idx, rect, radii = [0, 0, 0, 0]) => {
    const dv = new DataView(buf, idx * STRIDE.clip, STRIDE.clip)
    for (let i = 0; i < 4; i++) {
      dv.setFloat32(CLIP.rect + i * 4, rect[i], true)
      dv.setFloat32(CLIP.radii + i * 4, radii[i], true)
    }
  }
  const ancestorClip = [0, 0, 300, 200]
  const fieldRect = [20, 40, 200, 32]
  const scrolledRect = [20, 0, 200, 22] // presented [20, -10, 200, 32] clipped to [0, 0, 300, 200]
  const btnRect = [20, 100, 120, 36]
  const fieldTarget = { rect: fieldRect, overlay: false }
  const ovFieldTarget = { rect: fieldRect, overlay: true }
  const scrolledTarget = { rect: scrolledRect, overlay: false }
  const btnTarget = { rect: btnRect, overlay: false }

  const clipBuf = new ArrayBuffer(3 * STRIDE.clip)
  writeClip(clipBuf, 0, fieldRect, [6, 6, 6, 6])
  writeClip(clipBuf, 1, scrolledRect, [0, 0, 6, 6])
  writeClip(clipBuf, 2, ancestorClip, [0, 0, 0, 0])
  const clipBytes = new Uint8Array(clipBuf)
  const ownClipFlag = QUAD_CLIP_INDEX | (0 << 16)
  const scrolledClipFlag = QUAD_CLIP_INDEX | (1 << 16)
  const ancestorClipFlag = QUAD_CLIP_INDEX | (2 << 16)

  const buf = new ArrayBuffer(28 * STRIDE.quad)
  // 0..4: Canvas 2D / WebGPU pass set
  writeQuad(buf, 0, { rect: fieldRect, clip: ancestorClip, fill: [0.1, 0.1, 0.1, 1] }) // field body (no QUAD_FIELD_MARK -> keep)
  writeQuad(buf, 1, { rect: [20, 40, 1.5, 32], flags: QUAD_FIELD_MARK | ownClipFlag, fill: [1, 1, 1, 1] }) // zero-pad caret (suppress)
  writeQuad(buf, 2, { rect: [5, 44, 240, 24], flags: QUAD_FIELD_MARK | ownClipFlag, fill: [0.2, 0.4, 1, 0.4] }) // overflowing selection (suppress)
  writeQuad(buf, 3, { rect: [196, 48, 16, 16], flags: ownClipFlag, fill: [0.8, 0.2, 0.2, 1] }) // sibling badge sharing exact field clip in clip_children stack (keep)
  writeQuad(buf, 4, { rect: [16.5, 36.5, 207, 39], radii: [9.5, 9.5, 9.5, 9.5], fill: [0, 0, 0, 0], border: [1.5, 0, 0, 0], secondInk: [1, 1, 1, 0.8] }) // field focus ring
  // 5..16: field-mark edge cases
  writeQuad(buf, 5, { rect: [30, 48, 1.5, 16], flags: QUAD_FIELD_MARK, clip: fieldRect, fill: [1, 1, 1, 1] }) // sharp field inline caret (suppress)
  writeQuad(buf, 6, { rect: [30, -4, 1.5, 20], flags: QUAD_FIELD_MARK | scrolledClipFlag, fill: [1, 1, 1, 1] }) // partially scrolled field caret (suppress)
  writeQuad(buf, 7, { rect: fieldRect, flags: QUAD_FIELD_MARK, clip: fieldRect, fill: [0.2, 0.4, 1, 0.3] }) // zero-pad full-width selection matching exact fieldRect (suppress)
  writeQuad(buf, 8, { rect: [30, 48, 16, 16], flags: ancestorClipFlag, fill: [0.5, 0.5, 0.5, 1] }) // sibling badge indexed ancestor clip (keep)
  writeQuad(buf, 9, { rect: [30, 48, 1.5, 16], flags: QUAD_OVERLAY | QUAD_FIELD_MARK | ownClipFlag, fill: [1, 1, 1, 1] }) // overlay mark (keep for base, suppress for overlay)
  writeQuad(buf, 10, { rect: [40, 44, 100, 24], flags: QUAD_OVERLAY, clip: ancestorClip, fill: [0.1, 0.1, 0.2, 1] }) // overlay popover (keep)
  writeQuad(buf, 11, { rect: fieldRect, clip: fieldRect, fill: [0.1, 0.1, 0.1, 1] }) // sharp borderless body filling exact clip_children parent (keep)
  writeQuad(buf, 12, { rect: [30, 48, 1.5, 16], clip: fieldRect, fill: [1, 1, 1, 1] }) // square filled sibling badge matching exact inline field clip without flag (keep)
  writeQuad(buf, 13, { rect: [30, 48, 10, 16], flags: ownClipFlag, border: [1, 0, 0, 0], fill: [1, 1, 1, 1] }) // bordered mark without flag (keep)
  writeQuad(buf, 14, { rect: [30, 48, 10, 16], flags: QUAD_FIELD_MARK | ownClipFlag, kind: QUAD_KIND.glass, fill: [1, 1, 1, 0.2] }) // non-rect (keep)
  writeQuad(buf, 15, { rect: [30, 48, 10, 16], flags: ownClipFlag, shadow: [4, 2, 0, 0.5], fill: [1, 1, 1, 1] }) // shadowed mark without flag (keep)
  writeQuad(buf, 16, { rect: [30, 48, 10, 16], flags: ownClipFlag | QUAD_SQUIRCLE, fill: [1, 1, 1, 1] }) // squircle mark without flag (keep)
  // 17..27: focus-ring edge cases
  writeQuad(buf, 17, { rect: btnRect, fill: [0.2, 0.2, 0.2, 1] }) // button body (keep)
  writeQuad(buf, 18, { rect: [16.5, 96.5, 127, 43], radii: [3.5, 3.5, 3.5, 3.5], fill: [0, 0, 0, 0], border: [1.5, 0, 0, 0], secondInk: [1, 1, 1, 0.8] }) // exact sharp button focus ring (suppress)
  writeQuad(buf, 19, { rect: [16.5, 96.5, 127, 43], flags: QUAD_SQUIRCLE, radii: [7.5, 3.5, 3.5, 7.5], fill: [0, 0, 0, 0], border: [1.5, 0, 0, 0] }) // squircle asymmetric ring (suppress)
  writeQuad(buf, 20, { rect: [18, 98, 124, 40], radii: [3.5, 3.5, 3.5, 3.5], fill: [0, 0, 0, 0], border: [1.0, 0, 0, 0] }) // 1.0 pt border outset 2.0 pt (keep!)
  writeQuad(buf, 21, { rect: [16.5, 96.5, 127, 43], radii: [3.5, 3.5, 3.5, 3.5], fill: [0, 0, 0, 0], border: [1.0, 0, 0, 0] }) // 1.0 pt border outset 3.5 pt (keep!)
  writeQuad(buf, 22, { rect: [16.4, 96.5, 127.1, 43], radii: [3.5, 3.5, 3.5, 3.5], fill: [0, 0, 0, 0], border: [1.5, 0, 0, 0] }) // outset off by 0.1 > 0.01 (keep!)
  writeQuad(buf, 23, { rect: [16.5, 96.5, 127, 43], radii: [0, 0, 0, 0], fill: [0, 0, 0, 0], border: [1.5, 0, 0, 0] }) // radius < 3.5 (keep!)
  writeQuad(buf, 24, { rect: [16.5, 96.5, 127, 43], radii: [3.5, 3.5, 3.5, 3.5], fill: [0.5, 0, 0, 0.5], border: [1.5, 0, 0, 0] }) // filled outset (keep!)
  writeQuad(buf, 25, { rect: [16.5, 96.5, 127, 43], flags: QUAD_FROST, radii: [3.5, 3.5, 3.5, 3.5], fill: [0, 0, 0, 0], border: [1.5, 0, 0, 0] }) // frosted (keep!)
  writeQuad(buf, 26, { rect: [16.5, 96.5, 127, 43], flags: QUAD_OVERLAY, radii: [3.5, 3.5, 3.5, 3.5], fill: [0, 0, 0, 0], border: [1.5, 0, 0, 0] }) // overlay ring on base button (keep!)
  writeQuad(buf, 27, { rect: [16.5, 96.5, 127, 43], radii: [3.5, 3.5, 3.5, 3.5], fill: [0, 0, 0, 0], border: [1.5, 0, 0, 0], shadow: [2, 1, 0, 0.5] }) // shadowed ring (keep!)
  const dv = new DataView(buf)
  const q = i => i * STRIDE.quad

  assert.equal(isSuppressedQuad(dv, q(0), fieldTarget, null, clipBytes, 3), false)
  assert.equal(isSuppressedQuad(dv, q(1), fieldTarget, null, clipBytes, 3), true)
  assert.equal(isSuppressedQuad(dv, q(2), fieldTarget, null, clipBytes, 3), true)
  assert.equal(isSuppressedQuad(dv, q(3), fieldTarget, null, clipBytes, 3), false)
  assert.equal(isSuppressedQuad(dv, q(4), fieldTarget, null, clipBytes, 3), false)
  assert.equal(isSuppressedQuad(dv, q(4), fieldTarget, fieldTarget, clipBytes, 3), true)
  assert.equal(isSuppressedQuad(dv, q(5), fieldTarget, null, clipBytes, 3), true)
  assert.equal(isSuppressedQuad(dv, q(6), scrolledTarget, null, clipBytes, 3), true)
  assert.equal(isSuppressedQuad(dv, q(7), fieldTarget, null, clipBytes, 3), true)
  assert.equal(isSuppressedQuad(dv, q(7), null, null, clipBytes, 3), false)
  assert.equal(isSuppressedQuad(dv, q(8), fieldTarget, null, clipBytes, 3), false)
  assert.equal(isSuppressedQuad(dv, q(9), fieldTarget, null, clipBytes, 3), false)
  assert.equal(isSuppressedQuad(dv, q(9), ovFieldTarget, null, clipBytes, 3), true)
  assert.equal(isSuppressedQuad(dv, q(1), ovFieldTarget, null, clipBytes, 3), false)
  assert.equal(isSuppressedQuad(dv, q(10), fieldTarget, null, clipBytes, 3), false)
  assert.equal(isSuppressedQuad(dv, q(11), fieldTarget, null, clipBytes, 3), false)
  for (const idx of [12, 13, 14, 15, 16]) {
    assert.equal(isSuppressedQuad(dv, q(idx), fieldTarget, null, clipBytes, 3), false, `quad ${idx}`)
  }

  assert.equal(isSuppressedQuad(dv, q(17), null, btnTarget), false)
  assert.equal(isSuppressedQuad(dv, q(18), null, btnTarget), true)
  assert.equal(isSuppressedQuad(dv, q(19), null, btnTarget), true)
  assert.equal(isSuppressedQuad(dv, q(18), null, null), false)
  for (const idx of [20, 21, 22, 23, 24, 25, 26, 27]) {
    assert.equal(isSuppressedQuad(dv, q(idx), null, btnTarget), false, `ring ${idx}`)
  }
  assert.equal(isSuppressedQuad(dv, q(26), null, { rect: btnRect, overlay: true }), true)
  assert.equal(isSuppressedQuad(dv, q(18), null, { rect: btnRect, overlay: true }), false)

  // Canvas 2D: suppresses own_clip caret/selection, keeps body + sibling badge; pointerFocus also drops ring.
  const controls = [
    { id: 1n, role: ROLE.textField, flags: 0, overlay: false, rect: new Float32Array(fieldRect) },
    { id: 2n, role: ROLE.button, flags: 0, overlay: false, rect: new Float32Array(btnRect) },
    { id: 3n, role: ROLE.textField, flags: CTRL_OVERLAY, overlay: true, rect: new Float32Array(fieldRect) },
  ]
  const quads5 = new Uint8Array(buf, 0, 5 * STRIDE.quad)
  const kb2d = makeFakeCtx()
  drawQuads2d(kb2d.ctx, { quads: quads5, count: 5, clips: clipBytes, clipCount: 3, focus: 1n, controls, pointerFocus: false }, 300, 200, 1)
  assert.deepEqual(kb2d.ops.filter(o => o.op === 'fill').map(o => o.x), [20, 196, 16.5])

  const ptr2d = makeFakeCtx()
  drawQuads2d(ptr2d.ctx, { quads: quads5, count: 5, clips: clipBytes, clipCount: 3, focus: 1n, controls, pointerFocus: true }, 300, 200, 1)
  assert.deepEqual(ptr2d.ops.filter(o => o.op === 'fill').map(o => o.x), [20, 196])

  // WebGPU shapePass compacts away suppressed quads and keeps direct upload when nothing is suppressed.
  const origGpu = Object.getOwnPropertyDescriptor(globalThis.navigator ?? {}, 'gpu')
  const origFetch = globalThis.fetch
  const origUsage = globalThis.GPUBufferUsage
  const writes = [], submits = []
  let nextBufId = 0
  const device = {
    createShaderModule() { return {} },
    async createRenderPipelineAsync() { return { getBindGroupLayout() { return {} } } },
    createBuffer({ size, usage }) { return { id: nextBufId++, size, usage, destroy() {} } },
    createTexture() { return { createView() { return 'off' }, destroy() {} } },
    createBindGroup() { return {} },
    createCommandEncoder() {
      const passes = []
      return {
        beginRenderPass() {
          const draws = []
          const pass = { draws, setPipeline() {}, setBindGroup() {}, draw(...a) { draws.push(a) }, end() {} }
          passes.push(pass)
          return pass
        },
        finish() { return { passes } },
      }
    },
    queue: {
      writeBuffer(buffer, _dst, src, srcOff = 0, size = src.byteLength - srcOff) {
        writes.push({ bufferId: buffer.id, src, srcOff, size, copy: new Uint8Array(src, srcOff, size).slice() })
      },
      submit(cmds) { submits.push(cmds) },
    },
    destroy() {},
    lost: new Promise(() => {}),
  }
  globalThis.GPUBufferUsage = { UNIFORM: 1, STORAGE: 2, COPY_DST: 4 }
  globalThis.fetch = async () => ({ ok: true, async text() { return '' } })
  Object.defineProperty(globalThis.navigator, 'gpu', {
    configurable: true,
    value: {
      async requestAdapter() { return { async requestDevice() { return device } } },
      getPreferredCanvasFormat() { return 'bgra8unorm' },
    },
  })
  try {
    const mkCanvas = () => ({ width: 300, height: 200, getContext: () => ({ configure() {}, unconfigure() {}, getCurrentTexture: () => ({ createView: () => 'v' }) }) })
    const [, draw, destroy] = await renderer(mkCanvas(), () => assert.fail('unexpected fail'), null)
    const readXs = w => Array.from({ length: w.size / STRIDE.quad }, (_, i) => new DataView(w.copy.buffer).getFloat32(i * STRIDE.quad, true))

    // Unfocused: direct upload of all 5 quads.
    draw({ quads: quads5, count: 5, clips: clipBytes, clipCount: 3, focus: 0n, controls, pointerFocus: false }, 300, 200, 1)
    assert.equal(writes.find(w => w.bufferId === 1).src, buf)
    assert.deepEqual(submits[0][0].passes[0].draws, [[6, 5, 0, 0]])

    // Keyboard-focused textField: caret (20, w=1.5) and overflowing selection (5) dropped; body (20), badge (196), ring (16.5) kept.
    writes.length = 0
    draw({ quads: quads5, count: 5, clips: clipBytes, clipCount: 3, focus: 1n, controls, pointerFocus: false }, 300, 200, 1)
    const wKb = writes.find(w => w.bufferId === 1)
    assert.notEqual(wKb.src, buf)
    assert.deepEqual(readXs(wKb), [20, 196, 16.5])
    assert.deepEqual(submits[1][0].passes[0].draws, [[6, 3, 0, 0]])

    // Pointer-focused textField: ring (16.5) also dropped.
    writes.length = 0
    draw({ quads: quads5, count: 5, clips: clipBytes, clipCount: 3, focus: 1n, controls, pointerFocus: true }, 300, 200, 1)
    assert.deepEqual(readXs(writes.find(w => w.bufferId === 1)), [20, 196])
    assert.deepEqual(submits[2][0].passes[0].draws, [[6, 2, 0, 0]])
    destroy()
  } finally {
    if (origGpu) Object.defineProperty(globalThis.navigator, 'gpu', origGpu)
    else delete globalThis.navigator.gpu
    globalThis.fetch = origFetch
    if (origUsage === undefined) delete globalThis.GPUBufferUsage
    else globalThis.GPUBufferUsage = origUsage
  }

  // hasOverlayQuads respects overlay-layer ownership: overlay caret/ring suppressed only for overlay focus.
  const ovBuf = new ArrayBuffer(2 * STRIDE.quad)
  writeQuad(ovBuf, 0, { rect: [30, 48, 1.5, 16], flags: QUAD_OVERLAY | QUAD_FIELD_MARK | ownClipFlag, fill: [1, 1, 1, 1] })
  writeQuad(ovBuf, 1, { rect: [16.5, 36.5, 207, 39], flags: QUAD_OVERLAY, radii: [9.5, 9.5, 9.5, 9.5], fill: [0, 0, 0, 0], border: [1.5, 0, 0, 0] })
  const ovQuads = new Uint8Array(ovBuf)
  assert.equal(hasOverlayQuads({ quads: ovQuads, count: 2, clips: clipBytes, clipCount: 3, focus: 1n, controls, pointerFocus: true }), true)
  assert.equal(hasOverlayQuads({ quads: ovQuads, count: 2, clips: clipBytes, clipCount: 3, focus: 3n, controls, pointerFocus: true }), false)
  assert.equal(hasOverlayQuads({ quads: ovQuads, count: 2, clips: clipBytes, clipCount: 3, focus: 3n, controls, pointerFocus: false }), true)
})

// 29. host.js pointer/keyboard modality (EV.key(0,0)), Escape in #access inputs, wheel/PageUp/PageDown
//     consumption & zoom guards, window key forwarding, and DPR cap.
{
  const mkKey = (target, extra = {}) => ({
    key: 'Escape', shiftKey: false, metaKey: false, ctrlKey: false, altKey: false,
    isComposing: false, repeat: false, defaultPrevented: false, target,
    prevented: false, preventDefault() { this.prevented = true }, ...extra,
  })

  // 29a. semantics() getPointerMode, Tab modality sentinel, and Escape inside #access/#access-overlay inputs.
  const { doc, root, makeEl } = makeMockDom()
  const access = makeEl('div', 'access')
  const accessOverlay = makeEl('div', 'access-overlay')
  root.appendChild(access)
  root.appendChild(accessOverlay)
  const origDoc = globalThis.document
  globalThis.document = doc
  try {
    let ptrMode = true
    const sent = []
    const sendRec = (...a) => { if (a[0] === EV.key) ptrMode = false; sent.push(a) }
    const sync = semantics(access, accessOverlay, sendRec, () => {}, () => ptrMode)
    const controls = [
      { id: 1n, role: ROLE.textField, flags: 0, value: 'hi', name: 'Name', rect: [0, 0, 120, 28] },
      { id: 2n, role: ROLE.textField, flags: CTRL_OVERLAY, value: 'ov', name: 'Ov', rect: [0, 40, 120, 28] },
    ]
    sync({ ring: true, focus: 1n, focusRev: 0n, selection: [0, 0], controls }, false)
    assert.equal(access.classList.contains('pointer-focus'), true)
    assert.equal(accessOverlay.classList.contains('pointer-focus'), true)
    assert.equal(access.classList.contains('blood-focus'), false)
    const inp = access.children[0]
    const ovInp = accessOverlay.children[0]
    inp.focus()
    assert.equal(access.classList.contains('pointer-focus'), true)

    // Tab while in pointer mode emits EV.key(0, 0) once without preventing default; second Tab sends nothing.
    sent.length = 0
    const tab1 = mkKey(inp, { key: 'Tab' })
    access.onkeydown(tab1)
    assert.equal(tab1.prevented, false)
    assert.equal(access.classList.contains('pointer-focus'), false)
    assert.deepEqual(sent, [[EV.key, 0, 0]])
    access.onkeydown(mkKey(inp, { key: 'Tab' }))
    assert.equal(sent.length, 1)

    sync({ ring: true, focus: 1n, focusRev: 0n, selection: [0, 0], controls }, false)
    assert.equal(access.classList.contains('pointer-focus'), false)
    assert.equal(access.classList.contains('blood-focus'), true)

    // Escape inside #access <input> and #access-overlay <textarea> fires EV.key(27); composing/mods/select ignored.
    const ovArea = makeEl('textarea')
    accessOverlay.appendChild(ovArea)
    const innerSel = makeEl('select')
    access.appendChild(innerSel)
    const extInp = makeEl('input')
    root.appendChild(extInp)
    sent.length = 0
    const escInp = mkKey(inp, { key: 'Escape' })
    const escOvArea = mkKey(ovArea, { key: 'Escape' })
    const escOvInp = mkKey(ovInp, { key: 'Escape' })
    const escComp = mkKey(inp, { key: 'Escape', isComposing: true })
    const escCtrl = mkKey(inp, { key: 'Escape', ctrlKey: true })
    const escPrev = mkKey(inp, { key: 'Escape', defaultPrevented: true })
    const escRep = mkKey(inp, { key: 'Escape', repeat: true })
    const escSel = mkKey(innerSel, { key: 'Escape' })
    const escExt = mkKey(extInp, { key: 'Escape' })
    access.onkeydown(escInp)
    accessOverlay.onkeydown(escOvArea)
    accessOverlay.onkeydown(escOvInp)
    access.onkeydown(escComp)
    access.onkeydown(escCtrl)
    access.onkeydown(escPrev)
    access.onkeydown(escRep)
    access.onkeydown(escSel)
    access.onkeydown(escExt)
    assert.equal(escInp.prevented, true)
    assert.equal(escOvArea.prevented, true)
    assert.equal(escOvInp.prevented, true)
    assert.equal(escComp.prevented, false)
    assert.equal(escCtrl.prevented, false)
    assert.equal(escPrev.prevented, false)
    assert.equal(escRep.prevented, true)
    assert.equal(escSel.prevented, false)
    assert.equal(escExt.prevented, false)
    assert.deepEqual(sent, [[EV.key, 0, 27], [EV.key, 0, 27], [EV.key, 0, 27]])

    // Editor-tracked IME composition also blocks Escape inside <input>.
    sent.length = 0
    inp.oncompositionstart()
    const escIme = mkKey(inp, { key: 'Escape' })
    access.onkeydown(escIme)
    assert.equal(escIme.prevented, false)
    assert.equal(sent.length, 0)
    inp.oncompositionend()

    // Enter inside #access/#access-overlay <input> forwards EV.key(13); Shift sets shift bit (2).
    // Repeats prevent default without emitting 13; IME (isComposing, keyCode 229, editor state),
    // modifiers, defaultPrevented, <textarea>, contenteditable, <select>, and external inputs pass.
    const innerCe = makeEl('div')
    innerCe.isContentEditable = true
    access.appendChild(innerCe)
    ptrMode = true
    access.classList.add('pointer-focus')
    sent.length = 0
    const entInp = mkKey(inp, { key: 'Enter' })
    const entShift = mkKey(inp, { key: 'Enter', shiftKey: true })
    const entOvInp = mkKey(ovInp, { key: 'Enter' })
    const entRep = mkKey(inp, { key: 'Enter', repeat: true })
    const entComp = mkKey(inp, { key: 'Enter', isComposing: true })
    const ent229 = mkKey(inp, { key: 'Enter', keyCode: 229 })
    const esc229 = mkKey(inp, { key: 'Escape', keyCode: 229 })
    const entCtrl = mkKey(inp, { key: 'Enter', ctrlKey: true })
    const entMeta = mkKey(inp, { key: 'Enter', metaKey: true })
    const entAlt = mkKey(inp, { key: 'Enter', altKey: true })
    const entPrev = mkKey(inp, { key: 'Enter', defaultPrevented: true })
    const entArea = mkKey(ovArea, { key: 'Enter' })
    const entShiftArea = mkKey(ovArea, { key: 'Enter', shiftKey: true })
    const entCe = mkKey(innerCe, { key: 'Enter' })
    const entSel = mkKey(innerSel, { key: 'Enter' })
    const entExt = mkKey(extInp, { key: 'Enter' })
    access.onkeydown(entInp)
    assert.equal(access.classList.contains('pointer-focus'), false)
    access.onkeydown(entShift)
    accessOverlay.onkeydown(entOvInp)
    access.onkeydown(entRep)
    ptrMode = true
    access.classList.add('pointer-focus')
    const entRepPtr = mkKey(inp, { key: 'Enter', repeat: true })
    access.onkeydown(entRepPtr)
    assert.equal(access.classList.contains('pointer-focus'), false)
    access.onkeydown(entComp)
    access.onkeydown(ent229)
    access.onkeydown(esc229)
    access.onkeydown(entCtrl)
    access.onkeydown(entMeta)
    access.onkeydown(entAlt)
    access.onkeydown(entPrev)
    accessOverlay.onkeydown(entArea)
    accessOverlay.onkeydown(entShiftArea)
    access.onkeydown(entCe)
    access.onkeydown(entSel)
    access.onkeydown(entExt)
    assert.equal(entInp.prevented, true)
    assert.equal(entShift.prevented, true)
    assert.equal(entOvInp.prevented, true)
    assert.equal(entRep.prevented, true)
    assert.equal(entRepPtr.prevented, true)
    assert.equal(entComp.prevented, false)
    assert.equal(ent229.prevented, false)
    assert.equal(esc229.prevented, false)
    assert.equal(entCtrl.prevented, false)
    assert.equal(entMeta.prevented, false)
    assert.equal(entAlt.prevented, false)
    assert.equal(entPrev.prevented, false)
    assert.equal(entArea.prevented, false)
    assert.equal(entShiftArea.prevented, false)
    assert.equal(entCe.prevented, false)
    assert.equal(entSel.prevented, false)
    assert.equal(entExt.prevented, false)
    assert.deepEqual(sent, [[EV.key, 0, 13], [EV.key, 2, 13], [EV.key, 0, 13], [EV.key, 0, 0]])

    sent.length = 0
    inp.oncompositionstart()
    const entIme = mkKey(inp, { key: 'Enter' })
    access.onkeydown(entIme)
    assert.equal(entIme.prevented, false)
    assert.equal(sent.length, 0)
    inp.oncompositionend()
    innerCe.remove()

    ovArea.remove()
    innerSel.remove()
    sync.destroy()
  } finally {
    if (origDoc === undefined) delete globalThis.document
    else globalThis.document = origDoc
  }

  // 29b. start() wheel (zoom/zero/non-finite/consumption/captureScroll), PageUp/PageDown scoping,
  //      Tab EV.key(0,0) single-dispatch, Escape in #access input without double-fire, and DPR cap.
  const runHost = async ({ startOpts, dataCaptureScroll, setupFake, setupSurface } = {}, fn) => {
    const { doc: hDoc, root: hRoot, makeEl: hEl } = makeMockDom()
    const body = hEl('body')
    const html = hEl('html')
    hDoc.body = body
    hDoc.documentElement = html
    hDoc.activeElement = body
    hRoot.appendChild(html)
    html.appendChild(body)
    const surface = hEl('div', 'surface')
    surface.clientWidth = 200
    surface.clientHeight = 100
    if (dataCaptureScroll !== undefined) surface.dataset.captureScroll = dataCaptureScroll
    surface.getBoundingClientRect = () => ({ left: 10, top: 20, width: 200, height: 100 })
    setupSurface?.(surface)
    const back = hEl('canvas', 'back')
    const lbl = hEl('canvas', 'labels')
    const hAccess = hEl('div', 'access')
    surface.appendChild(back)
    surface.appendChild(lbl)
    surface.appendChild(hAccess)
    body.appendChild(surface)
    const extBtn = hEl('button', 'ext-btn')
    const extLink = hEl('a', 'ext-link')
    const extArea = hEl('textarea', 'ext-area')
    const extInp = hEl('input', 'ext-inp')
    const extDiv = hEl('div', 'ext-div')
    body.appendChild(extBtn); body.appendChild(extLink); body.appendChild(extArea); body.appendChild(extInp); body.appendChild(extDiv)

    const fake = makeFakeWasm()
    const origStep = fake.exports.step_surface
    fake.headerState.flags = FLAG_RING
    fake.headerState.focus = 9n
    let scrollY = 0
    let maxScrollY = 0
    let tickNow = 1000
    fake.exports.step_surface = (h, nowNs, kind, mods, a, b, headerPtr) => {
      if (kind === EV.scroll && b !== 0 && maxScrollY > 0) {
        const next = Math.max(0, Math.min(maxScrollY, scrollY - b / 16))
        scrollY = next
      }
      const r = origStep(h, nowNs, kind, mods, a, b, headerPtr)
      const dv = new DataView(fake.memory.buffer, headerPtr, 128)
      dv.setUint32(HEADER.controls, 3, true)
      dv.setUint32(HEADER.quads, 1, true)
      return r
    }
    fake.exports.read_surface_quads = (_h, ptr) => {
      const dv = new DataView(fake.memory.buffer, ptr, STRIDE.quad)
      dv.setFloat32(QUAD.rect, 0, true)
      dv.setFloat32(QUAD.rect + 4, -scrollY, true)
      dv.setFloat32(QUAD.rect + 8, 100, true)
      dv.setFloat32(QUAD.rect + 12, 40, true)
      return 1
    }
    fake.exports.read_surface_controls = (_h, ptr) => {
      const defs = [
        [9n, ROLE.button, 0],
        [10n, ROLE.button, 0],
        [11n, ROLE.textField, 0],
      ]
      for (let i = 0; i < defs.length; i++) {
        const dv = new DataView(fake.memory.buffer, ptr + i * STRIDE.control, STRIDE.control)
        dv.setBigUint64(A11Y.id, defs[i][0], true)
        dv.setUint8(A11Y.role, defs[i][1])
        dv.setUint8(A11Y.flags, defs[i][2])
      }
      return defs.length
    }
    setupFake?.(fake)
    const winObj = makeMockWindow()
    let resizeCb = null
    const orig = {
      doc: globalThis.document, win: globalThis.window, mm: globalThis.matchMedia,
      ro: globalThis.ResizeObserver, dpr: globalThis.devicePixelRatio, fetch: globalThis.fetch,
      perfNow: performance.now,
      gpu: Object.getOwnPropertyDescriptor(globalThis.navigator ?? {}, 'gpu'),
    }
    globalThis.document = hDoc
    globalThis.window = winObj
    globalThis.matchMedia = () => ({ matches: true })
    globalThis.devicePixelRatio = 5
    globalThis.ResizeObserver = class { constructor(cb) { resizeCb = cb } observe() {} disconnect() {} }
    globalThis.fetch = async () => ({ ok: true, async arrayBuffer() { return new Uint8Array(0).buffer } })
    performance.now = () => { tickNow += 1; return tickNow }
    Object.defineProperty(globalThis.navigator, 'gpu', { configurable: true, value: undefined })
    try {
      await withMockWasm(fake.exports, async () => {
        const stop = startOpts === undefined ? await start() : await start(startOpts)
        try {
          await fn({
            hDoc, hRoot, body, html, surface, hAccess, hOv: hDoc.getElementById('access-overlay'),
            extBtn, extLink, extArea, extInp, extDiv, fake, winObj,
            triggerResize: () => resizeCb?.(),
            setScrollMax: m => { maxScrollY = m; scrollY = 0 },
          })
        } finally {
          stop()
        }
      })
    } finally {
      if (orig.doc === undefined) delete globalThis.document; else globalThis.document = orig.doc
      if (orig.win === undefined) delete globalThis.window; else globalThis.window = orig.win
      if (orig.mm === undefined) delete globalThis.matchMedia; else globalThis.matchMedia = orig.mm
      if (orig.ro === undefined) delete globalThis.ResizeObserver; else globalThis.ResizeObserver = orig.ro
      if (orig.dpr === undefined) delete globalThis.devicePixelRatio; else globalThis.devicePixelRatio = orig.dpr
      globalThis.fetch = orig.fetch
      performance.now = orig.perfNow
      if (orig.gpu) Object.defineProperty(globalThis.navigator, 'gpu', orig.gpu)
      else delete globalThis.navigator.gpu
    }
  }

  await runHost({}, async ({ hDoc, body, html, surface, hAccess, hOv, extBtn, extLink, extArea, extInp, extDiv, fake, winObj, triggerResize, setScrollMax }) => {
    const [innerBtnA, innerBtnB, innerInp] = hAccess.children

    // DPR clamped to 3 (5 -> 3), supports fractional 1.25 and falls back to 1 for 0/NaN.
    assert.equal(hDoc.getElementById('back').width, 600)
    assert.equal(hDoc.getElementById('back').height, 300)
    globalThis.devicePixelRatio = 1.25; triggerResize()
    assert.equal(hDoc.getElementById('back').width, 250)
    globalThis.devicePixelRatio = 0; triggerResize()
    assert.equal(hDoc.getElementById('back').width, 200)
    globalThis.devicePixelRatio = NaN; triggerResize()
    assert.equal(hDoc.getElementById('back').width, 200)

    // wheel listener is registered with { passive: false }.
    const [wheelFn] = [...surface.listeners.get('wheel')]
    assert.deepEqual(surface.listenerOpts.get(wheelFn), { passive: false })

    const mkWheel = extra => ({ deltaMode: 0, deltaX: 0, deltaY: 0, ctrlKey: false, metaKey: false, clientX: 60, clientY: 45, prevented: false, preventDefault() { this.prevented = true }, ...extra })

    // Pinch-zoom (ctrlKey/metaKey), non-finite, zero, and sub-1/16th deltas never preventDefault or step.
    fake.calls.steps.length = 0
    for (const w of [
      mkWheel({ ctrlKey: true, deltaY: 10 }),
      mkWheel({ metaKey: true, deltaY: 10 }),
      mkWheel({ deltaX: NaN, deltaY: 5 }),
      mkWheel({ deltaX: 0, deltaY: Infinity }),
      mkWheel({ deltaX: 0, deltaY: 0 }),
      mkWheel({ deltaX: 1e-6, deltaY: 0 }),
    ]) {
      emitEvent(surface, 'wheel', w)
      assert.equal(w.prevented, false)
    }
    assert.equal(fake.calls.steps.length, 0)

    // Non-scrollable embedded surface: wheel forwards deltaMode 0/1/2 + i32 clamp with matching
    // move/scroll timestamp, and does NOT preventDefault so the host page can scroll.
    const wPix = mkWheel({ deltaMode: 0, deltaX: 2, deltaY: 10 })
    const wLine = mkWheel({ deltaMode: 1, deltaX: 0, deltaY: 2 })
    const wPage = mkWheel({ deltaMode: 2, deltaX: 0, deltaY: -1 })
    const wHuge = mkWheel({ deltaMode: 0, deltaX: 1e12, deltaY: -1e12 })
    for (const w of [wPix, wLine, wPage, wHuge]) {
      emitEvent(surface, 'wheel', w)
      assert.equal(w.prevented, false)
    }
    assert.deepEqual(fake.calls.steps.map(s => [s.kind, s.a, s.b]), [
      [EV.move, 800, 400], [EV.scroll, -32, -160],
      [EV.move, 800, 400], [EV.scroll, 0, -768],
      [EV.move, 800, 400], [EV.scroll, 0, 1600],
      [EV.move, 800, 400], [EV.scroll, -0x80000000, 0x7fffffff],
    ])
    for (let i = 0; i < fake.calls.steps.length; i += 2) {
      assert.equal(fake.calls.steps[i].nowNs, fake.calls.steps[i + 1].nowNs)
    }

    // Scrollable embedded surface: preventDefault only while scroll actually changes the frame.
    setScrollMax(20)
    const wConsumed = mkWheel({ deltaY: 15 })
    const wClampHit = mkWheel({ deltaY: 15 })
    const wAtBottom = mkWheel({ deltaY: 15 })
    emitEvent(surface, 'wheel', wConsumed)
    emitEvent(surface, 'wheel', wClampHit)
    emitEvent(surface, 'wheel', wAtBottom)
    assert.equal(wConsumed.prevented, true)
    assert.equal(wClampHit.prevented, true)
    assert.equal(wAtBottom.prevented, false)
    setScrollMax(0)

    // Pointer click -> Tab inside #access (bubbling to window) emits EV.key(0,0) once and clears modality for next focus.
    const clickDown = pid => {
      emitEvent(surface, 'pointerdown', { button: 0, isPrimary: true, pointerId: pid, clientX: 50, clientY: 50, target: surface, preventDefault() {} })
      emitEvent(surface, 'pointerup', { button: 0, isPrimary: true, pointerId: pid, clientX: 50, clientY: 50, target: surface, preventDefault() {} })
    }
    clickDown(1)
    assert.equal(hAccess.classList.contains('pointer-focus'), true)
    assert.equal(hOv.classList.contains('pointer-focus'), true)
    assert.equal(hAccess.classList.contains('blood-focus'), false)

    fake.calls.steps.length = 0
    const kTabA = mkKey(innerBtnA, { key: 'Tab' })
    hAccess.onkeydown(kTabA)
    winObj.emit('keydown', kTabA)
    assert.equal(kTabA.prevented, false)
    assert.equal(hAccess.classList.contains('pointer-focus'), false)
    innerBtnB.focus()
    assert.equal(hAccess.classList.contains('pointer-focus'), false)
    assert.equal(hAccess.classList.contains('blood-focus'), true)
    assert.deepEqual(fake.calls.steps.map(s => [s.kind, s.mods, s.a]), [
      [EV.key, 0, 0],
      [EV.a11yAction, 2, 10],
    ])

    // Ctrl+Tab / Cmd+Tab do not clear pointer modality or emit EV.key(0, 0).
    clickDown(2)
    fake.calls.steps.length = 0
    winObj.emit('keydown', mkKey(innerBtnA, { key: 'Tab', ctrlKey: true }))
    winObj.emit('keydown', mkKey(innerBtnA, { key: 'Tab', metaKey: true }))
    assert.equal(hAccess.classList.contains('pointer-focus'), true)
    assert.equal(fake.calls.steps.length, 0)

    // Non-Tab key inside external <input> keeps pointer-focus; Tab clears it and syncs EV.key(0,0).
    const kInpA = mkKey(extInp, { key: 'a' })
    winObj.emit('keydown', kInpA)
    assert.equal(kInpA.prevented, false)
    assert.equal(fake.calls.steps.length, 0)
    assert.equal(hAccess.classList.contains('pointer-focus'), true)
    extInp.isComposing = false
    const kInpTab = mkKey(extInp, { key: 'Tab' })
    winObj.emit('keydown', kInpTab)
    delete extInp.isComposing
    assert.equal(kInpTab.prevented, false)
    assert.equal(hAccess.classList.contains('pointer-focus'), false)
    assert.deepEqual(fake.calls.steps.map(s => [s.kind, s.mods, s.a]), [[EV.key, 0, 0]])

    // Click -> window blur keeps pointer modality across non-keyboard focus return and drops it
    // only on Tab or :focus-visible focus (e.g. address-bar Tab), without sending EV.key on blur.
    clickDown(21)
    fake.calls.steps.length = 0
    winObj.emit('blur', {})
    assert.deepEqual(fake.calls.steps.map(s => s.kind), [EV.blur])
    assert.equal(hAccess.classList.contains('pointer-focus'), true)
    fake.calls.steps.length = 0
    winObj.emit('keydown', mkKey(extInp, { key: 'Tab' }))
    assert.deepEqual(fake.calls.steps.map(s => [s.kind, s.mods, s.a]), [[EV.key, 0, 0]])
    clickDown(22)
    winObj.emit('blur', {})
    fake.calls.steps.length = 0
    innerBtnA.focus()
    assert.deepEqual(fake.calls.steps.map(s => [s.kind, s.mods]), [
      [EV.a11yAction, A11Y_ACT.focus],
    ])
    assert.equal(hAccess.classList.contains('pointer-focus'), true)
    const origBtnAFocus = innerBtnA.focus
    innerBtnA.focus = opts => (void opts?.focusVisible, origBtnAFocus.call(innerBtnA, opts))
    clickDown(23)
    winObj.emit('blur', {})
    innerBtnA.matches = sel => sel === ':focus-visible'
    fake.calls.steps.length = 0
    innerBtnA.focus()
    innerBtnA.focus = origBtnAFocus
    delete innerBtnA.matches
    assert.deepEqual(fake.calls.steps.map(s => [s.kind, s.mods]), [
      [EV.key, 0],
      [EV.a11yAction, A11Y_ACT.focus],
    ])
    assert.equal(hAccess.classList.contains('pointer-focus'), false)

    // ArrowDown outside text target syncs EV.key(0,0) once; Space on body (captureScroll: false)
    // leaves native scrolling intact (not prevented, does not forward 32).
    clickDown(3)
    fake.calls.steps.length = 0
    winObj.emit('keydown', mkKey(body, { key: 'ArrowDown' }))
    assert.deepEqual(fake.calls.steps.map(s => [s.kind, s.mods, s.a]), [[EV.key, 0, 0]])
    clickDown(4)
    fake.calls.steps.length = 0
    const kSpace = mkKey(body, { key: ' ' })
    winObj.emit('keydown', kSpace)
    assert.equal(kSpace.prevented, false)
    assert.deepEqual(fake.calls.steps.map(s => [s.kind, s.mods, s.a]), [[EV.key, 0, 0]])

    // Escape inside #access <input> fires EV.key(27) once even when bubbled to window; composing & external <input> ignored.
    fake.calls.steps.length = 0
    const kEscInnerInp = mkKey(innerInp, { key: 'Escape' })
    hAccess.onkeydown(kEscInnerInp)
    winObj.emit('keydown', kEscInnerInp)
    const kEscComp = mkKey(innerInp, { key: 'Escape', isComposing: true })
    hAccess.onkeydown(kEscComp)
    winObj.emit('keydown', kEscComp)
    const kEscExtInp = mkKey(extInp, { key: 'Escape' })
    winObj.emit('keydown', kEscExtInp)
    assert.equal(kEscInnerInp.prevented, true)
    assert.equal(kEscComp.prevented, false)
    assert.equal(kEscExtInp.prevented, false)
    assert.deepEqual(fake.calls.steps.map(s => [s.kind, s.mods, s.a]), [[EV.key, 0, 27]])

    // PageUp/PageDown: ignored on modifiers, external elements, and unfocused body/html; inside surface only prevented when consumed.
    setScrollMax(200)
    fake.calls.steps.length = 0
    for (const k of [
      mkKey(innerBtnA, { key: 'PageDown', shiftKey: true }),
      mkKey(innerBtnA, { key: 'PageUp', ctrlKey: true }),
      mkKey(innerBtnA, { key: 'PageDown', metaKey: true }),
      mkKey(innerBtnA, { key: 'PageDown', altKey: true }),
      mkKey(innerBtnA, { key: 'PageDown', isComposing: true }),
      mkKey(innerBtnA, { key: 'PageDown', defaultPrevented: true }),
      mkKey(extBtn, { key: 'PageDown' }),
      mkKey(extLink, { key: 'PageUp' }),
      mkKey(extInp, { key: 'PageDown' }),
      mkKey(extDiv, { key: 'PageDown' }),
      mkKey(body, { key: 'PageDown' }),
      mkKey(html, { key: 'PageUp' }),
    ]) {
      winObj.emit('keydown', k)
      assert.equal(k.prevented, false)
    }
    assert.equal(fake.calls.steps.length, 0)
    const kPgInside = mkKey(innerBtnA, { key: 'PageDown' })
    winObj.emit('keydown', kPgInside)
    assert.equal(kPgInside.prevented, true)
    setScrollMax(0)
    const kPgUnconsumed = mkKey(innerBtnA, { key: 'PageUp' })
    winObj.emit('keydown', kPgUnconsumed)
    assert.equal(kPgUnconsumed.prevented, false)

    // Embedded surface (captureScroll: false): never intercept Escape/Space/printable keys on body
    // or external controls (<summary>, <details>, <button>, [tabindex="0"]), only when focus is on #surface.
    const extSummary = hDoc.createElement('summary')
    const extSummarySpan = hDoc.createElement('span')
    extSummary.appendChild(extSummarySpan)
    const extTab0 = hDoc.createElement('div')
    extTab0.setAttribute('tabindex', '0')
    body.appendChild(extSummary)
    body.appendChild(extTab0)
    hDoc.activeElement = body
    fake.calls.steps.length = 0
    for (const k of [
      mkKey(body, { key: ' ' }),
      mkKey(body, { key: 'a' }),
      mkKey(body, { key: 'Escape' }),
      mkKey(extSummary, { key: ' ' }),
      mkKey(extSummarySpan, { key: 'Escape' }),
      mkKey(extTab0, { key: 'a' }),
      mkKey(extBtn, { key: ' ' }),
      mkKey(extLink, { key: 'x' }),
      mkKey(extArea, { key: 't' }),
      mkKey(innerBtnA, { key: 'Escape' }),
      mkKey(surface, { key: 't' }), // body is active, not #surface
    ]) {
      winObj.emit('keydown', k)
      assert.equal(k.prevented, false, `embedded should not intercept ${k.key} on ${k.target.tagName}`)
    }
    assert.equal(fake.calls.steps.length, 0)

    // start() gives #surface tabindex="-1" so blank canvas clicks can acquire focus (gate focus() on tabindex).
    assert.equal(surface.getAttribute('tabindex'), '-1')
    const rawSurfaceFocus = surface.focus
    surface.focus = opts => {
      if (surface.getAttribute('tabindex') == null) return
      rawSurfaceFocus(opts)
    }
    const clickSurface = (pid, x = 50, y = 50) => {
      emitEvent(surface, 'pointerdown', { button: 0, isPrimary: true, pointerId: pid, clientX: x, clientY: y, target: surface, preventDefault() {} })
      emitEvent(surface, 'pointerup', { button: 0, isPrimary: true, pointerId: pid, clientX: x, clientY: y, target: surface, preventDefault() {} })
    }
    // Clicking a mapped control (focus = 9n) focuses that control, not #surface.
    fake.headerState.focus = 9n
    hDoc.activeElement = body
    clickSurface(20)
    assert.equal(hDoc.activeElement, innerBtnA)

    // Clicking blank surface space (focus = 0n) moves focus from body to #surface and enables key ownership.
    fake.headerState.focus = 0n
    hDoc.activeElement = body
    clickSurface(21, 180, 90)
    assert.equal(hDoc.activeElement, surface)
    fake.calls.steps.length = 0
    for (const [k, wantPrev] of [
      [mkKey(surface, { key: 'a' }), true],
      [mkKey(surface, { key: 'R', shiftKey: true }), true],
      [mkKey(surface, { key: 'Escape' }), true],
      [mkKey(surface, { key: ' ' }), true],
      [mkKey(surface, { key: 'Escape', repeat: true }), true],
      [mkKey(surface, { key: 'r', metaKey: true }), false],
      [mkKey(surface, { key: 't', defaultPrevented: true }), false],
    ]) {
      winObj.emit('keydown', k)
      assert.equal(k.prevented, wantPrev)
    }
    assert.deepEqual(fake.calls.steps.map(s => [s.kind, s.mods, s.a, s.b]), [
      [EV.key, 0, 97, 0],
      [EV.key, 2, 82, 0],
      [EV.key, 0, 27, 0],
      [EV.key, 0, 32, 0],
    ])

    // Focusing external <button>, <summary>, or body revokes interception; blank click re-acquires it.
    extBtn.focus()
    assert.equal(hDoc.activeElement, extBtn)
    fake.calls.steps.length = 0
    for (const [target, key] of [[extBtn, 'a'], [extSummary, 'Escape'], [body, ' ']]) {
      if (target === body) hDoc.activeElement = body
      else target.focus()
      const ke = mkKey(target, { key })
      winObj.emit('keydown', ke)
      assert.equal(ke.prevented, false)
    }
    assert.equal(fake.calls.steps.length, 0)
    extBtn.focus()
    clickSurface(22, 180, 90)
    assert.equal(hDoc.activeElement, surface)

    // Clicking blank space while a mapped control is focused releases it onto #surface.
    fake.headerState.focus = 9n
    clickSurface(23)
    assert.equal(hDoc.activeElement, innerBtnA)
    fake.headerState.focus = 0n
    clickSurface(24, 180, 90)
    assert.equal(hDoc.activeElement, surface)
    fake.headerState.focus = 9n
    hDoc.activeElement = body
  })

  // start() removes the tabindex it added on teardown and preserves a caller-supplied tabindex.
  {
    let addedSurface = null
    await runHost({}, async ({ surface }) => {
      addedSurface = surface
      assert.equal(surface.getAttribute('tabindex'), '-1')
    })
    assert.equal(addedSurface.getAttribute('tabindex'), null)

    let keptSurface = null
    await runHost({ setupSurface: s => s.setAttribute('tabindex', '0') }, async ({ surface }) => {
      keptSurface = surface
      assert.equal(surface.getAttribute('tabindex'), '0')
    })
    assert.equal(keptSurface.getAttribute('tabindex'), '0')
  }

  // start() modal button click passes focusVisible: false in pointer mode and never emits
  // EV.key(0, 0) on restoredFocusId, non-:focus-visible return, or unsupported focusVisible.
  for (const supportsFv of [true, false]) await runHost({
    setupFake(fake) {
      const prevStep = fake.exports.step_surface
      fake.headerState.flags = FLAG_RING | FLAG_MODAL
      fake.headerState.focus = 20n
      fake.exports.step_surface = (h, nowNs, kind, mods, a, b, headerPtr) => {
        if (kind === EV.a11yAction && mods === A11Y_ACT.focus) {
          fake.headerState.focus = (BigInt(b >>> 0) << 32n) | BigInt(a >>> 0)
        }
        const r = prevStep(h, nowNs, kind, mods, a, b, headerPtr)
        new DataView(fake.memory.buffer, headerPtr, 128).setUint32(HEADER.controls, 2, true)
        return r
      }
      fake.exports.read_surface_controls = (_h, ptr) => {
        const defs = [[9n, ROLE.button, 0], [20n, ROLE.button, CTRL_OVERLAY]]
        defs.forEach(([id, role, flags], i) => {
          const dv = new DataView(fake.memory.buffer, ptr + i * STRIDE.control, STRIDE.control)
          dv.setBigUint64(A11Y.id, id, true)
          dv.setUint8(A11Y.role, role)
          dv.setUint8(A11Y.flags, flags)
        })
        return defs.length
      }
    },
  }, async ({ hDoc, body, surface, hOv, fake, winObj }) => {
    const [firstOv] = hOv.children
    const focusOpts = []
    const origFocus = firstOv.focus
    firstOv.focus = opts => {
      if (opts !== undefined) {
        if (supportsFv) void opts.focusVisible
        focusOpts.push(opts)
      }
      return origFocus.call(firstOv, opts)
    }
    const clickOv = pid => {
      fake.headerState.focus = 20n
      emitEvent(surface, 'pointerdown', {
        button: 0, isPrimary: true, pointerId: pid, clientX: 50, clientY: 50,
        target: surface, preventDefault() {},
      })
      emitEvent(surface, 'pointerup', {
        button: 0, isPrimary: true, pointerId: pid, clientX: 50, clientY: 50,
        target: surface, preventDefault() {},
      })
    }
    // (a) blur precedes focusout: sync() restores focus to 20n via restoredFocusId without EV.key.
    clickOv(1)
    assert.equal(hDoc.activeElement, firstOv)
    assert.equal(focusOpts.at(-1).preventScroll, true)
    assert.equal(focusOpts.at(-1).focusVisible, false)
    winObj.emit('blur', {})
    fake.calls.steps.length = 0
    emitEvent(hOv, 'focusout', { target: firstOv, relatedTarget: null })
    assert.deepEqual(fake.calls.steps.map(s => [s.kind, s.mods, s.a]), [
      [EV.a11yAction, A11Y_ACT.focus, 0],
      [EV.a11yAction, A11Y_ACT.focus, 20],
    ])
    assert.equal(hOv.classList.contains('pointer-focus'), true)

    // (b) firstOv.onfocus without :focus-visible keeps pointer modality and emits no EV.key(0, 0).
    clickOv(2)
    assert.equal(focusOpts.at(-1).focusVisible, false)
    winObj.emit('blur', {})
    firstOv.matches = () => false
    fake.calls.steps.length = 0
    firstOv.focus()
    assert.deepEqual(fake.calls.steps.map(s => [s.kind, s.mods, s.a]), [
      [EV.a11yAction, A11Y_ACT.focus, 20],
    ])
    assert.equal(hOv.classList.contains('pointer-focus'), true)

    // (c) :focus-visible return clears pointer mode only when focusVisible is supported.
    clickOv(3)
    winObj.emit('blur', {})
    firstOv.matches = sel => sel === ':focus-visible'
    fake.calls.steps.length = 0
    firstOv.focus()
    const want = supportsFv
      ? [[EV.key, 0, 0], [EV.a11yAction, A11Y_ACT.focus, 20]]
      : [[EV.a11yAction, A11Y_ACT.focus, 20]]
    assert.deepEqual(fake.calls.steps.map(s => [s.kind, s.mods, s.a]), want)
    assert.equal(hOv.classList.contains('pointer-focus'), !supportsFv)

    if (supportsFv) {
      // (d) keyboard-mode script focus omits focusVisible; clicking an already-active
      // :focus-visible button stays ambiguous on post-blur return (Chromium skips updating it).
      focusOpts.length = 0
      hDoc.activeElement = surface
      emitEvent(hOv, 'focusout', { target: firstOv, relatedTarget: null })
      assert.deepEqual(focusOpts.at(-1), { preventScroll: true })
      clickOv(4)
      winObj.emit('blur', {})
      fake.calls.steps.length = 0
      firstOv.focus()
      assert.deepEqual(fake.calls.steps.map(s => [s.kind, s.mods, s.a]), [
        [EV.a11yAction, A11Y_ACT.focus, 20],
      ])
      assert.equal(hOv.classList.contains('pointer-focus'), true)
    }
    // (e) in-page blur to body (e.g. clicking a non-focusable div) clears stale ambiguity so a
    // later post-blur :focus-visible re-entry (address-bar Tab) restores keyboard mode.
    hDoc.activeElement = body
    emitEvent(hOv, 'focusout', { target: firstOv, relatedTarget: null })
    winObj.emit('blur', {})
    fake.calls.steps.length = 0
    firstOv.focus()
    assert.deepEqual(fake.calls.steps.map(s => [s.kind, s.mods, s.a]), [
      [EV.key, 0, 0], [EV.a11yAction, A11Y_ACT.focus, 20],
    ])
    assert.equal(hOv.classList.contains('pointer-focus'), false)
  })

  // start() wires sync.noteTab for window keydown Tab into a non-empty <input>, clears it on
  // blur/pointerdown, and preserves post-blur preSelectedAll on <input> without pointerdown.
  await runHost({
    setupFake(fake) {
      const val = new TextEncoder().encode('hello')
      const prevStep = fake.exports.step_surface
      const prevCtrls = fake.exports.read_surface_controls
      fake.exports.step_surface = (h, nowNs, kind, mods, a, b, headerPtr) => {
        if (kind === EV.a11yAction && mods === A11Y_ACT.focus) {
          fake.headerState.focus = (BigInt(b >>> 0) << 32n) | BigInt(a >>> 0)
        }
        const r = prevStep(h, nowNs, kind, mods, a, b, headerPtr)
        new DataView(fake.memory.buffer, headerPtr, 128)
          .setUint32(HEADER.nameBytes, val.length, true)
        return r
      }
      fake.exports.read_surface_names = (_h, ptr) => {
        new Uint8Array(fake.memory.buffer, ptr, val.length).set(val)
        return val.length
      }
      fake.exports.read_surface_controls = (h, ptr) => {
        const n = prevCtrls(h, ptr)
        const dv = new DataView(fake.memory.buffer, ptr + 2 * STRIDE.control, STRIDE.control)
        dv.setUint32(A11Y.valueAt, 0, true)
        dv.setUint32(A11Y.valueLen, val.length, true)
        return n
      }
    },
  }, async ({ surface, hAccess, extBtn, fake, winObj }) => {
    const [, , inp] = hAccess.children
    assert.equal(inp.value, 'hello')
    const ptrDown = (pid, target) => emitEvent(surface, 'pointerdown', {
      button: 0, isPrimary: true, pointerId: pid, clientX: 50, clientY: 50,
      target, preventDefault() {},
    })
    const clickBtn = pid => {
      fake.headerState.focus = 9n
      ptrDown(pid, surface)
      emitEvent(surface, 'pointerup', {
        button: 0, isPrimary: true, pointerId: pid, clientX: 50, clientY: 50,
        target: surface, preventDefault() {},
      })
    }
    const lastSelect = () => fake.calls.edits.map(e => [e.id, e.cmd, e.anchor, e.caret])
    const focusWith = (sel, setup) => {
      extBtn.focus()
      setup()
      inp.setSelectionRange(sel[0], sel[1], 'forward')
      fake.calls.edits.length = 0
      inp.focus()
    }
    // External window keydown Tab (no #access.onkeydown) selects all via sync.noteTab.
    focusWith([0, 0], () => winObj.emit('keydown', mkKey(extBtn, { key: 'Tab' })))
    assert.deepEqual(lastSelect(), [[11n, EDIT_OP.select, 0, 5]])
    // window blur clears pendingTab set by window keydown Tab.
    focusWith([0, 0], () => {
      winObj.emit('keydown', mkKey(extBtn, { key: 'Tab' }))
      winObj.emit('blur', {})
    })
    assert.deepEqual(lastSelect(), [[11n, EDIT_OP.select, 5, 5]])
    // pointerdown clears pendingTab and keeps pointer focus collapsed.
    focusWith([0, 5], () => {
      winObj.emit('keydown', mkKey(extBtn, { key: 'Tab' }))
      ptrDown(1, inp)
    })
    assert.deepEqual(lastSelect(), [[11n, EDIT_OP.select, 5, 5]])
    // Click -> window blur -> address-bar Tab (preSelectedAll, no keydown/pointerdown) selects all.
    focusWith([0, 5], () => { clickBtn(2); winObj.emit('blur', {}) })
    assert.deepEqual(lastSelect(), [[11n, EDIT_OP.select, 0, 5]])
    // Click -> window blur -> pointerdown on <input> clears post-blur state and collapses to end.
    focusWith([0, 5], () => { clickBtn(3); winObj.emit('blur', {}); ptrDown(4, inp) })
    assert.deepEqual(lastSelect(), [[11n, EDIT_OP.select, 5, 5]])
    // Click -> window blur -> external pointerdown clears post-blur state without notifying Blood,
    // so a later programmatic focus retaining [0, 5] collapses to end; a later Tab still selects.
    focusWith([0, 5], () => {
      clickBtn(6)
      winObj.emit('blur', {})
      const stepsBefore = fake.calls.steps.length
      winObj.emitCapture('pointerdown', { target: extBtn })
      assert.equal(fake.calls.steps.length, stepsBefore)
    })
    assert.deepEqual(lastSelect(), [[11n, EDIT_OP.select, 5, 5]])
    // External capture pointerdown after Tab clears pendingTab (isolated with sel = [0, 0]).
    focusWith([0, 0], () => {
      winObj.emit('keydown', mkKey(extBtn, { key: 'Tab' }))
      winObj.emitCapture('pointerdown', { target: extBtn })
    })
    assert.deepEqual(lastSelect(), [[11n, EDIT_OP.select, 5, 5]])
    clickBtn(7)
    winObj.emit('blur', {})
    winObj.emitCapture('pointerdown', { target: extBtn })
    fake.calls.steps.length = 0
    focusWith([0, 0], () => winObj.emit('keydown', mkKey(extBtn, { key: 'Tab' })))
    assert.deepEqual(lastSelect(), [[11n, EDIT_OP.select, 0, 5]])
    assert.equal(fake.calls.steps.some(s => s.kind === EV.key && s.mods === 0 && s.a === 0), true)
    assert.equal(hAccess.classList.contains('pointer-focus'), false)
    // Click -> window blur -> window keydown Tab clears pointer modality and selects all.
    clickBtn(5)
    winObj.emit('blur', {})
    fake.calls.steps.length = 0
    focusWith([0, 0], () => winObj.emit('keydown', mkKey(extBtn, { key: 'Tab' })))
    assert.deepEqual(lastSelect(), [[11n, EDIT_OP.select, 0, 5]])
    assert.equal(fake.calls.steps.some(s => s.kind === EV.key && s.mods === 0 && s.a === 0), true)
    assert.equal(hAccess.classList.contains('pointer-focus'), false)
  })

  // 29c. captureScroll (via opts or data-capture-scroll) captures wheel and body/html PageUp/PageDown
  //      even when frame is unchanged, while still sparing pinch-zoom and external focused elements.
  for (const cfg of [{ startOpts: { captureScroll: true } }, { dataCaptureScroll: 'true' }]) {
    await runHost(cfg, async ({ hDoc, body, html, surface, extBtn, fake, winObj }) => {
      const wNorm = { deltaMode: 0, deltaX: 0, deltaY: 10, ctrlKey: false, metaKey: false, clientX: 60, clientY: 45, prevented: false, preventDefault() { this.prevented = true } }
      const wZoom = { deltaMode: 0, deltaX: 0, deltaY: 10, ctrlKey: true, metaKey: false, clientX: 60, clientY: 45, prevented: false, preventDefault() { this.prevented = true } }
      emitEvent(surface, 'wheel', wNorm)
      emitEvent(surface, 'wheel', wZoom)
      assert.equal(wNorm.prevented, true)
      assert.equal(wZoom.prevented, false)

      fake.calls.steps.length = 0
      const kBody = mkKey(body, { key: 'PageDown' })
      const kHtml = mkKey(html, { key: 'PageUp' })
      const kExt = mkKey(extBtn, { key: 'PageDown' })
      winObj.emit('keydown', kBody)
      winObj.emit('keydown', kHtml)
      winObj.emit('keydown', kExt)
      assert.equal(kBody.prevented, true)
      assert.equal(kHtml.prevented, true)
      assert.equal(kExt.prevented, false)
      assert.deepEqual(fake.calls.steps.map(s => [s.kind, s.a, s.b]), [
        [EV.move, 1600, 800], [EV.scroll, 0, -85 * 16],
        [EV.move, 1600, 800], [EV.scroll, 0, 85 * 16],
      ])

      // captureScroll: true with focus on body forwards Escape/printable keys, sparing external interactive controls.
      hDoc.activeElement = body
      fake.calls.steps.length = 0
      const capA = mkKey(body, { key: 'a' })
      const capEsc = mkKey(body, { key: 'Escape' })
      winObj.emit('keydown', capA)
      winObj.emit('keydown', capEsc)
      assert.equal(capA.prevented, true)
      assert.equal(capEsc.prevented, true)
      assert.deepEqual(fake.calls.steps.map(s => [s.kind, s.a]), [[EV.key, 97], [EV.key, 27]])

      const capSummary = hDoc.createElement('summary')
      const capTab0 = hDoc.createElement('div')
      capTab0.setAttribute('tabindex', '0')
      const capInp = hDoc.createElement('input')
      body.appendChild(capSummary); body.appendChild(capTab0); body.appendChild(capInp)
      fake.calls.steps.length = 0
      for (const [act, k] of [
        [extBtn, mkKey(extBtn, { key: ' ' })],
        [capSummary, mkKey(capSummary, { key: 'Escape' })],
        [capTab0, mkKey(capTab0, { key: 'a' })],
        [capInp, mkKey(capInp, { key: 'a' })],
        [extBtn, mkKey(body, { key: 'a' })],
        [extBtn, mkKey(body, { key: 'PageDown' })],
      ]) {
        hDoc.activeElement = act
        winObj.emit('keydown', k)
        assert.equal(k.prevented, false)
      }
      assert.equal(fake.calls.steps.length, 0)
    })
  }

  // 29d. frameDigest includes UTF-8 text/run/name planes (identical geometry, different text)
  //      and Escape collapse updates native input selection so subsequent typing inserts at caret.
  const enc = new TextEncoder()
  let textMode = 0
  let runByteOff = 0
  let ctrlLabel = 'Btn'
  let fieldText = 'hello'
  let selAnchor = 0
  let selCaret = 0
  const focusRev = 1n
  let escapeCollapses = false
  const makeTextBuf = () => {
    if (textMode === 0) return enc.encode('Row 1Row 2café')
    if (textMode === 1) return enc.encode('Row 1Row Ycafé')
    if (textMode === 2) return enc.encode('Row 1Row Ycafé')
    return enc.encode('Row 1Row Ycafè')
  }
  await runHost({
    setupFake(fake) {
      const origStep = fake.exports.step_surface
      fake.exports.step_surface = (h, nowNs, kind, mods, a, b, headerPtr) => {
        if (kind === EV.scroll && b === -16) runByteOff = 5
        else if (kind === EV.scroll && b === -32) textMode = 1
        else if (kind === EV.scroll && b === -40) { runByteOff = 10; textMode = 2 }
        else if (kind === EV.scroll && b === -48) textMode = 3
        else if (kind === EV.scroll && b === -64) ctrlLabel = 'Btn2'
        else if (kind === EV.key && a === 27 && escapeCollapses) selAnchor = selCaret
        const r = origStep(h, nowNs, kind, mods, a, b, headerPtr)
        const tbuf = makeTextBuf()
        const nbuf = enc.encode(ctrlLabel + fieldText)
        const dv = new DataView(fake.memory.buffer, headerPtr, 128)
        dv.setUint32(HEADER.runs, 1, true)
        dv.setUint32(HEADER.textBytes, tbuf.length, true)
        dv.setUint32(HEADER.nameBytes, nbuf.length, true)
        dv.setBigUint64(HEADER.focus, 11n, true)
        dv.setBigUint64(HEADER.focusRev, focusRev, true)
        dv.setUint32(HEADER.selectionAnchor, selAnchor, true)
        dv.setUint32(HEADER.selectionCaret, selCaret, true)
        return r
      }
      fake.exports.read_surface_text = (_h, ptr) => {
        const tbuf = makeTextBuf()
        new Uint8Array(fake.memory.buffer, ptr, tbuf.length).set(tbuf)
        return tbuf.length
      }
      fake.exports.read_surface_runs = (_h, ptr) => {
        const dv = new DataView(fake.memory.buffer, ptr, STRIDE.run)
        new Uint8Array(fake.memory.buffer, ptr, STRIDE.run).fill(0)
        dv.setFloat32(RUN.rect, 0, true); dv.setFloat32(RUN.rect + 4, 0, true)
        dv.setFloat32(RUN.rect + 8, 100, true); dv.setFloat32(RUN.rect + 12, 20, true)
        dv.setFloat32(RUN.clip, 0, true); dv.setFloat32(RUN.clip + 4, 0, true)
        dv.setFloat32(RUN.clip + 8, 200, true); dv.setFloat32(RUN.clip + 12, 100, true)
        dv.setUint32(RUN.byteOff, runByteOff, true)
        dv.setUint32(RUN.byteLen, 5, true)
        dv.setUint16(RUN.sizeMilli, 14 * 64, true)
        return 1
      }
      fake.exports.read_surface_names = (_h, ptr) => {
        const nbuf = enc.encode(ctrlLabel + fieldText)
        new Uint8Array(fake.memory.buffer, ptr, nbuf.length).set(nbuf)
        return nbuf.length
      }
      fake.exports.read_surface_controls = (_h, ptr) => {
        const lb = enc.encode(ctrlLabel).length
        const vb = enc.encode(fieldText).length
        const defs = [
          [9n, ROLE.button, 0, 0, lb, 0, 0],
          [10n, ROLE.button, 0, 0, 0, 0, 0],
          [11n, ROLE.textField, 0, 0, 0, lb, vb],
        ]
        for (let i = 0; i < defs.length; i++) {
          const dv = new DataView(fake.memory.buffer, ptr + i * STRIDE.control, STRIDE.control)
          new Uint8Array(fake.memory.buffer, ptr + i * STRIDE.control, STRIDE.control).fill(0)
          dv.setBigUint64(A11Y.id, defs[i][0], true)
          dv.setUint8(A11Y.role, defs[i][1])
          dv.setUint8(A11Y.flags, defs[i][2])
          dv.setUint32(A11Y.labelAt, defs[i][3], true)
          dv.setUint32(A11Y.labelLen, defs[i][4], true)
          dv.setUint32(A11Y.valueAt, defs[i][5], true)
          dv.setUint32(A11Y.valueLen, defs[i][6], true)
        }
        return defs.length
      }
    },
  }, async ({ hDoc, hAccess, surface, fake }) => {
    const [, , innerInp] = hAccess.children
    const mkWheel = dy => ({ deltaMode: 0, deltaX: 0, deltaY: dy, ctrlKey: false, metaKey: false, clientX: 60, clientY: 45, prevented: false, preventDefault() { this.prevented = true } })

    // Prime lastFrame.
    const w0 = mkWheel(99)
    emitEvent(surface, 'wheel', w0)
    assert.equal(w0.prevented, false)

    // Same text buffer, same run geometry, different run byteOff ("Row 1" -> "Row 2") -> prevented.
    const wOff = mkWheel(1)
    emitEvent(surface, 'wheel', wOff)
    assert.equal(wOff.prevented, true)

    // Same geometry & byteOff, run ASCII UTF-8 bytes mutated ("Row 2" -> "Row Y") -> prevented.
    const wAscii = mkWheel(2)
    emitEvent(surface, 'wheel', wAscii)
    assert.equal(wAscii.prevented, true)

    // Switch run to "café" (5 UTF-8 bytes at offset 10), then mutate to "cafè" at identical geometry/length.
    const wCafe = mkWheel(2.5)
    emitEvent(surface, 'wheel', wCafe)
    assert.equal(wCafe.prevented, true)
    const wUtf8 = mkWheel(3)
    emitEvent(surface, 'wheel', wUtf8)
    assert.equal(wUtf8.prevented, true)

    // Control label/names plane mutated with identical geometry -> prevented.
    const wName = mkWheel(4)
    emitEvent(surface, 'wheel', wName)
    assert.equal(wName.prevented, true)

    // Unchanged scroll -> NOT prevented.
    const wSame = mkWheel(99)
    emitEvent(surface, 'wheel', wSame)
    assert.equal(wSame.prevented, false)

    // Escape collapses selection on native input; subsequent typing inserts at collapsed caret.
    selAnchor = 1; selCaret = 4; escapeCollapses = true
    emitEvent(surface, 'wheel', mkWheel(99))
    assert.equal(innerInp.value, 'hello')
    assert.equal(innerInp.selectionStart, 1)
    assert.equal(innerInp.selectionEnd, 4)
    hAccess.onkeydown(mkKey(innerInp, { key: 'Escape' }))
    assert.equal(innerInp.selectionStart, 4)
    assert.equal(innerInp.selectionEnd, 4)
    // Next sync keeps collapsed caret.
    emitEvent(surface, 'wheel', mkWheel(99))
    assert.equal(innerInp.selectionStart, 4)
    assert.equal(innerInp.selectionEnd, 4)
    fake.calls.edits.length = 0
    let biPrev = false
    innerInp.onbeforeinput({ isComposing: false, cancelable: true, inputType: 'insertText', data: 'X', preventDefault() { biPrev = true } })
    assert.equal(biPrev, true)
    assert.deepEqual(fake.calls.edits.map(e => [e.id, e.cmd, e.anchor, e.caret, e.text]), [[11n, EDIT_OP.type, 4, 4, 'X']])

    // Pointer press (plain drag or Shift+click) on focused <input> never calls setSelectionRange or preventDefault.
    fieldText = 'hello world'
    selAnchor = 0; selCaret = 11
    hDoc.activeElement = innerInp
    emitEvent(surface, 'wheel', mkWheel(99))
    assert.equal(innerInp.selectionStart, 0)
    assert.equal(innerInp.selectionEnd, 11)
    let setSelCalls = 0
    const origSetSel = innerInp.setSelectionRange
    innerInp.setSelectionRange = (...args) => { setSelCalls++; return origSetSel(...args) }
    for (const [a, c, shiftKey] of [[0, 11, false], [0, 0, true]]) {
      selAnchor = a; selCaret = c
      emitEvent(surface, 'wheel', mkWheel(99))
      setSelCalls = 0
      fake.calls.steps.length = 0
      let prevented = false
      emitEvent(surface, 'pointerdown', {
        button: 0, isPrimary: true, pointerId: 30, shiftKey,
        clientX: 40, clientY: 35, target: innerInp, preventDefault() { prevented = true },
      })
      assert.equal(prevented, false)
      assert.equal(setSelCalls, 0)
      assert.deepEqual(fake.calls.steps.map(s => s.kind), [EV.down, EV.blur])
    }
    // After Escape collapse (0..5 -> 5..5), Shift+click pointerdown preserves 5..5 without setSelectionRange.
    selAnchor = 0; selCaret = 5
    emitEvent(surface, 'wheel', mkWheel(99))
    hAccess.onkeydown(mkKey(innerInp, { key: 'Escape' }))
    assert.equal(innerInp.selectionStart, 5)
    assert.equal(innerInp.selectionEnd, 5)
    setSelCalls = 0
    emitEvent(surface, 'pointerdown', {
      button: 0, isPrimary: true, pointerId: 31, shiftKey: true,
      clientX: 12, clientY: 35, target: innerInp, preventDefault() {},
    })
    assert.equal(setSelCalls, 0)
    assert.equal(innerInp.selectionStart, 5)
    assert.equal(innerInp.selectionEnd, 5)
  })

  // 29e. Offscreen focused/composing editor stays parked across scroll reconciliation, is reused
  //      with focus/selection/IME intact when it returns, and drops cleanly on blur, focus loss, or destroy.
  {
    const { doc, root, makeEl } = makeMockDom()
    const access = makeEl('div', 'access')
    const accessOverlay = makeEl('div', 'access-overlay')
    const outside = makeEl('button', 'outside')
    root.appendChild(access); root.appendChild(accessOverlay); root.appendChild(outside)
    const origDoc = globalThis.document
    globalThis.document = doc
    try {
      const commits = []
      const actions = []
      let onCommit = null
      const sync = semantics(access, accessOverlay, (...a) => actions.push(a), (...a) => {
        commits.push(a)
        return onCommit ? onCommit(...a) : undefined
      })
      const c1 = { id: 1n, role: ROLE.textField, flags: 0, value: 'hello', name: 'Field', rect: [10, 20, 120, 28] }
      const c2 = { id: 2n, role: ROLE.button, flags: 0, value: '', name: 'Other', rect: [10, 60, 80, 28] }
      sync({ ring: false, focus: 1n, focusRev: 1n, selection: [1, 4], controls: [c1, c2] }, false)
      const inp = access.children[0]
      inp.focus()
      inp.setSelectionRange(1, 4, 'forward')

      // Scroll offscreen (c1 omitted, Blood retains focus: 1n) -> parked offscreen, still mounted & focused.
      sync({ ring: false, focus: 1n, focusRev: 1n, selection: [1, 4], controls: [c2] }, false)
      assert.equal(inp.parentNode, access)
      assert.equal(doc.activeElement, inp)
      assert.equal(inp.dataset.offscreen, '1')
      assert.equal(inp.style.position, 'fixed')
      assert.equal(inp.style.left, '-9999px')
      assert.equal(inp.style.top, '-9999px')
      assert.equal(inp.style.opacity, '0')
      assert.equal(inp.style.pointerEvents, 'none')
      assert.notEqual(inp.style.display, 'none')
      assert.notEqual(inp.style.visibility, 'hidden')
      assert.equal(access.children[0].dataset.id, c2.id.toString(16).padStart(16, '0'))

      // Start IME composition while parked, then scroll back onscreen -> same DOM node reused & unparked.
      inp.oncompositionstart()
      inp.value = 'hel-ime'
      sync({ ring: false, focus: 1n, focusRev: 1n, selection: [1, 4], controls: [c1, c2] }, false)
      assert.equal(inp.dataset.offscreen, undefined)
      assert.equal(inp.style.position, '')
      assert.equal(inp.style.opacity, '')
      assert.equal(inp.style.pointerEvents, '')
      assert.equal(inp.style.transform, 'translate3d(10px,20px,0)')
      assert.equal(doc.activeElement, inp)
      assert.equal(inp.isComposing(), true)
      assert.equal(inp.value, 'hel-ime')
      inp.oncompositionend()
      assert.equal(access.children[0], inp)
      assert.equal(commits.some(c => c[1] === EDIT_OP.commit), true)

      // Selection survives offscreen round-trip when not composing.
      inp.setSelectionRange(2, 4, 'forward')
      sync({ ring: false, focus: 1n, focusRev: 1n, selection: [2, 4], controls: [] }, false)
      assert.equal(inp.dataset.offscreen, '1')
      sync({ ring: false, focus: 1n, focusRev: 1n, selection: [2, 4], controls: [c1] }, false)
      assert.equal(access.children[0], inp)
      assert.equal(doc.activeElement, inp)
      assert.equal(inp.selectionStart, 2)
      assert.equal(inp.selectionEnd, 4)

      // Typing multiple chars, IME commit, and rejected edit while parked keep focusRev/value aligned
      // and survive scrolling back onscreen.
      {
        let modelVal = 'hello'
        let modelRev = 1n
        let modelSel = [5, 5]
        let rejectNext = false
        sync({ ring: false, focus: 1n, focusRev: modelRev, selection: modelSel, controls: [{ ...c1, value: modelVal }] }, false)
        inp.setSelectionRange(5, 5, 'forward')
        sync({ ring: false, focus: 1n, focusRev: modelRev, focusValue: modelVal, selection: modelSel, controls: [] }, false)
        assert.equal(inp.dataset.offscreen, '1')
        commits.length = 0
        const tEnc = new TextEncoder(), tDec = new TextDecoder()
        onCommit = (_id, op, a, c, text, basis) => {
          if (rejectNext || basis !== modelRev) {
            rejectNext = false
            sync({ ring: false, focus: 1n, focusRev: modelRev, focusValue: modelVal, selection: modelSel, controls: [] }, false)
            return false
          }
          const raw = tEnc.encode(modelVal)
          const lo = Math.min(a, c), hi = Math.max(a, c)
          const ins = tEnc.encode(text)
          const next = new Uint8Array(lo + ins.length + (raw.length - hi))
          next.set(raw.subarray(0, lo), 0)
          next.set(ins, lo)
          next.set(raw.subarray(hi), lo + ins.length)
          modelVal = tDec.decode(next)
          modelRev += 1n
          modelSel = [lo + ins.length, lo + ins.length]
          sync({ ring: false, focus: 1n, focusRev: modelRev, focusValue: modelVal, selection: modelSel, controls: [] }, false)
          return true
        }
        let p1 = false, p2 = false
        inp.onbeforeinput({ isComposing: false, cancelable: true, inputType: 'insertText', data: 'a', preventDefault() { p1 = true } })
        inp.onbeforeinput({ isComposing: false, cancelable: true, inputType: 'insertText', data: 'b', preventDefault() { p2 = true } })
        assert.equal(p1 && p2, true)
        assert.equal(modelVal, 'helloab')
        assert.equal(modelRev, 3n)
        assert.equal(inp.value, 'helloab')

        inp.oncompositionstart()
        inp.value = 'helloabé'
        inp.oncompositionend()
        assert.equal(modelVal, 'helloabé')
        assert.equal(modelRev, 4n)
        assert.equal(inp.value, 'helloabé')

        // Rejected IME commit while parked reverts DOM value instead of drifting.
        rejectNext = true
        inp.oncompositionstart()
        inp.value = 'helloabé!'
        inp.oncompositionend()
        assert.equal(modelVal, 'helloabé')
        assert.equal(inp.value, 'helloabé')

        // Scroll back onscreen: same DOM node reused with authoritative updated text and selection.
        sync({ ring: false, focus: 1n, focusRev: modelRev, selection: modelSel, controls: [{ ...c1, value: modelVal }] }, false)
        assert.equal(access.children[0], inp)
        assert.equal(inp.dataset.offscreen, undefined)
        assert.equal(inp.value, 'helloabé')
        assert.equal(inp.selectionStart, 8)
        assert.equal(inp.selectionEnd, 8)
        onCommit = null
      }

      // Blur while parked emits action(focus, 0n) exactly once and removes the node cleanly.
      const focusClear = [EV.a11yAction, A11Y_ACT.focus, 0, 0]
      sync({ ring: false, focus: 1n, focusRev: 4n, selection: [2, 4], controls: [] }, false)
      assert.equal(inp.dataset.offscreen, '1')
      actions.length = 0
      outside.focus()
      assert.equal(inp.parentNode, null)
      assert.equal(access.children.length, 0)
      assert.deepEqual(actions, [focusClear])

      // Parked editor in #access-overlay blurring externally also emits action(focus, 0n) once.
      sync({ ring: false, focus: 1n, focusRev: 1n, selection: [0, 0], controls: [{ ...c1, flags: CTRL_OVERLAY }] }, false)
      const ovInp = accessOverlay.children[0]
      ovInp.focus()
      sync({ ring: false, focus: 1n, focusRev: 1n, selection: [0, 0], controls: [] }, false)
      assert.equal(ovInp.parentNode, accessOverlay)
      actions.length = 0
      outside.focus()
      assert.equal(ovInp.parentNode, null)
      assert.deepEqual(actions, [focusClear])

      // Blur while parked AND composing (lastFocus === 1n) emits action(focus, 0n) once and removes the node.
      sync({ ring: false, focus: 1n, focusRev: 1n, selection: [0, 0], controls: [c1] }, false)
      const compBlurInp = access.children[0]
      compBlurInp.focus()
      compBlurInp.oncompositionstart()
      sync({ ring: false, focus: 1n, focusRev: 1n, selection: [0, 0], controls: [] }, false)
      actions.length = 0
      outside.focus()
      assert.equal(compBlurInp.parentNode, null)
      assert.deepEqual(actions, [focusClear])

      // Blood clearing focus (focus: 0n) drops parked non-composing editor without a spurious focus(0n).
      sync({ ring: false, focus: 1n, focusRev: 1n, selection: [0, 0], controls: [c1] }, false)
      const inp2 = access.children[0]
      inp2.focus()
      sync({ ring: false, focus: 1n, focusRev: 1n, selection: [0, 0], controls: [] }, false)
      assert.equal(inp2.parentNode, access)
      actions.length = 0
      sync({ ring: false, focus: 0n, focusRev: 1n, selection: [0, 0], controls: [] }, false)
      assert.equal(inp2.parentNode, null)
      assert.deepEqual(actions, [])

      // Composing editor stays parked while composing even if Blood clears focus, then drops on compositionend (no extra 0n).
      sync({ ring: false, focus: 1n, focusRev: 1n, selection: [0, 0], controls: [c1] }, false)
      const inp3 = access.children[0]
      inp3.focus()
      inp3.oncompositionstart()
      sync({ ring: false, focus: 0n, focusRev: 1n, selection: [0, 0], controls: [] }, false)
      assert.equal(inp3.parentNode, access)
      actions.length = 0
      inp3.oncompositionend()
      assert.equal(inp3.parentNode, null)
      assert.deepEqual(actions, [])

      // compositionend while parked and unfocused (lastFocus === 1n) clears Blood focus once (both with and without sync on commit).
      for (const syncOnCommit of [false, true]) {
        sync({ ring: false, focus: 1n, focusRev: 1n, selection: [5, 5], controls: [c1] }, false)
        const inpUnfoc = access.children[0]
        inpUnfoc.focus()
        inpUnfoc.oncompositionstart()
        sync({ ring: false, focus: 1n, focusRev: 1n, selection: [5, 5], controls: [] }, false)
        doc.activeElement = outside
        if (syncOnCommit) {
          inpUnfoc.value = 'hello!'
          onCommit = () => {
            sync({ ring: false, focus: 1n, focusRev: 2n, selection: [6, 6], controls: [] }, false)
            return true
          }
        }
        actions.length = 0
        inpUnfoc.oncompositionend()
        onCommit = null
        assert.equal(inpUnfoc.parentNode, null)
        assert.deepEqual(actions, [focusClear])
      }

      // Synthetic blur without focusout skips premature microtasks and drops on macrotask, emitting focus(0n) once.
      sync({ ring: false, focus: 1n, focusRev: 1n, selection: [0, 0], controls: [c1] }, false)
      const inpSynth = access.children[0]
      inpSynth.focus()
      sync({ ring: false, focus: 1n, focusRev: 1n, selection: [0, 0], controls: [] }, false)
      actions.length = 0
      doc.activeElement = outside
      inpSynth.onblur({ target: inpSynth })
      assert.equal(inpSynth.parentNode, access)
      await Promise.resolve()
      assert.equal(inpSynth.parentNode, access)
      assert.deepEqual(actions, [])
      await new Promise(r => setTimeout(r, 0))
      assert.equal(inpSynth.parentNode, null)
      assert.deepEqual(actions, [focusClear])

      // Focusing a sibling in #access drops a parked editor without emitting a spurious focus(0n),
      // even when microtasks flush between blur and focusout while activeElement is body.
      sync({ ring: false, focus: 1n, focusRev: 1n, selection: [0, 0], controls: [c1, c2] }, false)
      const inp4 = access.children[0]
      const btn2 = access.children[1]
      inp4.focus()
      sync({ ring: false, focus: 1n, focusRev: 1n, selection: [0, 0], controls: [c2] }, false)
      actions.length = 0
      const body = makeEl('body', 'body')
      doc.activeElement = body
      inp4.onblur({ target: inp4 })
      await Promise.resolve()
      assert.equal(inp4.parentNode, access)
      assert.deepEqual(actions, [])
      for (const fn of [...access.listeners.get('focusout')]) fn({ target: inp4, relatedTarget: btn2 })
      assert.equal(inp4.parentNode, null)
      assert.deepEqual(actions, [])
      doc.activeElement = btn2
      btn2.onfocus()
      assert.deepEqual(actions, [[EV.a11yAction, A11Y_ACT.focus, 2, 0]])
      await new Promise(r => setTimeout(r, 0))
      assert.deepEqual(actions, [[EV.a11yAction, A11Y_ACT.focus, 2, 0]])

      sync({ ring: false, focus: 1n, focusRev: 1n, selection: [0, 0], controls: [c1] }, false)
      const inp5 = access.children[0]
      inp5.focus()
      sync({ ring: false, focus: 1n, focusRev: 1n, selection: [0, 0], controls: [] }, false)
      assert.equal(inp5.parentNode, access)
      // destroy() cancels any pending blur-drop macrotask timer without emitting focus(0n).
      actions.length = 0
      doc.activeElement = outside
      inp5.onblur({ target: inp5 })
      sync.destroy()
      assert.equal(inp5.parentNode, null)
      await new Promise(r => setTimeout(r, 0))
      assert.deepEqual(actions, [])
    } finally {
      if (origDoc === undefined) delete globalThis.document
      else globalThis.document = origDoc
    }
  }

  // 29f. openWindow focusValue decoding and authoritative parked editor sync (CRLF paste,
  //      undo/redo, length-changing transform, rejected stale edit, Escape collapse, empty vs null).
  {
    const fake = makeFakeWasm()
    const payload = new TextEncoder().encode('prefix|hello仮|suffix')
    const valOff = new TextEncoder().encode('prefix|').length
    const valLen = new TextEncoder().encode('hello仮').length
    fake.exports.read_surface_text = (_h, ptr) => {
      new Uint8Array(fake.memory.buffer, ptr, payload.length).set(payload)
      return payload.length
    }
    await withMockWasm(fake.exports, async () => {
      const ui = await openWindow(new Uint8Array(0), 200, 100, false)
      // Unset FLAG_HAS_FOCUS_VALUE -> null.
      assert.equal(ui.step(1).focusValue, null)
      // Empty string with textBytes === 0 -> "" (distinct from null).
      fake.headerState.flags = FLAG_HAS_FOCUS_VALUE
      fake.headerState.textBytes = 0
      fake.headerState.focusValueAt = 0
      fake.headerState.focusValueLen = 0
      assert.equal(ui.step(2).focusValue, '')
      // Multi-byte UTF-8 slice at non-zero offset inside text plane.
      fake.headerState.textBytes = payload.length
      fake.headerState.focusValueAt = valOff
      fake.headerState.focusValueLen = valLen
      assert.equal(ui.step(3).focusValue, 'hello仮')
      // FLAG_QUIT suppresses focusValue even if FLAG_HAS_FOCUS_VALUE is set.
      fake.headerState.flags = FLAG_QUIT | FLAG_HAS_FOCUS_VALUE
      assert.equal(ui.step(4).focusValue, null)
      // Out-of-bounds range throws.
      fake.headerState.flags = FLAG_HAS_FOCUS_VALUE
      fake.headerState.focusValueAt = payload.length
      fake.headerState.focusValueLen = 1
      assert.throws(() => ui.step(5), /Invalid focus value range/)
      ui.close()
    })
  }

  {
    const { doc, root, makeEl } = makeMockDom()
    const access = makeEl('div', 'access')
    const accessOverlay = makeEl('div', 'access-overlay')
    root.appendChild(access); root.appendChild(accessOverlay)
    const origDoc = globalThis.document
    globalThis.document = doc
    try {
      const commits = []
      const actions = []
      let onCommit = null
      const sync = semantics(access, accessOverlay, (...a) => actions.push(a), (...a) => {
        commits.push(a)
        return onCommit ? onCommit(...a) : undefined
      })
      const c1 = { id: 1n, role: ROLE.textField, flags: 0, value: '', name: 'Field', rect: [10, 20, 120, 28] }
      let modelVal = ''
      let modelRev = 1n
      let modelSel = [0, 0]
      const syncParked = (focusValue = modelVal, focus = 1n) =>
        sync({ ring: false, focus, focusRev: modelRev, focusValue, selection: modelSel, controls: [] }, false)
      const syncOnscreen = () =>
        sync({ ring: false, focus: 1n, focusRev: modelRev, focusValue: null, selection: modelSel, controls: [{ ...c1, value: modelVal }] }, false)

      syncOnscreen()
      const inp = access.children[0]
      // Emulate real HTML <input type="text"> stripping CR/LF on .value assignment.
      let rawVal = inp.value
      Object.defineProperty(inp, 'value', {
        get() { return rawVal },
        set(v) { rawVal = String(v).replace(/[\r\n]/g, '') },
      })
      inp.focus()
      syncParked()

      // Parked newline and CRLF paste followed by typing 'x' -> "a bx" (not "a xb").
      const tEnc = new TextEncoder(), tDec = new TextDecoder()
      const normalizeSingleLine = s => s.replace(/\r\n|[\r\n\t]/g, ' ')
      const applySplice = (a, c, text) => {
        const raw = tEnc.encode(modelVal)
        const lo = Math.min(a, c), hi = Math.max(a, c)
        const ins = tEnc.encode(normalizeSingleLine(text))
        const next = new Uint8Array(lo + ins.length + (raw.length - hi))
        next.set(raw.subarray(0, lo), 0)
        next.set(ins, lo)
        next.set(raw.subarray(hi), lo + ins.length)
        modelVal = tDec.decode(next)
        modelRev += 1n
        modelSel = [lo + ins.length, lo + ins.length]
      }
      for (const pasted of ['a\nb', 'a\r\nb']) {
        modelVal = ''; modelRev += 1n; modelSel = [0, 0]
        syncParked()
        onCommit = (_id, op, a, c, text, basis) => {
          assert.equal(basis, modelRev)
          applySplice(a, c, text)
          syncParked()
          return true
        }
        let prevented = false
        inp.onpaste({
          clipboardData: { getData: () => pasted },
          preventDefault() { prevented = true },
        })
        assert.equal(prevented, true)
        assert.equal(inp.value, 'a b')
        assert.equal(inp.selectionStart, 3)
        inp.onbeforeinput({ isComposing: false, cancelable: true, inputType: 'insertText', data: 'x', preventDefault() {} })
        assert.equal(modelVal, 'a bx')
        assert.equal(inp.value, 'a bx')
        assert.equal(inp.selectionStart, 4)
      }

      // Parked undo/redo updates focusValue & focusRev so subsequent typing succeeds.
      const prevRev = modelRev
      onCommit = (_id, op, a, c, text, basis) => {
        assert.equal(basis, modelRev)
        if (op === EDIT_OP.undo) { modelVal = 'a b'; modelRev += 1n; modelSel = [3, 3] }
        else if (op === EDIT_OP.redo) { modelVal = 'a bx'; modelRev += 1n; modelSel = [4, 4] }
        else applySplice(a, c, text)
        syncParked()
        return true
      }
      inp.onkeydown({ key: 'z', metaKey: true, ctrlKey: false, altKey: false, shiftKey: false, isComposing: false, preventDefault() {} })
      assert.equal(inp.value, 'a b')
      assert.equal(inp.syncEditor.rev(), prevRev + 1n)
      inp.onkeydown({ key: 'z', metaKey: true, ctrlKey: false, altKey: false, shiftKey: true, isComposing: false, preventDefault() {} })
      assert.equal(inp.value, 'a bx')
      assert.equal(inp.syncEditor.rev(), prevRev + 2n)
      inp.onbeforeinput({ isComposing: false, cancelable: true, inputType: 'insertText', data: '!', preventDefault() {} })
      assert.equal(modelVal, 'a bx!')
      assert.equal(inp.value, 'a bx!')

      // Parked length-changing app transform and rejected stale edit (even when send/sync runs before returning false).
      onCommit = (_id, _op, _a, _c, text, basis) => {
        assert.equal(basis, modelRev)
        modelVal = text.trim().toUpperCase()
        modelRev += 1n
        modelSel = [modelVal.length, modelVal.length]
        syncParked()
        return true
      }
      inp.onpaste({ clipboardData: { getData: () => '  xyz  ' }, preventDefault() {} })
      assert.equal(inp.value, 'XYZ')
      const xyzRev = modelRev
      onCommit = () => {
        // Mimic start(): send() runs before commit() returns false.
        syncParked()
        return false
      }
      inp.value = 'ab!'
      inp.oninput()
      assert.equal(inp.value, 'XYZ')
      assert.equal(inp.syncEditor.rev(), xyzRev)

      // Parked Escape selection collapse (0..5 -> 5..5, same focusRev) followed by typing 'X' -> "helloX".
      modelVal = 'hello'; modelRev += 1n; modelSel = [0, 5]
      syncParked()
      assert.equal(inp.selectionStart, 0)
      assert.equal(inp.selectionEnd, 5)
      modelSel = [5, 5]
      syncParked()
      assert.equal(inp.selectionStart, 5)
      assert.equal(inp.selectionEnd, 5)
      onCommit = (_id, _op, a, c, text, basis) => {
        assert.equal(basis, modelRev)
        applySplice(a, c, text)
        syncParked()
        return true
      }
      inp.onbeforeinput({ isComposing: false, cancelable: true, inputType: 'insertText', data: 'X', preventDefault() {} })
      assert.equal(modelVal, 'helloX')
      assert.equal(inp.value, 'helloX')

      // Parked empty string "" clears DOM value; undefined/null leaves value intact while focused; retired drops node.
      modelVal = ''; modelRev += 1n; modelSel = [0, 0]
      syncParked('')
      assert.equal(inp.value, '')
      inp.value = 'keep'
      syncParked(null)
      assert.equal(inp.value, 'keep')
      sync({ ring: false, focus: 1n, focusRev: modelRev, focusValue: undefined, selection: modelSel, controls: [] }, false)
      assert.equal(inp.value, 'keep')
      sync({ ring: false, focus: 1n, focusRev: modelRev, selection: modelSel, controls: [] }, false)
      assert.equal(inp.value, 'keep')
      syncParked(null, 0n)
      assert.equal(inp.parentNode, null)
      sync.destroy()
    } finally {
      if (origDoc === undefined) delete globalThis.document
      else globalThis.document = origDoc
    }
  }
}
// Leading U+FEFF (BOM) must be preserved in decoded control values/names and editor byte->UTF-16 offsets.
{
  const bomBytes = new Uint8Array([0xef, 0xbb, 0xbf, 0x61, 0x62, 0x63]) // "\uFEFFabc" (6 UTF-8 bytes)
  const fake = makeFakeWasm({
    step_surface(handle, nowNs, kind, mods, a, b, headerPtr) {
      fake.calls.steps.push({ handle, nowNs, kind, mods, a, b })
      const dv = new DataView(fake.memory.buffer, headerPtr, 128)
      new Uint8Array(fake.memory.buffer, headerPtr, 128).fill(0)
      dv.setUint32(HEADER.abi, ABI_VERSION, true)
      dv.setUint32(HEADER.controls, 1, true)
      dv.setUint32(HEADER.nameBytes, bomBytes.length, true)
      return 1
    },
    read_surface_controls(_h, ptr, cap) {
      assert.ok(cap >= 1)
      const dv = new DataView(fake.memory.buffer, ptr, STRIDE.control)
      dv.setBigUint64(A11Y.id, 77n, true)
      dv.setUint8(A11Y.role, ROLE.textField)
      dv.setUint8(A11Y.flags, 0)
      dv.setUint32(A11Y.labelAt, 0, true)
      dv.setUint32(A11Y.labelLen, bomBytes.length, true)
      dv.setUint32(A11Y.valueAt, 0, true)
      dv.setUint32(A11Y.valueLen, bomBytes.length, true)
      return 1
    },
    read_surface_names(_h, ptr, cap) {
      assert.ok(cap >= bomBytes.length)
      new Uint8Array(fake.memory.buffer, ptr, bomBytes.length).set(bomBytes)
      return bomBytes.length
    },
  })

  await withMockWasm(fake.exports, async () => {
    const win = await openWindow(new Uint8Array(0), 400, 200, true)
    const frame = win.step(1)
    assert.equal(frame.controls.length, 1)
    assert.equal(frame.controls[0].value, '\uFEFFabc')
    assert.equal(frame.controls[0].name, '\uFEFFabc')
    win.close()
  })

  // bindEditor maps UTF-8 byte 6 -> UTF-16 unit 4 ("\uFEFFabc".length) and typing 'X' sends byte 6 (not 3).
  const input = {
    value: '',
    selectionStart: 0,
    selectionEnd: 0,
    selectionDirection: 'forward',
    setSelectionRange(a, z, d) { this.selectionStart = a; this.selectionEnd = z; this.selectionDirection = d },
  }
  const commits = []
  const sync = bindEditor(input, 77n, (...args) => commits.push(args))
  sync({ value: '\uFEFFabc' }, { focus: 77n, focusRev: 1n, selection: [6, 6] })
  assert.equal(input.value, '\uFEFFabc')
  assert.equal(input.selectionStart, 4)
  assert.equal(input.selectionEnd, 4)
  input.value = '\uFEFFabcX'
  input.selectionStart = 5
  input.selectionEnd = 5
  input.oninput({ inputType: 'insertText', data: 'X', isComposing: false })
  assert.deepEqual(commits, [[77n, EDIT_OP.paste, 6, 6, 'X', 1n]])

  // readRuns preserves leading U+FEFF on rendered text runs (matching window.js and editor.js).
  const rBuf = new ArrayBuffer(256 + STRIDE.run * 2)
  const u8 = new Uint8Array(rBuf)
  u8.set(bomBytes, 0)
  const rDv = new DataView(rBuf)
  rDv.setFloat32(256 + RUN.rect + 8, 80, true)
  rDv.setFloat32(256 + RUN.rect + 12, 20, true)
  rDv.setUint32(256 + RUN.byteOff, 0, true)
  rDv.setUint32(256 + RUN.byteLen, bomBytes.length, true)
  rDv.setUint16(256 + RUN.sizeMilli, 14 * 64, true)
  rDv.setUint32(256 + RUN.rgba, 0xffffffff, true)
  // A pure-BOM run (3 bytes) must decode to "\uFEFF", not "".
  const p1 = 256 + STRIDE.run
  rDv.setFloat32(p1 + RUN.rect + 8, 10, true)
  rDv.setFloat32(p1 + RUN.rect + 12, 20, true)
  rDv.setUint32(p1 + RUN.byteOff, 0, true)
  rDv.setUint32(p1 + RUN.byteLen, 3, true)
  rDv.setUint16(p1 + RUN.sizeMilli, 14 * 64, true)
  rDv.setUint32(p1 + RUN.rgba, 0xffffffff, true)
  const bomRuns = readRuns(rBuf, 256, 2, 0, bomBytes.length)
  assert.deepEqual(bomRuns.map(r => r.text), ['\uFEFFabc', '\uFEFF'])
}
// Pointer-focus ring suppression still matches overlay focus rings carrying a non-zero overlay band.
{
  const buf = new ArrayBuffer(STRIDE.quad)
  const dv = new DataView(buf)
  const toHalf = v => (v === 0 ? 0 : v === 5 ? 0x4500 : v === 1.5 ? 0x3e00 : 0x3c00)
  dv.setFloat32(QUAD.rect, 6.5, true)
  dv.setFloat32(QUAD.rect + 4, 16.5, true)
  dv.setFloat32(QUAD.rect + 8, 87, true)
  dv.setFloat32(QUAD.rect + 12, 31, true)
  dv.setUint32(QUAD.kind, QUAD_KIND.rect, true)
  dv.setUint32(QUAD.flags, QUAD_OVERLAY | (2 << QUAD_OVERLAY_BAND_SHIFT), true)
  for (let i = 0; i < 4; i++) dv.setUint16(QUAD.radii + i * 2, toHalf(5), true)
  dv.setUint16(QUAD.border, toHalf(1.5), true)
  const pf = { rect: [10, 20, 80, 24], overlay: true }
  assert.equal(isSuppressedQuad(dv, 0, null, pf), true)
  dv.setUint32(QUAD.flags, QUAD_OVERLAY | 8 | (2 << QUAD_OVERLAY_BAND_SHIFT), true)
  assert.equal(isSuppressedQuad(dv, 0, null, pf), false)
}
// 42. Web a11y: 2-way focus sync, carried ARIA flags, modal inert/restore, self-contained CSS, and live regions.
{
  const ctrlBuf = new Uint8Array(STRIDE.control)
  const nameBytes = new TextEncoder().encode('Item 2')
  const cdv = new DataView(ctrlBuf.buffer)
  cdv.setBigUint64(A11Y.id, 42n, true)
  cdv.setUint32(A11Y.labelAt, 0, true)
  cdv.setUint32(A11Y.labelLen, nameBytes.length, true)
  cdv.setUint32(A11Y.posInSet, 2, true)
  cdv.setUint32(A11Y.setSize, 5, true)
  cdv.setUint8(A11Y.role, ROLE.button)
  cdv.setUint8(A11Y.flags, A11Y_FLAG.expanded | CTRL_OVERLAY)
  const fake = makeFakeWasm({
    step_surface(_h, _now, _k, _m, _a, _b, headerPtr) {
      const dv = new DataView(fake.memory.buffer, headerPtr, 128)
      new Uint8Array(fake.memory.buffer, headerPtr, 128).fill(0)
      dv.setUint32(HEADER.abi, ABI_VERSION, true)
      dv.setUint32(HEADER.flags, fake.headerState.flags, true)
      dv.setUint32(HEADER.controls, 1, true)
      dv.setUint32(HEADER.nameBytes, nameBytes.length, true)
      return 1
    },
    read_surface_controls(_h, ptr, cap) {
      if (cap < 1) return 0
      new Uint8Array(fake.memory.buffer, ptr, STRIDE.control).set(ctrlBuf)
      return 1
    },
    read_surface_names(_h, ptr, cap) {
      const n = Math.min(cap, nameBytes.length)
      new Uint8Array(fake.memory.buffer, ptr, n).set(nameBytes.subarray(0, n))
      return n
    },
  })
  fake.headerState.flags = FLAG_MODAL
  await withMockWasm(fake.exports, async () => {
    const win = await openWindow(new Uint8Array(0), 100, 100, true)
    const f1 = win.step(1)
    assert.equal(f1.modal, true)
    assert.equal(f1.controls[0].posInSet, 2)
    assert.equal(f1.controls[0].setSize, 5)
    fake.headerState.flags = FLAG_QUIT | FLAG_MODAL
    const f2 = win.step(2)
    assert.equal(f2.modal, false)
    win.close()
  })
}
// 42b. start() marks base canvases aria-hidden, sets translate=no/notranslate, mounts live regions, exposes stop.announce, and cleans up.
{
  const { doc, makeEl, root } = makeMockDom()
  const head = makeEl('head', '')
  root.appendChild(head)
  doc.head = head
  const surface = makeEl('div', 'surface')
  const back = makeEl('canvas', 'back')
  const labelsEl = makeEl('canvas', 'labels')
  const access = makeEl('div', 'access')
  surface.appendChild(back)
  surface.appendChild(labelsEl)
  surface.appendChild(access)
  root.appendChild(surface)
  const fake = makeFakeWasm()
  const orig = {
    doc: globalThis.document, win: globalThis.window, mm: globalThis.matchMedia,
    ro: globalThis.ResizeObserver, dpr: globalThis.devicePixelRatio, fetch: globalThis.fetch,
    gpu: Object.getOwnPropertyDescriptor(globalThis.navigator ?? {}, 'gpu'),
  }
  globalThis.document = doc
  globalThis.window = { addEventListener() {}, removeEventListener() {} }
  globalThis.matchMedia = () => ({ matches: true })
  globalThis.devicePixelRatio = 1
  globalThis.ResizeObserver = class { observe() {} disconnect() {} }
  globalThis.fetch = async () => ({ ok: true, async arrayBuffer() { return new Uint8Array(0).buffer } })
  Object.defineProperty(globalThis.navigator, 'gpu', { configurable: true, value: undefined })
  try {
    await withMockWasm(fake.exports, async () => {
      const stop = await start()
      assert.equal(typeof stop.announce, 'function')
      assert.equal(back.getAttribute('aria-hidden'), 'true')
      assert.equal(labelsEl.getAttribute('aria-hidden'), 'true')
      assert.equal(access.getAttribute('translate'), 'no')
      assert.equal(access.classList.contains('notranslate'), true)
      assert.ok(doc.getElementById('blood-ui-host-style'))
      assert.ok(doc.getElementById('blood-ui-live-polite'))
      assert.ok(doc.getElementById('blood-ui-live-assertive'))
      assert.equal(stop.announce('Ready', true), true)
      await new Promise(r => setTimeout(r, 15))
      assert.equal(doc.getElementById('blood-ui-live-polite').textContent, 'Ready')
      stop()
      assert.equal(back.getAttribute('aria-hidden'), null)
      assert.equal(labelsEl.getAttribute('aria-hidden'), null)
      assert.equal(access.getAttribute('translate'), null)
      assert.equal(access.classList.contains('notranslate'), false)
      assert.equal(doc.getElementById('blood-ui-host-style'), null)
      assert.equal(doc.getElementById('blood-ui-live-polite'), null)
      assert.equal(doc.getElementById('blood-ui-live-assertive'), null)
      assert.equal(stop.announce('After stop', true), false)
    })
  } finally {
    if (orig.doc === undefined) delete globalThis.document; else globalThis.document = orig.doc
    if (orig.win === undefined) delete globalThis.window; else globalThis.window = orig.win
    if (orig.mm === undefined) delete globalThis.matchMedia; else globalThis.matchMedia = orig.mm
    if (orig.ro === undefined) delete globalThis.ResizeObserver; else globalThis.ResizeObserver = orig.ro
    if (orig.dpr === undefined) delete globalThis.devicePixelRatio; else globalThis.devicePixelRatio = orig.dpr
    globalThis.fetch = orig.fetch
    if (orig.gpu) Object.defineProperty(globalThis.navigator, 'gpu', orig.gpu)
    else delete globalThis.navigator.gpu
  }
}
{
  const { doc, makeEl, root } = makeMockDom()
  const head = makeEl('head', '')
  root.appendChild(head)
  doc.head = head
  doc.body = root
  const surface = makeEl('div', 'surface')
  const back = makeEl('canvas', 'back')
  const labelsEl = makeEl('canvas', 'labels')
  const access = makeEl('div', 'access')
  const extBtn = makeEl('button', 'ext')
  surface.appendChild(back)
  surface.appendChild(labelsEl)
  surface.appendChild(access)
  root.appendChild(surface)
  root.appendChild(extBtn)
  // Pre-existing #overlay without aria-hidden must be marked hidden on reuse.
  const preOv = makeEl('canvas', 'overlay')
  surface.appendChild(preOv)
  const origDoc = globalThis.document
  globalThis.document = doc
  try {
    const { overlayBack, accessOverlay } = ensureOverlayCanvases(surface, access)
    assert.equal(overlayBack, preOv)
    assert.equal(preOv.getAttribute('aria-hidden'), 'true')

    // Self-contained host CSS is layered, deduplicated, and refcounted.
    const rel1 = ensureHostStyle()
    const rel2 = ensureHostStyle()
    const styleEl = doc.getElementById('blood-ui-host-style')
    assert.ok(styleEl && styleEl.textContent.includes('@layer blood-ui-host'))
    rel1()
    assert.equal(doc.getElementById('blood-ui-host-style'), styleEl)
    rel2()
    assert.equal(doc.getElementById('blood-ui-host-style'), null)

    // Pre-mounted live regions sit before #surface (outside #surface.children and #access).
    const { polite, assertive, createdIds } = ensureLiveRegions(surface)
    assert.deepEqual(createdIds, ['blood-ui-live-polite', 'blood-ui-live-assertive'])
    assert.equal(surface.children.includes(polite), false)
    assert.equal(polite.getAttribute('aria-live'), 'polite')
    assert.equal(assertive.getAttribute('aria-live'), 'assertive')
    assert.equal(root.children.indexOf(polite) < root.children.indexOf(surface), true)
    assert.equal(root.children.indexOf(assertive) < root.children.indexOf(surface), true)

    // Announcer clears synchronously, coalesces same-tick, strips trailing U+200B, uses setTimeout (not rAF).
    const ann = createAnnouncer(polite, assertive)
    polite.textContent = 'Stale'
    assert.equal(ann.announce('   ', true), false)
    assert.equal(ann.announce('Saved\u200B', true), true)
    assert.equal(polite.textContent, '')
    assert.equal(ann.announce('2 items', true), true)
    await new Promise(r => setTimeout(r, 15))
    assert.equal(polite.textContent, 'Saved\n2 items')
    // Repeat identical announcement re-clears before writing.
    assert.equal(ann.announce('Saved\n2 items', true), true)
    assert.equal(polite.textContent, '')
    await new Promise(r => setTimeout(r, 15))
    assert.equal(polite.textContent, 'Saved\n2 items')
    // Destroy cancels pending assertive write.
    assert.equal(ann.announce('Error!', false), true)
    ann.destroy()
    await new Promise(r => setTimeout(r, 15))
    assert.equal(assertive.textContent, '')
    polite.remove()
    assertive.remove()

    // semantics(): ARIA attrs, 2-way focus sync, modal inert + restore.
    const sent = []
    const sync = semantics(access, accessOverlay, (...a) => sent.push(a), () => true)
    const btn = (id, flags, name, extra = {}) => ({
      id, role: ROLE.button, flags, value: '', name, posInSet: 0, setSize: 0, rect: [0, 0, 80, 24], ...extra,
    })
    const sw = (id, flags, name, value = '') => ({
      id, role: ROLE.switch, flags, value, name, posInSet: 0, setSize: 0, rect: [0, 0, 80, 24],
    })
    const frame = (controls, focus = 0n, modal = false) => ({
      ring: false, focus, focusRev: 0n, selection: [0, 0], controls, modal,
    })

    sync(frame([
      btn(1n, A11Y_FLAG.expanded, 'Menu', { posInSet: 1, setSize: 3, value: 'Ctrl+M' }),
      btn(2n, 0, 'Same', { value: 'Same' }),
      sw(3n, 0, 'Tri', 'mixed'),
      sw(4n, A11Y_FLAG.checked, 'Dark', ''),
    ], 0n), false)
    const [b1, b2, s3, s4] = access.children
    assert.equal(b1.getAttribute('aria-expanded'), 'true')
    assert.equal(b1.getAttribute('aria-posinset'), null)
    assert.equal(b1.getAttribute('aria-setsize'), null)
    assert.equal(b1.getAttribute('aria-description'), 'Ctrl+M')
    assert.equal(b2.getAttribute('aria-expanded'), null)
    assert.equal(b2.getAttribute('aria-posinset'), null)
    assert.equal(b2.getAttribute('aria-description'), null)
    assert.equal(s3.role, 'checkbox')
    assert.equal(s3.ariaChecked, 'mixed')
    assert.equal(s3.getAttribute('aria-description'), null)
    assert.equal(s4.role, 'switch')
    assert.equal(s4.ariaChecked, 'true')

    // Does NOT steal focus when an external element owns focus.
    extBtn.focus()
    sent.length = 0
    sync(frame([btn(1n, 0, 'A'), btn(2n, 0, 'B')], 1n), false)
    assert.equal(doc.activeElement, extBtn)

    // Moves DOM focus when focus is already inside #access, with zero echoed focus action.
    b1.focus()
    sent.length = 0
    sync(frame([btn(1n, 0, 'A'), btn(2n, 0, 'B')], 1n), false)
    sync(frame([btn(1n, 0, 'A'), btn(2n, 0, 'B')], 2n), false)
    assert.equal(doc.activeElement, b2)
    assert.deepEqual(sent, [])

    // Clearing focus (2n -> 0n) returns focus to #surface without looping.
    sync(frame([btn(1n, 0, 'A'), btn(2n, 0, 'B')], 0n), false)
    assert.equal(doc.activeElement, surface)
    assert.deepEqual(sent, [])

    // Deferred target mount: Blood moves focus to 9n before 9n appears; focuses once mounted.
    sync(frame([btn(1n, 0, 'A')], 9n), false)
    assert.equal(doc.activeElement, surface)
    sync(frame([btn(1n, 0, 'A'), btn(9n, 0, 'Late')], 9n), false)
    const b9 = access.children[1]
    assert.equal(doc.activeElement, b9)
    // Unchanged 9n does not yank focus back if user moves to #surface.
    surface.focus()
    sync(frame([btn(1n, 0, 'A'), btn(9n, 0, 'Late')], 9n), false)
    assert.equal(doc.activeElement, surface)

    // Modal open sets inert/aria-hidden on #access and dialog/aria-modal on #access-overlay,
    // moves focus into the first overlay control, and restores prior attrs + invoker focus on close.
    accessOverlay.setAttribute('role', 'region')
    b1.focus()
    sent.length = 0
    sync(frame([btn(1n, 0, 'Open')], 1n, false), false)
    sync(frame([btn(1n, 0, 'Open'), btn(10n, CTRL_OVERLAY, 'Confirm')], 1n, true), false)
    assert.equal(access.inert, true)
    assert.equal(access.getAttribute('aria-hidden'), 'true')
    assert.equal(accessOverlay.getAttribute('role'), 'dialog')
    assert.equal(accessOverlay.getAttribute('aria-modal'), 'true')
    const b10 = accessOverlay.children[0]
    assert.equal(doc.activeElement, b10)
    assert.deepEqual(sent, [[EV.a11yAction, A11Y_ACT.focus, 10, 0]])
    sent.length = 0

    // Close modal with focus=0n -> restores #access attrs and b1 focus, syncing Blood focus back to 1n.
    sync(frame([btn(1n, 0, 'Open')], 0n, false), false)
    assert.equal(access.inert, false)
    assert.equal(access.getAttribute('aria-hidden'), null)
    assert.equal(accessOverlay.getAttribute('role'), 'region')
    assert.equal(accessOverlay.getAttribute('aria-modal'), null)
    assert.equal(doc.activeElement, b1)
    assert.deepEqual(sent, [[EV.a11yAction, A11Y_ACT.focus, 1, 0]])

    // Destroy while modal is open restores attributes cleanly.
    sync(frame([btn(1n, 0, 'Open')], 0n, true), false)
    assert.equal(access.inert, true)
    sync.destroy()
    assert.equal(access.inert, false)
    assert.equal(access.getAttribute('aria-hidden'), null)
    assert.equal(accessOverlay.getAttribute('role'), 'region')
  } finally {
    if (origDoc === undefined) delete globalThis.document; else globalThis.document = origDoc
  }
}
// 43. Round 2 regressions: backdrop-dropped invoker restore, parked-input fallback, #surface/nested modal focus, ARIA 1.2, re-entrant send, WeakMap host style.
{
  const { doc, makeEl, root } = makeMockDom()
  const head = makeEl('head', '')
  const existingLayer = makeEl('style', 'host-layers')
  existingLayer.textContent = '@layer base, utilities;'
  head.appendChild(existingLayer)
  root.appendChild(head)
  doc.head = head
  doc.body = root
  const surface = makeEl('div', 'surface')
  const access = makeEl('div', 'access')
  const accessOverlay = makeEl('div', 'access-overlay')
  const extBtn = makeEl('button', 'ext')
  surface.appendChild(access)
  surface.appendChild(accessOverlay)
  root.appendChild(surface)
  root.appendChild(extBtn)
  const origDoc = globalThis.document
  globalThis.document = doc
  try {
    // ensureHostStyle prepends before existing host layers, includes margin:0, and tolerates unset document on release.
    const rel = ensureHostStyle()
    const injected = doc.getElementById('blood-ui-host-style')
    assert.equal(head.children[0], injected)
    assert.ok(injected.textContent.includes('margin: 0'))
    delete globalThis.document
    assert.doesNotThrow(() => rel())
    globalThis.document = doc
    assert.equal(head.children.includes(injected), false)

    // ARIA 1.2: no aria-posinset/aria-setsize on bare buttons, no aria-expanded on input or switch, no aria-pressed on switch.
    const sent = []
    const roCommits = []
    const sync = semantics(access, accessOverlay, (...a) => sent.push(a), (...a) => { roCommits.push(a); return true })
    const btn = (id, flags, name, extra = {}) => ({
      id, role: ROLE.button, flags, value: '', name, posInSet: 0, setSize: 0, rect: [0, 0, 80, 24], ...extra,
    })
    const inp = (id, flags, name, value = '') => ({
      id, role: ROLE.textField, flags, value, name, posInSet: 0, setSize: 0, rect: [0, 0, 80, 24],
    })
    const sw = (id, flags, name, value = '') => ({
      id, role: ROLE.switch, flags, value, name, posInSet: 0, setSize: 0, rect: [0, 0, 80, 24],
    })
    const frame = (controls, focus = 0n, modal = false) => ({
      ring: false, focus, focusRev: 0n, selection: [0, 0], controls, modal,
    })

    sync(frame([
      btn(1n, A11Y_FLAG.expanded, 'Menu', { posInSet: 1, setSize: 3 }),
      inp(2n, A11Y_FLAG.expanded | A11Y_FLAG.selectable, 'Search'),
      sw(3n, A11Y_FLAG.expanded | A11Y_FLAG.selectable | A11Y_FLAG.selected, 'Tri', 'mixed'),
      sw(4n, A11Y_FLAG.expanded | A11Y_FLAG.selectable, 'Dark'),
    ], 0n), false)
    const [b1, i2, s3, s4] = access.children
    assert.equal(b1.getAttribute('aria-expanded'), 'true')
    assert.equal(b1.getAttribute('aria-posinset'), null)
    assert.equal(b1.getAttribute('aria-setsize'), null)
    assert.equal(i2.getAttribute('aria-expanded'), null)
    assert.equal(i2.ariaPressed, undefined)
    assert.equal(s3.getAttribute('aria-expanded'), null)
    assert.equal(s3.ariaPressed, undefined)
    assert.equal(s4.getAttribute('aria-expanded'), null)
    assert.equal(s4.ariaPressed, undefined)
    assert.equal(i2.readOnly, false)
    assert.equal(i2.placeholder, 'Search')
    assert.equal(b1.readOnly, false)
    assert.equal('placeholder' in b1, false)

    // READ_ONLY sets native readOnly on inputs without disabling them, clears placeholder,
    // and never touches buttons. Disabled editable inputs keep their label placeholder.
    sync(frame([
      btn(1n, A11Y_FLAG.readOnly, 'Menu'),
      inp(2n, A11Y_FLAG.readOnly, 'Locked'),
      inp(5n, A11Y_FLAG.disabled, 'Muted'),
      inp(6n, 0, undefined),
    ], 0n), false)
    const [rb1, ri2, di5, ui6] = access.children
    assert.equal(rb1.readOnly, false)
    assert.equal(rb1.disabled, false)
    assert.equal(ri2.readOnly, true)
    assert.equal(ri2.placeholder, '')
    assert.equal(ri2.ariaLabel, 'Locked')
    assert.equal(ri2.disabled, false)
    assert.equal(di5.placeholder, 'Muted')
    assert.equal(ui6.placeholder, '')
    // Focusing, selecting, or issuing edit events on a readOnly input emits no EDIT_OP and keeps native selection.
    roCommits.length = 0
    sync(frame([inp(2n, A11Y_FLAG.readOnly, 'Locked', 'hello')], 0n), false)
    const roInp = access.children[0]
    roInp.focus()
    assert.equal(roCommits.length, 0)
    roInp.setSelectionRange(1, 4, 'forward')
    roInp.onselect()
    roInp.onselectionchange()
    assert.equal(roCommits.length, 0)
    sync(frame([inp(2n, A11Y_FLAG.readOnly, 'Locked', 'hello')], 2n), false)
    assert.equal(roInp.selectionStart, 1)
    assert.equal(roInp.selectionEnd, 4)
    let prevented = 0
    const mkEv = extra => ({ preventDefault() { prevented++ }, ...extra })
    roInp.onkeydown(mkEv({ key: 'z', ctrlKey: true, metaKey: false, altKey: false, shiftKey: false, isComposing: false }))
    roInp.onbeforeinput(mkEv({ inputType: 'insertText', data: 'x', cancelable: true, isComposing: false }))
    roInp.onpaste(mkEv({ clipboardData: { getData: () => 'x' } }))
    assert.equal(prevented, 0)
    assert.equal(roCommits.length, 0)
    // Locking mid-composition immediately reverts provisional text and discards late compositionend even after unlock.
    sync(frame([inp(2n, 0, 'Unlocked', 'hello')], 2n), false)
    assert.equal(roInp.readOnly, false)
    assert.equal(roInp.placeholder, 'Unlocked')
    roInp.oncompositionstart()
    roInp.value = 'hello-ime'
    sync(frame([inp(2n, A11Y_FLAG.readOnly, 'Locked', 'hello')], 2n), false)
    assert.equal(roInp.readOnly, true)
    assert.equal(roInp.isComposing(), false)
    assert.equal(roInp.value, 'hello')
    sync(frame([inp(2n, 0, 'Unlocked', 'hello')], 2n), false)
    roInp.value = 'hello-ime'
    roInp.oncompositionend()
    assert.equal(roInp.value, 'hello')
    assert.equal(roCommits.length, 0)
    // Subsequent normal edit after canceled compositionend still commits.
    roInp.onbeforeinput(mkEv({ inputType: 'insertText', data: '!', cancelable: true, isComposing: false }))
    assert.equal(roCommits.length, 1)
    roCommits.length = 0
    // Parked offscreen input tracks readOnly and cancels active composition across lock->unlock->compositionend.
    sync({ ...frame([], 2n), focusValue: 'hello' }, false)
    assert.equal(roInp.dataset.offscreen, '1')
    assert.equal(roInp.readOnly, false)
    roInp.oncompositionstart()
    roInp.value = 'hello-p'
    sync({ ...frame([], 2n), focusValue: null }, false)
    assert.equal(roInp.readOnly, true)
    assert.equal(roInp.isComposing(), false)
    assert.equal(roInp.value, 'hello')
    sync({ ...frame([], 2n), focusValue: 'hello' }, false)
    roInp.value = 'hello-p'
    roInp.oncompositionend()
    assert.equal(roInp.value, 'hello')
    assert.equal(roCommits.length, 0)
    // Unmapped/non-cancelable beforeinput and non-composition oninput recover after lock/unlock without compositionend.
    roInp.oncompositionstart()
    roInp.value = 'hello-nc'
    sync(frame([inp(2n, A11Y_FLAG.readOnly, 'Locked', 'hello')], 2n), false)
    sync(frame([inp(2n, 0, 'Unlocked', 'hello')], 2n), false)
    roInp.value = 'hello-drop'
    roInp.oninput()
    assert.equal(roInp.value, 'hello')
    assert.equal(roCommits.length, 0)
    roInp.onbeforeinput(mkEv({ inputType: 'insertFromDrop', data: '!', cancelable: true, isComposing: false }))
    roInp.value = 'hello!'
    roInp.oninput()
    assert.equal(roCommits.length, 1)
    roCommits.length = 0
    roInp.oncompositionstart()
    sync(frame([inp(2n, A11Y_FLAG.readOnly, 'Locked', 'hello!')], 2n), false)
    sync(frame([inp(2n, 0, 'Unlocked', 'hello!')], 2n), false)
    roInp.value = 'hello'
    roInp.oninput({ isComposing: false, inputType: 'deleteContentBackward' })
    assert.equal(roCommits.length, 1)
    roCommits.length = 0
    // Locking a composing onscreen input in the same frame focus moves to a sibling transfers DOM focus immediately.
    sync(frame([inp(2n, 0, 'A', 'hello'), inp(3n, 0, 'B', 'world')], 2n), false)
    const sibInp = access.children[1]
    roInp.oncompositionstart()
    roInp.value = 'hello-z'
    sync(frame([inp(2n, A11Y_FLAG.readOnly, 'A', 'hello'), inp(3n, 0, 'B', 'world')], 3n), false)
    assert.equal(roInp.isComposing(), false)
    assert.equal(doc.activeElement, sibInp)
    // Parked unfocused composing input canceled by focusValue: null drops and emits focus(0n).
    sync(frame([inp(2n, 0, 'A', 'hello')], 2n), false)
    roInp.focus()
    roInp.oncompositionstart()
    sync({ ...frame([], 2n), focusValue: 'hello' }, false)
    doc.activeElement = extBtn
    sent.length = 0
    sync({ ...frame([], 2n), focusValue: null }, false)
    assert.equal(roInp.parentNode, null)
    assert.equal(sent.some(a => a[0] === EV.a11yAction && a[1] === A11Y_ACT.focus && a[2] === 0 && a[3] === 0), true)
    sync(frame([inp(2n, 0, 'Unlocked')], 0n), false)
    assert.equal(access.children[0].readOnly, false)

    // Backdrop drops invoker b1 from frame.controls when modal opens;
    // closing recreates b1 and restores focus.
    sync(frame([btn(1n, 0, 'Open')], 1n, false), false)
    const oldB1 = access.children[0]
    oldB1.focus()
    sent.length = 0
    sync(frame([btn(10n, CTRL_OVERLAY, 'OK')], 0n, true), false)
    assert.equal(accessOverlay.getAttribute('aria-label'), 'Dialog')
    assert.equal(oldB1.isConnected, false)
    const b10 = accessOverlay.children[0]
    assert.equal(doc.activeElement, b10)
    sent.length = 0
    sync(frame([btn(1n, 0, 'Open')], 0n, false), false)
    const newB1 = access.children[0]
    assert.notEqual(newB1, oldB1)
    assert.equal(doc.activeElement, newB1)
    assert.equal(accessOverlay.getAttribute('aria-label'), null)
    assert.deepEqual(sent, [[EV.a11yAction, A11Y_ACT.focus, 1, 0]])

    // Opening modal while #surface holds focus moves focus into overlay.
    surface.focus()
    sent.length = 0
    sync(frame([btn(20n, CTRL_OVERLAY, 'First')], 0n, true), false)
    assert.equal(doc.activeElement, accessOverlay.children[0])
    assert.deepEqual(sent, [[EV.a11yAction, A11Y_ACT.focus, 20, 0]])

    // While modal stays open, clearing focus (20n -> 0n) keeps focus inside
    // #access-overlay, not #surface.
    sent.length = 0
    sync(frame([btn(20n, CTRL_OVERLAY, 'First')], 20n, true), false)
    sync(frame([btn(21n, CTRL_OVERLAY, 'Second')], 0n, true), false)
    assert.equal(doc.activeElement, accessOverlay.children[0])
    assert.deepEqual(sent, [[EV.a11yAction, A11Y_ACT.focus, 21, 0]])

    // External blur to body while modal is open prevents stealing focus back on modal close.
    const [focusOutFn] = [...accessOverlay.listeners.get('focusout')]
    doc.activeElement = doc.body
    focusOutFn({ target: accessOverlay.children[0], relatedTarget: doc.body })
    sent.length = 0
    sync(frame([btn(1n, 0, 'Open')], 0n, false), false)
    assert.equal(doc.activeElement, doc.body)
    assert.deepEqual(sent, [])

    sync.destroy()
  } finally {
    if (origDoc === undefined) delete globalThis.document; else globalThis.document = origDoc
  }
}
// 30. Ascending 8-bit draw bands (0..255): partition/draw/labels ordering, Canvas 2D + WebGPU
//     pixel occlusion, band-sorted staging, exact fallback transitions, and host.js toggles.
{
  const bandFlag = b => (b << QUAD_OVERLAY_BAND_SHIFT)

  const buildRunBuffers = specs => {
    const bytes = specs.map(r => new TextEncoder().encode(r.text))
    const textBytes = new Uint8Array(bytes.reduce((n, b) => n + b.length, 0))
    let tOff = 0
    for (const b of bytes) { textBytes.set(b, tOff); tOff += b.length }
    const combined = new ArrayBuffer(256 + specs.length * STRIDE.run)
    new Uint8Array(combined, 0, textBytes.length).set(textBytes)
    const runsOnly = new Uint8Array(specs.length * STRIDE.run)
    const cdv = new DataView(combined)
    const rdv = new DataView(runsOnly.buffer)
    let byteOff = 0
    const writeRec = (dv, base, r, len) => {
      const p = base
      dv.setFloat32(p + RUN.rect, r.x ?? 0, true)
      dv.setFloat32(p + RUN.rect + 4, r.y ?? 0, true)
      dv.setFloat32(p + RUN.rect + 8, r.w ?? 10, true)
      dv.setFloat32(p + RUN.rect + 12, r.h ?? 10, true)
      dv.setUint32(p + RUN.byteOff, byteOff, true)
      dv.setUint32(p + RUN.byteLen, len, true)
      dv.setUint16(p + RUN.sizeMilli, Math.round((r.size ?? r.h ?? 10) * 64), true)
      dv.setUint8(p + RUN.face, 0)
      const align = r.align ?? 0
      const overlayBits = r.overlay ? RUN_OVERLAY : 0
      if (r.banded) {
        dv.setUint8(p + RUN.align, align | RUN_CLIP_INDEX | RUN_BANDED | overlayBits)
        dv.setUint32(p + RUN.clip, r.slot ?? NO_CLIP, true)
        dv.setUint32(p + RUN.clip + 4, r.band ?? 0, true)
      } else {
        dv.setUint8(p + RUN.align, align | overlayBits)
        for (let k = 0; k < 4; k++) dv.setFloat32(p + RUN.clip + k * 4, 0, true)
      }
      const rgba = r.rgba ?? [255, 255, 255, 255]
      for (let k = 0; k < 4; k++) dv.setUint8(p + RUN.rgba + k, rgba[k])
    }
    specs.forEach((r, i) => {
      const len = bytes[i].length
      writeRec(cdv, 256 + i * STRIDE.run, r, len)
      writeRec(rdv, i * STRIDE.run, r, len)
      byteOff += len
    })
    return {
      combined, runsOnly, textBytes,
      runs: readRuns(combined, 256, specs.length, 0, textBytes.length, null, 0),
    }
  }

  const buildFrame = (quadSpecs, runSpecs) => {
    const buf = new ArrayBuffer(quadSpecs.length * STRIDE.quad)
    quadSpecs.forEach((s, i) => writeQuad(buf, i, s))
    const rr = buildRunBuffers(runSpecs)
    return {
      quads: new Uint8Array(buf), count: quadSpecs.length,
      clips: null, clipCount: 0,
      runs: rr.runs, runsOnly: rr.runsOnly, textBytes: rr.textBytes,
    }
  }

  // --- 30a. Standalone partitionQuads / drawQuads2d / labels draw-band ordering ---
  {
    // Base decreasing bands [2, 0, 0, 1] -> ordered false, drawn ascending with stable ties.
    const buf = new ArrayBuffer(4 * STRIDE.quad)
    writeQuad(buf, 0, { rect: [20, 0, 10, 10], flags: bandFlag(2) })
    writeQuad(buf, 1, { rect: [0, 0, 10, 10], flags: 0 })
    writeQuad(buf, 2, { rect: [1, 0, 10, 10], flags: 0 })
    writeQuad(buf, 3, { rect: [10, 0, 10, 10], flags: bandFlag(1) })
    const quads = new Uint8Array(buf)
    assert.deepEqual(partitionQuads(quads, 4), { baseCount: 4, overlayCount: 0, ordered: false })
    const { ctx, ops } = makeFakeCtx()
    drawQuads2d(ctx, { quads, count: 4, clips: null, clipCount: 0 }, 100, 100, 1)
    assert.deepEqual(ops.map(o => o.x), [0, 1, 10, 20])

    // Band filter across layers.
    const fbuf = new ArrayBuffer(6 * STRIDE.quad)
    writeQuad(fbuf, 0, { rect: [20, 0, 10, 10], flags: bandFlag(2) })
    writeQuad(fbuf, 1, { rect: [0, 0, 10, 10], flags: 0 })
    writeQuad(fbuf, 2, { rect: [1, 0, 10, 10], flags: 0 })
    writeQuad(fbuf, 3, { rect: [10, 0, 10, 10], flags: bandFlag(1) })
    writeQuad(fbuf, 4, { rect: [30, 0, 10, 10], flags: QUAD_OVERLAY | bandFlag(1) })
    writeQuad(fbuf, 5, { rect: [40, 0, 10, 10], flags: QUAD_OVERLAY })
    const fquads = new Uint8Array(fbuf)
    assert.deepEqual(partitionQuads(fquads, 6), { baseCount: 4, overlayCount: 2, ordered: false })
    const xOf = (layer, band) => {
      const c = makeFakeCtx()
      drawQuads2d(c.ctx, { quads: fquads, count: 6, clips: null, clipCount: 0 }, 100, 100, 1, layer, true, band)
      return c.ops.map(o => o.x)
    }
    assert.deepEqual(xOf('all', -1), [0, 1, 10, 20, 40, 30])
    assert.deepEqual(xOf('base', 1), [10])
    assert.deepEqual(xOf('overlay', 1), [30])
    assert.deepEqual(xOf('all', 1), [10, 30])
    assert.deepEqual(xOf('all', 0), [0, 1, 40])
    assert.deepEqual(xOf('all', null), [0, 1, 10, 20, 40, 30])
    assert.deepEqual(xOf('all', -5), [0, 1, 10, 20, 40, 30])
    assert.deepEqual(xOf('all', -0), [0, 1, 40])
    assert.deepEqual(xOf('all', undefined), [0, 1, 10, 20, 40, 30])
    for (const badBand of [NaN, '0', false, 1.5, 256, -Infinity, Infinity, -1.5, true, '', {}]) {
      const bad = makeFakeCtx()
      drawQuads2d(bad.ctx, { quads: fquads, count: 6, clips: null, clipCount: 0 }, 100, 100, 1, 'all', true, badBand)
      assert.deepEqual(bad.ops, [])
      assert.deepEqual(bad.clears, [[0, 0, 100, 100]])
    }

    // Non-decreasing bands resetting from base to overlay -> ordered true.
    const rbuf = new ArrayBuffer(3 * STRIDE.quad)
    writeQuad(rbuf, 0, { rect: [20, 0, 10, 10], flags: bandFlag(2) })
    writeQuad(rbuf, 1, { rect: [30, 0, 10, 10], flags: QUAD_OVERLAY })
    writeQuad(rbuf, 2, { rect: [31, 0, 10, 10], flags: QUAD_OVERLAY | bandFlag(1) })
    const rquads = new Uint8Array(rbuf)
    assert.deepEqual(partitionQuads(rquads, 3), { baseCount: 1, overlayCount: 2, ordered: true })
    const rc = makeFakeCtx()
    drawQuads2d(rc.ctx, { quads: rquads, count: 3, clips: null, clipCount: 0 }, 100, 100, 1)
    assert.deepEqual(rc.ops.map(o => o.x), [20, 30, 31])

    // Decreasing bands within overlay -> ordered false, drawn [base 0, ov 1, ov 2].
    const obuf = new ArrayBuffer(3 * STRIDE.quad)
    writeQuad(obuf, 0, { rect: [0, 0, 10, 10], flags: 0 })
    writeQuad(obuf, 1, { rect: [22, 0, 10, 10], flags: QUAD_OVERLAY | bandFlag(2) })
    writeQuad(obuf, 2, { rect: [11, 0, 10, 10], flags: QUAD_OVERLAY | bandFlag(1) })
    const oquads = new Uint8Array(obuf)
    assert.deepEqual(partitionQuads(oquads, 3), { baseCount: 1, overlayCount: 2, ordered: false })
    const oc = makeFakeCtx()
    drawQuads2d(oc.ctx, { quads: oquads, count: 3, clips: null, clipCount: 0 }, 100, 100, 1)
    assert.deepEqual(oc.ops.map(o => o.x), [0, 11, 22])

    // labels out-of-order bands decoded from RUN_BANDED | RUN_CLIP_INDEX (NO_CLIP, band byte lane 1).
    const rr = buildRunBuffers([
      { text: 'b2a', x: 20, band: 0x102, banded: true, rgba: [255, 0, 0, 255] },
      { text: 'b0a', x: 0, band: 0, banded: true, rgba: [255, 0, 0, 255] },
      { text: 'o2', x: 42, band: 2, banded: true, overlay: true, rgba: [0, 255, 0, 255] },
      { text: 'b0b', x: 1, band: 0, banded: true, rgba: [255, 0, 0, 255] },
      { text: 'o0', x: 30, band: 0, banded: true, overlay: true, rgba: [0, 255, 0, 255] },
      { text: 'b1', x: 10, band: 1, banded: true, rgba: [255, 0, 0, 255] },
      { text: 'o1', x: 31, band: 1, banded: true, overlay: true, rgba: [0, 255, 0, 255] },
    ])
    assert.deepEqual(rr.runs.map(r => r.band), [2, 0, 2, 0, 0, 1, 1])
    assert.ok(rr.runs.every(r => r.bounds.length === 4 && r.bounds[0] === 0 && r.bounds[2] === 0))
    const textOrder = (layer, band) => {
      const c = makeFakeCtx()
      labels(c.ctx, rr.runs, 100, 100, 1, layer, true, band)
      return c.ops.filter(o => o.op === 'text').map(o => o.text)
    }
    assert.deepEqual(textOrder('all', -1), ['b0a', 'b0b', 'b1', 'b2a', 'o0', 'o1', 'o2'])
    assert.deepEqual(textOrder('base', 1), ['b1'])
    assert.deepEqual(textOrder('overlay', 2), ['o2'])
    assert.deepEqual(textOrder('all', 0), ['b0a', 'b0b', 'o0'])
    assert.deepEqual(textOrder('all', null), ['b0a', 'b0b', 'b1', 'b2a', 'o0', 'o1', 'o2'])
    assert.deepEqual(textOrder('all', -3), ['b0a', 'b0b', 'b1', 'b2a', 'o0', 'o1', 'o2'])
    assert.deepEqual(textOrder('all', -0), ['b0a', 'b0b', 'o0'])
    assert.deepEqual(textOrder('all', undefined), ['b0a', 'b0b', 'b1', 'b2a', 'o0', 'o1', 'o2'])
    for (const badBand of [NaN, '0', false, 1.5, 256, -Infinity, Infinity, -1.5, true, '', {}]) {
      const bad = makeFakeCtx()
      labels(bad.ctx, rr.runs, 100, 100, 1, 'all', true, badBand)
      assert.equal(bad.ops.length, 0)
      assert.deepEqual(bad.clears, [[0, 0, 100, 100]])
    }

    // Invalid run bands normalize to band 0.
    const mkBandRun = (text, band) => ({
      text, face: 0, size: 12, align: 0, overlay: false, ink: '#fff',
      x: 0, y: 0, w: 20, h: 12, bounds: [0, 0, 0, 0], radii: null, band,
    })
    for (const badBand of [NaN, 1.5, -1, 256, undefined]) {
      const runs = [mkBandRun('two', 2), mkBandRun('zero', badBand), mkBandRun('one', 1)]
      const cAll = makeFakeCtx()
      labels(cAll.ctx, runs, 100, 100, 1)
      assert.deepEqual(cAll.ops.filter(o => o.op === 'text').map(o => o.text), ['zero', 'one', 'two'])
      const cZero = makeFakeCtx()
      labels(cZero.ctx, runs, 100, 100, 1, 'all', true, 0)
      assert.deepEqual(cZero.ops.filter(o => o.op === 'text').map(o => o.text), ['zero'])
    }

    // Exact band 255 matches only band-255 quads and runs.
    const b255Buf = new ArrayBuffer(2 * STRIDE.quad)
    writeQuad(b255Buf, 0, { rect: [5, 0, 10, 10], flags: bandFlag(255) })
    writeQuad(b255Buf, 1, { rect: [7, 0, 10, 10], flags: bandFlag(254) })
    const c255 = makeFakeCtx()
    drawQuads2d(c255.ctx, { quads: new Uint8Array(b255Buf), count: 2, clips: null, clipCount: 0 }, 100, 100, 1, 'all', true, 255)
    assert.deepEqual(c255.ops.map(o => o.x), [5])
    const c255l = makeFakeCtx()
    labels(c255l.ctx, [mkBandRun('f254', 254), mkBandRun('f255', 255)], 100, 100, 1, 'all', true, 255)
    assert.deepEqual(c255l.ops.filter(o => o.op === 'text').map(o => o.text), ['f255'])

    // Zero-width / zero-height quads are counted by partitionQuads but skipped by drawQuads2d.
    const zbuf = new ArrayBuffer(3 * STRIDE.quad)
    writeQuad(zbuf, 0, { rect: [0, 0, 0, 10], flags: 0 })
    writeQuad(zbuf, 1, { rect: [5, 5, 10, 10], flags: 0 })
    writeQuad(zbuf, 2, { rect: [0, 0, 10, 0], flags: QUAD_OVERLAY })
    const zquads = new Uint8Array(zbuf)
    assert.deepEqual(partitionQuads(zquads, 3), { baseCount: 2, overlayCount: 1, ordered: true })
    const zc = makeFakeCtx()
    drawQuads2d(zc.ctx, { quads: zquads, count: 3, clips: null, clipCount: 0 }, 100, 100, 1)
    assert.deepEqual(zc.ops.map(o => o.x), [5])

    // Fractional clipCount floors to 1 valid clip slot, matching scanQuads (slot 1 is dropped).
    const clipBuf = new ArrayBuffer(2 * STRIDE.clip)
    const clipDv = new DataView(clipBuf)
    for (let i = 0; i < 2; i++) {
      clipDv.setFloat32(i * STRIDE.clip + CLIP.rect, i * 10, true)
      clipDv.setFloat32(i * STRIDE.clip + CLIP.rect + 4, 0, true)
      clipDv.setFloat32(i * STRIDE.clip + CLIP.rect + 8, 50, true)
      clipDv.setFloat32(i * STRIDE.clip + CLIP.rect + 12, 50, true)
    }
    const clipQuads = new ArrayBuffer(2 * STRIDE.quad)
    writeQuad(clipQuads, 0, { rect: [0, 0, 10, 10], flags: QUAD_CLIP_INDEX | (0 << 16) })
    writeQuad(clipQuads, 1, { rect: [20, 0, 10, 10], flags: QUAD_CLIP_INDEX | (1 << 16) })
    const fracC = makeFakeCtx()
    drawQuads2d(fracC.ctx, { quads: new Uint8Array(clipQuads), count: 2, clips: new Uint8Array(clipBuf), clipCount: 1.5 }, 100, 100, 1)
    assert.deepEqual(fracC.clips, [
      { kind: 'rect', rect: [0, 0, 50, 50], radii: null },
    ])
    assert.deepEqual(fracC.ops.map(o => o.x), [0])
    const fullC = makeFakeCtx()
    drawQuads2d(fullC.ctx, { quads: new Uint8Array(clipQuads), count: 2, clips: new Uint8Array(clipBuf), clipCount: 2 }, 100, 100, 1)
    assert.deepEqual(fullC.clips, [
      { kind: 'rect', rect: [0, 0, 50, 50], radii: null },
      { kind: 'rect', rect: [10, 0, 50, 50], radii: null },
    ])
    assert.deepEqual(fullC.ops.map(o => o.x), [0, 20])
  }

  // --- 30b. Pixel rasterizer helpers (exact sRGB source-over) ---
  const blendAt = (px, w, h, x, y, r, g, b, a) => {
    if (x < 0 || y < 0 || x >= w || y >= h || !(a > 0)) return
    const idx = (y * w + x) * 4
    const da = px[idx + 3] / 255
    const outA = a + da * (1 - a)
    if (!(outA > 0)) {
      px[idx] = px[idx + 1] = px[idx + 2] = px[idx + 3] = 0
      return
    }
    const dr = px[idx], dg = px[idx + 1], db = px[idx + 2]
    px[idx] = Math.round((r * a + dr * da * (1 - a)) / outA)
    px[idx + 1] = Math.round((g * a + dg * da * (1 - a)) / outA)
    px[idx + 2] = Math.round((b * a + db * da * (1 - a)) / outA)
    px[idx + 3] = Math.round(outA * 255)
  }

  const ensureCanvasPixels = canvas => {
    const w = Math.max(0, Math.floor(canvas.width || 0))
    const h = Math.max(0, Math.floor(canvas.height || 0))
    if (!canvas._pixels || canvas._pixels.length !== w * h * 4) canvas._pixels = new Uint8Array(w * h * 4)
    return canvas._pixels
  }

  const makePixelCtx = canvas => {
    const stack = []
    const view = { a: 1, b: 0, c: 0, d: 1, e: 0, f: 0, clip: null }
    let path = null
    const syncBuf = () => {
      const w = Math.max(0, Math.floor(canvas.width || 0))
      const h = Math.max(0, Math.floor(canvas.height || 0))
      if (!canvas._pixels || canvas._pixels.length !== w * h * 4) canvas._pixels = new Uint8Array(w * h * 4)
      return { w, h, px: canvas._pixels }
    }
    const parseColor = col => {
      if (typeof col !== 'string') return null
      if (col === 'transparent') return [0, 0, 0, 0]
      const m = /^rgba?\(([^)]+)\)$/.exec(col.trim())
      if (!m) return null
      const parts = m[1].split(',').map(v => parseFloat(v))
      if (parts.length < 3 || parts.slice(0, 3).some(v => !Number.isFinite(v))) return null
      const a = parts.length > 3 ? parts[3] : 1
      return [parts[0], parts[1], parts[2], Number.isFinite(a) ? a : 1]
    }
    const devRect = (x, y, w, h) => {
      const x0 = x * view.a + y * view.c + view.e
      const y0 = x * view.b + y * view.d + view.f
      const x1 = (x + w) * view.a + (y + h) * view.c + view.e
      const y1 = (x + w) * view.b + (y + h) * view.d + view.f
      return [Math.min(x0, x1), Math.min(y0, y1), Math.abs(x1 - x0), Math.abs(y1 - y0)]
    }
    const paintDevRect = (dx, dy, dw, dh, color) => {
      if (ctx.globalCompositeOperation !== 'source-over') return
      const { w: cw, h: ch, px } = syncBuf()
      if (!color || !(dw > 0 && dh > 0)) return
      const [r, g, b, rawA] = color
      const a = rawA * ctx.globalAlpha
      if (!(a > 0)) return
      let x0 = Math.max(0, Math.floor(dx)), y0 = Math.max(0, Math.floor(dy))
      let x1 = Math.min(cw, Math.ceil(dx + dw)), y1 = Math.min(ch, Math.ceil(dy + dh))
      if (view.clip) {
        x0 = Math.max(x0, view.clip[0]); y0 = Math.max(y0, view.clip[1])
        x1 = Math.min(x1, view.clip[2]); y1 = Math.min(y1, view.clip[3])
      }
      for (let py = y0; py < y1; py++) {
        for (let pxx = x0; pxx < x1; pxx++) blendAt(px, cw, ch, pxx, py, r, g, b, a)
      }
    }
    const ctx = {
      fillStyle: '', strokeStyle: '', lineWidth: 1,
      globalAlpha: 1, globalCompositeOperation: 'source-over',
      shadowColor: 'transparent', shadowBlur: 0, shadowOffsetX: 0, shadowOffsetY: 0,
      filter: 'none', lineDash: [],
      textBaseline: '', textAlign: '', font: '',
      get pixels() { return syncBuf().px },
      setLineDash(dash) { ctx.lineDash = [...dash] },
      setTransform(a, b, c, d, e, f) {
        view.a = a; view.b = b; view.c = c; view.d = d; view.e = e; view.f = f
      },
      translate(x, y) {
        view.e += x * view.a + y * view.c
        view.f += x * view.b + y * view.d
      },
      scale(sx, sy) {
        view.a *= sx
        view.b *= sx
        view.c *= sy
        view.d *= sy
      },
      clearRect(x, y, w, h) {
        const { w: cw, h: ch, px } = syncBuf()
        const [dx, dy, dw, dh] = devRect(x, y, w, h)
        const x0 = Math.max(0, Math.floor(dx)), y0 = Math.max(0, Math.floor(dy))
        const x1 = Math.min(cw, Math.ceil(dx + dw)), y1 = Math.min(ch, Math.ceil(dy + dh))
        for (let py = y0; py < y1; py++) for (let pxx = x0; pxx < x1; pxx++) {
          const idx = (py * cw + pxx) * 4
          px[idx] = px[idx + 1] = px[idx + 2] = px[idx + 3] = 0
        }
      },
      beginPath() { path = null },
      rect(x, y, w, h) { path = { rect: [x, y, w, h] } },
      roundRect(x, y, w, h) { path = { rect: [x, y, w, h] } },
      clip() {
        if (!path) return
        const [dx, dy, dw, dh] = devRect(...path.rect)
        const nx0 = Math.floor(dx), ny0 = Math.floor(dy), nx1 = Math.ceil(dx + dw), ny1 = Math.ceil(dy + dh)
        if (!(nx1 > nx0 && ny1 > ny0)) { view.clip = [0, 0, 0, 0]; return }
        if (view.clip) {
          const x0 = Math.max(view.clip[0], nx0), y0 = Math.max(view.clip[1], ny0)
          const x1 = Math.min(view.clip[2], nx1), y1 = Math.min(view.clip[3], ny1)
          view.clip = x1 > x0 && y1 > y0 ? [x0, y0, x1, y1] : [0, 0, 0, 0]
        } else {
          view.clip = [nx0, ny0, nx1, ny1]
        }
      },
      save() {
        stack.push({
          fillStyle: ctx.fillStyle, strokeStyle: ctx.strokeStyle, lineWidth: ctx.lineWidth,
          globalAlpha: ctx.globalAlpha, globalCompositeOperation: ctx.globalCompositeOperation,
          shadowColor: ctx.shadowColor, shadowBlur: ctx.shadowBlur,
          shadowOffsetX: ctx.shadowOffsetX, shadowOffsetY: ctx.shadowOffsetY,
          filter: ctx.filter, lineDash: [...ctx.lineDash],
          textBaseline: ctx.textBaseline, textAlign: ctx.textAlign, font: ctx.font,
          a: view.a, b: view.b, c: view.c, d: view.d, e: view.e, f: view.f,
          clip: view.clip ? [...view.clip] : null,
        })
      },
      restore() {
        const s = stack.pop()
        if (!s) return
        ctx.fillStyle = s.fillStyle; ctx.strokeStyle = s.strokeStyle; ctx.lineWidth = s.lineWidth
        ctx.globalAlpha = s.globalAlpha; ctx.globalCompositeOperation = s.globalCompositeOperation
        ctx.shadowColor = s.shadowColor; ctx.shadowBlur = s.shadowBlur
        ctx.shadowOffsetX = s.shadowOffsetX; ctx.shadowOffsetY = s.shadowOffsetY
        ctx.filter = s.filter; ctx.lineDash = [...s.lineDash]
        ctx.textBaseline = s.textBaseline; ctx.textAlign = s.textAlign; ctx.font = s.font
        view.a = s.a; view.b = s.b; view.c = s.c; view.d = s.d; view.e = s.e; view.f = s.f
        view.clip = s.clip
      },
      createLinearGradient() { return { addColorStop() {} } },
      fill() {
        if (!path) return
        const [dx, dy, dw, dh] = devRect(...path.rect)
        paintDevRect(dx, dy, dw, dh, parseColor(ctx.fillStyle))
      },
      stroke() {},
      fillText(...args) {
        assert.equal(args.length, 3, 'fillText must omit maxWidth')
        const [text, x, y] = args
        const color = parseColor(ctx.fillStyle)
        if (!color) return
        const fm = /([0-9.]+)px/.exec(ctx.font || '')
        const size = fm ? parseFloat(fm[1]) : 12
        const w = text.length * size
        let x0 = x
        if (ctx.textAlign === 'center') x0 = x - w / 2
        else if (ctx.textAlign === 'right') x0 = x - w
        const [dx, dy, dw, dh] = devRect(x0, y - size / 2, w, size)
        paintDevRect(dx, dy, dw, dh, color)
      },
      drawImage(source, dx, dy) {
        if (ctx.drawImageStates) ctx.drawImageStates.push({
          globalAlpha: ctx.globalAlpha, globalCompositeOperation: ctx.globalCompositeOperation,
          shadowColor: ctx.shadowColor, shadowBlur: ctx.shadowBlur,
          shadowOffsetX: ctx.shadowOffsetX, shadowOffsetY: ctx.shadowOffsetY,
          filter: ctx.filter, lineDash: [...ctx.lineDash],
          a: view.a, d: view.d,
        })
        if (ctx.globalCompositeOperation !== 'source-over') return
        const { w: cw, h: ch, px } = syncBuf()
        const sw = Math.max(0, Math.floor(source.width || 0))
        const sh = Math.max(0, Math.floor(source.height || 0))
        const sp = ensureCanvasPixels(source)
        const ox = Math.round(dx * view.a + dy * view.c + view.e)
        const oy = Math.round(dx * view.b + dy * view.d + view.f)
        for (let sy = 0; sy < sh; sy++) {
          for (let sx = 0; sx < sw; sx++) {
            const si = (sy * sw + sx) * 4
            const a = (sp[si + 3] / 255) * ctx.globalAlpha
            if (!(a > 0)) continue
            const tx = Math.round(ox + sx * view.a), ty = Math.round(oy + sy * view.d)
            if (tx < 0 || ty < 0 || tx >= cw || ty >= ch) continue
            if (view.clip && !(tx >= view.clip[0] && ty >= view.clip[1] && tx < view.clip[2] && ty < view.clip[3])) continue
            blendAt(px, cw, ch, tx, ty, sp[si], sp[si + 1], sp[si + 2], a)
          }
        }
      },
    }
    return ctx
  }

  const makePixelCanvas = (w, h) => {
    const canvas = {
      width: w, height: h, _ctx: null, _pixels: new Uint8Array(w * h * 4),
      cloneNode() { return canvas },
      replaceWith() {},
      getContext(kind) {
        assert.equal(kind, '2d')
        if (!canvas._ctx) canvas._ctx = makePixelCtx(canvas)
        return canvas._ctx
      },
    }
    return canvas
  }

  const makeGpuCanvas = (w, h, tag) => {
    const canvas = {
      width: w, height: h, tag, _pixels: new Uint8Array(w * h * 4),
      cloneNode() { return canvas },
      replaceWith() {},
      getContext(kind) {
        assert.equal(kind, 'webgpu')
        return {
          configure() {}, unconfigure() {},
          getCurrentTexture() { return { createView() { return { canvas, tag } } } },
        }
      },
    }
    return canvas
  }

  const pixelAt = (canvas, x, y) => {
    const px = ensureCanvasPixels(canvas)
    const w = Math.max(0, Math.floor(canvas.width || 0))
    const h = Math.max(0, Math.floor(canvas.height || 0))
    if (x < 0 || y < 0 || x >= w || y >= h) return [0, 0, 0, 0]
    const i = (y * w + x) * 4
    return [px[i], px[i + 1], px[i + 2], px[i + 3]]
  }

  const compositeAt = (canvases, x, y) => {
    let pr = 0, pg = 0, pb = 0, pa = 0
    for (const c of canvases) {
      const [r, g, b, a] = pixelAt(c, x, y)
      const sa = a / 255
      if (!(sa > 0)) continue
      pr = (r / 255) * sa + pr * (1 - sa)
      pg = (g / 255) * sa + pg * (1 - sa)
      pb = (b / 255) * sa + pb * (1 - sa)
      pa = sa + pa * (1 - sa)
    }
    if (!(pa > 0)) return [0, 0, 0, 0]
    return [Math.round(pr / pa * 255), Math.round(pg / pa * 255), Math.round(pb / pa * 255), Math.round(pa * 255)]
  }

  // --- 30c. Shared banded frames mirroring gpu_abi_tests.blood:1388-1398 ---
  const BLACK = [0, 0, 0, 1]
  const BLUE = [0, 0, 1, 1]
  const RED = [255, 0, 0, 255]
  const GREEN = [0, 255, 0, 255]
  const YELLOW = [255, 255, 0, 255]

  // Base band 0 black backdrop, base band 0 red "Under", base band 1 opaque blue card covering
  // "Under", base band 1 green "Over" in a sub-region of the card.
  const bandedFrame = buildFrame([
    { rect: [0, 0, 60, 40], flags: 0, fill: BLACK },
    { rect: [0, 0, 50, 32], flags: bandFlag(1), fill: BLUE },
  ], [
    { text: 'Under', x: 4, y: 4, w: 40, h: 16, size: 16, align: 0, band: 0, banded: true, rgba: RED },
    { text: 'Over', x: 30, y: 18, w: 20, h: 12, size: 12, align: 0, band: 1, banded: true, rgba: GREEN },
  ])

  // Same geometry in mode 3: base band 0, overlay text band 0, overlay modal quad band 3,
  // overlay modal text band 3.
  const modalFrame = buildFrame([
    { rect: [0, 0, 60, 40], flags: 0, fill: BLACK },
    { rect: [0, 0, 50, 32], flags: QUAD_OVERLAY | bandFlag(3), fill: BLUE },
  ], [
    { text: 'Base', x: 2, y: 34, w: 16, h: 5, size: 5, align: 0, band: 0, banded: true, rgba: [255, 255, 255, 255] },
    { text: 'Ovtxt', x: 4, y: 4, w: 40, h: 16, size: 16, align: 0, band: 0, banded: true, overlay: true, rgba: RED },
    { text: 'Mod', x: 30, y: 18, w: 20, h: 12, size: 12, align: 0, band: 3, banded: true, overlay: true, rgba: GREEN },
  ])

  // Unbanded maxBand === 0 frame: small black box + yellow "Plain" text.
  const unbandedFrame = buildFrame([
    { rect: [0, 0, 20, 20], flags: 0, fill: BLACK },
  ], [
    { text: 'Plain', x: 4, y: 4, w: 16, h: 12, size: 12, align: 0, banded: false, rgba: YELLOW },
  ])

  // Non-interleaved overlay frame used to dirty #overlay before the banded modal frame.
  const overlaySimpleFrame = buildFrame([
    { rect: [0, 0, 60, 40], flags: QUAD_OVERLAY, fill: [1, 0, 0, 1] },
  ], [
    { text: 'Ov0', x: 4, y: 4, w: 20, h: 12, size: 12, align: 0, band: 0, banded: true, overlay: true, rgba: YELLOW },
  ])

  const assertBlueUnder = (canvas, x, y) => assert.deepEqual(pixelAt(canvas, x, y), [0, 0, 255, 255])
  const assertGreenOver = (canvas, x, y) => assert.deepEqual(pixelAt(canvas, x, y), [0, 255, 0, 255])
  const assertTransparent = (canvas, x, y) => assert.deepEqual(pixelAt(canvas, x, y), [0, 0, 0, 0])

  // --- 30d. Canvas 2D renderer pixel occlusion, overlay modal, and fallback transition ---
  {
    const origGpu = Object.getOwnPropertyDescriptor(globalThis.navigator ?? {}, 'gpu')
    Object.defineProperty(globalThis.navigator, 'gpu', { configurable: true, value: undefined })
    try {
      const baseCanvas = makePixelCanvas(60, 40)
      const overlayCanvas = makePixelCanvas(60, 40)
      const labelsCanvas = makePixelCanvas(60, 40)
      const overlayLabelsCanvas = makePixelCanvas(60, 40)
      const targets = {
        baseInk: labelsCanvas.getContext('2d'),
        overlayInk: overlayLabelsCanvas.getContext('2d'),
        showShapes: true, showLabels: true,
      }
      const [kind, draw] = await renderer(baseCanvas, () => assert.fail('unexpected fail'), overlayCanvas)
      assert.equal(kind, 'Canvas 2D')

      // Start with an unbanded frame so #back holds pixels before the first interleaved draw.
      assert.equal(draw(unbandedFrame, 60, 40, 1, targets), false)
      assert.deepEqual(pixelAt(baseCanvas, 10, 10), [0, 0, 0, 255])
      assert.deepEqual(pixelAt(labelsCanvas, 10, 8), [255, 255, 0, 255])

      // Banded frame: red "Under" hidden by blue band-1 card, green "Over" on top; #back cleared.
      // Pre-dirty the ink context to prove quads/labels reset alpha/composite internally while preserving caller state.
      targets.baseInk.globalAlpha = 0.1
      targets.baseInk.globalCompositeOperation = 'destination-out'
      assert.equal(draw(bandedFrame, 60, 40, 1, targets), true)
      assertBlueUnder(labelsCanvas, 10, 8)
      assertGreenOver(labelsCanvas, 35, 22)
      assertTransparent(baseCanvas, 10, 8)
      assertTransparent(baseCanvas, 35, 22)
      assert.deepEqual(compositeAt([baseCanvas, labelsCanvas, overlayCanvas, overlayLabelsCanvas], 10, 8), [0, 0, 255, 255])
      assert.deepEqual(compositeAt([baseCanvas, labelsCanvas, overlayCanvas, overlayLabelsCanvas], 35, 22), [0, 255, 0, 255])
      assert.equal(targets.baseInk.globalAlpha, 0.1)
      assert.equal(targets.baseInk.globalCompositeOperation, 'destination-out')
      targets.baseInk.globalAlpha = 1
      targets.baseInk.globalCompositeOperation = 'source-over'

      // Exact transition back to maxBand === 0 restores single-pass #back + #labels with no stale pixels.
      assert.equal(draw(unbandedFrame, 60, 40, 1, targets), false)
      assert.deepEqual(pixelAt(baseCanvas, 10, 10), [0, 0, 0, 255])
      assert.deepEqual(pixelAt(labelsCanvas, 10, 8), [255, 255, 0, 255])
      assertTransparent(baseCanvas, 35, 22)
      assertTransparent(labelsCanvas, 35, 22)
      assertTransparent(labelsCanvas, 10, 30)

      // Modal overlay frame (mode 3): base drawn on #back, overlay composited on #overlay-labels.
      assert.equal(draw(overlaySimpleFrame, 60, 40, 1, targets), false)
      assert.deepEqual(pixelAt(overlayCanvas, 10, 8), [255, 0, 0, 255])
      assert.equal(draw(modalFrame, 60, 40, 1, targets), true)
      assert.deepEqual(pixelAt(baseCanvas, 10, 8), [0, 0, 0, 255])
      assertBlueUnder(overlayLabelsCanvas, 10, 8)
      assertGreenOver(overlayLabelsCanvas, 35, 22)
      assertTransparent(overlayCanvas, 10, 8)
      assert.deepEqual(compositeAt([baseCanvas, labelsCanvas, overlayCanvas, overlayLabelsCanvas], 10, 8), [0, 0, 255, 255])
      assert.deepEqual(compositeAt([baseCanvas, labelsCanvas, overlayCanvas, overlayLabelsCanvas], 35, 22), [0, 255, 0, 255])

      // Single-canvas (overlay === null) crossLayer interleaving: base text band 0 covered by overlay quad band 0.
      const singleCrossFrame = buildFrame([
        { rect: [0, 0, 60, 40], flags: 0, fill: BLACK },
        { rect: [0, 0, 50, 32], flags: QUAD_OVERLAY, fill: BLUE },
      ], [
        { text: 'Under', x: 4, y: 4, w: 40, h: 16, size: 16, align: 0, band: 0, banded: true, rgba: RED },
      ])
      const singleBack = makePixelCanvas(60, 40)
      const singleInkCanvas = makePixelCanvas(60, 40)
      const [singleKind, singleDraw] = await renderer(singleBack, () => assert.fail('unexpected fail'), null)
      assert.equal(singleKind, 'Canvas 2D')
      assert.equal(singleDraw(singleCrossFrame, 60, 40, 1, {
        baseInk: singleInkCanvas.getContext('2d'), showShapes: true, showLabels: true,
      }), true)
      assertBlueUnder(singleInkCanvas, 10, 8)
      assertTransparent(singleBack, 10, 8)
    } finally {
      if (origGpu) Object.defineProperty(globalThis.navigator, 'gpu', origGpu)
      else delete globalThis.navigator.gpu
    }
  }

  // --- 30d1. Overflowing text is clipped to the run box intersected with bounds ---
  {
    const pxCanvas = makePixelCanvas(60, 40)
    const pxCtx = pxCanvas.getContext('2d')
    const mkPxRun = (overrides = {}) => ({
      text: 'ABCDEFGHIJ', face: 0, size: 10, align: 0, overlay: false,
      ink: 'rgba(255,0,0,1)', x: 10, y: 10, w: 20, h: 8,
      bounds: [0, 0, 0, 0], radii: null, band: 0, ...overrides,
    })
    const assertRed = (x, y) => assert.deepEqual(pixelAt(pxCanvas, x, y), RED)
    for (const bounds of [[0, 0, 0, 0], [0, 0, 60, 40]]) {
      for (const align of [0, 1, 2]) {
        labels(pxCtx, [mkPxRun({ bounds, align })], 60, 40, 1)
        assertRed(10, 10)
        assertRed(29, 17)
        assertTransparent(pxCanvas, 9, 14)
        assertTransparent(pxCanvas, 30, 14)
        assertTransparent(pxCanvas, 20, 9)
        assertTransparent(pxCanvas, 20, 18)
      }
    }
    // Narrower bounds tighten the clip inside the run box.
    labels(pxCtx, [mkPxRun({ bounds: [14, 12, 10, 4] })], 60, 40, 1)
    assertRed(14, 12)
    assertRed(23, 15)
    assertTransparent(pxCanvas, 13, 14)
    assertTransparent(pxCanvas, 24, 14)
    assertTransparent(pxCanvas, 18, 11)
    assertTransparent(pxCanvas, 18, 16)
    // Disjoint bounds clip out all pixels.
    labels(pxCtx, [mkPxRun({ bounds: [40, 10, 10, 8] })], 60, 40, 1)
    assertTransparent(pxCanvas, 20, 14)
    assertTransparent(pxCanvas, 45, 14)
    // scaleY stretches glyphs (6px * 2 = 12px) while the run-box clip stays at h = 8.
    labels(pxCtx, [mkPxRun({ size: 6, scaleY: 2 })], 60, 40, 1)
    assertRed(20, 10)
    assertRed(20, 17)
    assertTransparent(pxCanvas, 20, 9)
    assertTransparent(pxCanvas, 20, 18)
    assertTransparent(pxCanvas, 30, 14)
    // Shifted runs: widened scrolled field fills its viewport; un-widened clips at x + w.
    labels(pxCtx, [mkPxRun({ x: -20, w: 80, h: 10, bounds: [10, 10, 20, 10] })], 60, 40, 1)
    assertRed(10, 14)
    assertRed(29, 14)
    assertTransparent(pxCanvas, 9, 14)
    assertTransparent(pxCanvas, 30, 14)
    labels(pxCtx, [mkPxRun({ x: -5, w: 20, h: 10, bounds: [0, 0, 60, 40] })], 60, 40, 1)
    assertRed(0, 14)
    assertRed(14, 14)
    assertTransparent(pxCanvas, 15, 14)
  }

  // --- 30d2. Pre-bucketed Canvas 2D interleaved bands, stable ties, and suppression ---
  {
    const origGpu = Object.getOwnPropertyDescriptor(globalThis.navigator ?? {}, 'gpu')
    Object.defineProperty(globalThis.navigator, 'gpu', { configurable: true, value: undefined })
    try {
      const back = makePixelCanvas(60, 40)
      const overlay = makePixelCanvas(60, 40)
      const inkCanvas = makePixelCanvas(60, 40)
      const ovInkCanvas = makePixelCanvas(60, 40)
      const controls = [
        { id: 1n, role: ROLE.textField, flags: 0, overlay: false, rect: new Float32Array([30, 25, 20, 10]) },
      ]
      const frame = {
        ...buildFrame([
          { rect: [0, 0, 10, 10], flags: bandFlag(2), fill: [1, 1, 0, 1] },
          { rect: [0, 0, 20, 20], flags: 0, fill: BLACK },
          { rect: [0, 0, 15, 15], flags: bandFlag(1), fill: BLUE },
          { rect: [12, 12, 3, 3], flags: bandFlag(1), fill: [1, 0, 0, 1] },
          { rect: [30, 25, 20, 10], flags: bandFlag(1) | QUAD_FIELD_MARK, fill: [1, 0, 1, 1] },
        ], [
          { text: 'Under', x: 4, y: 4, w: 40, h: 16, size: 16, align: 0, band: 0, banded: true, rgba: RED },
        ]),
        focus: 1n,
        controls,
      }
      assert.equal(partitionQuads(frame.quads, 5).ordered, false)
      const [kind, draw] = await renderer(back, () => assert.fail('unexpected fail'), overlay)
      assert.equal(kind, 'Canvas 2D')
      assert.equal(draw(frame, 60, 40, 1, {
        baseInk: inkCanvas.getContext('2d'),
        overlayInk: ovInkCanvas.getContext('2d'),
        showShapes: true, showLabels: true,
      }), true)
      // Out-of-order input [2, 0, 1] draws ascending: band 2 yellow over band 1 blue over band 0 black.
      assert.deepEqual(pixelAt(inkCanvas, 5, 5), [255, 255, 0, 255])
      // Band 1 intra-band tie preserves input order: red after blue.
      assert.deepEqual(pixelAt(inkCanvas, 13, 13), [255, 0, 0, 255])
      // Outside the band-0 "Under" text rect (x 4..44, y 4..20), band-0 black remains uncovered.
      assert.deepEqual(pixelAt(inkCanvas, 17, 2), [0, 0, 0, 255])
      // Suppressed QUAD_FIELD_MARK quad leaves its region untouched.
      assert.deepEqual(pixelAt(inkCanvas, 35, 30), [0, 0, 0, 0])
      assertTransparent(back, 10, 8)
    } finally {
      if (origGpu) Object.defineProperty(globalThis.navigator, 'gpu', origGpu)
      else delete globalThis.navigator.gpu
    }
  }

  // --- 30e. Mock WebGPU env with submit-time band rasterization ---
  const makeGpuEnv = (w, h) => {
    const buffers = []
    const writes = []
    const submits = []
    let lastQuadBuffer = null
    let lastUniform = null
    const rasterizeQuad = (px, cw, ch, bytes, idx, scale) => {
      const p = idx * STRIDE.quad
      if (p + STRIDE.quad > bytes.length) return
      const dv = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength)
      const x = dv.getFloat32(p + QUAD.rect, true)
      const y = dv.getFloat32(p + QUAD.rect + 4, true)
      const qw = dv.getFloat32(p + QUAD.rect + 8, true)
      const qh = dv.getFloat32(p + QUAD.rect + 12, true)
      if (!(qw > 0 && qh > 0)) return
      const half = o => decodeHalf(dv.getUint16(p + o, true))
      const a = Math.min(1, half(QUAD.fill + 6))
      if (!(a > 0)) return
      const lin = v => {
        const c = v / a
        if (!(c > 0)) return 0
        if (c >= 1) return 255
        const s = c < 0.0031308 ? 12.92 * c : 1.055 * c ** (1 / 2.4) - 0.055
        return Math.min(255, Math.max(0, Math.round(255 * s)))
      }
      const r = lin(half(QUAD.fill)), g = lin(half(QUAD.fill + 2)), b = lin(half(QUAD.fill + 4))
      const x0 = Math.max(0, Math.floor(x * scale)), y0 = Math.max(0, Math.floor(y * scale))
      const x1 = Math.min(cw, Math.ceil((x + qw) * scale)), y1 = Math.min(ch, Math.ceil((y + qh) * scale))
      for (let yy = y0; yy < y1; yy++) {
        for (let xx = x0; xx < x1; xx++) blendAt(px, cw, ch, xx, yy, r, g, b, a)
      }
    }
    const device = {
      createShaderModule() { return {} },
      async createRenderPipelineAsync(desc) {
        return { entry: desc.vertex?.entryPoint, getBindGroupLayout() { return {} } }
      },
      createBuffer({ size, usage }) {
        const b = { id: buffers.length, size, usage, contents: null, destroyed: 0, destroy() { this.destroyed++ } }
        buffers.push(b)
        return b
      },
      createTexture({ size }) {
        const offCanvas = { width: size[0], height: size[1] }
        return { createView() { return { canvas: offCanvas, offscreen: true } }, destroy() {} }
      },
      createBindGroup(desc) {
        const q = desc.entries.find(e => e.binding === 1)
        if (q) lastQuadBuffer = q.resource.buffer
        return { desc }
      },
      createCommandEncoder() {
        const passes = []
        return {
          beginRenderPass(desc) {
            const att = desc.colorAttachments[0]
            const pass = {
              view: att.view, loadOp: att.loadOp, draws: [], ended: false,
              pipeline: null, bindGroup: null,
              setPipeline(p) { pass.pipeline = p },
              setBindGroup(_s, g) { pass.bindGroup = g },
              draw(v, inst, fv, fi) { pass.draws.push([v, inst, fv, fi]) },
              end() { pass.ended = true },
            }
            passes.push(pass)
            return pass
          },
          finish() { return { passes } },
        }
      },
      queue: {
        writeBuffer(buffer, dstOff, src, srcOff = 0, size = src.byteLength - srcOff) {
          const copy = new Uint8Array(src, srcOff, size).slice()
          writes.push({ bufferId: buffer.id, dstOff, src, srcOff, size, copy, buffer })
          if (buffer.size === STRIDE.uniforms) lastUniform = new DataView(copy.buffer)
          buffer.contents = copy
        },
        submit(cmds) {
          submits.push(cmds)
          for (const cmd of cmds) {
            for (const pass of cmd.passes) {
              const canvas = pass.view?.canvas
              if (!canvas) continue
              const cw = Math.max(0, Math.floor(canvas.width || 0))
              const ch = Math.max(0, Math.floor(canvas.height || 0))
              const px = ensureCanvasPixels(canvas)
              if (pass.loadOp === 'clear') px.fill(0)
              if (pass.pipeline?.entry === 'present_vs') {
                const srcCanvas = pass.bindGroup?.desc?.entries?.[0]?.resource?.canvas
                if (srcCanvas) px.set(ensureCanvasPixels(srcCanvas))
                continue
              }
              const scale = lastUniform ? lastUniform.getFloat32(8, true) : 1
              const quadBytes = lastQuadBuffer?.contents
              if (!quadBytes) continue
              for (const [, inst, , fi] of pass.draws) {
                for (let k = 0; k < inst; k++) rasterizeQuad(px, cw, ch, quadBytes, fi + k, scale)
              }
            }
          }
        },
      },
      destroy() {},
      lost: new Promise(() => {}),
    }
    const baseCanvas = makeGpuCanvas(w, h, 'base')
    const overlayCanvas = makeGpuCanvas(w, h, 'ov')
    const gpu = {
      async requestAdapter() { return { async requestDevice() { return device } } },
      getPreferredCanvasFormat() { return 'bgra8unorm' },
    }
    return { device, gpu, buffers, writes, submits, baseCanvas, overlayCanvas }
  }

  // --- 30f. WebGPU renderer pixel occlusion, overlay modal, and fallback transition ---
  await withGpuTextureUsage(async () => {
    const origGpu = Object.getOwnPropertyDescriptor(globalThis.navigator ?? {}, 'gpu')
    const origFetch = globalThis.fetch
    const origUsage = globalThis.GPUBufferUsage
    globalThis.GPUBufferUsage = { UNIFORM: 1, STORAGE: 2, COPY_DST: 4 }
    globalThis.fetch = async () => ({ ok: true, async text() { return '' } })
    try {
      const env = makeGpuEnv(60, 40)
      Object.defineProperty(globalThis.navigator, 'gpu', { configurable: true, value: env.gpu })
      const labelsCanvas = makePixelCanvas(60, 40)
      const overlayLabelsCanvas = makePixelCanvas(60, 40)
      const targets = {
        baseInk: labelsCanvas.getContext('2d'),
        overlayInk: overlayLabelsCanvas.getContext('2d'),
        showShapes: true, showLabels: true,
      }
      const [kind, draw, destroy] = await renderer(env.baseCanvas, () => assert.fail('unexpected fail'), env.overlayCanvas)
      assert.equal(kind, 'WebGPU')

      // Start unbanded -> single submit; #back has the base shape.
      assert.equal(draw(unbandedFrame, 60, 40, 1, targets), false)
      assert.deepEqual(pixelAt(env.baseCanvas, 10, 10), [0, 0, 0, 255])
      assert.deepEqual(pixelAt(labelsCanvas, 10, 8), [255, 255, 0, 255])

      // Banded frame -> composite bands onto #labels, #back cleared transparent at the end.
      // Dirty caller paint state must not leak into drawImage and must be restored after.
      const dirtyInk = ink => {
        dirtyPaintState(ink)
        ink.drawImageStates = []
      }
      dirtyInk(targets.baseInk)
      dirtyInk(targets.overlayInk)
      assert.equal(draw(bandedFrame, 60, 40, 1, targets), true)
      assert.ok(targets.baseInk.drawImageStates.length > 0)
      for (const s of targets.baseInk.drawImageStates) assertResetPaint(s)
      assertRestoredPaint(targets.baseInk)
      assertRestoredPaint(targets.overlayInk)
      assertBlueUnder(labelsCanvas, 10, 8)
      assertGreenOver(labelsCanvas, 35, 22)
      assertTransparent(env.baseCanvas, 10, 8)
      assertTransparent(env.baseCanvas, 35, 22)
      assertTransparent(env.overlayCanvas, 10, 8)

      // Transition back to maxBand === 0: single-pass #back + #labels, no stale band pixels.
      assert.equal(draw(unbandedFrame, 60, 40, 1, targets), false)
      assert.deepEqual(pixelAt(env.baseCanvas, 10, 10), [0, 0, 0, 255])
      assert.deepEqual(pixelAt(labelsCanvas, 10, 8), [255, 255, 0, 255])
      assertTransparent(env.baseCanvas, 35, 22)
      assertTransparent(labelsCanvas, 35, 22)

      // Overlay modal frame (mode 3): base stays on #back, overlay composited and cleared.
      assert.equal(draw(overlaySimpleFrame, 60, 40, 1, targets), false)
      assert.deepEqual(pixelAt(env.overlayCanvas, 10, 8), [255, 0, 0, 255])
      assert.equal(draw(modalFrame, 60, 40, 1, targets), true)
      assert.ok(targets.overlayInk.drawImageStates.length > 0)
      for (const s of targets.overlayInk.drawImageStates) assertResetPaint(s)
      assertRestoredPaint(targets.baseInk)
      assertRestoredPaint(targets.overlayInk)
      assert.deepEqual(pixelAt(env.baseCanvas, 10, 8), [0, 0, 0, 255])
      assertBlueUnder(overlayLabelsCanvas, 10, 8)
      assertGreenOver(overlayLabelsCanvas, 35, 22)
      assertTransparent(env.overlayCanvas, 10, 8)
      assert.deepEqual(compositeAt([env.baseCanvas, labelsCanvas, env.overlayCanvas, overlayLabelsCanvas], 10, 8), [0, 0, 255, 255])
      assert.deepEqual(compositeAt([env.baseCanvas, labelsCanvas, env.overlayCanvas, overlayLabelsCanvas], 35, 22), [0, 255, 0, 255])
      destroy()

      // Single-canvas (overlay === null) crossLayer interleaving: base text band 0 covered by overlay quad band 0.
      const singleFrame = buildFrame([
        { rect: [0, 0, 60, 40], flags: 0, fill: BLACK },
        { rect: [0, 0, 50, 32], flags: QUAD_OVERLAY, fill: BLUE },
      ], [
        { text: 'Under', x: 4, y: 4, w: 40, h: 16, size: 16, align: 0, band: 0, banded: true, rgba: RED },
      ])
      {
        const singleEnv = makeGpuEnv(60, 40)
        Object.defineProperty(globalThis.navigator, 'gpu', { configurable: true, value: singleEnv.gpu })
        const singleInkCanvas = makePixelCanvas(60, 40)
        const singleInkCtx = singleInkCanvas.getContext('2d')
        const [singleKind, singleDraw, singleDestroy] = await renderer(singleEnv.baseCanvas, () => assert.fail('unexpected fail'), null)
        assert.equal(singleKind, 'WebGPU')
        dirtyPaintState(singleInkCtx)
        singleInkCtx.drawImageStates = []
        assert.equal(singleDraw(singleFrame, 60, 40, 1, {
          baseInk: singleInkCtx, showShapes: true, showLabels: true,
        }), true)
        assert.ok(singleInkCtx.drawImageStates.length > 0)
        for (const s of singleInkCtx.drawImageStates) assertResetPaint(s)
        assertRestoredPaint(singleInkCtx)
        assertBlueUnder(singleInkCanvas, 10, 8)
        assertTransparent(singleEnv.baseCanvas, 10, 8)
        singleDestroy()
      }

      // 0×0 canvas guard: WebGPU compositing must not call drawImage on an empty canvas.
      {
        const zeroEnv = makeGpuEnv(0, 0)
        Object.defineProperty(globalThis.navigator, 'gpu', { configurable: true, value: zeroEnv.gpu })
        const zeroInkCanvas = makePixelCanvas(60, 40)
        const zeroCtx = zeroInkCanvas.getContext('2d')
        let drawImageCalls = 0
        const origDrawImage = zeroCtx.drawImage.bind(zeroCtx)
        zeroCtx.drawImage = (...args) => { drawImageCalls++; return origDrawImage(...args) }
        const [zeroKind, zeroDraw, zeroDestroy] = await renderer(zeroEnv.baseCanvas, () => assert.fail('unexpected fail'), zeroEnv.overlayCanvas)
        assert.equal(zeroKind, 'WebGPU')
        assert.equal(zeroDraw(bandedFrame, 60, 40, 1, {
          baseInk: zeroCtx,
          overlayInk: makePixelCanvas(60, 40).getContext('2d'),
          showShapes: true, showLabels: true,
        }), true)
        assert.equal(drawImageCalls, 0)
        zeroDestroy()
      }

      // WebGPU scale = 2 interleaved compositing: setTransform(1,0,0,1,0,0) places pixels at exact physical coordinates.
      {
        const hiEnv = makeGpuEnv(120, 80)
        Object.defineProperty(globalThis.navigator, 'gpu', { configurable: true, value: hiEnv.gpu })
        const hiInkCanvas = makePixelCanvas(120, 80)
        const hiOverlayInkCanvas = makePixelCanvas(120, 80)
        const [hiKind, hiDraw, hiDestroy] = await renderer(hiEnv.baseCanvas, () => assert.fail('unexpected fail'), hiEnv.overlayCanvas)
        assert.equal(hiKind, 'WebGPU')
        assert.equal(hiDraw(bandedFrame, 60, 40, 2, {
          baseInk: hiInkCanvas.getContext('2d'),
          overlayInk: hiOverlayInkCanvas.getContext('2d'),
          showShapes: true, showLabels: true,
        }), true)
        assert.deepEqual(pixelAt(hiInkCanvas, 20, 16), [0, 0, 255, 255])
        assert.deepEqual(pixelAt(hiInkCanvas, 70, 44), [0, 255, 0, 255])
        // Blue band-1 card ends at logical 50×32 (physical 100×64); pixels beyond stay black backdrop.
        assert.deepEqual(pixelAt(hiInkCanvas, 110, 70), [0, 0, 0, 255])
        assertTransparent(hiEnv.baseCanvas, 20, 16)
        hiDestroy()
      }

      // WebGPU showShapes / showLabels toggles flipped false -> true switch from fallback to interleaved.
      {
        const togEnv = makeGpuEnv(60, 40)
        Object.defineProperty(globalThis.navigator, 'gpu', { configurable: true, value: togEnv.gpu })
        const togInkCanvas = makePixelCanvas(60, 40)
        const togOverlayInkCanvas = makePixelCanvas(60, 40)
        const targets = {
          baseInk: togInkCanvas.getContext('2d'),
          overlayInk: togOverlayInkCanvas.getContext('2d'),
          showShapes: false, showLabels: false,
        }
        const [togKind, togDraw, togDestroy] = await renderer(togEnv.baseCanvas, () => assert.fail('unexpected fail'), togEnv.overlayCanvas)
        assert.equal(togKind, 'WebGPU')
        assert.equal(togDraw(bandedFrame, 60, 40, 1, targets), true)
        assertBlueUnder(togEnv.baseCanvas, 10, 8)
        assert.deepEqual(pixelAt(togInkCanvas, 10, 8), [255, 0, 0, 255])
        targets.showShapes = true
        assert.equal(togDraw(bandedFrame, 60, 40, 1, targets), true)
        assertBlueUnder(togEnv.baseCanvas, 10, 8)
        targets.showLabels = true
        assert.equal(togDraw(bandedFrame, 60, 40, 1, targets), true)
        assertBlueUnder(togInkCanvas, 10, 8)
        assertGreenOver(togInkCanvas, 35, 22)
        assertTransparent(togEnv.baseCanvas, 10, 8)
        togDestroy()
      }

      // WebGPU contiguous quad-only bands 1..4 coalesce into one submit + blit after band 0 text.
      {
        const coEnv = makeGpuEnv(60, 40)
        Object.defineProperty(globalThis.navigator, 'gpu', { configurable: true, value: coEnv.gpu })
        const coInkCanvas = makePixelCanvas(60, 40)
        const coOverlayInkCanvas = makePixelCanvas(60, 40)
        const coTargets = {
          baseInk: coInkCanvas.getContext('2d'),
          overlayInk: coOverlayInkCanvas.getContext('2d'),
          showShapes: true, showLabels: true,
        }
        const [coKind, coDraw, coDestroy] = await renderer(coEnv.baseCanvas, () => assert.fail('unexpected fail'), coEnv.overlayCanvas)
        assert.equal(coKind, 'WebGPU')
        const coalesceFrame = buildFrame([
          { rect: [0, 0, 60, 40], flags: 0, fill: BLACK },
          { rect: [0, 0, 50, 32], flags: bandFlag(1), fill: BLUE },
          { rect: [0, 0, 50, 32], flags: bandFlag(2), fill: [0, 1, 0, 1] },
          { rect: [0, 0, 50, 32], flags: bandFlag(3), fill: [1, 1, 0, 1] },
          { rect: [0, 0, 50, 32], flags: bandFlag(4), fill: [1, 0, 1, 1] },
        ], [
          { text: 'Under', x: 4, y: 4, w: 40, h: 16, size: 16, align: 0, band: 0, banded: true, rgba: RED },
        ])
        coTargets.baseInk.drawImageStates = []
        const before = coEnv.submits.length
        assert.equal(coDraw(coalesceFrame, 60, 40, 1, coTargets), true)
        const freshPasses = coEnv.submits.slice(before)
          .flatMap(cmds => cmds.flatMap(cmd => cmd.passes))
          .filter(p => p.pipeline?.entry !== 'present_vs')
        assert.deepEqual(freshPasses.map(p => p.draws), [[[6, 1, 0, 0]], [[6, 4, 0, 1]], []])
        assert.equal(coTargets.baseInk.drawImageStates.length, 2)
        assert.deepEqual(pixelAt(coInkCanvas, 10, 8), [255, 0, 255, 255])
        assertTransparent(coEnv.baseCanvas, 10, 8)
        coDestroy()
      }

      // WebGPU coalesces a quad-only band (1) into a following quad+text band (2):
      // one pass/blit before band 2's text instead of two.
      {
        const cqEnv = makeGpuEnv(60, 40)
        Object.defineProperty(globalThis.navigator, 'gpu', { configurable: true, value: cqEnv.gpu })
        const cqInkCanvas = makePixelCanvas(60, 40)
        const cqInk = cqInkCanvas.getContext('2d')
        const cqOverlayInk = makePixelCanvas(60, 40).getContext('2d')
        const events = []
        const origFillText = cqInk.fillText
        const origDrawImage = cqInk.drawImage
        cqInk.fillText = (...args) => { events.push('text:' + args[0]); return origFillText(...args) }
        cqInk.drawImage = (...args) => { events.push('blit'); return origDrawImage(...args) }
        const cqTargets = { baseInk: cqInk, overlayInk: cqOverlayInk, showShapes: true, showLabels: true }
        const [cqKind, cqDraw, cqDestroy] = await renderer(cqEnv.baseCanvas, () => assert.fail('unexpected fail'), cqEnv.overlayCanvas)
        assert.equal(cqKind, 'WebGPU')
        const bandTextFrame = buildFrame([
          { rect: [0, 0, 60, 40], flags: 0, fill: BLACK },
          { rect: [0, 0, 50, 32], flags: bandFlag(1), fill: BLUE },
          { rect: [0, 0, 20, 20], flags: bandFlag(2), fill: [1, 1, 0, 1] },
        ], [
          { text: 'Under', x: 4, y: 4, w: 40, h: 16, size: 16, align: 0, band: 0, banded: true, rgba: RED },
          { text: 'Over', x: 30, y: 16, w: 20, h: 10, size: 10, align: 0, band: 2, banded: true, rgba: GREEN },
        ])
        cqTargets.baseInk.drawImageStates = []
        const beforeBandText = cqEnv.submits.length
        assert.equal(cqDraw(bandTextFrame, 60, 40, 1, cqTargets), true)
        const bandPasses = cqEnv.submits.slice(beforeBandText)
          .flatMap(cmds => cmds.flatMap(cmd => cmd.passes))
          .filter(p => p.pipeline?.entry !== 'present_vs')
        assert.deepEqual(bandPasses.map(p => p.draws), [[[6, 1, 0, 0]], [[6, 2, 0, 1]], []])
        assert.equal(cqTargets.baseInk.drawImageStates.length, 2)
        assert.deepEqual(events, ['blit', 'text:Under', 'blit', 'text:Over'])
        assert.deepEqual(pixelAt(cqInkCanvas, 10, 8), [255, 255, 0, 255])
        assert.deepEqual(pixelAt(cqInkCanvas, 25, 25), [0, 0, 255, 255])
        assertTransparent(cqEnv.baseCanvas, 10, 8)
        cqDestroy()
      }

      // WebGPU direct === false out-of-order bands [2,0,1] / [255,0] interleaved pixel occlusion.
      {
        const outEnv = makeGpuEnv(60, 40)
        Object.defineProperty(globalThis.navigator, 'gpu', { configurable: true, value: outEnv.gpu })
        const outInkCanvas = makePixelCanvas(60, 40)
        const outOverlayInkCanvas = makePixelCanvas(60, 40)
        const outTargets = {
          baseInk: outInkCanvas.getContext('2d'),
          overlayInk: outOverlayInkCanvas.getContext('2d'),
          showShapes: true, showLabels: true,
        }
        const [outKind, outDraw, outDestroy] = await renderer(outEnv.baseCanvas, () => assert.fail('unexpected fail'), outEnv.overlayCanvas)
        assert.equal(outKind, 'WebGPU')
        const outOfOrderFrame = buildFrame([
          { rect: [52, 0, 8, 8], flags: bandFlag(2), fill: [1, 1, 0, 1] },
          { rect: [0, 0, 60, 40], flags: 0, fill: BLACK },
          { rect: [0, 0, 50, 32], flags: bandFlag(1), fill: BLUE },
          { rect: [35, 0, 15, 20], flags: QUAD_OVERLAY | bandFlag(255), fill: [1, 0, 1, 1] },
          { rect: [0, 0, 30, 20], flags: QUAD_OVERLAY | bandFlag(0), fill: [1, 0, 0, 1] },
        ], [
          { text: 'Under', x: 4, y: 4, w: 40, h: 16, size: 16, align: 0, band: 0, banded: true, rgba: RED },
          { text: 'Over', x: 30, y: 18, w: 20, h: 12, size: 12, align: 0, band: 1, banded: true, rgba: GREEN },
          { text: 'Ov0', x: 4, y: 4, w: 20, h: 12, size: 12, align: 0, band: 0, banded: true, overlay: true, rgba: YELLOW },
        ])
        assert.equal(partitionQuads(outOfOrderFrame.quads, 5).ordered, false)
        outTargets.baseInk.drawImageStates = []
        assert.equal(outDraw(outOfOrderFrame, 60, 40, 1, outTargets), true)
        assert.ok(outTargets.baseInk.drawImageStates.length > 0)
        assert.deepEqual(pixelAt(outInkCanvas, 10, 8), [0, 0, 255, 255])
        assert.deepEqual(pixelAt(outInkCanvas, 35, 22), [0, 255, 0, 255])
        assert.deepEqual(pixelAt(outInkCanvas, 55, 4), [255, 255, 0, 255])
        assert.deepEqual(pixelAt(outInkCanvas, 55, 35), [0, 0, 0, 255])
        assert.deepEqual(pixelAt(outOverlayInkCanvas, 10, 8), [255, 255, 0, 255])
        assert.deepEqual(pixelAt(outOverlayInkCanvas, 28, 8), [255, 0, 0, 255])
        assert.deepEqual(pixelAt(outOverlayInkCanvas, 40, 10), [255, 0, 255, 255])
        assertTransparent(outOverlayInkCanvas, 35, 22)
        const allOut = [outEnv.baseCanvas, outInkCanvas, outEnv.overlayCanvas, outOverlayInkCanvas]
        assert.deepEqual(compositeAt(allOut, 10, 8), [255, 255, 0, 255])
        assert.deepEqual(compositeAt(allOut, 28, 8), [255, 0, 0, 255])
        assert.deepEqual(compositeAt(allOut, 40, 10), [255, 0, 255, 255])
        assert.deepEqual(compositeAt(allOut, 35, 22), [0, 255, 0, 255])
        assert.deepEqual(compositeAt(allOut, 55, 4), [255, 255, 0, 255])
        assert.deepEqual(compositeAt(allOut, 55, 35), [0, 0, 0, 255])
        assertTransparent(outEnv.baseCanvas, 10, 8)
        assertTransparent(outEnv.overlayCanvas, 10, 8)
        outDestroy()
      }

      // WebGPU doBase && !doOv with overlayDirty true clears the stale overlay canvas and resets dirty.
      {
        const trEnv = makeGpuEnv(60, 40)
        Object.defineProperty(globalThis.navigator, 'gpu', { configurable: true, value: trEnv.gpu })
        const trInkCanvas = makePixelCanvas(60, 40)
        const trOverlayInkCanvas = makePixelCanvas(60, 40)
        const trTargets = {
          baseInk: trInkCanvas.getContext('2d'),
          overlayInk: trOverlayInkCanvas.getContext('2d'),
          showShapes: true, showLabels: true,
        }
        const [trKind, trDraw, trDestroy] = await renderer(trEnv.baseCanvas, () => assert.fail('unexpected fail'), trEnv.overlayCanvas)
        assert.equal(trKind, 'WebGPU')
        assert.equal(trDraw(overlaySimpleFrame, 60, 40, 1, trTargets), false)
        assert.deepEqual(pixelAt(trEnv.overlayCanvas, 10, 8), [255, 0, 0, 255])
        assert.deepEqual(pixelAt(trEnv.overlayCanvas, 55, 35), [255, 0, 0, 255])
        const dirtyBefore = trEnv.submits.length
        assert.equal(trDraw(bandedFrame, 60, 40, 1, trTargets), true)
        const dirtySubmits = trEnv.submits.length - dirtyBefore
        assertBlueUnder(trInkCanvas, 10, 8)
        assertGreenOver(trInkCanvas, 35, 22)
        assertTransparent(trEnv.overlayCanvas, 10, 8)
        assertTransparent(trEnv.overlayCanvas, 55, 35)
        assertTransparent(trOverlayInkCanvas, 10, 8)
        assertTransparent(trOverlayInkCanvas, 55, 35)
        assertTransparent(trEnv.baseCanvas, 10, 8)
        const cleanBefore = trEnv.submits.length
        assert.equal(trDraw(bandedFrame, 60, 40, 1, trTargets), true)
        assert.equal(trEnv.submits.length - cleanBefore, dirtySubmits - 1)
        trDestroy()
      }
    } finally {
      if (origGpu) Object.defineProperty(globalThis.navigator, 'gpu', origGpu)
      else delete globalThis.navigator.gpu
      globalThis.fetch = origFetch
      if (origUsage === undefined) delete globalThis.GPUBufferUsage
      else globalThis.GPUBufferUsage = origUsage
    }
  })

  // --- 30g. WebGPU direct zero-copy uploads vs stable (overlay, band) staging ---
  await withGpuTextureUsage(async () => {
    const origGpu = Object.getOwnPropertyDescriptor(globalThis.navigator ?? {}, 'gpu')
    const origFetch = globalThis.fetch
    const origUsage = globalThis.GPUBufferUsage
    globalThis.GPUBufferUsage = { UNIFORM: 1, STORAGE: 2, COPY_DST: 4 }
    globalThis.fetch = async () => ({ ok: true, async text() { return '' } })
    try {
      const env = makeGpuEnv(60, 40)
      Object.defineProperty(globalThis.navigator, 'gpu', { configurable: true, value: env.gpu })
      const [kind, draw, destroy] = await renderer(env.baseCanvas, () => assert.fail('unexpected fail'), env.overlayCanvas)
      assert.equal(kind, 'WebGPU')

      // Non-decreasing bands across base -> overlay keep the direct zero-copy upload and one submit.
      const orderedFrame = buildFrame([
        { rect: [1, 0, 10, 10], flags: 0 },
        { rect: [11, 0, 10, 10], flags: bandFlag(1) },
        { rect: [2, 0, 10, 10], flags: QUAD_OVERLAY | bandFlag(0) },
        { rect: [12, 0, 10, 10], flags: QUAD_OVERLAY | bandFlag(1) },
      ], [])
      assert.deepEqual(partitionQuads(orderedFrame.quads, 4), { baseCount: 2, overlayCount: 2, ordered: true })
      env.writes.length = 0
      const submitsBefore = env.submits.length
      assert.equal(draw(orderedFrame, 60, 40, 1), false)
      const directWrite = env.writes.find(w => w.bufferId === 1)
      assert.equal(directWrite.src, orderedFrame.quads.buffer)
      assert.equal(env.submits.length, submitsBefore + 1)
      const lastPasses = env.submits[env.submits.length - 1][0].passes
      assert.equal(lastPasses.length, 4)
      assert.deepEqual(lastPasses[0].draws, [[6, 2, 0, 0]])
      assert.deepEqual(lastPasses[2].draws, [[6, 2, 0, 2]])

      // Out-of-order bands stage into stable (overlay, band) order: base [1,3,11,21], overlay [2,12,22].
      const stagedFrame = buildFrame([
        { rect: [21, 0, 10, 10], flags: bandFlag(2) },
        { rect: [1, 0, 10, 10], flags: 0 },
        { rect: [3, 0, 10, 10], flags: 0 },
        { rect: [11, 0, 10, 10], flags: bandFlag(1) },
        { rect: [22, 0, 10, 10], flags: QUAD_OVERLAY | bandFlag(2) },
        { rect: [2, 0, 10, 10], flags: QUAD_OVERLAY | bandFlag(0) },
        { rect: [12, 0, 10, 10], flags: QUAD_OVERLAY | bandFlag(1) },
      ], [])
      assert.deepEqual(partitionQuads(stagedFrame.quads, 7), { baseCount: 4, overlayCount: 3, ordered: false })
      env.writes.length = 0
      assert.equal(draw(stagedFrame, 60, 40, 1), false)
      const stagedWrite = env.writes.find(w => w.bufferId === 1)
      assert.notEqual(stagedWrite.src, stagedFrame.quads.buffer)
      const stagedXs = []
      const sdv = new DataView(stagedWrite.copy.buffer)
      for (let i = 0; i < 7; i++) stagedXs.push(sdv.getFloat32(i * STRIDE.quad, true))
      assert.deepEqual(stagedXs, [1, 3, 11, 21, 2, 12, 22])
      destroy()
    } finally {
      if (origGpu) Object.defineProperty(globalThis.navigator, 'gpu', origGpu)
      else delete globalThis.navigator.gpu
      globalThis.fetch = origFetch
      if (origUsage === undefined) delete globalThis.GPUBufferUsage
      else globalThis.GPUBufferUsage = origUsage
    }
  })

  // --- 30h. host.js start() banded frame, DOM order, pixel occlusion, and toggle repaints ---
  const runPixelHost = async ({ frame, backChecked = true, labelsChecked = true, duringOpen }, fn) => {
    const getCtx = (node, kind) => {
      assert.equal(kind, '2d')
      if (!node._ctx) node._ctx = makePixelCtx(node)
      return node._ctx
    }
    const { doc, root, makeEl } = makeMockDom({ getContext: getCtx })
    const surface = makeEl('div', 'surface')
    surface.clientWidth = 60
    surface.clientHeight = 40
    const back = makeEl('canvas', 'back')
    const lbl = makeEl('canvas', 'labels')
    const access = makeEl('div', 'access')
    surface.appendChild(back)
    surface.appendChild(lbl)
    surface.appendChild(access)
    root.appendChild(surface)
    for (const id of ['status', 'renderer', 'counter', 'stats', 'error', 'back-toggle', 'labels-toggle', 'inspect']) {
      root.appendChild(makeEl('div', id))
    }
    const backToggle = doc.getElementById('back-toggle')
    const labelsToggle = doc.getElementById('labels-toggle')
    backToggle.checked = backChecked
    labelsToggle.checked = labelsChecked
    const fake = makeFakeWasm()
    const state = { frame }
    const origStep = fake.exports.step_surface
    fake.exports.step_surface = (h, nowNs, kind, mods, a, b, headerPtr) => {
      const r = origStep(h, nowNs, kind, mods, a, b, headerPtr)
      const dv = new DataView(fake.memory.buffer, headerPtr, 128)
      dv.setUint32(HEADER.abi, ABI_VERSION, true)
      dv.setUint32(HEADER.quads, state.frame.quads.length / STRIDE.quad, true)
      dv.setUint32(HEADER.runs, state.frame.runsOnly.length / STRIDE.run, true)
      dv.setUint32(HEADER.textBytes, state.frame.textBytes.length, true)
      dv.setUint32(HEADER.clips, 0, true)
      return r
    }
    fake.exports.read_surface_quads = (_h, ptr, cap) => {
      const bytes = state.frame.quads
      const count = bytes.length / STRIDE.quad
      if (cap < count) return 0
      if (bytes.length) new Uint8Array(fake.memory.buffer, ptr, bytes.length).set(bytes)
      return count
    }
    fake.exports.read_surface_runs = (_h, ptr, cap) => {
      const bytes = state.frame.runsOnly
      const count = bytes.length / STRIDE.run
      if (cap < count) return 0
      if (bytes.length) new Uint8Array(fake.memory.buffer, ptr, bytes.length).set(bytes)
      return count
    }
    fake.exports.read_surface_text = (_h, ptr, cap) => {
      const bytes = state.frame.textBytes
      if (cap < bytes.length) return 0
      if (bytes.length) new Uint8Array(fake.memory.buffer, ptr, bytes.length).set(bytes)
      return bytes.length
    }
    const orig = {
      doc: globalThis.document, win: globalThis.window, mm: globalThis.matchMedia,
      ro: globalThis.ResizeObserver, dpr: globalThis.devicePixelRatio, fetch: globalThis.fetch,
      gpu: Object.getOwnPropertyDescriptor(globalThis.navigator ?? {}, 'gpu'),
    }
    const winObj = makeMockWindow()
    globalThis.document = doc
    globalThis.window = winObj
    globalThis.matchMedia = () => ({ matches: true })
    globalThis.devicePixelRatio = 1
    globalThis.ResizeObserver = class { observe() {} disconnect() {} }
    globalThis.fetch = async () => ({ ok: true, async arrayBuffer() { return new Uint8Array(0).buffer } })
    Object.defineProperty(globalThis.navigator, 'gpu', { configurable: true, value: undefined })
    try {
      await withMockWasm(fake.exports, async () => {
        let startPromise
        if (duringOpen) {
          const instantiate = WebAssembly.instantiate
          let openReached
          let releaseOpen
          const opened = new Promise(resolve => { openReached = resolve })
          WebAssembly.instantiate = (...args) => new Promise(resolve => {
            releaseOpen = () => resolve(instantiate(...args))
            openReached()
          })
          startPromise = start()
          await opened
          duringOpen({ doc, backToggle, labelsToggle })
          releaseOpen()
        } else {
          startPromise = start()
        }
        const stop = await startPromise
        try {
          await fn({ doc, surface, backToggle, labelsToggle, state, stop })
        } finally {
          stop()
        }
      })
    } finally {
      if (orig.doc === undefined) delete globalThis.document; else globalThis.document = orig.doc
      if (orig.win === undefined) delete globalThis.window; else globalThis.window = orig.win
      if (orig.mm === undefined) delete globalThis.matchMedia; else globalThis.matchMedia = orig.mm
      if (orig.ro === undefined) delete globalThis.ResizeObserver; else globalThis.ResizeObserver = orig.ro
      if (orig.dpr === undefined) delete globalThis.devicePixelRatio; else globalThis.devicePixelRatio = orig.dpr
      globalThis.fetch = orig.fetch
      if (orig.gpu) Object.defineProperty(globalThis.navigator, 'gpu', orig.gpu)
      else delete globalThis.navigator.gpu
    }
  }

  await runPixelHost({ frame: bandedFrame }, async ({ doc, surface, backToggle, labelsToggle }) => {
    const backEl = doc.getElementById('back')
    const labelsEl = doc.getElementById('labels')
    const overlayEl = doc.getElementById('overlay')
    const overlayLabelsEl = doc.getElementById('overlay-labels')
    const setToggle = (el, checked) => {
      el.checked = checked
      emitEvent(el, 'change', { target: el })
    }
    assert.deepEqual(surface.children.map(c => c.id), ['back', 'labels', 'access', 'overlay', 'overlay-labels', 'access-overlay'])
    assert.equal(doc.getElementById('error').textContent, '')

    // Initial banded frame: blue band-1 card hides red "Under", green "Over" on top, #back cleared.
    assertBlueUnder(labelsEl, 10, 8)
    assertGreenOver(labelsEl, 35, 22)
    assertTransparent(backEl, 10, 8)
    assertTransparent(backEl, 35, 22)
    assert.deepEqual(compositeAt([backEl, labelsEl, overlayEl, overlayLabelsEl], 10, 8), [0, 0, 255, 255])
    assert.deepEqual(compositeAt([backEl, labelsEl, overlayEl, overlayLabelsEl], 35, 22), [0, 255, 0, 255])

    // Hide shapes -> #labels contains only text (red "Under" visible again), card moves onto #back.
    setToggle(backToggle, false)
    assert.equal(doc.getElementById('back').style.visibility, 'hidden')
    assert.equal(doc.getElementById('overlay').style.visibility, 'hidden')
    assert.deepEqual(pixelAt(labelsEl, 10, 8), [255, 0, 0, 255])
    assertGreenOver(labelsEl, 35, 22)
    assertBlueUnder(backEl, 10, 8)

    // Show shapes again -> repaint returns to interleaved occlusion and clears #back.
    setToggle(backToggle, true)
    assert.equal(doc.getElementById('back').style.visibility, 'visible')
    assertBlueUnder(labelsEl, 10, 8)
    assertGreenOver(labelsEl, 35, 22)
    assertTransparent(backEl, 10, 8)

    // Hide labels -> shapes (blue card) on #back, labels hidden via CSS.
    setToggle(labelsToggle, false)
    assert.equal(doc.getElementById('labels').style.visibility, 'hidden')
    assert.equal(doc.getElementById('overlay-labels').style.visibility, 'hidden')
    assertBlueUnder(backEl, 10, 8)
    assert.deepEqual(pixelAt(labelsEl, 10, 8), [255, 0, 0, 255])

    // Show labels again -> interleaved compositing restored.
    setToggle(labelsToggle, true)
    assert.equal(doc.getElementById('labels').style.visibility, 'visible')
    assertBlueUnder(labelsEl, 10, 8)
    assertGreenOver(labelsEl, 35, 22)
    assertTransparent(backEl, 10, 8)
    assert.deepEqual(surface.children.map(c => c.id), ['back', 'labels', 'access', 'overlay', 'overlay-labels', 'access-overlay'])
  })

  // Toggles starting false when a banded frame arrives, then toggled on -> switches to interleaved.
  await runPixelHost({ frame: bandedFrame, backChecked: false, labelsChecked: false }, async ({ doc, backToggle, labelsToggle }) => {
    const backEl = doc.getElementById('back')
    const labelsEl = doc.getElementById('labels')
    const overlayEl = doc.getElementById('overlay')
    const overlayLabelsEl = doc.getElementById('overlay-labels')
    const access = doc.getElementById('access')
    const accessOverlay = doc.getElementById('access-overlay')
    // Initially-unchecked toggles apply hidden visibility before any change event or repaint.
    assert.equal(backEl.style.visibility, 'hidden')
    assert.equal(overlayEl.style.visibility, 'hidden')
    assert.equal(access.classList.contains('no-shapes'), true)
    assert.equal(accessOverlay.classList.contains('no-shapes'), true)
    assert.equal(labelsEl.style.visibility, 'hidden')
    assert.equal(overlayLabelsEl.style.visibility, 'hidden')
    // Fallback paint leaves base shapes on #back and plain base text on #labels.
    assertBlueUnder(backEl, 10, 8)
    assert.deepEqual(pixelAt(labelsEl, 10, 8), [255, 0, 0, 255])
    assertGreenOver(labelsEl, 35, 22)

    backToggle.checked = false
    emitEvent(backToggle, 'change', { target: backToggle })
    labelsToggle.checked = false
    emitEvent(labelsToggle, 'change', { target: labelsToggle })
    assertBlueUnder(backEl, 10, 8)
    assert.deepEqual(pixelAt(labelsEl, 10, 8), [255, 0, 0, 255])

    backToggle.checked = true
    emitEvent(backToggle, 'change', { target: backToggle })
    // showShapes true, showLabels still false -> still fallback, labels hidden.
    assert.equal(backEl.style.visibility, 'visible')
    assert.equal(overlayEl.style.visibility, 'visible')
    assert.equal(access.classList.contains('no-shapes'), false)
    assert.equal(accessOverlay.classList.contains('no-shapes'), false)
    assert.equal(doc.getElementById('labels').style.visibility, 'hidden')
    assertBlueUnder(backEl, 10, 8)
    assert.deepEqual(pixelAt(labelsEl, 10, 8), [255, 0, 0, 255])

    labelsToggle.checked = true
    emitEvent(labelsToggle, 'change', { target: labelsToggle })
    // Both toggles on -> interleaved: #back cleared, blue card occludes red text.
    assert.equal(doc.getElementById('labels').style.visibility, 'visible')
    assertTransparent(backEl, 10, 8)
    assertBlueUnder(labelsEl, 10, 8)
    assertGreenOver(labelsEl, 35, 22)
  })

  // Toggles flipped while openWindow is still awaiting are picked up before initial visibility.
  await runPixelHost({
    frame: bandedFrame,
    backChecked: true,
    labelsChecked: true,
    duringOpen: ({ backToggle, labelsToggle }) => {
      backToggle.checked = false
      labelsToggle.checked = false
    },
  }, async ({ doc }) => {
    assert.equal(doc.getElementById('back').style.visibility, 'hidden')
    assert.equal(doc.getElementById('overlay').style.visibility, 'hidden')
    assert.equal(doc.getElementById('labels').style.visibility, 'hidden')
    assert.equal(doc.getElementById('overlay-labels').style.visibility, 'hidden')
  })

  // Overlay modal mode 3 in host: #overlay/#overlay-labels occlusion, #back clean, children order unchanged.
  await runPixelHost({ frame: modalFrame }, async ({ doc, surface }) => {
    const backEl = doc.getElementById('back')
    const labelsEl = doc.getElementById('labels')
    const overlayEl = doc.getElementById('overlay')
    const overlayLabelsEl = doc.getElementById('overlay-labels')
    assert.deepEqual(surface.children.map(c => c.id), ['back', 'labels', 'access', 'overlay', 'overlay-labels', 'access-overlay'])
    assert.deepEqual(pixelAt(backEl, 10, 8), [0, 0, 0, 255])
    assertBlueUnder(overlayLabelsEl, 10, 8)
    assertGreenOver(overlayLabelsEl, 35, 22)
    assertTransparent(overlayEl, 10, 8)
    assert.deepEqual(compositeAt([backEl, labelsEl, overlayEl, overlayLabelsEl], 10, 8), [0, 0, 255, 255])
    assert.deepEqual(compositeAt([backEl, labelsEl, overlayEl, overlayLabelsEl], 35, 22), [0, 255, 0, 255])
  })
}

// 37. StrokeInst rendering: Canvas 2D renderer order and WebGPU strokePipeline paths.
{
  const BAND = (b, overlay = false) => ((overlay ? QUAD_OVERLAY : 0) | (b << QUAD_OVERLAY_BAND_SHIFT))

  function writeStroke(buf, idx, opts = {}, byteOffset = 0) {
    const p = byteOffset + idx * STRIDE.stroke
    assert.ok(p + STRIDE.stroke <= buf.byteLength)
    const dv = new DataView(buf, p, STRIDE.stroke)
    const kind = opts.kind ?? STROKE_KIND.line
    const x0 = opts.x0 ?? 0
    const y0 = opts.y0 ?? 0
    const x1 = opts.x1 ?? 10
    const y1 = opts.y1 ?? 0
    const cx = opts.cx ?? (kind === STROKE_KIND.line ? (x0 + x1) * 0.5 : 0)
    const cy = opts.cy ?? (kind === STROKE_KIND.line ? (y0 + y1) * 0.5 : 0)
    dv.setFloat32(STROKE.ctrl, x0, true)
    dv.setFloat32(STROKE.ctrl + 4, y0, true)
    dv.setFloat32(STROKE.ctrl + 8, cx, true)
    dv.setFloat32(STROKE.ctrl + 12, cy, true)
    dv.setFloat32(STROKE.endW, x1, true)
    dv.setFloat32(STROKE.endW + 4, y1, true)
    dv.setFloat32(STROKE.endW + 8, opts.hw ?? 1, true)
    dv.setFloat32(STROKE.endW + 12, opts.lenPt ?? 0, true)
    const arc = opts.arc ?? [0, 1, 0, 1]
    for (let i = 0; i < 4; i++) dv.setUint16(STROKE.arc + i * 2, encodeHalf(arc[i] ?? 0), true)
    if (opts.rawPeriod !== undefined) dv.setUint16(STROKE.arc + 6, opts.rawPeriod, true)
    const ink = opts.ink ?? [1, 1, 1, 1]
    for (let i = 0; i < 4; i++) dv.setUint16(STROKE.ink + i * 2, encodeHalf(ink[i] ?? 0), true)
    dv.setUint32(STROKE.meta, opts.clipIx ?? NO_CLIP, true)
    dv.setUint32(STROKE.meta + 4, opts.dutyQ8 ?? 255, true)
    dv.setUint32(STROKE.meta + 8, opts.caps ?? 0, true)
    dv.setUint32(STROKE.meta + 12, kind, true)
  }

  function writeClip(buf, idx, rect, radii = [0, 0, 0, 0], byteOffset = 0) {
    const dv = new DataView(buf, byteOffset + idx * STRIDE.clip, STRIDE.clip)
    for (let i = 0; i < 4; i++) dv.setFloat32(CLIP.rect + i * 4, rect[i], true)
    for (let i = 0; i < 4; i++) dv.setFloat32(CLIP.radii + i * 4, radii[i], true)
  }

  const mkStrokeFrame = (buf, clips = null, clipCount = 0) => ({
    strokes: new Uint8Array(buf),
    strokeCount: buf.byteLength / STRIDE.stroke,
    clips,
    clipCount,
  })

  const mkRun = (text, x, y, w, h, band, overlay = false) => ({
    text, face: 0, size: 12, align: 0, ink: 'rgb(0,0,0)', x, y, w, h,
    bounds: [0, 0, 0, 0], radii: null, band, overlay,
  })

  function makeStrokeCtx() {
    const ops = []
    const clips = []
    const clears = []
    const transforms = []
    const dashCalls = []
    const stack = []
    let saves = 0
    let restores = 0
    let cmds = []
    let path = null
    let lastRect = null
    const snapshot = () => ({
      fillStyle: ctx.fillStyle, strokeStyle: ctx.strokeStyle, lineWidth: ctx.lineWidth,
      lineCap: ctx.lineCap, lineJoin: ctx.lineJoin, lineDashOffset: ctx.lineDashOffset,
      lineDash: [...ctx.lineDash], globalAlpha: ctx.globalAlpha,
      globalCompositeOperation: ctx.globalCompositeOperation,
      shadowColor: ctx.shadowColor, shadowBlur: ctx.shadowBlur,
      shadowOffsetX: ctx.shadowOffsetX, shadowOffsetY: ctx.shadowOffsetY,
      filter: ctx.filter, textBaseline: ctx.textBaseline, textAlign: ctx.textAlign, font: ctx.font,
    })
    const paintFields = () => ({
      globalAlpha: ctx.globalAlpha,
      globalCompositeOperation: ctx.globalCompositeOperation,
      shadowColor: ctx.shadowColor, shadowBlur: ctx.shadowBlur,
      shadowOffsetX: ctx.shadowOffsetX, shadowOffsetY: ctx.shadowOffsetY,
      filter: ctx.filter, lineDash: [...ctx.lineDash], lineDashOffset: ctx.lineDashOffset,
    })
    const ctx = {
      fillStyle: '', strokeStyle: '', lineWidth: 1, lineCap: 'butt', lineJoin: 'miter',
      lineDashOffset: 0, lineDash: [],
      globalAlpha: 1, globalCompositeOperation: 'source-over',
      shadowColor: 'rgba(0,0,0,0)', shadowBlur: 0, shadowOffsetX: 0, shadowOffsetY: 0,
      filter: 'none', textBaseline: '', textAlign: '', font: '',
      setLineDash(dash) { ctx.lineDash = [...dash]; dashCalls.push([...dash]) },
      setTransform(...args) { transforms.push(args) },
      clearRect(x, y, w, h) { clears.push([x, y, w, h]) },
      save() { saves++; stack.push(snapshot()) },
      restore() {
        restores++
        const top = stack.pop()
        if (!top) return
        for (const k of Object.keys(top)) {
          ctx[k] = k === 'lineDash' ? [...top[k]] : top[k]
        }
      },
      beginPath() { cmds = []; path = null; lastRect = null },
      moveTo(x, y) { cmds.push(['moveTo', x, y]) },
      lineTo(x, y) { cmds.push(['lineTo', x, y]) },
      quadraticCurveTo(cx, cy, x, y) { cmds.push(['quadraticCurveTo', cx, cy, x, y]) },
      arc(x, y, r, a0, a1, ccw) { cmds.push(['arc', x, y, r, a0, a1, !!ccw]) },
      rect(x, y, w, h) { path = { kind: 'rect', rect: [x, y, w, h], radii: null } },
      roundRect(x, y, w, h, radii) {
        lastRect = [x, y, w, h]
        path = { kind: 'roundRect', rect: [x, y, w, h], radii: radii ? [...radii] : null }
      },
      clip() { if (path) clips.push(path) },
      createLinearGradient() {
        const stops = []
        return { stops, addColorStop(t, c) { stops.push([t, c]) } }
      },
      fill() {
        ops.push({
          op: 'fill', x: lastRect ? lastRect[0] : undefined,
          cmds: cmds.map(c => [...c]), fillStyle: ctx.fillStyle, ...paintFields(),
        })
      },
      stroke() {
        ops.push({
          op: 'stroke', cmds: cmds.map(c => [...c]), strokeStyle: ctx.strokeStyle,
          lineWidth: ctx.lineWidth, lineCap: ctx.lineCap, lineJoin: ctx.lineJoin,
          ...paintFields(),
        })
      },
      fillText(text, x, y) {
        ops.push({ op: 'text', text, x, y, globalAlpha: ctx.globalAlpha, filter: ctx.filter })
      },
      drawImage() { ops.push({ op: 'drawImage' }) },
    }
    return {
      ctx, ops, clips, clears, transforms, dashCalls,
      get saves() { return saves },
      get restores() { return restores },
    }
  }

  const approx = (a, b, eps = 1e-6) => assert.ok(Math.abs(a - b) <= eps, `expected ${a} ~= ${b}`)
  const strokeXs = rec => rec.ops.filter(o => o.op === 'stroke').map(o => o.cmds[0][1])
  const assertDisc = (op, x, y, r, col = 'rgba(255,255,255,1)') => {
    assert.equal(op.op, 'fill')
    assert.equal(op.fillStyle, col)
    assert.equal(op.cmds.length, 1)
    const c = op.cmds[0]
    assert.equal(c[0], 'arc')
    approx(c[1], x)
    approx(c[2], y)
    approx(c[3], r)
    approx(c[4], 0)
    approx(c[5], 2 * Math.PI)
    assert.equal(c[6], false)
  }
  const assertSemiCap = (op, x, y, r, ux, uy, col = 'rgba(255,255,255,1)', eps = 1e-5) => {
    assert.equal(op.op, 'fill')
    assert.equal(op.fillStyle, col)
    assert.equal(op.cmds.length, 1)
    const c = op.cmds[0]
    assert.equal(c[0], 'arc')
    approx(c[1], x, eps)
    approx(c[2], y, eps)
    approx(c[3], r, eps)
    approx(c[5] - c[4], Math.PI, eps)
    assert.equal(c[6], false)
    const mid = 0.5 * (c[4] + c[5])
    approx(Math.cos(mid), ux, eps)
    approx(Math.sin(mid), uy, eps)
  }
  const mk2dCanvas = ctx => ({
    cloneNode() { return mk2dCanvas(ctx) },
    replaceWith() {},
    getContext(kind) { return kind === '2d' ? ctx : null },
  })
  async function drawStrokes(ctx, frame, width, height, scale = 1, layer = 'all') {
    const nav = globalThis.navigator
    const origGpu = nav ? Object.getOwnPropertyDescriptor(nav, 'gpu') : undefined
    if (nav) Object.defineProperty(nav, 'gpu', { configurable: true, value: undefined })
    try {
      const backCtx = layer === 'overlay' ? makeStrokeCtx().ctx : ctx
      const ovCanvas = layer === 'all' ? null : mk2dCanvas(layer === 'overlay' ? ctx : makeStrokeCtx().ctx)
      const [backend, draw] = await renderer(mk2dCanvas(backCtx), err => assert.fail(String(err)), ovCanvas)
      assert.equal(backend, 'Canvas 2D')
      draw(frame, width, height, scale)
    } finally {
      if (nav) {
        if (origGpu) Object.defineProperty(nav, 'gpu', origGpu)
        else delete nav.gpu
      }
    }
  }
  const drawSingle = async opts => {
    const buf = new ArrayBuffer(STRIDE.stroke)
    writeStroke(buf, 0, opts)
    const rec = makeStrokeCtx()
    await drawStrokes(rec.ctx, mkStrokeFrame(buf), 200, 200, 1)
    assert.equal(rec.saves, rec.restores)
    return rec
  }

  // 37a. Canvas 2D line trim, caps, bezier arc-length trim, and arc sweeps.
  {
    const buf = new ArrayBuffer(STRIDE.stroke)
    writeStroke(buf, 0, {
      x0: 10, y0: 20, x1: 110, y1: 70, hw: 3, arc: [0.25, 0.75, 0, 1],
      ink: [1, 0, 0, 1], caps: 0, kind: STROKE_KIND.line,
    })
    const rec = makeStrokeCtx()
    await drawStrokes(rec.ctx, mkStrokeFrame(buf), 200, 100, 1)
    assert.equal(rec.ops.length, 1)
    const op = rec.ops[0]
    assert.equal(op.op, 'stroke')
    assert.equal(op.strokeStyle, 'rgba(255,0,0,1)')
    assert.equal(op.lineWidth, 6)
    assert.equal(op.lineCap, 'butt')
    assert.equal(op.lineJoin, 'round')
    assert.deepEqual(op.lineDash, [])
    assert.equal(op.lineDashOffset, 0)
    assert.deepEqual(op.cmds, [['moveTo', 35, 32.5], ['lineTo', 85, 57.5]])
    assert.deepEqual(rec.clears, [[0, 0, 200, 100]])
    assert.deepEqual(rec.clips, [])

    writeStroke(buf, 0, {
      x0: 10, y0: 20, x1: 110, y1: 70, hw: 3, arc: [0.25, 0.75, 0, 1],
      caps: CAP_ROUND, kind: STROKE_KIND.line,
    })
    const round = makeStrokeCtx()
    await drawStrokes(round.ctx, mkStrokeFrame(buf), 200, 100, 1)
    assert.equal(round.ops[0].lineCap, 'round')
  }
  {
    const buf = new ArrayBuffer(STRIDE.stroke)
    writeStroke(buf, 0, {
      x0: 10, y0: 10, cx: 50, cy: 90, x1: 90, y1: 10, hw: 2,
      arc: [0, 1, 0, 1], kind: STROKE_KIND.bezier,
    })
    const full = makeStrokeCtx()
    await drawStrokes(full.ctx, mkStrokeFrame(buf), 200, 100, 1)
    assert.equal(full.ops.length, 1)
    assert.deepEqual(full.ops[0].cmds, [
      ['moveTo', 10, 10],
      ['quadraticCurveTo', 50, 90, 90, 10],
    ])

    const speed = t => {
      const m = 1 - t
      return Math.hypot(2 * m * 40 + 2 * t * 40, 2 * m * 80 - 2 * t * 80)
    }
    const arcLen = t => {
      const n = 200
      let s = 0
      for (let i = 0; i < n; i++) {
        const a = t * i / n, b = t * (i + 1) / n
        s += (speed(a) + 4 * speed((a + b) / 2) + speed(b)) * (b - a) / 6
      }
      return s
    }
    const total = arcLen(1)
    const tFor = frac => {
      let lo = 0, hi = 1
      for (let i = 0; i < 50; i++) {
        const mid = 0.5 * (lo + hi)
        if (arcLen(mid) < frac * total) lo = mid
        else hi = mid
      }
      return 0.5 * (lo + hi)
    }
    const t0 = tFor(0.2), t1 = tFor(0.8)
    const lerp = (a, b, t) => a + (b - a) * t
    const ax = lerp(10, 50, t0), ay = lerp(10, 90, t0)
    const bx = lerp(50, 90, t0), by = lerp(90, 10, t0)
    const px = lerp(ax, bx, t0), py = lerp(ay, by, t0)
    const tt = (t1 - t0) / (1 - t0)
    const c1x = lerp(px, bx, tt), c1y = lerp(py, by, tt)
    const r2x = lerp(bx, 90, tt), r2y = lerp(by, 10, tt)
    const ex = lerp(c1x, r2x, tt), ey = lerp(c1y, r2y, tt)

    writeStroke(buf, 0, {
      x0: 10, y0: 10, cx: 50, cy: 90, x1: 90, y1: 10, hw: 2,
      arc: [0.2, 0.8, 0, 1], kind: STROKE_KIND.bezier,
    })
    const trimmed = makeStrokeCtx()
    await drawStrokes(trimmed.ctx, mkStrokeFrame(buf), 200, 100, 1)
    assert.equal(trimmed.ops.length, 1)
    const cmds = trimmed.ops[0].cmds
    assert.equal(cmds.length, 2)
    assert.equal(cmds[0][0], 'moveTo')
    assert.equal(cmds[1][0], 'quadraticCurveTo')
    approx(cmds[0][1], px, 2e-2)
    approx(cmds[0][2], py, 2e-2)
    approx(cmds[1][1], c1x, 2e-2)
    approx(cmds[1][2], c1y, 2e-2)
    approx(cmds[1][3], ex, 2e-2)
    approx(cmds[1][4], ey, 2e-2)
    assert.ok(Math.abs(cmds[0][1] - 10) > 1, 'trimmed bezier starts after p0')
    assert.ok(Math.abs(cmds[1][3] - 90) > 1, 'trimmed bezier ends before p2')
  }
  {
    const buf = new ArrayBuffer(STRIDE.stroke)
    writeStroke(buf, 0, {
      x0: 50, y0: 50, cx: -1, cy: 1, x1: 20, hw: 2,
      arc: [0.25, 0.75, 0, 1], kind: STROKE_KIND.arc,
    })
    const pos = makeStrokeCtx()
    await drawStrokes(pos.ctx, mkStrokeFrame(buf), 200, 100, 1)
    assert.equal(pos.ops.length, 1)
    assert.deepEqual(pos.ops[0].cmds, [['arc', 50, 50, 20, -0.5, 0.5, false]])

    writeStroke(buf, 0, {
      x0: 50, y0: 50, cx: 1, cy: -1, x1: 20, hw: 2,
      arc: [0.25, 0.75, 0, 1], kind: STROKE_KIND.arc,
    })
    const neg = makeStrokeCtx()
    await drawStrokes(neg.ctx, mkStrokeFrame(buf), 200, 100, 1)
    assert.deepEqual(neg.ops[0].cmds, [['arc', 50, 50, 20, 0.5, -0.5, true]])

    writeStroke(buf, 0, {
      x0: 50, y0: 50, cx: 0, cy: 2 * Math.PI, x1: 20, hw: 2,
      arc: [0, 1, 0, 1], kind: STROKE_KIND.arc,
    })
    const full = makeStrokeCtx()
    await drawStrokes(full.ctx, mkStrokeFrame(buf), 200, 100, 1)
    const arcOp = full.ops[0].cmds[0]
    assert.equal(arcOp[0], 'arc')
    approx(arcOp[3], 20, 1e-6)
    approx(arcOp[4], 0, 1e-6)
    approx(arcOp[5], 2 * Math.PI, 1e-5)
    assert.equal(arcOp[6], false)

    // sweep === 0 is skipped before ctx.save() (both butt and round caps).
    for (const [ang, caps] of [[0, 0], [1.5, CAP_ROUND]]) {
      const zeroSweep = await drawSingle({ x0: 50, y0: 50, cx: ang, cy: ang, x1: 20, hw: 2, caps, kind: STROKE_KIND.arc })
      assert.equal(zeroSweep.ops.length, 0)
      assert.equal(zeroSweep.saves, 0)
    }

    // |sweep| > 2*pi clamps full spans to one signed turn and preserves shorter trimmed sub-arcs.
    const overPos = await drawSingle({ x0: 50, y0: 50, cx: 0.5, cy: 0.5 + 3 * Math.PI, x1: 20, hw: 2, kind: STROKE_KIND.arc })
    assert.equal(overPos.ops.length, 1)
    approx(overPos.ops[0].cmds[0][4], 0.5, 1e-5)
    approx(overPos.ops[0].cmds[0][5], 0.5 + 2 * Math.PI, 1e-5)
    assert.equal(overPos.ops[0].cmds[0][6], false)

    const overNeg = await drawSingle({ x0: 50, y0: 50, cx: 0.5, cy: 0.5 - 3 * Math.PI, x1: 20, hw: 2, kind: STROKE_KIND.arc })
    assert.equal(overNeg.ops.length, 1)
    approx(overNeg.ops[0].cmds[0][4], 0.5, 1e-5)
    approx(overNeg.ops[0].cmds[0][5], 0.5 - 2 * Math.PI, 1e-5)
    assert.equal(overNeg.ops[0].cmds[0][6], true)

    const subPos = await drawSingle({ x0: 50, y0: 50, cx: 0, cy: 4 * Math.PI, x1: 20, hw: 2, arc: [0.25, 0.5, 0, 1], kind: STROKE_KIND.arc })
    approx(subPos.ops[0].cmds[0][4], Math.PI, 1e-5)
    approx(subPos.ops[0].cmds[0][5], 2 * Math.PI, 1e-5)
    assert.equal(subPos.ops[0].cmds[0][6], false)

    const subNeg = await drawSingle({ x0: 50, y0: 50, cx: 0, cy: -4 * Math.PI, x1: 20, hw: 2, arc: [0.25, 0.5, 0, 1], kind: STROKE_KIND.arc })
    approx(subNeg.ops[0].cmds[0][4], -Math.PI, 1e-5)
    approx(subNeg.ops[0].cmds[0][5], -2 * Math.PI, 1e-5)
    assert.equal(subNeg.ops[0].cmds[0][6], true)

    const subWide = await drawSingle({ x0: 50, y0: 50, cx: 0, cy: 4 * Math.PI, x1: 20, hw: 2, arc: [0.125, 0.875, 0, 1], kind: STROKE_KIND.arc })
    approx(subWide.ops[0].cmds[0][4], 0.5 * Math.PI, 1e-5)
    approx(subWide.ops[0].cmds[0][5], 2.5 * Math.PI, 1e-5)
    assert.equal(subWide.ops[0].cmds[0][6], false)

    // [s0, s1] clamps to [0, 1]; disjoint windows are skipped before ctx.save().
    const clamped = await drawSingle({ x0: 10, y0: 0, x1: 50, y1: 0, arc: [-0.5, 1.5, 0, 0] })
    assert.deepEqual(clamped.ops[0].cmds, [['moveTo', 10, 0], ['lineTo', 50, 0]])
    for (const arc of [[1.5, 2, 0, 0], [-2, -0.5, 0, 0]]) {
      const out = await drawSingle({ x0: 10, y0: 0, x1: 50, y1: 0, arc })
      assert.equal(out.ops.length, 0)
      assert.equal(out.saves, 0)
    }
  }
  {
    // Coincident-endpoint zero-length strokes match stroke_fs (bezier_t stays at 0.5).
    const buttFull = await drawSingle({ x0: 40, y0: 40, cx: 40, cy: 40, x1: 40, y1: 40, hw: 4, caps: 0 })
    assert.equal(buttFull.ops.length, 1)
    assertDisc(buttFull.ops[0], 40, 40, 4)
    for (const arc of [[0, 0.5, 0, 0], [0.5, 1, 0, 0]]) {
      const edge = await drawSingle({ x0: 40, y0: 40, x1: 40, y1: 40, hw: 4, arc, caps: 0 })
      assert.equal(edge.ops.length, 1)
      assertDisc(edge.ops[0], 40, 40, 4)
    }
    for (const arc of [[0, 0.25, 0, 0], [0.75, 1, 0, 0]]) {
      const miss = await drawSingle({ x0: 40, y0: 40, x1: 40, y1: 40, hw: 4, arc, caps: 0 })
      assert.equal(miss.ops.length, 0)
      assert.equal(miss.saves, 0)
    }
    const roundSide = await drawSingle({ x0: 40, y0: 40, x1: 40, y1: 40, hw: 4, arc: [0, 0.25, 0, 0], caps: CAP_ROUND })
    assert.equal(roundSide.ops.length, 1)
    assertDisc(roundSide.ops[0], 40, 40, 4)

    // Zero-length dashed line: lenPt === 0 is solid; lenPt > 0 checks t = 0.5 (if in [lo, hi]) else lo.
    const zDashSolid = await drawSingle({ x0: 40, y0: 40, x1: 40, y1: 40, hw: 4, lenPt: 0, arc: [0, 1, 0, 4], caps: CAP_DASH, dutyQ8: 0 })
    assertDisc(zDashSolid.ops[0], 40, 40, 4)
    for (const caps of [CAP_DASH, CAP_ROUND | CAP_DASH]) {
      const zMidOff = await drawSingle({ x0: 40, y0: 40, x1: 40, y1: 40, hw: 4, lenPt: 10, arc: [0, 1, 0, 4], caps, dutyQ8: 0 })
      assert.equal(zMidOff.ops.length, 0)
      assert.equal(zMidOff.saves, 0)
    }
    const zMidOn = await drawSingle({ x0: 40, y0: 40, x1: 40, y1: 40, hw: 4, lenPt: 8, arc: [0, 1, 0, 4], caps: CAP_DASH, dutyQ8: 0 })
    assertDisc(zMidOn.ops[0], 40, 40, 4)
    const zLoOn = await drawSingle({ x0: 40, y0: 40, x1: 40, y1: 40, hw: 4, lenPt: 10, arc: [0, 0.25, 0, 4], caps: CAP_ROUND | CAP_DASH, dutyQ8: 0 })
    assertDisc(zLoOn.ops[0], 40, 40, 4)
    const zLoOff = await drawSingle({ x0: 40, y0: 40, x1: 40, y1: 40, hw: 4, lenPt: 10, arc: [0.25, 0.375, 0, 4], caps: CAP_ROUND | CAP_DASH, dutyQ8: 0 })
    assert.equal(zLoOff.ops.length, 0)
    assert.equal(zLoOff.saves, 0)

    // Zero-length Bezier (p0 === ctrl === p1) vs non-degenerate hairpin (p0 === p1 !== ctrl).
    const zbButt = await drawSingle({ x0: 15, y0: 25, cx: 15, cy: 25, x1: 15, y1: 25, hw: 3, kind: STROKE_KIND.bezier })
    assertDisc(zbButt.ops[0], 15, 25, 3)
    const zbMiss = await drawSingle({ x0: 15, y0: 25, cx: 15, cy: 25, x1: 15, y1: 25, hw: 3, arc: [0, 0.25, 0, 0], kind: STROKE_KIND.bezier })
    assert.equal(zbMiss.ops.length, 0)
    const zbRound = await drawSingle({ x0: 15, y0: 25, cx: 15, cy: 25, x1: 15, y1: 25, hw: 3, arc: [0, 0.25, 0, 0], caps: CAP_ROUND, kind: STROKE_KIND.bezier })
    assertDisc(zbRound.ops[0], 15, 25, 3)
    const hairpin = await drawSingle({ x0: 15, y0: 25, cx: 35, cy: 25, x1: 15, y1: 25, hw: 3, kind: STROKE_KIND.bezier })
    assert.equal(hairpin.ops.length, 1)
    assert.equal(hairpin.ops[0].op, 'stroke')
    assert.equal(hairpin.ops[0].cmds[1][0], 'quadraticCurveTo')

    // Zero-radius arc (r === 0, sweep !== 0): disc for round cap or full turn, wedge for partial butt.
    const r0Round = await drawSingle({ x0: 30, y0: 30, cx: 0, cy: Math.PI, x1: 0, hw: 5, lenPt: 0, caps: CAP_ROUND, kind: STROKE_KIND.arc })
    assertDisc(r0Round.ops[0], 30, 30, 5)
    const r0Full = await drawSingle({ x0: 30, y0: 30, cx: 0, cy: 2 * Math.PI, x1: 0, hw: 5, lenPt: 0, caps: 0, kind: STROKE_KIND.arc })
    assertDisc(r0Full.ops[0], 30, 30, 5)
    const r0Wedge = await drawSingle({ x0: 30, y0: 30, cx: 0, cy: Math.PI, x1: 0, hw: 5, lenPt: 0, caps: 0, kind: STROKE_KIND.arc })
    assert.equal(r0Wedge.ops.length, 1)
    assert.equal(r0Wedge.ops[0].op, 'fill')
    assert.deepEqual(r0Wedge.ops[0].cmds[0], ['moveTo', 30, 30])
    approx(r0Wedge.ops[0].cmds[1][4], 0, 1e-5)
    approx(r0Wedge.ops[0].cmds[1][5], Math.PI, 1e-5)
    assert.equal(r0Wedge.ops[0].cmds[1][6], false)
    const r0DashButt = await drawSingle({ x0: 30, y0: 30, cx: 0, cy: Math.PI, x1: 0, hw: 5, lenPt: 40, arc: [0, 1, 0, 8], caps: CAP_DASH, dutyQ8: 0, kind: STROKE_KIND.arc })
    assert.equal(r0DashButt.ops.length, 0)
    assert.equal(r0DashButt.saves, 0)
    const r0DashFull = await drawSingle({ x0: 30, y0: 30, cx: 0, cy: 2 * Math.PI, x1: 0, hw: 5, lenPt: 40, arc: [0, 1, 0, 8], caps: CAP_ROUND | CAP_DASH, dutyQ8: 0, kind: STROKE_KIND.arc })
    assert.equal(r0DashFull.ops.length, 0)
    assert.equal(r0DashFull.saves, 0)
    const r0DashOut = await drawSingle({ x0: 30, y0: 30, cx: 0, cy: Math.PI, x1: 0, hw: 5, lenPt: 40, arc: [0, 1, 0, 8], caps: CAP_ROUND | CAP_DASH, dutyQ8: 0, kind: STROKE_KIND.arc })
    assert.equal(r0DashOut.ops.length, 1)
    assert.deepEqual(r0DashOut.ops[0].cmds[0], ['moveTo', 30, 30])
    approx(r0DashOut.ops[0].cmds[1][4], Math.PI, 1e-5)
    approx(r0DashOut.ops[0].cmds[1][5], 0, 1e-5)
    assert.equal(r0DashOut.ops[0].cmds[1][6], false)
  }

  // 37b. Dash caps: duty 0 skipped, duty 128 ~ half dash, trimmed positive lineDashOffset, duty 255 solid.
  {
    const buf = new ArrayBuffer(STRIDE.stroke)
    writeStroke(buf, 0, {
      x0: 0, y0: 0, x1: 40, y1: 0, hw: 1, lenPt: 40,
      arc: [0, 1, 0, 4], caps: CAP_DASH, dutyQ8: 0, kind: STROKE_KIND.line,
    })
    const zero = makeStrokeCtx()
    await drawStrokes(zero.ctx, mkStrokeFrame(buf), 100, 100, 1)
    assert.equal(zero.ops.length, 0)

    writeStroke(buf, 0, {
      x0: 0, y0: 0, x1: 40, y1: 0, hw: 1, lenPt: 40,
      arc: [0, 1, 0, 4], caps: CAP_DASH, dutyQ8: 128, kind: STROKE_KIND.line,
    })
    const half = makeStrokeCtx()
    await drawStrokes(half.ctx, mkStrokeFrame(buf), 100, 100, 1)
    assert.equal(half.ops.length, 1)
    const hd = half.ops[0].lineDash
    assert.equal(hd.length, 2)
    approx(hd[0], 4 * (128 / 255), 1e-9)
    approx(hd[1], 4 * (127 / 255), 1e-9)
    approx(hd[0] + hd[1], 4, 1e-9)
    assert.equal(half.ops[0].lineDashOffset, 0)
    assert.ok(half.dashCalls.some(d => d.length === 2 && Math.abs(d[0] - hd[0]) < 1e-9))

    writeStroke(buf, 0, {
      x0: 0, y0: 0, x1: 30, y1: 0, hw: 1, lenPt: 30,
      arc: [0.25, 0.75, 0, 8], caps: CAP_DASH, dutyQ8: 128, kind: STROKE_KIND.line,
    })
    const trim = makeStrokeCtx()
    await drawStrokes(trim.ctx, mkStrokeFrame(buf), 100, 100, 1)
    assert.equal(trim.ops.length, 1)
    approx(trim.ops[0].lineDashOffset, 7.5, 1e-9)
    assert.ok(trim.ops[0].lineDashOffset > 0)
    assert.deepEqual(trim.ops[0].cmds, [['moveTo', 7.5, 0], ['lineTo', 22.5, 0]])

    writeStroke(buf, 0, {
      x0: 0, y0: 0, x1: 40, y1: 0, hw: 1, lenPt: 40,
      arc: [0, 1, 0, 4], caps: CAP_DASH, dutyQ8: 255, kind: STROKE_KIND.line,
    })
    const solid = makeStrokeCtx()
    await drawStrokes(solid.ctx, mkStrokeFrame(buf), 100, 100, 1)
    assert.equal(solid.ops.length, 1)
    assert.deepEqual(solid.ops[0].lineDash, [])
    assert.equal(solid.ops[0].lineDashOffset, 0)

    // dutyQ8 > 255 clamps to solid.
    const overDuty = await drawSingle({ x0: 0, y0: 0, x1: 40, y1: 0, lenPt: 40, arc: [0, 1, 0, 4], caps: CAP_DASH, dutyQ8: 500 })
    assert.equal(overDuty.ops.length, 1)
    assert.deepEqual(overDuty.ops[0].lineDash, [])

    // period <= 0.01 or non-finite renders solid even when dutyQ8 === 0 (0x211e is max f16 <= 0.01;
    // 0x211f is min f16 > 0.01, which is what 0.01 rounds to in binary16).
    assert.ok(decodeHalf(0x211e) <= 0.01 && decodeHalf(0x211f) > 0.01)
    for (const p of [0, -4, NaN, Infinity, -Infinity]) {
      const r = await drawSingle({ x0: 0, y0: 0, x1: 40, y1: 0, lenPt: 40, arc: [0, 1, 0, p], caps: CAP_DASH, dutyQ8: 0 })
      assert.equal(r.ops.length, 1, `expected solid for period=${p}`)
      assert.deepEqual(r.ops[0].lineDash, [])
      assert.ok(r.dashCalls.every(d => d.length === 0))
    }
    const pLe = await drawSingle({ x0: 0, y0: 0, x1: 40, y1: 0, lenPt: 40, arc: [0, 1, 0, 0], rawPeriod: 0x211e, caps: CAP_DASH, dutyQ8: 0 })
    assert.equal(pLe.ops.length, 1)
    assert.deepEqual(pLe.ops[0].lineDash, [])
    const pGt = await drawSingle({ x0: 0, y0: 0, x1: 40, y1: 0, lenPt: 40, arc: [0, 1, 0, 0], rawPeriod: 0x211f, caps: CAP_DASH, dutyQ8: 0 })
    assert.equal(pGt.ops.length, 0)
    assert.equal(pGt.saves, 0)

    // lenPt === 0 (or non-finite) yields fract(0) = 0 <= duty, so dashed strokes render solid.
    for (const lenPt of [0, -0, NaN, Infinity, -Infinity]) {
      for (const dutyQ8 of [0, 128]) {
        const r = await drawSingle({ x0: 0, y0: 0, x1: 40, y1: 0, lenPt, arc: [0, 1, 0, 4], caps: CAP_ROUND | CAP_DASH, dutyQ8 })
        assert.equal(r.ops.length, 1, `expected solid for lenPt=${lenPt} dutyQ8=${dutyQ8}`)
        assert.equal(r.ops[0].op, 'stroke')
        assert.equal(r.ops[0].lineCap, 'round')
        assert.deepEqual(r.ops[0].lineDash, [])
        assert.equal(r.ops[0].lineDashOffset, 0)
        assert.ok(r.dashCalls.every(d => d.length === 0))
      }
    }

    // Negative lenPt runs fract(t * lenPt / period) backwards (shifts on-interval by period * duty).
    const negZero = await drawSingle({ x0: 0, y0: 0, x1: 40, y1: 0, lenPt: -40, arc: [0, 1, 0, 4], caps: CAP_DASH, dutyQ8: 0 })
    assert.equal(negZero.ops.length, 0)
    const negHalf = await drawSingle({ x0: 0, y0: 0, x1: 30, y1: 0, lenPt: -30, arc: [0.25, 0.75, 0, 8], caps: CAP_DASH, dutyQ8: 128 })
    assert.equal(negHalf.ops.length, 1)
    approx(negHalf.ops[0].lineDashOffset, (7.5 + 8 * (128 / 255)) % 8, 1e-9)

    // Dash-offset wrap when lo * lenPt > period and when it is an exact multiple of period.
    const wrap = await drawSingle({ x0: 0, y0: 0, x1: 30, y1: 0, lenPt: 30, arc: [0.5, 1, 0, 8], caps: CAP_DASH, dutyQ8: 128 })
    approx(wrap.ops[0].lineDashOffset, 7, 1e-9)
    const exactMult = await drawSingle({ x0: 0, y0: 0, x1: 64, y1: 0, lenPt: 64, arc: [0.25, 1, 0, 16], caps: CAP_DASH, dutyQ8: 128 })
    assert.equal(exactMult.ops[0].lineDashOffset, 0)

    // CAP_ROUND | CAP_DASH: butt-capped dashed body + endpoint-only outward semicircles gated by dash phase.
    const zeroLead = await drawSingle({
      x0: 40, y0: 40, x1: 160, y1: 40, hw: 4, lenPt: 120,
      arc: [0, 1, 0, 64], ink: [1, 0, 0, 1], caps: CAP_ROUND | CAP_DASH, dutyQ8: 0,
    })
    assert.equal(zeroLead.ops.length, 1)
    assertSemiCap(zeroLead.ops[0], 40, 40, 4, -1, 0, 'rgba(255,0,0,1)')

    const zeroBoth = await drawSingle({
      x0: 40, y0: 40, x1: 168, y1: 40, hw: 4, lenPt: 128,
      arc: [0, 1, 0, 64], caps: CAP_ROUND | CAP_DASH, dutyQ8: 0,
    })
    assert.equal(zeroBoth.ops.length, 2)
    assertSemiCap(zeroBoth.ops[0], 40, 40, 4, -1, 0)
    assertSemiCap(zeroBoth.ops[1], 168, 40, 4, 1, 0)

    const zeroTrimExact = await drawSingle({
      x0: 0, y0: 0, x1: 64, y1: 0, hw: 3, lenPt: 64,
      arc: [0.25, 0.75, 0, 16], caps: CAP_ROUND | CAP_DASH, dutyQ8: 0,
    })
    assert.equal(zeroTrimExact.ops.length, 2)
    assertSemiCap(zeroTrimExact.ops[0], 16, 0, 3, -1, 0)
    assertSemiCap(zeroTrimExact.ops[1], 48, 0, 3, 1, 0)

    const zeroSkip = await drawSingle({
      x0: 0, y0: 0, x1: 100, y1: 0, hw: 3, lenPt: 100,
      arc: [0.25, 0.75, 0, 64], caps: CAP_ROUND | CAP_DASH, dutyQ8: 0,
    })
    assert.equal(zeroSkip.ops.length, 0)
    assert.equal(zeroSkip.saves, 0)

    const leadOnly = await drawSingle({
      x0: 0, y0: 0, x1: 38, y1: 0, hw: 2, lenPt: 38,
      arc: [0, 1, 0, 10], caps: CAP_ROUND | CAP_DASH, dutyQ8: 128,
    })
    assert.equal(leadOnly.ops.length, 2)
    assert.equal(leadOnly.ops[0].op, 'stroke')
    assert.equal(leadOnly.ops[0].lineCap, 'butt')
    assert.equal(leadOnly.ops[0].lineDash.length, 2)
    assertSemiCap(leadOnly.ops[1], 0, 0, 2, -1, 0)

    // 0.1875 * 40 / 10 = 0.75 (> 128/255, skip start); 0.5625 * 40 / 10 = 2.25 (<= 128/255, keep end).
    const trailOnly = await drawSingle({
      x0: 0, y0: 0, x1: 40, y1: 0, hw: 2, lenPt: 40,
      arc: [0.1875, 0.5625, 0, 10], caps: CAP_ROUND | CAP_DASH, dutyQ8: 128,
    })
    assert.equal(trailOnly.ops.length, 2)
    assert.equal(trailOnly.ops[0].lineCap, 'butt')
    assertSemiCap(trailOnly.ops[1], 22.5, 0, 2, 1, 0)

    // Bezier endpoint tangents (including ctrl === p0 and ctrl === p1 chord fallbacks).
    const bezCaps = await drawSingle({
      x0: 0, y0: 0, cx: 0, cy: 50, x1: 50, y1: 50, hw: 3, lenPt: 80,
      arc: [0, 1, 0, 16], caps: CAP_ROUND | CAP_DASH, dutyQ8: 128, kind: STROKE_KIND.bezier,
    })
    assert.equal(bezCaps.ops.length, 3)
    assert.equal(bezCaps.ops[0].lineCap, 'butt')
    assertSemiCap(bezCaps.ops[1], 0, 0, 3, 0, -1)
    assertSemiCap(bezCaps.ops[2], 50, 50, 3, 1, 0)

    for (const [cx, cy] of [[0, 0], [100, 0]]) {
      const fb = await drawSingle({
        x0: 0, y0: 0, cx, cy, x1: 100, y1: 0, hw: 2, lenPt: 100,
        arc: [0, 1, 0, 20], caps: CAP_ROUND | CAP_DASH, dutyQ8: 0, kind: STROKE_KIND.bezier,
      })
      assert.equal(fb.ops.length, 2)
      assertSemiCap(fb.ops[0], 0, 0, 2, -1, 0)
      assertSemiCap(fb.ops[1], 100, 0, 2, 1, 0)
    }

    // Arc endpoint tangents follow signed sweep; full circles omit outward endpoint caps.
    const arcPosCaps = await drawSingle({
      x0: 0, y0: 0, cx: 0, cy: Math.PI / 2, x1: 10, hw: 2, lenPt: 16,
      arc: [0, 1, 0, 8], caps: CAP_ROUND | CAP_DASH, dutyQ8: 128, kind: STROKE_KIND.arc,
    })
    assert.equal(arcPosCaps.ops.length, 3)
    assert.equal(arcPosCaps.ops[0].lineCap, 'butt')
    assertSemiCap(arcPosCaps.ops[1], 10, 0, 2, 0, -1)
    assertSemiCap(arcPosCaps.ops[2], 0, 10, 2, -1, 0)

    const arcNegCaps = await drawSingle({
      x0: 0, y0: 0, cx: 0, cy: -Math.PI / 2, x1: 10, hw: 2, lenPt: 16,
      arc: [0, 1, 0, 8], caps: CAP_ROUND | CAP_DASH, dutyQ8: 128, kind: STROKE_KIND.arc,
    })
    assert.equal(arcNegCaps.ops.length, 3)
    assert.equal(arcNegCaps.ops[0].lineCap, 'butt')
    assertSemiCap(arcNegCaps.ops[1], 10, 0, 2, 0, 1)
    assertSemiCap(arcNegCaps.ops[2], 0, -10, 2, -1, 0)

    const arcFullDash = await drawSingle({
      x0: 0, y0: 0, cx: 0, cy: 2 * Math.PI, x1: 10, hw: 2, lenPt: 64,
      arc: [0, 1, 0, 16], caps: CAP_ROUND | CAP_DASH, dutyQ8: 128, kind: STROKE_KIND.arc,
    })
    assert.equal(arcFullDash.ops.length, 1)
    assert.equal(arcFullDash.ops[0].op, 'stroke')
    assert.equal(arcFullDash.ops[0].lineCap, 'butt')

    const arcFullZero = await drawSingle({
      x0: 0, y0: 0, cx: 0, cy: 2 * Math.PI, x1: 10, hw: 2, lenPt: 64,
      arc: [0, 1, 0, 16], caps: CAP_ROUND | CAP_DASH, dutyQ8: 0, kind: STROKE_KIND.arc,
    })
    assert.equal(arcFullZero.ops.length, 0)
    assert.equal(arcFullZero.saves, 0)
  }

  // 37c. Clips, OOB indexed clips, invalid/degenerate strokes, layer split and band order.
  {
    const clipBuf = new ArrayBuffer(2 * STRIDE.clip)
    const cdv = new DataView(clipBuf)
    cdv.setFloat32(CLIP.rect, 10, true)
    cdv.setFloat32(CLIP.rect + 4, 20, true)
    cdv.setFloat32(CLIP.rect + 8, 30, true)
    cdv.setFloat32(CLIP.rect + 12, 40, true)
    cdv.setFloat32(STRIDE.clip + CLIP.rect, 5, true)
    cdv.setFloat32(STRIDE.clip + CLIP.rect + 4, 6, true)
    cdv.setFloat32(STRIDE.clip + CLIP.rect + 8, 70, true)
    cdv.setFloat32(STRIDE.clip + CLIP.rect + 12, 80, true)
    for (let i = 0; i < 4; i++) cdv.setFloat32(STRIDE.clip + CLIP.radii + i * 4, 4, true)
    const clips = new Uint8Array(clipBuf)

    const buf = new ArrayBuffer(4 * STRIDE.stroke)
    writeStroke(buf, 0, { x0: 1, x1: 11, clipIx: 0 })
    writeStroke(buf, 1, { x0: 2, x1: 12, clipIx: 2 })
    writeStroke(buf, 2, { x0: 3, x1: 13, clipIx: 1 })
    writeStroke(buf, 3, { x0: 4, x1: 14, clipIx: NO_CLIP })
    const rec = makeStrokeCtx()
    await drawStrokes(rec.ctx, mkStrokeFrame(buf, clips, 2), 200, 200, 1)
    assert.deepEqual(strokeXs(rec), [1, 3, 4])
    assert.equal(rec.clips.length, 2)
    assert.deepEqual(rec.clips[0], { kind: 'rect', rect: [10, 20, 30, 40], radii: null })
    assert.deepEqual(rec.clips[1], { kind: 'roundRect', rect: [5, 6, 70, 80], radii: [4, 4, 4, 4] })

    const noClips = makeStrokeCtx()
    await drawStrokes(noClips.ctx, mkStrokeFrame(buf, null, 0), 200, 200, 1)
    assert.deepEqual(strokeXs(noClips), [4])
    assert.deepEqual(noClips.clips, [])
  }
  {
    const buf = new ArrayBuffer(10 * STRIDE.stroke)
    writeStroke(buf, 0, { hw: 0 })
    writeStroke(buf, 1, { hw: -2 })
    writeStroke(buf, 2, { x0: NaN })
    writeStroke(buf, 3, { x1: Infinity, cx: 0 })
    writeStroke(buf, 4, { arc: [0.5, 0.5, 0, 1] })
    writeStroke(buf, 5, { arc: [0.6, 0.4, 0, 1] })
    writeStroke(buf, 6, { kind: 3 })
    writeStroke(buf, 7, { ink: [0, 0, 0, 0] })
    writeStroke(buf, 8, { kind: STROKE_KIND.arc, cx: -1, cy: 1, x1: -5 })
    writeStroke(buf, 9, { arc: [NaN, 1, 0, 1] })
    const rec = makeStrokeCtx()
    await drawStrokes(rec.ctx, mkStrokeFrame(buf), 100, 100, 1)
    assert.equal(rec.ops.length, 0)
    assert.deepEqual(rec.clears, [[0, 0, 100, 100]])
  }
  {
    const buf = new ArrayBuffer(4 * STRIDE.stroke)
    writeStroke(buf, 0, { x0: 20, x1: 30, caps: BAND(1) })
    writeStroke(buf, 1, { x0: 10, x1: 20, caps: BAND(0) })
    writeStroke(buf, 2, { x0: 40, x1: 50, caps: BAND(1, true) })
    writeStroke(buf, 3, { x0: 30, x1: 40, caps: BAND(0, true) })
    const frame = mkStrokeFrame(buf)

    const all = makeStrokeCtx()
    await drawStrokes(all.ctx, frame, 100, 100, 1, 'all')
    assert.deepEqual(strokeXs(all), [10, 20, 30, 40])
    const base = makeStrokeCtx()
    await drawStrokes(base.ctx, frame, 100, 100, 1, 'base')
    assert.deepEqual(strokeXs(base), [10, 20])
    const ov = makeStrokeCtx()
    await drawStrokes(ov.ctx, frame, 100, 100, 1, 'overlay')
    assert.deepEqual(strokeXs(ov), [30, 40])

    // Empty requested layer skips drawing and save/restore even when the other layer is unsorted.
    const ovOnlyBuf = new ArrayBuffer(2 * STRIDE.stroke)
    writeStroke(ovOnlyBuf, 0, { x0: 20, x1: 30, caps: BAND(2, true) })
    writeStroke(ovOnlyBuf, 1, { x0: 10, x1: 20, caps: BAND(0, true) })
    const emptyBase = makeStrokeCtx()
    await drawStrokes(emptyBase.ctx, mkStrokeFrame(ovOnlyBuf), 100, 100, 1, 'base')
    assert.equal(emptyBase.ops.length, 0)
    assert.equal(emptyBase.saves, 0)
    assert.deepEqual(emptyBase.clears, [[0, 0, 100, 100]])
  }
  {
    // All-zero [0, 0, 0, 0] clip slot clips nothing (even with non-zero radii); zero-area non-zero rect clips empty.
    const clipBuf = new ArrayBuffer(2 * STRIDE.clip)
    writeClip(clipBuf, 0, [0, 0, 0, 0], [8, 8, 8, 8])
    writeClip(clipBuf, 1, [0, 0, 0, 10])
    const clips = new Uint8Array(clipBuf)
    const buf = new ArrayBuffer(2 * STRIDE.stroke)
    writeStroke(buf, 0, { x0: 1, x1: 11, clipIx: 0 })
    writeStroke(buf, 1, { x0: 2, x1: 12, clipIx: 1 })
    const rec = makeStrokeCtx()
    await drawStrokes(rec.ctx, mkStrokeFrame(buf, clips, 2), 100, 100, 1)
    assert.deepEqual(strokeXs(rec), [1, 2])
    assert.deepEqual(rec.clips, [{ kind: 'rect', rect: [-1, -1, 0, 0], radii: null }])
  }
  {
    // Non-zero byteOffset views (unaligned Uint8Array and aligned Uint32Array) for strokes and clips.
    const clipOff = 5
    const rawClips = new ArrayBuffer(clipOff + STRIDE.clip + 7)
    new Uint8Array(rawClips).fill(0xaa)
    writeClip(rawClips, 0, [3, 4, 50, 60], [0, 0, 0, 0], clipOff)
    const clipView = new Uint8Array(rawClips, clipOff, STRIDE.clip)

    const sOff = 3
    const rawStrokes = new ArrayBuffer(sOff + 3 * STRIDE.stroke + 11)
    new Uint8Array(rawStrokes).fill(0xff)
    writeStroke(rawStrokes, 0, { x0: 30, x1: 40, caps: BAND(2), clipIx: 0 }, sOff)
    writeStroke(rawStrokes, 1, { x0: 99, x1: 109, caps: BAND(1), clipIx: 1 }, sOff)
    writeStroke(rawStrokes, 2, { x0: 10, x1: 20, caps: BAND(0), clipIx: NO_CLIP }, sOff)
    const unaligned = makeStrokeCtx()
    await drawStrokes(unaligned.ctx, {
      strokes: new Uint8Array(rawStrokes, sOff, 3 * STRIDE.stroke),
      strokeCount: 3, clips: clipView, clipCount: 1,
    }, 200, 100, 1)
    assert.deepEqual(strokeXs(unaligned), [10, 30])
    assert.deepEqual(unaligned.clips, [{ kind: 'rect', rect: [3, 4, 50, 60], radii: null }])

    const aOff = 16
    const rawAligned = new ArrayBuffer(aOff + 2 * STRIDE.stroke + 8)
    new Uint8Array(rawAligned).fill(0xee)
    writeStroke(rawAligned, 0, { x0: 5, x1: 15, caps: BAND(0), clipIx: 0 }, aOff)
    writeStroke(rawAligned, 1, { x0: 25, x1: 35, caps: BAND(0, true), clipIx: NO_CLIP }, aOff)
    const aligned = makeStrokeCtx()
    await drawStrokes(aligned.ctx, {
      strokes: new Uint32Array(rawAligned, aOff, (2 * STRIDE.stroke) / 4),
      strokeCount: 2, clips: clipView, clipCount: 1,
    }, 200, 100, 1)
    assert.deepEqual(strokeXs(aligned), [5, 25])
    assert.deepEqual(aligned.clips, [{ kind: 'rect', rect: [3, 4, 50, 60], radii: null }])
  }
  {
    // Dirty caller 2D paint state is reset for stroked bodies, filled caps, and discs, then restored.
    const dirtyStrokeCtx = ctx => {
      dirtyPaintState(ctx)
      ctx.lineDashOffset = 9
      ctx.lineCap = 'square'
      ctx.lineJoin = 'bevel'
      ctx.lineWidth = 13
      ctx.strokeStyle = '#123456'
      ctx.fillStyle = '#654321'
    }
    const assertRestoredStrokeCtx = ctx => {
      assertRestoredPaint(ctx)
      assert.equal(ctx.lineDashOffset, 9)
      assert.equal(ctx.lineCap, 'square')
      assert.equal(ctx.lineJoin, 'bevel')
      assert.equal(ctx.lineWidth, 13)
      assert.equal(ctx.strokeStyle, '#123456')
      assert.equal(ctx.fillStyle, '#654321')
    }
    const buf = new ArrayBuffer(STRIDE.stroke)
    writeStroke(buf, 0, { x0: 0, y0: 0, x1: 20, y1: 0, hw: 2, ink: [0, 1, 0, 1] })
    const solid = makeStrokeCtx()
    dirtyStrokeCtx(solid.ctx)
    await drawStrokes(solid.ctx, mkStrokeFrame(buf), 100, 100, 1)
    assert.equal(solid.ops.length, 1)
    assertResetPaint(solid.ops[0])
    assert.equal(solid.ops[0].lineDashOffset, 0)
    assert.equal(solid.ops[0].lineCap, 'butt')
    assert.equal(solid.ops[0].lineJoin, 'round')
    assert.equal(solid.ops[0].lineWidth, 4)
    assert.equal(solid.ops[0].strokeStyle, 'rgba(0,255,0,1)')
    assertRestoredStrokeCtx(solid.ctx)

    writeStroke(buf, 0, {
      x0: 0, y0: 0, x1: 38, y1: 0, hw: 2, lenPt: 38,
      arc: [0, 1, 0, 10], ink: [0, 0, 1, 1], caps: CAP_ROUND | CAP_DASH, dutyQ8: 128,
    })
    const capped = makeStrokeCtx()
    dirtyStrokeCtx(capped.ctx)
    await drawStrokes(capped.ctx, mkStrokeFrame(buf), 100, 100, 1)
    assert.equal(capped.ops.length, 2)
    assert.equal(capped.ops[0].globalAlpha, 1)
    assert.equal(capped.ops[0].globalCompositeOperation, 'source-over')
    assert.equal(capped.ops[0].shadowBlur, 0)
    assert.equal(capped.ops[0].filter, 'none')
    assert.equal(capped.ops[0].lineDashOffset, 0)
    assert.equal(capped.ops[0].lineCap, 'butt')
    assert.equal(capped.ops[1].op, 'fill')
    assert.equal(capped.ops[1].fillStyle, 'rgba(0,0,255,1)')
    assert.equal(capped.ops[1].globalAlpha, 1)
    assert.equal(capped.ops[1].shadowBlur, 0)
    assert.equal(capped.ops[1].filter, 'none')
    assertRestoredStrokeCtx(capped.ctx)

    writeStroke(buf, 0, { x0: 10, y0: 10, x1: 10, y1: 10, hw: 3, ink: [1, 0, 0, 1] })
    const disc = makeStrokeCtx()
    dirtyStrokeCtx(disc.ctx)
    await drawStrokes(disc.ctx, mkStrokeFrame(buf), 100, 100, 1)
    assert.equal(disc.ops.length, 1)
    assertResetPaint(disc.ops[0])
    assert.equal(disc.ops[0].lineDashOffset, 0)
    assert.equal(disc.ops[0].fillStyle, 'rgba(255,0,0,1)')
    assertRestoredStrokeCtx(disc.ctx)
  }

  // 37d. renderer() Canvas 2D ordering, interleaving, and stroke-only overlay dirty clearing.
  {
    const origGpu = Object.getOwnPropertyDescriptor(globalThis.navigator ?? {}, 'gpu')
    const origWarn = console.warn
    console.warn = () => {}
    Object.defineProperty(globalThis.navigator, 'gpu', { configurable: true, value: undefined })
    try {
      // Non-interleaved multi-band quad+stroke ordering: quad b0 -> stroke b0 -> quad b1 -> stroke b1.
      {
        const qbuf = new ArrayBuffer(2 * STRIDE.quad)
        writeQuad(qbuf, 0, { rect: [20, 0, 10, 10], flags: 1 << QUAD_OVERLAY_BAND_SHIFT })
        writeQuad(qbuf, 1, { rect: [10, 0, 10, 10], flags: 0 })
        const sbuf = new ArrayBuffer(2 * STRIDE.stroke)
        writeStroke(sbuf, 0, { x0: 200, x1: 210, caps: 1 << QUAD_OVERLAY_BAND_SHIFT })
        writeStroke(sbuf, 1, { x0: 100, x1: 110, caps: 0 })
        const rec = makeStrokeCtx()
        const [, draw] = await renderer(mk2dCanvas(rec.ctx), () => {})
        const frame = {
          quads: new Uint8Array(qbuf), count: 2,
          strokes: new Uint8Array(sbuf), strokeCount: 2,
          clips: null, clipCount: 0,
        }
        draw(frame, 300, 100, 1)
        assert.deepEqual(rec.ops.map(o => o.op === 'fill' ? ['fill', o.x] : ['stroke', o.cmds[0][1]]), [
          ['fill', 10], ['stroke', 100], ['fill', 20], ['stroke', 200],
        ])
        assert.equal(rec.clears.length, 1)
      }
      // Interleaved with text runs: quad b0 -> stroke b0 -> text b0 -> stroke b1 -> text b1 (0 quads in b1).
      {
        const qbuf = new ArrayBuffer(STRIDE.quad)
        writeQuad(qbuf, 0, { rect: [10, 0, 10, 10], flags: 0 })
        const sbuf = new ArrayBuffer(2 * STRIDE.stroke)
        writeStroke(sbuf, 0, { x0: 100, x1: 110, caps: 0 })
        writeStroke(sbuf, 1, { x0: 200, x1: 210, caps: 1 << QUAD_OVERLAY_BAND_SHIFT })
        const back = makeStrokeCtx()
        const ink = makeStrokeCtx()
        const [, draw] = await renderer(mk2dCanvas(back.ctx), () => {})
        const frame = {
          quads: new Uint8Array(qbuf), count: 1,
          strokes: new Uint8Array(sbuf), strokeCount: 2,
          runs: [mkRun('A', 0, 0, 20, 12, 0), mkRun('B', 0, 0, 20, 12, 1)],
          clips: null, clipCount: 0,
        }
        const interleaved = draw(frame, 300, 100, 1, { baseInk: ink.ctx, showShapes: true, showLabels: true })
        assert.equal(interleaved, true)
        assert.equal(ink.clears.length, 1)
        assert.deepEqual(ink.ops.map(o => o.op), ['fill', 'stroke', 'text', 'stroke', 'text'])
        assert.equal(ink.ops[1].cmds[0][1], 100)
        assert.equal(ink.ops[2].text, 'A')
        assert.equal(ink.ops[3].cmds[0][1], 200)
        assert.equal(ink.ops[4].text, 'B')
      }
      // Stroke-only overlay sets overlayDirty and clears on the next stroke-free frame, then stays clean.
      {
        const sbuf = new ArrayBuffer(STRIDE.stroke)
        writeStroke(sbuf, 0, { x0: 50, x1: 60, caps: QUAD_OVERLAY })
        const base = makeStrokeCtx()
        const ov = makeStrokeCtx()
        const [, draw] = await renderer(mk2dCanvas(base.ctx), () => {}, mk2dCanvas(ov.ctx))
        const ovFrame = {
          quads: new Uint8Array(0), count: 0,
          strokes: new Uint8Array(sbuf), strokeCount: 1,
          clips: null, clipCount: 0,
        }
        const emptyFrame = {
          quads: new Uint8Array(0), count: 0,
          strokes: new Uint8Array(0), strokeCount: 0,
          clips: null, clipCount: 0,
        }
        draw(ovFrame, 100, 100, 1)
        assert.deepEqual([base.clears.length, ov.clears.length, ov.ops.length], [1, 1, 1])
        draw(emptyFrame, 100, 100, 1)
        assert.deepEqual([base.clears.length, ov.clears.length, ov.ops.length], [2, 2, 1])
        draw(emptyFrame, 100, 100, 1)
        assert.deepEqual([base.clears.length, ov.clears.length, ov.ops.length], [3, 2, 1])
      }
      // Multi-band drawShapes2dLayer reuses buckets without per-band full-plane rescans.
      {
        const n = 32
        const qbuf = new ArrayBuffer(n * STRIDE.quad)
        const sbuf = new ArrayBuffer(n * STRIDE.stroke)
        for (let i = 0; i < n; i++) {
          const b = n - 1 - i
          writeQuad(qbuf, i, { rect: [b, 0, 5, 5], flags: BAND(b) })
          writeStroke(sbuf, i, { x0: 100 + b, x1: 105 + b, caps: BAND(b) })
        }
        const rec = makeStrokeCtx()
        const [, draw] = await renderer(mk2dCanvas(rec.ctx), () => {})
        const origGetU32 = DataView.prototype.getUint32
        let u32Reads = 0
        DataView.prototype.getUint32 = function (...args) {
          u32Reads++
          return origGetU32.apply(this, args)
        }
        try {
          draw({
            quads: new Uint8Array(qbuf), count: n,
            strokes: new Uint8Array(sbuf), strokeCount: n,
            clips: null, clipCount: 0,
          }, 300, 100, 1)
        } finally {
          DataView.prototype.getUint32 = origGetU32
        }
        const expected = []
        for (let b = 0; b < n; b++) expected.push(['fill', b], ['stroke', 100 + b])
        assert.deepEqual(rec.ops.map(o => o.op === 'fill' ? ['fill', o.x] : ['stroke', o.cmds[0][1]]), expected)
        assert.equal(rec.transforms.length, 1)
        assert.equal(rec.clears.length, 1)
        // Linear pass (scan + bucket + draw) stays well below O(n^2) per-band rescans (> 2048).
        assert.ok(u32Reads < n * 16, `expected linear getUint32 reads, got ${u32Reads}`)
      }
      // Empty-layer short-circuit (including all-OOB strokes) and direct single/mixed-plane paths.
      {
        const n = 8
        const oobBuf = new ArrayBuffer(n * STRIDE.stroke)
        for (let i = 0; i < n; i++) writeStroke(oobBuf, i, { x0: i, clipIx: 0, caps: BAND(n - 1 - i) })
        const rec = makeStrokeCtx()
        const [, draw] = await renderer(mk2dCanvas(rec.ctx), () => {})
        const origGetU32 = DataView.prototype.getUint32
        let u32Reads = 0
        DataView.prototype.getUint32 = function (...args) {
          u32Reads++
          return origGetU32.apply(this, args)
        }
        try {
          draw({
            quads: new Uint8Array(0), count: 0,
            strokes: new Uint8Array(oobBuf), strokeCount: n,
            clips: null, clipCount: 0,
          }, 100, 100, 1)
        } finally {
          DataView.prototype.getUint32 = origGetU32
        }
        assert.equal(rec.ops.length, 0)
        assert.equal(rec.saves, 0)
        assert.equal(rec.transforms.length, 1)
        assert.equal(rec.clears.length, 1)
        assert.equal(u32Reads, n)

        // Dual-canvas with empty base and unsorted overlay-only strokes short-circuits base.
        const ovBuf = new ArrayBuffer(3 * STRIDE.stroke)
        writeStroke(ovBuf, 0, { x0: 30, x1: 40, caps: BAND(2, true) })
        writeStroke(ovBuf, 1, { x0: 10, x1: 20, caps: BAND(0, true) })
        writeStroke(ovBuf, 2, { x0: 20, x1: 30, caps: BAND(1, true) })
        const base = makeStrokeCtx()
        const ov = makeStrokeCtx()
        const [, drawDual] = await renderer(mk2dCanvas(base.ctx), () => {}, mk2dCanvas(ov.ctx))
        drawDual({
          quads: new Uint8Array(0), count: 0,
          strokes: new Uint8Array(ovBuf), strokeCount: 3,
          clips: null, clipCount: 0,
        }, 100, 100, 1)
        assert.deepEqual([base.transforms.length, base.clears.length, base.saves, base.ops.length], [1, 1, 0, 0])
        assert.deepEqual([ov.transforms.length, ov.clears.length], [1, 1])
        assert.deepEqual(strokeXs(ov), [10, 20, 30])

        // Direct (already ordered) base + overlay quads and strokes across bands with non-zero byteOffset.
        const qbuf = new ArrayBuffer(2 * STRIDE.quad)
        writeQuad(qbuf, 0, { rect: [1, 0, 5, 5], flags: BAND(0) })
        writeQuad(qbuf, 1, { rect: [2, 0, 5, 5], flags: BAND(1, true) })
        const sOff = 9
        const rawS = new ArrayBuffer(sOff + 3 * STRIDE.stroke + 5)
        new Uint8Array(rawS).fill(0x77)
        writeStroke(rawS, 0, { x0: 11, x1: 16, caps: BAND(0) }, sOff)
        writeStroke(rawS, 1, { x0: 21, x1: 26, caps: BAND(0, true) }, sOff)
        writeStroke(rawS, 2, { x0: 22, x1: 27, caps: BAND(1, true) }, sOff)
        const dirRec = makeStrokeCtx()
        const [, drawDir] = await renderer(mk2dCanvas(dirRec.ctx), () => {})
        drawDir({
          quads: new Uint8Array(qbuf), count: 2,
          strokes: new Uint8Array(rawS, sOff, 3 * STRIDE.stroke), strokeCount: 3,
          clips: null, clipCount: 0,
        }, 100, 100, 1)
        assert.deepEqual(dirRec.ops.map(o => o.op === 'fill' ? ['fill', o.x] : ['stroke', o.cmds[0][1]]), [
          ['fill', 1], ['stroke', 11], ['stroke', 21], ['fill', 2], ['stroke', 22],
        ])
      }
      // Single-canvas crossLayer (unmasked): only base text (band 0) and overlay stroke (band 0).
      {
        const sbuf = new ArrayBuffer(STRIDE.stroke)
        writeStroke(sbuf, 0, { x0: 60, x1: 70, caps: BAND(0, true) })
        const back = makeStrokeCtx()
        const ink = makeStrokeCtx()
        const [, draw] = await renderer(mk2dCanvas(back.ctx), () => {})
        const baseFrame = {
          quads: new Uint8Array(0), count: 0,
          strokes: new Uint8Array(sbuf), strokeCount: 1,
          clips: null, clipCount: 0,
        }
        const targets = { baseInk: ink.ctx, showShapes: true, showLabels: true }
        // Prime baseDirty without base text so the cross-layer draw clears the backing canvas.
        assert.equal(draw({ ...baseFrame, runs: [] }, 200, 100, 1, targets), false)
        assert.deepEqual(strokeXs(back), [60])
        assert.equal(ink.ops.length, 0)
        back.ops.length = 0
        back.clears.length = 0
        ink.ops.length = 0
        ink.clears.length = 0
        const crossed = draw({
          ...baseFrame,
          runs: [mkRun('base0', 0, 0, 20, 12, 0, false)],
        }, 200, 100, 1, targets)
        assert.equal(crossed, true)
        assert.deepEqual(back.clears, [[0, 0, 200, 100]])
        assert.equal(back.ops.length, 0)
        assert.deepEqual(ink.clears, [[0, 0, 200, 100]])
        assert.deepEqual(
          ink.ops.map(o => o.op === 'text' ? ['text', o.text] : o.op === 'stroke' ? ['stroke', o.cmds[0][1]] : [o.op, o.x]),
          [['text', 'base0'], ['stroke', 60]],
        )
      }
      // Single-canvas crossLayer: base stroke + base text under overlay quad/stroke/text across bands.
      {
        const qbuf = new ArrayBuffer(STRIDE.quad)
        writeQuad(qbuf, 0, { rect: [50, 0, 10, 10], flags: BAND(0, true) })
        const sbuf = new ArrayBuffer(3 * STRIDE.stroke)
        writeStroke(sbuf, 0, { x0: 10, x1: 20, caps: BAND(0) })
        writeStroke(sbuf, 1, { x0: 60, x1: 70, caps: BAND(0, true) })
        writeStroke(sbuf, 2, { x0: 80, x1: 90, caps: BAND(1, true) })
        const back = makeStrokeCtx()
        const ink = makeStrokeCtx()
        const [, draw] = await renderer(mk2dCanvas(back.ctx), () => {})
        const crossed = draw({
          quads: new Uint8Array(qbuf), count: 1,
          strokes: new Uint8Array(sbuf), strokeCount: 3,
          runs: [
            mkRun('base0', 0, 0, 20, 12, 0, false),
            mkRun('ov0', 0, 0, 20, 12, 0, true),
            mkRun('ov1', 0, 0, 20, 12, 1, true),
          ],
          clips: null, clipCount: 0,
        }, 200, 100, 1, { baseInk: ink.ctx, showShapes: true, showLabels: true })
        assert.equal(crossed, true)
        assert.equal(back.ops.length, 0)
        assert.deepEqual(ink.ops.map(o => o.op === 'text' ? o.text : o.op === 'fill' ? `q:${o.x}` : `s:${o.cmds[0][1]}`), [
          's:10', 'base0', 'q:50', 's:60', 'ov0', 's:80', 'ov1',
        ])
      }
      // Dual-canvas overlay interleave (overlay stroke b1 over overlay text b0) and showShapes === false.
      {
        const sbuf = new ArrayBuffer(3 * STRIDE.stroke)
        writeStroke(sbuf, 0, { x0: 10, x1: 20, caps: BAND(0) })
        writeStroke(sbuf, 1, { x0: 30, x1: 40, caps: BAND(1, true) })
        writeStroke(sbuf, 2, { x0: 20, x1: 30, caps: BAND(0, true) })
        const qbuf = new ArrayBuffer(STRIDE.quad)
        writeQuad(qbuf, 0, { rect: [5, 0, 10, 10], flags: BAND(0, true) })
        const frame = {
          quads: new Uint8Array(qbuf), count: 1,
          strokes: new Uint8Array(sbuf), strokeCount: 3,
          runs: [
            mkRun('base0', 0, 0, 20, 12, 0, false),
            mkRun('ov0', 0, 0, 20, 12, 0, true),
            mkRun('ov1', 0, 0, 20, 12, 1, true),
          ],
          clips: null, clipCount: 0,
        }
        const base = makeStrokeCtx()
        const ov = makeStrokeCtx()
        const baseInk = makeStrokeCtx()
        const ovInk = makeStrokeCtx()
        const [, draw] = await renderer(mk2dCanvas(base.ctx), () => {}, mk2dCanvas(ov.ctx))
        // showShapes === false keeps strokes alongside quads on the hidden shape canvases, off ink.
        const hidden = draw(frame, 200, 100, 1, {
          baseInk: baseInk.ctx, overlayInk: ovInk.ctx, showShapes: false, showLabels: true,
        })
        assert.equal(hidden, true)
        assert.deepEqual(strokeXs(base), [10])
        assert.deepEqual(ov.ops.map(o => o.op === 'fill' ? `q:${o.x}` : `s:${o.cmds[0][1]}`), ['q:5', 's:20', 's:30'])
        assert.deepEqual(baseInk.ops.map(o => [o.op, o.text]), [['text', 'base0']])
        assert.deepEqual(ovInk.ops.map(o => [o.op, o.text]), [['text', 'ov0'], ['text', 'ov1']])

        // Flipping showShapes back to true clears the dirty overlay canvas and interleaves onto ovInk.
        base.ops.length = 0
        ov.ops.length = 0
        baseInk.ops.length = 0
        ovInk.ops.length = 0
        const prevOvClears = ov.clears.length
        const shown = draw(frame, 200, 100, 1, {
          baseInk: baseInk.ctx, overlayInk: ovInk.ctx, showShapes: true, showLabels: true,
        })
        assert.equal(shown, true)
        assert.deepEqual(strokeXs(base), [10])
        assert.deepEqual(baseInk.ops.map(o => [o.op, o.text]), [['text', 'base0']])
        assert.equal(ov.clears.length, prevOvClears + 1)
        assert.equal(ov.ops.length, 0)
        assert.deepEqual(ovInk.ops.map(o => o.op === 'text' ? o.text : o.op === 'fill' ? `q:${o.x}` : `s:${o.cmds[0][1]}`), [
          'q:5', 's:20', 'ov0', 's:30', 'ov1',
        ])
      }
      // Single-canvas showShapes === false also keeps interleaved strokes off baseInk, then clears back on restore.
      {
        const sbuf = new ArrayBuffer(STRIDE.stroke)
        writeStroke(sbuf, 0, { x0: 40, x1: 50, caps: BAND(1) })
        const frame = {
          quads: new Uint8Array(0), count: 0,
          strokes: new Uint8Array(sbuf), strokeCount: 1,
          runs: [mkRun('A', 0, 0, 20, 12, 0)],
          clips: null, clipCount: 0,
        }
        const back = makeStrokeCtx()
        const ink = makeStrokeCtx()
        const [, draw] = await renderer(mk2dCanvas(back.ctx), () => {})
        assert.equal(draw(frame, 100, 100, 1, { baseInk: ink.ctx, showShapes: false, showLabels: true }), true)
        assert.deepEqual(strokeXs(back), [40])
        assert.deepEqual(ink.ops.map(o => [o.op, o.text]), [['text', 'A']])
        back.ops.length = 0
        ink.ops.length = 0
        const prevClears = back.clears.length
        assert.equal(draw(frame, 100, 100, 1, { baseInk: ink.ctx, showShapes: true, showLabels: true }), true)
        assert.equal(back.clears.length, prevClears + 1)
        assert.equal(back.ops.length, 0)
        assert.deepEqual(ink.ops.map(o => o.op === 'text' ? o.text : `s:${o.cmds[0][1]}`), ['A', 's:40'])
      }
    } finally {
      if (origGpu) Object.defineProperty(globalThis.navigator, 'gpu', origGpu)
      else delete globalThis.navigator.gpu
      console.warn = origWarn
    }
  }

  // 37e. WebGPU strokes: lazy buffers, direct/staged upload, ordering, interleaving, growth, destroy.
  await withGpuTextureUsage(async () => {
    const origGpu = Object.getOwnPropertyDescriptor(globalThis.navigator ?? {}, 'gpu')
    const origFetch = globalThis.fetch
    const origUsage = globalThis.GPUBufferUsage
    const origWarn = console.warn
    console.warn = () => {}
    globalThis.GPUBufferUsage = { UNIFORM: 1, STORAGE: 2, COPY_DST: 4 }
    globalThis.fetch = async () => ({ ok: true, async text() { return '' } })

    const makeStrokeMockGpu = () => {
      const buffers = []
      const bindGroups = []
      const writes = []
      const submits = []
      const pipelines = []
      let baseTex = 0, ovTex = 0
      const device = {
        createShaderModule() { return { kind: 'shader' } },
        async createRenderPipelineAsync(desc) {
          const pipe = {
            kind: 'pipe',
            entry: desc.vertex?.entryPoint,
            frag: desc.fragment?.entryPoint,
            getBindGroupLayout(i) { return { pipeline: pipe.entry, index: i } },
          }
          pipelines.push(pipe)
          return pipe
        },
        createBuffer({ size, usage }) {
          const b = { id: buffers.length, size, usage, destroyed: 0, destroy() { this.destroyed++ } }
          buffers.push(b)
          return b
        },
        createTexture() { return { createView() { return 'offscreen' }, destroy() {} } },
        createBindGroup(desc) {
          const g = { id: bindGroups.length, desc }
          bindGroups.push(desc)
          return g
        },
        createCommandEncoder() {
          const passes = []
          return {
            beginRenderPass(desc) {
              const pass = {
                view: desc.colorAttachments[0].view,
                loadOp: desc.colorAttachments[0].loadOp,
                draws: [],
                events: [],
                ended: false,
                pipeline: null,
                bindGroup: null,
                setPipeline(p) { pass.pipeline = p },
                setBindGroup(slot, g) { pass.bindGroup = [slot, g?.id] },
                draw(v, inst, fv, fi) {
                  pass.draws.push([v, inst, fv, fi])
                  pass.events.push({ entry: pass.pipeline?.entry, group: pass.bindGroup?.[1], args: [v, inst, fv, fi] })
                },
                end() { pass.ended = true },
              }
              passes.push(pass)
              return pass
            },
            finish() { return { passes } },
          }
        },
        queue: {
          writeBuffer(buffer, dstOff, src, srcOff = 0, size = src.byteLength - srcOff) {
            const copy = new Uint8Array(src, srcOff, size).slice()
            writes.push({ bufferId: buffer.id, dstOff, src, srcOff, size, copy })
          },
          submit(cmds) { submits.push(cmds) },
        },
        destroy() {},
        lost: new Promise(() => {}),
      }
      const makeCanvas = tag => ({
        width: 100, height: 100,
        getContext(kind) {
          assert.equal(kind, 'webgpu')
          return {
            configure() {},
            unconfigure() {},
            getCurrentTexture() {
              const n = tag === 'base' ? ++baseTex : ++ovTex
              return { createView() { return `${tag}#${n}` } }
            },
          }
        },
      })
      return {
        buffers, bindGroups, writes, submits, pipelines,
        getOvTex: () => ovTex,
        makeCanvas,
        gpu: {
          async requestAdapter() { return { async requestDevice() { return device } } },
          getPreferredCanvasFormat() { return 'bgra8unorm' },
        },
      }
    }
    const mkStrokes = specs => {
      const buf = new ArrayBuffer(specs.length * STRIDE.stroke)
      specs.forEach((spec, i) => writeStroke(buf, i, spec))
      return new Uint8Array(buf)
    }
    const mkQuads = specs => {
      const buf = new ArrayBuffer(specs.length * STRIDE.quad)
      specs.forEach(([x, flags], i) => writeQuad(buf, i, { rect: [x, 0, 10, 10], flags }))
      return new Uint8Array(buf)
    }
    const readXs = (write, stride) => {
      const n = write.size / stride
      const dv = new DataView(write.copy.buffer)
      return Array.from({ length: n }, (_, i) => dv.getFloat32(i * stride, true))
    }
    const bindingList = desc => desc.entries.map(e => e.binding).sort((a, b) => a - b)
    const resourceBuffer = (desc, binding) => desc.entries.find(e => e.binding === binding).resource.buffer
    const emptyFrame = (extra = {}) => ({
      quads: new Uint8Array(0), count: 0,
      strokes: new Uint8Array(0), strokeCount: 0,
      clips: new Uint8Array(0), clipCount: 0,
      ...extra,
    })
    const useGpu = env => Object.defineProperty(globalThis.navigator, 'gpu', { configurable: true, value: env.gpu })

    try {
      // Stroke-free frames create no stroke buffers or bind groups.
      {
        const env = makeStrokeMockGpu()
        useGpu(env)
        const [kind, draw, destroy] = await renderer(env.makeCanvas('base'), () => assert.fail('unexpected fail'), env.makeCanvas('ov'))
        assert.equal(kind, 'WebGPU')
        assert.deepEqual(env.pipelines.map(p => [p.entry, p.frag]), [
          ['quad_vs', 'quad_fs'], ['stroke_vs', 'stroke_fs'], ['present_vs', 'present_fs'],
        ])
        assert.equal(env.buffers.length, 4)
        assert.equal(env.bindGroups.length, 1)
        assert.deepEqual(bindingList(env.bindGroups[0]), [0, 1, 3, 9])
        draw({
          quads: mkQuads([[10, 0]]), count: 1,
          strokes: new Uint8Array(0), strokeCount: 0,
          clips: new Uint8Array(0), clipCount: 0,
        }, 100, 100, 1)
        assert.equal(env.buffers.length, 4)
        assert.equal(env.bindGroups.length, 2)
        assert.equal(env.bindGroups[1].layout.pipeline, 'present_vs')
        assert.deepEqual(env.submits[0][0].passes[0].draws, [[6, 1, 0, 0]])
        assert.equal(env.submits[0][0].passes[0].events[0].entry, 'quad_vs')
        destroy()
      }

      // First stroke frame allocates strokeStorage lazily and matches shaders.wgsl.inc auto layouts.
      {
        const env = makeStrokeMockGpu()
        useGpu(env)
        const base = Object.assign(env.makeCanvas('base'), { width: 125, height: 27 })
        const ov = Object.assign(env.makeCanvas('ov'), { width: 125, height: 27 })
        const [kind, draw, destroy] = await renderer(base, () => assert.fail('unexpected fail'), ov)
        assert.equal(kind, 'WebGPU')
        const strokes = mkStrokes([{ x0: 11, kind: STROKE_KIND.line }])
        draw(emptyFrame({ strokes, strokeCount: 1 }), 81, 17, 1.5)
        assert.equal(env.buffers.length, 5)
        assert.equal(env.buffers[4].size, 64 * STRIDE.stroke)
        assert.equal(env.buffers[4].usage & 2, 2)
        assert.equal(env.bindGroups.length, 3)
        const sgroup = env.bindGroups[1]
        assert.equal(sgroup.layout.pipeline, 'stroke_vs')
        assert.deepEqual(bindingList(sgroup), [0, 3, 4, 9])
        assert.equal(sgroup.entries.some(e => e.binding === 1), false)
        const { readFile } = await import('node:fs/promises')
        const wgsl = (await readFile(new URL('../../linux/shaders.wgsl.inc', import.meta.url), 'utf8')).replace(/\/\*[\s\S]*?\*\/|\/\/.*/g, '')
        const g0 = new Map([...wgsl.matchAll(/@group\(0\)\s*@binding\((\d+)\)\s*var(?:<[^>]+>)?\s+(\w+)\s*:/g)].map(m => [m[2], Number(m[1])]))
        const fns = new Map()
        for (const m of wgsl.matchAll(/\bfn\s+(\w+)\s*\(/g)) {
          let i = m.index + m[0].length, pd = 1
          while (i < wgsl.length && pd > 0) { if (wgsl[i] === '(') pd++; else if (wgsl[i] === ')') pd--; i++ }
          const open = wgsl.indexOf('{', i)
          assert.ok(open >= 0, `missing body for ${m[1]}`)
          let j = open + 1, bd = 1
          while (j < wgsl.length && bd > 0) { if (wgsl[j] === '{') bd++; else if (wgsl[j] === '}') bd--; j++ }
          fns.set(m[1], wgsl.slice(open + 1, j - 1))
        }
        const usedBindings = roots => {
          const seen = new Set(roots), q = [...roots], out = new Set()
          while (q.length) {
            const name = q.pop()
            assert.ok(fns.has(name), `missing WGSL fn ${name}`)
            for (const [, id] of fns.get(name).matchAll(/(?<![.\w])([A-Za-z_]\w*)\b/g)) {
              if (g0.has(id)) out.add(g0.get(id))
              if (fns.has(id) && !seen.has(id)) { seen.add(id); q.push(id) }
            }
          }
          return [...out].sort((a, b) => a - b)
        }
        assert.deepEqual(bindingList(env.bindGroups[0]), usedBindings(['quad_vs', 'quad_fs']))
        assert.deepEqual(bindingList(sgroup), usedBindings(['stroke_vs', 'stroke_fs']))
        const tp = env.writes.find(w => w.bufferId === 3)
        assert.deepEqual([...new Float32Array(tp.copy.buffer)], [125, 27])
        const sw = env.writes.find(w => w.bufferId === 4)
        assert.equal(sw.src, strokes.buffer)
        assert.equal(sw.size, STRIDE.stroke)
        const pass = env.submits[0][0].passes[0]
        assert.equal(pass.events.length, 1)
        assert.equal(pass.events[0].entry, 'stroke_vs')
        assert.equal(pass.events[0].group, 1)
        assert.deepEqual(pass.events[0].args, [6, 1, 0, 0])
        destroy()
      }

      // Direct ordered upload vs staged interleaved/descending reorder and OOB clip dropping.
      {
        const env = makeStrokeMockGpu()
        useGpu(env)
        const [, draw, destroy] = await renderer(env.makeCanvas('base'), () => assert.fail('unexpected fail'), env.makeCanvas('ov'))

        const ordered = mkStrokes([
          { x0: 1, caps: BAND(0) },
          { x0: 2, caps: BAND(1) },
          { x0: 3, caps: BAND(0, true) },
          { x0: 4, caps: BAND(1, true) },
        ])
        env.writes.length = 0
        env.submits.length = 0
        draw(emptyFrame({ strokes: ordered, strokeCount: 4 }), 100, 100, 1)
        const wOrdered = env.writes.find(w => w.bufferId === 4)
        assert.equal(wOrdered.src, ordered.buffer)
        assert.equal(wOrdered.size, 4 * STRIDE.stroke)
        assert.equal(env.bindGroups.length, 3)
        assert.equal(env.submits[0][0].passes.length, 4)
        assert.deepEqual(env.submits[0][0].passes[0].draws, [[6, 2, 0, 0]])
        assert.deepEqual(env.submits[0][0].passes[2].draws, [[6, 2, 0, 2]])
        assert.equal(env.submits[0][0].passes[0].events[0].entry, 'stroke_vs')
        assert.equal(env.submits[0][0].passes[2].events[0].entry, 'stroke_vs')

        const interleaved = mkStrokes([
          { x0: 1, caps: BAND(0, true) },
          { x0: 2, caps: BAND(0) },
          { x0: 3, caps: BAND(1, true) },
          { x0: 4, caps: BAND(1) },
        ])
        env.writes.length = 0
        env.submits.length = 0
        draw(emptyFrame({ strokes: interleaved, strokeCount: 4 }), 100, 100, 1)
        const wStaged = env.writes.find(w => w.bufferId === 4)
        assert.notEqual(wStaged.src, interleaved.buffer)
        assert.equal(wStaged.size, 4 * STRIDE.stroke)
        assert.deepEqual(readXs(wStaged, STRIDE.stroke), [2, 4, 1, 3])
        assert.equal(env.submits[0][0].passes.length, 4)
        assert.deepEqual(env.submits[0][0].passes[0].draws, [[6, 2, 0, 0]])
        assert.deepEqual(env.submits[0][0].passes[2].draws, [[6, 2, 0, 2]])

        const descending = mkStrokes([
          { x0: 20, caps: BAND(2) },
          { x0: 0, caps: BAND(0) },
          { x0: 10, caps: BAND(1) },
        ])
        env.writes.length = 0
        env.submits.length = 0
        draw(emptyFrame({ strokes: descending, strokeCount: 3 }), 100, 100, 1)
        const wDesc = env.writes.find(w => w.bufferId === 4)
        assert.notEqual(wDesc.src, descending.buffer)
        assert.equal(wDesc.size, 3 * STRIDE.stroke)
        assert.deepEqual(readXs(wDesc, STRIDE.stroke), [0, 10, 20])
        assert.deepEqual(env.submits[0][0].passes[0].draws, [[6, 3, 0, 0]])

        const clips1 = new Uint8Array(STRIDE.clip)
        const clipDv = new DataView(clips1.buffer)
        clipDv.setFloat32(CLIP.rect, 1, true)
        clipDv.setFloat32(CLIP.rect + 4, 2, true)
        clipDv.setFloat32(CLIP.rect + 8, 30, true)
        clipDv.setFloat32(CLIP.rect + 12, 40, true)
        const mixed = mkStrokes([
          { x0: 5, clipIx: 0 },
          { x0: 6, clipIx: 1 },
          { x0: 7, clipIx: NO_CLIP },
        ])
        env.writes.length = 0
        env.submits.length = 0
        draw(emptyFrame({ strokes: mixed, strokeCount: 3, clips: clips1, clipCount: 1 }), 100, 100, 1)
        const wMixed = env.writes.find(w => w.bufferId === 4)
        assert.notEqual(wMixed.src, mixed.buffer)
        assert.equal(wMixed.size, 2 * STRIDE.stroke)
        assert.deepEqual(readXs(wMixed, STRIDE.stroke), [5, 7])
        assert.equal(env.writes.find(w => w.bufferId === 2).size, STRIDE.clip)
        assert.deepEqual(env.submits[0][0].passes[0].draws, [[6, 2, 0, 0]])
        assert.equal(env.bindGroups.length, 3)
        destroy()
      }

      // Multi-band non-interleaved single-canvas draw order in one render pass.
      {
        const env = makeStrokeMockGpu()
        useGpu(env)
        const [, draw, destroy] = await renderer(env.makeCanvas('base'), () => assert.fail('unexpected fail'), null)
        const quads = mkQuads([[1, BAND(0)], [2, BAND(1)]])
        const strokes = mkStrokes([
          { x0: 10, caps: BAND(0) },
          { x0: 20, caps: BAND(1) },
        ])
        draw({
          quads, count: 2,
          strokes, strokeCount: 2,
          clips: new Uint8Array(0), clipCount: 0,
        }, 100, 100, 1)
        assert.equal(env.submits[0][0].passes.length, 2)
        const pass = env.submits[0][0].passes[0]
        assert.deepEqual(pass.events.map(e => [e.entry, e.group, ...e.args]), [
          ['quad_vs', 0, 6, 1, 0, 0],
          ['stroke_vs', 1, 6, 1, 0, 0],
          ['quad_vs', 0, 6, 1, 0, 1],
          ['stroke_vs', 1, 6, 1, 0, 1],
        ])
        destroy()
      }

      // Stroke in band 1 above text in band 0 triggers WebGPU interleaving even with zero quads.
      {
        const env = makeStrokeMockGpu()
        useGpu(env)
        const ink = makeStrokeCtx()
        const [, draw, destroy] = await renderer(env.makeCanvas('base'), () => assert.fail('unexpected fail'), null)
        const strokes = mkStrokes([
          { x0: 10, caps: BAND(0) },
          { x0: 20, caps: BAND(1) },
        ])
        const frame = {
          quads: new Uint8Array(0), count: 0,
          strokes, strokeCount: 2,
          runs: [mkRun('A', 0, 0, 20, 12, 0), mkRun('B', 0, 0, 20, 12, 1)],
          clips: new Uint8Array(0), clipCount: 0,
        }
        const interleaved = draw(frame, 100, 100, 1, { baseInk: ink.ctx, showShapes: true, showLabels: true })
        assert.equal(interleaved, true)
        assert.equal(env.submits.length, 3)
        assert.equal(env.submits[0][0].passes[0].events[0].entry, 'stroke_vs')
        assert.deepEqual(env.submits[0][0].passes[0].events[0].args, [6, 1, 0, 0])
        assert.equal(env.submits[1][0].passes[0].events[0].entry, 'stroke_vs')
        assert.deepEqual(env.submits[1][0].passes[0].events[0].args, [6, 1, 0, 1])
        assert.deepEqual(env.submits[2][0].passes[0].draws, [])
        assert.deepEqual(ink.ops.map(o => o.op === 'text' ? o.text : o.op), ['drawImage', 'A', 'drawImage', 'B'])
        destroy()
      }

      // Single-canvas base stroke before overlay quad, and crossLayer from overlay stroke above base text.
      {
        const env = makeStrokeMockGpu()
        useGpu(env)
        const [, draw, destroy] = await renderer(env.makeCanvas('base'), () => assert.fail('unexpected fail'), null)
        const quads = mkQuads([[10, QUAD_OVERLAY]])
        const strokes = mkStrokes([{ x0: 20, caps: 0 }])
        draw({
          quads, count: 1,
          strokes, strokeCount: 1,
          clips: new Uint8Array(0), clipCount: 0,
        }, 100, 100, 1)
        assert.equal(env.submits[0][0].passes.length, 2)
        assert.deepEqual(env.submits[0][0].passes[0].events.map(e => [e.entry, e.group, ...e.args]), [
          ['stroke_vs', 1, 6, 1, 0, 0],
          ['quad_vs', 0, 6, 1, 0, 0],
        ])
        destroy()
      }
      {
        const env = makeStrokeMockGpu()
        useGpu(env)
        const ink = makeStrokeCtx()
        const [, draw, destroy] = await renderer(env.makeCanvas('base'), () => assert.fail('unexpected fail'), null)
        const strokes = mkStrokes([{ x0: 30, caps: BAND(1, true) }])
        const frame = {
          quads: new Uint8Array(0), count: 0,
          strokes, strokeCount: 1,
          runs: [{
            text: 'Under', face: 0, size: 12, align: 0, ink: 'rgb(0,0,0)', x: 0, y: 0, w: 20, h: 12,
            bounds: [0, 0, 0, 0], radii: null, band: 0, overlay: false,
          }],
          clips: new Uint8Array(0), clipCount: 0,
        }
        const crossed = draw(frame, 100, 100, 1, { baseInk: ink.ctx, showShapes: true, showLabels: true })
        assert.equal(crossed, true)
        assert.deepEqual(ink.ops.map(o => o.op === 'text' ? o.text : o.op), ['Under', 'drawImage'])
        const strokeSubmits = env.submits.filter(s => s[0].passes.some(p => p.events.some(e => e.entry === 'stroke_vs')))
        assert.equal(strokeSubmits.length, 1)
        assert.deepEqual(strokeSubmits[0][0].passes[0].events[0].args, [6, 1, 0, 0])
        destroy()
      }

      // Stroke-only overlay marks overlayDirty, draws overlay pass, clears on the next stroke-free frame.
      {
        const env = makeStrokeMockGpu()
        useGpu(env)
        const [, draw, destroy] = await renderer(env.makeCanvas('base'), () => assert.fail('unexpected fail'), env.makeCanvas('ov'))
        const strokes = mkStrokes([{ x0: 30, caps: QUAD_OVERLAY }])
        draw(emptyFrame({ strokes, strokeCount: 1 }), 100, 100, 1)
        assert.equal(env.getOvTex(), 1)
        assert.equal(env.submits[0][0].passes.length, 3)
        assert.deepEqual(env.submits[0][0].passes[0].draws, [])
        assert.deepEqual(env.submits[0][0].passes[1].draws, [[6, 1, 0, 0]])
        assert.equal(env.submits[0][0].passes[1].events[0].entry, 'stroke_vs')
        const baseQuads = mkQuads([[5, 0]])
        draw({
          quads: baseQuads, count: 1,
          strokes: new Uint8Array(0), strokeCount: 0,
          clips: new Uint8Array(0), clipCount: 0,
        }, 100, 100, 1)
        assert.equal(env.getOvTex(), 2)
        assert.equal(env.submits[1][0].passes.length, 3)
        assert.deepEqual(env.submits[1][0].passes[2].draws, [])
        draw({
          quads: baseQuads, count: 1,
          strokes: new Uint8Array(0), strokeCount: 0,
          clips: new Uint8Array(0), clipCount: 0,
        }, 100, 100, 1)
        assert.equal(env.getOvTex(), 2)
        assert.equal(env.submits[2][0].passes.length, 2)
        destroy()
      }

      // Stroke buffer growth, stroke-free clips growth rebinding strokeGroup, and destroy.
      {
        const env = makeStrokeMockGpu()
        useGpu(env)
        const [, draw, destroy] = await renderer(env.makeCanvas('base'), () => assert.fail('unexpected fail'), null)
        const one = mkStrokes([{ x0: 1 }])
        draw(emptyFrame({ strokes: one, strokeCount: 1 }), 100, 100, 1)
        assert.equal(env.buffers.length, 5)
        const oldStroke = env.buffers[4]
        assert.equal(oldStroke.size, 64 * STRIDE.stroke)
        assert.equal(env.bindGroups.length, 3)
        assert.deepEqual(bindingList(env.bindGroups[1]), [0, 3, 4, 9])

        const manySpecs = Array.from({ length: 65 }, (_, i) => ({ x0: i }))
        const many = mkStrokes(manySpecs)
        env.writes.length = 0
        draw(emptyFrame({ strokes: many, strokeCount: 65 }), 100, 100, 1)
        assert.equal(oldStroke.destroyed, 1)
        assert.equal(env.buffers.length, 6)
        const grownStroke = env.buffers[5]
        assert.equal(grownStroke.size, 128 * STRIDE.stroke)
        assert.equal(grownStroke.destroyed, 0)
        assert.equal(env.bindGroups.length, 4)
        assert.deepEqual(bindingList(env.bindGroups[3]), [0, 3, 4, 9])
        assert.equal(resourceBuffer(env.bindGroups[3], 4), grownStroke)
        assert.equal(env.writes.find(w => w.bufferId === 5).size, 65 * STRIDE.stroke)
        assert.deepEqual(env.submits[1][0].passes[0].draws, [[6, 65, 0, 0]])

        const oldClips = env.buffers[2]
        const clips17 = new Uint8Array(17 * STRIDE.clip)
        env.writes.length = 0
        draw(emptyFrame({ clips: clips17, clipCount: 17 }), 100, 100, 1)
        assert.equal(oldClips.destroyed, 1)
        assert.equal(env.buffers.length, 7)
        const grownClips = env.buffers[6]
        assert.equal(grownClips.size, 32 * STRIDE.clip)
        assert.equal(env.writes.find(w => w.bufferId === 6).size, 17 * STRIDE.clip)
        assert.equal(env.writes.find(w => w.bufferId === 5), undefined)
        assert.equal(env.bindGroups.length, 6)
        const rebound = env.bindGroups[5]
        assert.equal(rebound.layout.pipeline, 'stroke_vs')
        assert.deepEqual(bindingList(rebound), [0, 3, 4, 9])
        assert.equal(resourceBuffer(rebound, 3), grownClips)
        assert.equal(resourceBuffer(rebound, 4), grownStroke)
        assert.equal(resourceBuffer(rebound, 9), env.buffers[3])

        destroy()
        assert.equal(env.buffers[5].destroyed, 1)
        assert.equal(env.buffers[0].destroyed, 1)
        assert.equal(env.buffers[1].destroyed, 1)
        assert.equal(env.buffers[3].destroyed, 1)
        assert.equal(env.buffers[6].destroyed, 1)
      }

      // Non-zero byteOffset views for strokes and clips on both direct and staged WebGPU uploads.
      {
        const env = makeStrokeMockGpu()
        useGpu(env)
        const [, draw, destroy] = await renderer(env.makeCanvas('base'), () => assert.fail('unexpected fail'), null)

        const clipOff = 5
        const rawClips = new ArrayBuffer(clipOff + STRIDE.clip + 9)
        new Uint8Array(rawClips).fill(0xbb)
        writeClip(rawClips, 0, [7, 8, 90, 100], [0, 0, 0, 0], clipOff)
        const clipView = new Uint8Array(rawClips, clipOff, STRIDE.clip)

        const dirOff = 16
        const rawDir = new ArrayBuffer(dirOff + 2 * STRIDE.stroke + 12)
        new Uint8Array(rawDir).fill(0xcc)
        writeStroke(rawDir, 0, { x0: 12, caps: BAND(0), clipIx: 0 }, dirOff)
        writeStroke(rawDir, 1, { x0: 24, caps: BAND(1), clipIx: NO_CLIP }, dirOff)
        env.writes.length = 0
        draw(emptyFrame({
          strokes: new Uint32Array(rawDir, dirOff, (2 * STRIDE.stroke) / 4),
          strokeCount: 2, clips: clipView, clipCount: 1,
        }), 100, 100, 1)
        const wDir = env.writes.find(w => w.bufferId === 4)
        assert.equal(wDir.src, rawDir)
        assert.equal(wDir.srcOff, dirOff)
        assert.equal(wDir.size, 2 * STRIDE.stroke)
        assert.deepEqual(readXs(wDir, STRIDE.stroke), [12, 24])
        const wClip = env.writes.find(w => w.bufferId === 2)
        assert.equal(wClip.src, rawClips)
        assert.equal(wClip.srcOff, clipOff)
        assert.equal(wClip.size, STRIDE.clip)
        assert.deepEqual(readXs(wClip, STRIDE.clip), [7])

        const stgOff = 7
        const rawStg = new ArrayBuffer(stgOff + 3 * STRIDE.stroke + 6)
        new Uint8Array(rawStg).fill(0xdd)
        writeStroke(rawStg, 0, { x0: 33, caps: BAND(2), clipIx: 0 }, stgOff)
        writeStroke(rawStg, 1, { x0: 99, caps: BAND(1), clipIx: 1 }, stgOff)
        writeStroke(rawStg, 2, { x0: 11, caps: BAND(0), clipIx: NO_CLIP }, stgOff)
        env.writes.length = 0
        draw(emptyFrame({
          strokes: new Uint8Array(rawStg, stgOff, 3 * STRIDE.stroke),
          strokeCount: 3, clips: clipView, clipCount: 1,
        }), 100, 100, 1)
        const wStg = env.writes.find(w => w.bufferId === 4)
        assert.notEqual(wStg.src, rawStg)
        assert.equal(wStg.srcOff, 0)
        assert.equal(wStg.size, 2 * STRIDE.stroke)
        assert.deepEqual(readXs(wStg, STRIDE.stroke), [11, 33])
        destroy()
      }

      // showShapes === false disables WebGPU interleaving of strokes onto ink canvases alongside quads.
      {
        const env = makeStrokeMockGpu()
        useGpu(env)
        const baseInk = makeStrokeCtx()
        const ovInk = makeStrokeCtx()
        const [, draw, destroy] = await renderer(env.makeCanvas('base'), () => assert.fail('unexpected fail'), env.makeCanvas('ov'))
        const frame = {
          quads: mkQuads([[1, BAND(0)]]), count: 1,
          strokes: mkStrokes([{ x0: 10, caps: BAND(1) }, { x0: 20, caps: BAND(1, true) }]), strokeCount: 2,
          runs: [mkRun('base0', 0, 0, 20, 12, 0), mkRun('ov0', 0, 0, 20, 12, 0, true)],
          clips: new Uint8Array(0), clipCount: 0,
        }
        assert.equal(draw(frame, 100, 100, 1, {
          baseInk: baseInk.ctx, overlayInk: ovInk.ctx, showShapes: false, showLabels: true,
        }), true)
        assert.equal(env.submits.length, 1)
        assert.equal(env.submits[0][0].passes.length, 4)
        assert.deepEqual(
          env.submits[0][0].passes[0].events.map(e => e.entry), ['quad_vs', 'stroke_vs'],
        )
        assert.deepEqual(env.submits[0][0].passes[2].events.map(e => e.entry), ['stroke_vs'])
        assert.deepEqual(baseInk.ops.map(o => [o.op, o.text]), [['text', 'base0']])
        assert.deepEqual(ovInk.ops.map(o => [o.op, o.text]), [['text', 'ov0']])

        env.submits.length = 0
        baseInk.ops.length = 0
        ovInk.ops.length = 0
        assert.equal(draw(frame, 100, 100, 1, {
          baseInk: baseInk.ctx, overlayInk: ovInk.ctx, showShapes: true, showLabels: true,
        }), true)
        assert.deepEqual(baseInk.ops.map(o => o.op === 'text' ? o.text : o.op), ['drawImage', 'base0', 'drawImage'])
        assert.deepEqual(ovInk.ops.map(o => o.op === 'text' ? o.text : o.op), ['ov0', 'drawImage'])
        destroy()
      }
      {
        const env = makeStrokeMockGpu()
        useGpu(env)
        const ink = makeStrokeCtx()
        const [, draw, destroy] = await renderer(env.makeCanvas('base'), () => assert.fail('unexpected fail'), null)
        const frame = {
          quads: mkQuads([[1, BAND(0)]]), count: 1,
          strokes: mkStrokes([{ x0: 10, caps: BAND(0, true) }]), strokeCount: 1,
          runs: [mkRun('base0', 0, 0, 20, 12, 0)],
          clips: new Uint8Array(0), clipCount: 0,
        }
        assert.equal(draw(frame, 100, 100, 1, { baseInk: ink.ctx, showShapes: false, showLabels: true }), true)
        assert.equal(env.submits.length, 1)
        assert.deepEqual(env.submits[0][0].passes[0].events.map(e => e.entry), ['quad_vs', 'stroke_vs'])
        assert.deepEqual(ink.ops.map(o => [o.op, o.text]), [['text', 'base0']])
        destroy()
      }
    } finally {
      if (origGpu) Object.defineProperty(globalThis.navigator, 'gpu', origGpu)
      else delete globalThis.navigator.gpu
      globalThis.fetch = origFetch
      console.warn = origWarn
      if (origUsage === undefined) delete globalThis.GPUBufferUsage
      else globalThis.GPUBufferUsage = origUsage
    }
  })
}
// 38. WebGPU renders linear-premultiplied shapes into an offscreen *-srgb target and
//     presents sRGB-premultiplied pixels into the non-sRGB swapchain view (#10618).
await withGpuTextureUsage(async () => {
  const origGpu = Object.getOwnPropertyDescriptor(globalThis.navigator ?? {}, 'gpu')
  const origFetch = globalThis.fetch
  const origUsage = globalThis.GPUBufferUsage
  globalThis.GPUBufferUsage = { UNIFORM: 1, STORAGE: 2, COPY_DST: 4 }
  globalThis.fetch = async () => ({ ok: true, async text() { return '// ui.wgsl' } })
  try {
    for (const fmt of ['bgra8unorm', 'rgba8unorm']) {
      const srgbFmt = fmt + '-srgb'
      const env = makeMockWebGpu(fmt)
      const {
        pipelines, configs, viewArgs, textures, submits, destroyedAtSubmit, acquired, scopes,
      } = env
      Object.defineProperty(globalThis.navigator, 'gpu', { configurable: true, value: env.gpu })
      const base = env.makeCanvas('base', 64, 32)
      const ov = env.makeCanvas('ov', 64, 32)
      const [kind, draw, destroy] = await renderer(base, e => assert.fail(String(e)), ov)
      assert.equal(kind, 'WebGPU')
      assert.equal(configs.length, 2)
      for (const { cfg } of configs) {
        assert.equal(cfg.format, fmt)
        assert.equal(cfg.alphaMode, 'premultiplied')
        assert.equal(cfg.viewFormats, undefined)
      }
      const byEntry = new Map(pipelines.map(p => [p.desc.vertex.entryPoint, p.desc]))
      for (const name of ['quad_vs', 'stroke_vs']) {
        const t = byEntry.get(name).fragment.targets[0]
        assert.equal(t.format, srgbFmt)
        assert.equal(t.blend.color.srcFactor, 'one')
        assert.equal(t.blend.color.dstFactor, 'one-minus-src-alpha')
      }
      const presentTarget = byEntry.get('present_vs').fragment.targets[0]
      assert.equal(presentTarget.format, fmt)
      assert.equal(presentTarget.blend, undefined)
      const presentWgsl = byEntry.get('present_vs').fragment.module.code
      assert.match(presentWgsl, /if \(!\(p\.a > 0\.0\)\)/)
      assert.match(presentWgsl, /clamp\(p\.rgb \/ p\.a, vec3<f32>\(0\.0\), vec3<f32>\(1\.0\)\)/)
      assert.match(presentWgsl, /min\(lin_to_srgb\(straight\) \* a, vec3<f32>\(a\)\), a/)
      assert.match(presentWgsl, /select\(hi, lo, c <= vec3<f32>\(0\.0031308\)\)/)

      // Empty frame clears swapchain directly without allocating an offscreen texture.
      const empty = { quads: new Uint8Array(0), count: 0, clips: new Uint8Array(0), clipCount: 0 }
      draw(empty, 64, 32, 1)
      assert.equal(textures.length, 0)
      assert.deepEqual(submits[0][0].passes.map(p => [p.view, p.draws]), [['base#1', []]])

      // Same-size base + overlay share one *-srgb offscreen texture and present to non-sRGB.
      const qbuf = new ArrayBuffer(2 * STRIDE.quad)
      writeQuad(qbuf, 0, { rect: [0, 0, 10, 10], flags: 0 })
      writeQuad(qbuf, 1, { rect: [0, 0, 10, 10], flags: QUAD_OVERLAY })
      const twoQuads = {
        quads: new Uint8Array(qbuf), count: 2, clips: new Uint8Array(0), clipCount: 0,
      }
      draw(twoQuads, 64, 32, 1)
      assert.equal(textures.length, 1)
      assert.deepEqual(textures[0].desc, { size: [64, 32], format: srgbFmt, usage: 20 })
      assert.deepEqual(viewArgs.filter(a => a !== undefined), [])
      const passSummary = submits[1][0].passes.map(p => [
        p.view, p.pipeline.desc.vertex.entryPoint, p.draws,
      ])
      assert.deepEqual(passSummary, [
        [{ off: 0 }, 'quad_vs', [[6, 1, 0, 0]]],
        ['base#2', 'present_vs', [[3, undefined, undefined, undefined]]],
        [{ off: 0 }, 'quad_vs', [[6, 1, 0, 1]]],
        ['ov#1', 'present_vs', [[3, undefined, undefined, undefined]]],
      ])

      // Mismatched overlay size retires the prior offscreen texture only after queue.submit.
      ov.width = 32; ov.height = 16
      draw(twoQuads, 64, 32, 1)
      assert.equal(textures.length, 2)
      assert.deepEqual(destroyedAtSubmit[2], [0, 0])
      assert.deepEqual(textures.map(t => t.destroyed), [1, 0])

      // Zero-sized overlay skips acquisition without disrupting a valid base draw.
      ov.width = 0; ov.height = 0
      acquired.length = 0
      draw(twoQuads, 64, 32, 1)
      assert.deepEqual(acquired, ['base'])
      assert.equal(textures.length, 3)
      assert.deepEqual(submits[3][0].passes.map(p => p.view), [{ off: 2 }, 'base#4'])

      // Both canvases zero-sized: skips acquisition, offscreen allocation, and submit.
      base.width = 0; base.height = 0
      acquired.length = 0
      const submitsBeforeZero = submits.length
      draw(twoQuads, 64, 32, 1)
      assert.deepEqual(acquired, [])
      assert.equal(submits.length, submitsBeforeZero)
      assert.equal(textures.length, 3)

      // Async OOM error scope evicts the cached offscreen texture so the next same-size draw
      // allocates a fresh one, and all pushed error scopes stay balanced.
      base.width = 48; base.height = 24
      env.setFailNextScope('out-of-memory')
      draw(twoQuads, 48, 24, 1)
      assert.equal(textures.length, 4)
      assert.equal(scopes.length, 0)
      await Promise.resolve()
      await Promise.resolve()
      assert.equal(textures[3].destroyed, 1)
      draw(twoQuads, 48, 24, 1)
      assert.equal(textures.length, 5)
      assert.equal(scopes.length, 0)

      destroy()
      assert.deepEqual(textures.map(t => t.destroyed), [1, 1, 1, 1, 1])
    }
  } finally {
    if (origGpu) Object.defineProperty(globalThis.navigator, 'gpu', origGpu)
    else delete globalThis.navigator.gpu
    globalThis.fetch = origFetch
    if (origUsage === undefined) delete globalThis.GPUBufferUsage
    else globalThis.GPUBufferUsage = origUsage
  }
})

// 39. Tab and Shift+Tab into an editable field select all text instead of collapsing to the
//     end, while pointer, programmatic, modified-Tab, IME, and readOnly focus stay intact (#6728).
{
  const origDoc = globalThis.document
  const origSt = globalThis.setTimeout
  const origCt = globalThis.clearTimeout
  const timers = new Map()
  let nextTimer = 1
  globalThis.setTimeout = cb => { const id = nextTimer++; timers.set(id, cb); return id }
  globalThis.clearTimeout = id => { timers.delete(id) }
  const flushTimers = () => {
    for (const [id, cb] of [...timers]) { timers.delete(id); cb() }
  }
  const { doc, root, makeEl } = makeMockDom()
  const access = makeEl('div', 'access')
  const accessOverlay = makeEl('div', 'access-overlay')
  root.appendChild(access)
  root.appendChild(accessOverlay)
  globalThis.document = doc
  try {
    const text = 'caf\u00e9' // 4 UTF-16 units, 5 UTF-8 bytes
    let pointerMode = false
    let curFocus = 0n
    let curSel = [0, 0]
    let curRev = 3n
    let refocusDuringKey = false
    const commits = []
    const controls = [
      { id: 1n, role: ROLE.button, flags: 0, value: '', name: 'Btn', rect: [0, 0, 40, 20] },
      { id: 2n, role: ROLE.textField, flags: 0, value: text, name: 'A', rect: [0, 24, 100, 24] },
      { id: 3n, role: ROLE.textField, flags: 0, value: '', name: 'Empty', rect: [0, 52, 100, 24] },
      {
        id: 4n, role: ROLE.textField, flags: A11Y_FLAG.readOnly,
        value: 'locked', name: 'RO', rect: [0, 80, 100, 24],
      },
    ]
    const mkFrame = () => ({
      ring: !pointerMode, focus: curFocus, focusRev: curRev, selection: curSel, controls,
    })
    let sync
    const send = (type, mods, a, b) => {
      if (type === EV.key) {
        pointerMode = false
        if (refocusDuringKey) {
          refocusDuringKey = false
          curFocus = 3n
          sync(mkFrame(), false)
        }
      } else if (type === EV.a11yAction && mods === A11Y_ACT.focus) {
        curFocus = (BigInt(b >>> 0) << 32n) | BigInt(a >>> 0)
        // Simulate Blood returning a stale collapsed selection on Input.Focus.
        curSel = [0, 0]
        sync(mkFrame(), false)
      }
    }
    const commit = (id, op, anchor, caret, data, basis) => {
      commits.push([id, op, anchor, caret, data, basis])
      if (op === EDIT_OP.select) {
        curSel = [anchor, caret]
        sync(mkFrame(), false)
      }
    }
    sync = semantics(access, accessOverlay, send, commit, () => pointerMode)
    sync(mkFrame(), false)
    const [btn, inp, emptyInp, roInp] = access.children
    const mkKey = (target, extra = {}) => ({
      key: 'Tab', target, shiftKey: false, ctrlKey: false, altKey: false, metaKey: false,
      isComposing: false, defaultPrevented: false, preventDefault() {}, ...extra,
    })

    // 39a. Pre-focus browser select-all (e.g. Chromium / address-bar Tab without prior keydown).
    inp.setSelectionRange(0, text.length, 'forward')
    inp.focus()
    assert.deepEqual(commits, [[2n, EDIT_OP.select, 0, 5, '', 3n]])
    assert.equal(inp.selectionStart, 0)
    assert.equal(inp.selectionEnd, 4)
    // Typing replaces the whole selected range instead of appending.
    commits.length = 0
    inp.onbeforeinput({
      isComposing: false, cancelable: true, inputType: 'insertText', data: 'X',
      preventDefault() {},
    })
    assert.deepEqual(commits, [[2n, EDIT_OP.type, 0, 5, 'X', 3n]])

    const focusInp = ({ from = btn, before, sel = [0, 0], want = [5, 5] } = {}) => {
      if (from) from.focus()
      inp.setSelectionRange(sel[0], sel[1], 'forward')
      commits.length = 0
      before?.()
      inp.focus()
      assert.deepEqual(commits, [[2n, EDIT_OP.select, want[0], want[1], '', 3n]])
    }

    // 39b. Post-focus-style Tab and Shift+Tab (collapsed selection inside onfocus).
    for (const shiftKey of [false, true]) {
      focusInp({ before: () => access.onkeydown(mkKey(btn, { shiftKey })), want: [0, 5] })
      assert.equal(inp.selectionStart, 0)
      assert.equal(inp.selectionEnd, 4)
    }

    // 39c. Tab switching out of pointer mode keeps pendingTab across a real in-sync focus().
    btn.focus()
    pointerMode = true
    refocusDuringKey = true
    const emptyFocusBefore = emptyInp.focusCalls
    inp.setSelectionRange(4, 4, 'forward')
    commits.length = 0
    access.onkeydown(mkKey(btn))
    assert.equal(emptyInp.focusCalls, emptyFocusBefore + 1)
    assert.equal(doc.activeElement, emptyInp)
    inp.focus()
    assert.deepEqual(commits, [[2n, EDIT_OP.select, 0, 5, '', 3n]])

    // 39d-f. Consumed, expired, modified/prevented/IME, late-prevented, and pointer-mode focuses
    //        collapse to end instead of selecting all.
    const collapseCases = [
      { from: null, before: () => { access.onkeydown(mkKey(inp)); btn.focus() } },
      { before: () => { access.onkeydown(mkKey(btn)); flushTimers() } },
      ...[
        { ctrlKey: true }, { altKey: true }, { metaKey: true },
        { defaultPrevented: true }, { isComposing: true }, { keyCode: 229 },
      ].map(extra => ({ before: () => access.onkeydown(mkKey(btn, extra)) })),
      { from: emptyInp, before: () => access.onkeydown(mkKey(emptyInp, { keyCode: 229 })) },
      { before: () => { const e = mkKey(btn); access.onkeydown(e); e.defaultPrevented = true } },
      { before: () => { pointerMode = true }, sel: [0, text.length] },
    ]
    for (const c of collapseCases) focusInp(c)
    pointerMode = false
    commits.length = 0
    access.onkeydown(mkKey(inp))
    emptyInp.focus()
    assert.deepEqual(commits, [[3n, EDIT_OP.select, 0, 0, '', 3n]])
    commits.length = 0
    roInp.setSelectionRange(0, 6, 'forward')
    access.onkeydown(mkKey(emptyInp))
    roInp.focus()
    assert.deepEqual(commits, [])
    assert.equal(roInp.selectionStart, 0)
    assert.equal(roInp.selectionEnd, 6)

    // 39g. destroy() clears any pending Tab timer.
    access.onkeydown(mkKey(btn))
    assert.equal(timers.size, 1)
    sync.destroy()
    assert.equal(timers.size, 0)
  } finally {
    globalThis.setTimeout = origSt
    globalThis.clearTimeout = origCt
    if (origDoc === undefined) delete globalThis.document
    else globalThis.document = origDoc
  }
}

console.log('window_render_test: ok')
