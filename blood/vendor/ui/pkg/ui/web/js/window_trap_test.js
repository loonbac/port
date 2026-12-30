// Regression tests for retiring `window.js` on any exception escaping a Wasm export.
// Run directly with `bun pkg/ui/web/js/window_trap_test.js` (also imported by `replay.js`).
import assert from 'node:assert/strict'
import { ABI_VERSION, EDIT_OP, HEADER } from './abi.js'
import { openWindow } from './window.js'

function makeFake(overrides = {}) {
  const memory = new WebAssembly.Memory({ initial: 4 })
  let bump = 256
  const state = { quads: 0, closes: 0, steps: 0, edits: 0 }
  const exports = {
    memory,
    open_surface() { return 1n },
    close_surface() { state.closes++; return 1 },
    blood_alloc(n) { const p = bump; bump += (n + 15) & ~15; return p },
    blood_free() {},
    step_surface(_h, _now, _k, _m, _a, _b, hdrPtr) {
      state.steps++
      const dv = new DataView(memory.buffer, hdrPtr, 128)
      for (let i = 0; i < 128; i += 4) dv.setUint32(i, 0, true)
      dv.setUint32(HEADER.abi, ABI_VERSION, true)
      dv.setUint32(HEADER.quads, state.quads, true)
      return 1
    },
    edit_surface() { state.edits++; return 1 },
    read_surface_quads(_h, _p, cap) { return Math.min(state.quads, cap) },
    ...overrides,
  }
  return { exports, state }
}

async function withMock(exports, fn) {
  const origInst = WebAssembly.instantiate
  const origImp = WebAssembly.Module.imports
  WebAssembly.instantiate = async () => ({ module: {}, instance: { exports } })
  WebAssembly.Module.imports = () => []
  try {
    return await fn()
  } finally {
    WebAssembly.instantiate = origInst
    WebAssembly.Module.imports = origImp
  }
}

// 1. RangeError (call-stack exhaustion) and plain Error from step_surface retire the surface.
for (const mkErr of [
  () => new RangeError('Maximum call stack size exceeded.'),
  () => new Error('export threw'),
]) {
  const fake = makeFake()
  await withMock(fake.exports, async () => {
    const win = await openWindow(new Uint8Array(0), 100, 100, false)
    const err = mkErr()
    fake.exports.step_surface = () => { fake.state.steps++; throw err }
    assert.throws(() => win.step(1), (got) => got === err)
    assert.equal(win.dead, true)
    assert.throws(() => win.step(2), /must be reopened/)
    assert.equal(fake.state.steps, 1)
    win.close()
    assert.equal(fake.state.closes, 0)
  })
}

// 2. RangeError from edit_surface retires the surface and blocks later edits and steps.
{
  const fake = makeFake()
  await withMock(fake.exports, async () => {
    const win = await openWindow(new Uint8Array(0), 100, 100, false)
    fake.exports.edit_surface = () => { fake.state.edits++; throw new RangeError('stack') }
    assert.throws(() => win.edit(1, 1n, EDIT_OP.type, 0, 0, 'a'), RangeError)
    assert.equal(win.dead, true)
    assert.throws(() => win.edit(2, 1n, EDIT_OP.type, 0, 0, 'b'), /must be reopened/)
    assert.equal(fake.state.edits, 1)
    win.close()
    assert.equal(fake.state.closes, 0)
  })
}

// 3. RangeError from read_surface_quads, blood_alloc (during step), and blood_free (on grow).
{
  const fake = makeFake({ read_surface_quads() { throw new RangeError('read stack') } })
  fake.state.quads = 1
  await withMock(fake.exports, async () => {
    const win = await openWindow(new Uint8Array(0), 100, 100, false)
    assert.throws(() => win.step(1), RangeError)
    assert.equal(win.dead, true)
  })
}
{
  const fake = makeFake()
  await withMock(fake.exports, async () => {
    const win = await openWindow(new Uint8Array(0), 100, 100, false)
    fake.state.quads = 1
    fake.exports.blood_alloc = () => { throw new RangeError('alloc stack') }
    assert.throws(() => win.step(1), RangeError)
    assert.equal(win.dead, true)
  })
}
{
  const fake = makeFake()
  await withMock(fake.exports, async () => {
    const win = await openWindow(new Uint8Array(0), 100, 100, false)
    fake.state.quads = 1
    win.step(1)
    fake.state.quads = 64
    fake.exports.blood_free = () => { throw new RangeError('free stack') }
    assert.throws(() => win.step(2), RangeError)
    assert.equal(win.dead, true)
  })
}

// 4. Non-RuntimeError thrown by blood_alloc during openWindow does not re-enter close_surface.
{
  const fake = makeFake({ blood_alloc() { throw new RangeError('hdr stack') } })
  await withMock(fake.exports, async () => {
    await assert.rejects(() => openWindow(new Uint8Array(0), 100, 100, false), RangeError)
  })
  assert.equal(fake.state.closes, 0)
}

// 5. JS-side RangeError (invalid basis) and null blood_alloc keep the surface usable.
{
  const fake = makeFake()
  await withMock(fake.exports, async () => {
    const win = await openWindow(new Uint8Array(0), 100, 100, false)
    assert.throws(() => win.edit(1, 1n, EDIT_OP.type, 0, 0, 'x', -1n), RangeError)
    assert.equal(win.dead, false)
    const origAlloc = fake.exports.blood_alloc
    fake.exports.blood_alloc = () => 0
    fake.state.quads = 1
    assert.throws(() => win.step(1), /Wasm allocation failed/)
    assert.equal(win.dead, false)
    fake.exports.blood_alloc = origAlloc
    assert.equal(win.step(2).count, 1)
    win.close()
    assert.equal(fake.state.closes, 1)
  })
}

console.log('window_trap_test: ok')
