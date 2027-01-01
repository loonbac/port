// Verifies `pkg/ui/web/js/abi.js` matches Blood's derived C ABI (`pkg/ui/mac/ui_types.h`),
// `pkg/ui/*.blood`, `pkg/ui/linux/shaders.wgsl.inc`, `pkg/ui/web/surface.blood`, and
// `tools/ui-preview/frame.blood`.
// Run directly (`bun pkg/ui/web/js/abi_check.js`) or imported by `tools/ui-preview/replay.js`.
import assert from 'node:assert/strict'
import { readFile } from 'node:fs/promises'
import { fileURLToPath } from 'node:url'
import { dirname, resolve } from 'node:path'
import * as abi from './abi.js'

const SCALAR_LAYOUT = {
  u8: [1, 1], i8: [1, 1], bool: [1, 1],
  u16: [2, 2], i16: [2, 2],
  u32: [4, 4], i32: [4, 4], f32: [4, 4],
  u64: [8, 8], i64: [8, 8], f64: [8, 8],
}

function parseBloodConsts(src) {
  const out = new Map()
  for (const m of src.matchAll(/^pub const ([A-Z0-9_]+)\s*:\s*[a-z0-9_]+\s*=\s*(\d+|0x[0-9a-fA-F]+)(?:[ui]\d+)?\b/gm)) {
    out.set(m[1], Number(m[2]))
  }
  return out
}

function parseHeaderAsserts(src) {
  const sizes = new Map()
  const offsets = new Map()
  for (const m of src.matchAll(/_Static_assert\(sizeof\((\w+)\)\s*==\s*(\d+)/g)) {
    sizes.set(m[1], Number(m[2]))
  }
  for (const m of src.matchAll(/_Static_assert\(offsetof\((\w+),\s*(\w+)\)\s*==\s*(\d+)/g)) {
    offsets.set(`${m[1]}.${m[2]}`, Number(m[3]))
  }
  return { sizes, offsets }
}

function parsePackedStruct(src, name) {
  const re = new RegExp(`@repr\\(C,\\s*nopad\\)[^\\n]*\\npub struct ${name}\\s*\\{([\\s\\S]*?)\\n\\}`)
  const m = src.match(re)
  assert.ok(m, `Could not find @repr(C, nopad) struct ${name}`)
  const offsets = new Map()
  let off = 0
  let maxAlign = 1
  for (const raw of m[1].split('\n')) {
    const line = raw.replace(/\/\/.*$/, '').trim()
    if (!line) continue
    const fm = line.match(/^(?:pub\s+)?([a-z0-9_]+)\s*:\s*([a-z0-9_]+)/)
    assert.ok(fm, `Unrecognized field in ${name}: ${line}`)
    const spec = SCALAR_LAYOUT[fm[2]]
    assert.ok(spec, `Unsupported scalar type ${fm[2]} in ${name}.${fm[1]}`)
    const [size, align] = spec
    assert.equal(off % align, 0, `Implicit padding before ${name}.${fm[1]} at ${off}`)
    offsets.set(fm[1], off)
    off += size
    if (align > maxAlign) maxAlign = align
  }
  assert.equal(off % maxAlign, 0, `Implicit tail padding in ${name} (${off})`)
  return { size: off, offsets }
}

export async function assertAbiSync(repoRoot = resolve(dirname(fileURLToPath(import.meta.url)), '../../../..')) {
  const read = rel => readFile(resolve(repoRoot, rel), 'utf8')
  const [uiTypes, gpuAbi, uiAbi, gpuEncode, canvas, shellCore, a11y, sem, textFieldInput, wgsl, surface, previewFrame] = await Promise.all([
    read('pkg/ui/mac/ui_types.h'),
    read('pkg/ui/gpu/abi.blood'),
    read('pkg/ui/abi.blood'),
    read('pkg/ui/gpu/encode.blood'),
    read('pkg/ui/canvas.blood'),
    read('pkg/ui/window/core.blood'),
    read('pkg/ui/a11y.blood'),
    read('pkg/ui/sem.blood'),
    read('pkg/ui/field/input.blood'),
    read('pkg/ui/linux/shaders.wgsl.inc'),
    read('pkg/ui/web/surface.blood'),
    read('tools/ui-preview/frame.blood'),
  ])

  const { sizes, offsets } = parseHeaderAsserts(uiTypes)
  const checkSize = (cName, actual) => assert.equal(actual, sizes.get(cName), `sizeof(${cName}) drift`)
  const checkOff = (cName, field, actual) =>
    assert.equal(actual, offsets.get(`${cName}.${field}`), `offsetof(${cName}, ${field}) drift`)

  checkSize('QuadInst', abi.STRIDE.quad)
  checkSize('TriInst', abi.STRIDE.tri)
  checkSize('IconRun', abi.STRIDE.icon)
  checkSize('TextRun', abi.STRIDE.run)
  checkSize('GlyphInst', abi.STRIDE.glyph)
  checkSize('StrokeInst', abi.STRIDE.stroke)
  checkSize('ImageInst', abi.STRIDE.image)
  checkSize('ClipRect', abi.STRIDE.clip)
  checkSize('FrameUniforms', abi.STRIDE.uniforms)

  for (const [k, f] of [
    ['rect', 'rect'], ['clip', 'clip'], ['kind', 'kind'], ['flags', 'flags'],
    ['radii', 'radii'], ['border', 'border'], ['fill', 'fill'],
    ['secondInk', 'second_ink'], ['shadow', 'shadow'],
  ]) checkOff('QuadInst', f, abi.QUAD[k])

  for (const [k, f] of [
    ['rect', 'rect'], ['clip', 'clip'], ['byteOff', 'byte_off'], ['byteLen', 'byte_len'],
    ['sizeMilli', 'size_milli'], ['face', 'face'], ['align', 'align'], ['rgba', 'rgba'],
    ['shift', 'shift'], ['loose', 'loose'], ['fadeY', 'fade_y'],
  ]) checkOff('TextRun', f, abi.RUN[k])

  for (const [k, f] of [
    ['ctrl', 'ctrl'], ['endW', 'end_w'], ['arc', 'arc'], ['ink', 'ink'], ['meta', 'meta'],
  ]) checkOff('StrokeInst', f, abi.STROKE[k])

  checkOff('ClipRect', 'rect', abi.CLIP.rect)
  checkOff('ClipRect', 'radii', abi.CLIP.radii)

  const a11yLayout = parsePackedStruct(a11y, 'A11yNode')
  assert.equal(abi.STRIDE.control, a11yLayout.size, 'sizeof(A11yNode) drift')
  for (const [k, f] of [
    ['id', 'id'], ['parent', 'parent'], ['x', 'x'], ['y', 'y'], ['w', 'w'], ['h', 'h'],
    ['labelAt', 'label_at'], ['labelLen', 'label_len'], ['valueAt', 'value_at'], ['valueLen', 'value_len'],
    ['posInSet', 'pos_in_set'], ['setSize', 'set_size'], ['role', 'role'], ['flags', 'flags'],
    ['reserved', 'reserved'], ['pad', 'pad'],
  ]) assert.equal(abi.A11Y[k], a11yLayout.offsets.get(f), `offsetof(A11yNode, ${f}) drift`)

  const surfLayout = parsePackedStruct(surface, 'SurfaceWire')
  assert.equal(abi.STRIDE.surface, surfLayout.size, 'sizeof(SurfaceWire) drift')
  for (const [k, f] of [
    ['slotId', 'slot_id'], ['flags', 'flags'],
    ['x', 'x'], ['y', 'y'], ['w', 'w'], ['h', 'h'],
    ['tl', 'tl'], ['tr', 'tr'], ['br', 'br'], ['bl', 'bl'],
    ['clipX', 'clip_x'], ['clipY', 'clip_y'], ['clipW', 'clip_w'], ['clipH', 'clip_h'],
    ['pad0', 'pad0'], ['pad1', 'pad1'],
  ]) assert.equal(abi.SURFACE[k], surfLayout.offsets.get(f), `offsetof(SurfaceWire, ${f}) drift`)

  const surfConsts = parseBloodConsts(surface)
  assert.equal(abi.ABI_VERSION, 2)
  assert.equal(abi.ABI_VERSION, surfConsts.get('ABI_VERSION'))
  assert.equal(abi.HEADER_WORDS, surfConsts.get('HEADER_WORDS'))
  assert.equal(abi.HEADER_BYTES, surfConsts.get('HEADER_WORDS') * 4)
  assert.equal(abi.MAX_EDIT_BYTES, surfConsts.get('MAX_EDIT_BYTES'))
  assert.equal(abi.FLAG_BUSY, surfConsts.get('FLAG_BUSY'))
  assert.equal(abi.FLAG_RING, surfConsts.get('FLAG_RING'))
  assert.equal(abi.FLAG_ANIMATING, surfConsts.get('FLAG_ANIMATING'))
  assert.equal(abi.FLAG_HAS_DEADLINE, surfConsts.get('FLAG_HAS_DEADLINE'))
  assert.equal(abi.FLAG_QUIT, surfConsts.get('FLAG_QUIT'))
  assert.equal(abi.FLAG_HAS_FOCUS_VALUE, surfConsts.get('FLAG_HAS_FOCUS_VALUE'))
  assert.equal(abi.FLAG_MODAL, surfConsts.get('FLAG_MODAL'))
  assert.equal(abi.SURFACE_VISIBLE, surfConsts.get('SURFACE_VISIBLE'))
  assert.equal(abi.SURFACE_OVERLAY, surfConsts.get('SURFACE_OVERLAY'))
  assert.equal(abi.CTRL_OVERLAY, surfConsts.get('CTRL_OVERLAY'))
  assert.ok(abi.CTRL_OVERLAY > 0 && abi.CTRL_OVERLAY <= 255, 'CTRL_OVERLAY must fit in u8')

  // Verify every `FieldOperation` variant has a matching `EDIT_*` constant, `EDIT_OP` entry,
  // and `Surface.edit` match arm.
  const foMatch = textFieldInput.match(/^pub enum FieldOperation\s*\{([^}]+)\}/m)
  assert.ok(foMatch, 'Could not find pub enum FieldOperation')
  const foVariants = foMatch[1].split(',').map(s => s.trim()).filter(Boolean)
  const editOpPairs = [
    ['select', 'EDIT_SELECT', 'Select'],
    ['type', 'EDIT_TYPE', 'Type'],
    ['paste', 'EDIT_PASTE', 'Paste'],
    ['backspace', 'EDIT_BACKSPACE', 'Backspace'],
    ['forwardDelete', 'EDIT_FORWARD_DELETE', 'ForwardDelete'],
    ['cut', 'EDIT_CUT', 'Cut'],
    ['undo', 'EDIT_UNDO', 'Undo'],
    ['redo', 'EDIT_REDO', 'Redo'],
    ['commit', 'EDIT_COMMIT', 'Commit'],
  ]
  assert.deepEqual([...foVariants].sort(), editOpPairs.map(p => p[2]).sort(), 'FieldOperation variant drift')
  const editCodes = new Set()
  for (const [k, c, variant] of editOpPairs) {
    const val = surfConsts.get(c)
    assert.equal(abi.EDIT_OP[k], val, `${c} drift`)
    assert.ok(!editCodes.has(val), `Duplicate EDIT_OP code ${val}`)
    editCodes.add(val)
    assert.match(surface, new RegExp(`\\b${c}\\s*=>\\s*\\.${variant}\\b`), `Surface.edit arm missing for ${c}`)
  }
  assert.match(previewFrame, /pub fn edit_surface\(\s*handle:\s*u64,\s*id:\s*u64,\s*time_ns:\s*u64,\s*basis:\s*u64,\s*command:\s*u32,\s*anchor:\s*u32,\s*caret:\s*u32,\s*data:\s*\[u8\]/, 'edit_surface ABI signature drift')

  const whMatch = surface.match(/pub fn write_header[\s\S]*?\n\}/)
  assert.ok(whMatch, 'Could not find write_header')
  const slots = new Map()
  for (const m of whMatch[0].matchAll(/out\[(\d+)u64\]\s*=\s*([^\n]+)/g)) {
    slots.set(Number(m[1]), m[2].trim())
  }
  const expectedWords = [
    ['abi', 0, 'ABI_VERSION'],
    ['flags', 1, 'flags'],
    ['quads', 2, 'h.quads'],
    ['tris', 3, 'h.tris'],
    ['icons', 4, 'h.icons'],
    ['runs', 5, 'h.runs'],
    ['glyphs', 6, 'h.glyphs'],
    ['strokes', 7, 'h.strokes'],
    ['images', 8, 'h.images'],
    ['clips', 9, 'h.clips'],
    ['textBytes', 10, 'h.text_bytes'],
    ['controls', 11, 'h.controls'],
    ['nameBytes', 12, 'h.name_bytes'],
    ['surfaces', 13, 'h.surfaces'],
    ['focus', 14, 'h.focus.to_u32()'],
    ['deadlineNs', 16, 'deadline_ns.to_u32()'],
    ['selectionAnchor', 18, 'h.selection_anchor'],
    ['selectionCaret', 19, 'h.selection_caret'],
    ['glassLayers', 20, 'h.glass_layers'],
    ['glyphLayers', 21, 'h.glyph_layers'],
    ['focusRev', 22, 'h.focus_rev.to_u32()'],
    ['focusValueAt', 24, 'fv_at'],
    ['focusValueLen', 25, 'fv_len'],
  ]
  for (const [k, word, expr] of expectedWords) {
    assert.equal(abi.HEADER[k], word * 4, `HEADER.${k} byte offset drift`)
    assert.equal(slots.get(word), expr, `write_header word ${word} (${k}) drift`)
  }
  assert.equal(slots.get(15), '(h.focus >> 32u64).to_u32()')
  assert.equal(slots.get(17), '(deadline_ns >> 32u64).to_u32()')
  assert.equal(slots.get(23), '(h.focus_rev >> 32u64).to_u32()')

  const gpuConsts = parseBloodConsts(`${gpuAbi}\n${uiAbi}`)
  for (const [k, c] of [
    ['rect', 'QUAD_RECT'], ['vibrancy', 'QUAD_VIBRANCY'], ['glass', 'QUAD_GLASS'],
    ['glassPill', 'QUAD_GLASS_PILL'], ['glow', 'QUAD_GLOW'], ['gradient', 'QUAD_GRADIENT'],
  ]) assert.equal(abi.QUAD_KIND[k], gpuConsts.get(c), `${c} drift`)
  assert.equal(abi.QUAD_OVERLAY, gpuConsts.get('QUAD_OVERLAY'))
  assert.equal(abi.QUAD_FROST, gpuConsts.get('QUAD_FROST'))
  assert.equal(abi.QUAD_CLIP_INDEX, gpuConsts.get('QUAD_CLIP_INDEX'))
  assert.equal(abi.QUAD_FIELD_MARK, gpuConsts.get('QUAD_FIELD_MARK'))
  assert.equal(abi.QUAD_OVERLAY_BAND_SHIFT, gpuConsts.get('QUAD_OVERLAY_BAND_SHIFT'))
  assert.equal(abi.QUAD_OVERLAY_BAND_MASK, gpuConsts.get('QUAD_OVERLAY_BAND_MASK'))
  assert.equal(gpuConsts.get('IMAGE_OVERLAY_BAND_SHIFT'), abi.QUAD_OVERLAY_BAND_SHIFT)
  assert.equal(gpuConsts.get('IMAGE_OVERLAY_BAND_MASK'), abi.QUAD_OVERLAY_BAND_MASK)
  for (const [k, c] of [
    ['line', 'STROKE_LINE'], ['bezier', 'STROKE_BEZIER'], ['arc', 'STROKE_ARC'],
  ]) assert.equal(abi.STROKE_KIND[k], gpuConsts.get(c), `${c} drift`)
  assert.equal(abi.CAP_ROUND, gpuConsts.get('CAP_ROUND'), 'CAP_ROUND drift')
  assert.equal(abi.CAP_DASH, gpuConsts.get('CAP_DASH'), 'CAP_DASH drift')
  assert.equal(gpuConsts.get('STROKE_BAND_SHIFT'), abi.QUAD_OVERLAY_BAND_SHIFT, 'STROKE_BAND_SHIFT drift')
  assert.equal(gpuConsts.get('STROKE_BAND_MASK'), abi.QUAD_OVERLAY_BAND_MASK, 'STROKE_BAND_MASK drift')
  const strokeOvMatch = canvas.match(/^pub const STROKE_OVERLAY\s*:\s*u32\s*=\s*(.+?)\s*(?:\/\/.*)?$/m)
  assert.ok(strokeOvMatch, 'Could not find pub const STROKE_OVERLAY')
  const strokeOvExpr = strokeOvMatch[1]
  const strokeOv = strokeOvExpr === 'ui.engine.QUAD_OVERLAY'
    ? gpuConsts.get('QUAD_OVERLAY')
    : /^(?:\d+|0x[0-9a-fA-F]+)(?:u32)?$/.test(strokeOvExpr)
      ? Number(strokeOvExpr.replace(/u32$/, ''))
      : undefined
  assert.equal(strokeOv, abi.QUAD_OVERLAY, 'STROKE_OVERLAY drift')
  assert.equal(abi.QUAD_OVERLAY_BAND_MASK & (abi.CAP_ROUND | abi.QUAD_OVERLAY | abi.CAP_DASH), 0, 'STROKE_BAND_MASK bit collision')
  assert.equal((abi.CAP_ROUND & abi.QUAD_OVERLAY) | (abi.CAP_ROUND & abi.CAP_DASH) | (abi.QUAD_OVERLAY & abi.CAP_DASH), 0, 'stroke cap/overlay bit collision')
  assert.equal(abi.QUAD_FIELD_MARK & (gpuConsts.get('QUAD_SQUIRCLE') | abi.QUAD_OVERLAY | abi.QUAD_FROST | abi.QUAD_CLIP_INDEX | abi.QUAD_OVERLAY_BAND_MASK | 0xffff0000), 0, 'QUAD_FIELD_MARK bit collision')
  assert.equal(abi.QUAD_OVERLAY_BAND_MASK & (gpuConsts.get('QUAD_SQUIRCLE') | abi.QUAD_OVERLAY | abi.QUAD_FROST | abi.QUAD_CLIP_INDEX | abi.QUAD_FIELD_MARK | 0xffff0000), 0, 'QUAD_OVERLAY_BAND_MASK bit collision')
  assert.equal(abi.RUN_BANDED, 8)
  assert.equal(abi.RUN_BANDED, gpuConsts.get('RUN_BANDED'))
  assert.equal(abi.RUN_CLIP_INDEX, gpuConsts.get('RUN_CLIP_INDEX'))
  assert.equal(abi.NO_CLIP, 0xffffffff)
  assert.equal(abi.NO_CLIP, gpuConsts.get('NO_CLIP'))
  assert.equal(abi.RUN_OVERLAY, 128)
  assert.equal(abi.RUN_OVERLAY, gpuConsts.get('RUN_OVERLAY'))
  assert.match(
    gpuEncode,
    /if (?:st\.)?overlay \{ ui\.engine\.RUN_OVERLAY \} else \{ 0u8 \}/,
    'gpu_encode RUN_OVERLAY bit drift',
  )
  assert.equal(abi.ICON_CLIP_INDEX, gpuConsts.get('ICON_CLIP_INDEX'))
  for (const [k, c] of [
    ['regular', 'FACE_REGULAR'], ['medium', 'FACE_MEDIUM'], ['semibold', 'FACE_SEMIBOLD'],
    ['bold', 'FACE_BOLD'], ['mono', 'FACE_MONO'], ['light', 'FACE_LIGHT'],
    ['tabularMono', 'FACE_TABULAR_MONO'], ['user', 'FACE_USER'],
  ]) assert.equal(abi.FACE[k], gpuConsts.get(c), `${c} drift`)

  const a11yConsts = parseBloodConsts(`${a11y}\n${sem}`)
  for (const [k, c] of [
    ['checked', 'CHECKED'], ['expanded', 'EXPANDED'], ['selected', 'SELECTED'],
    ['disabled', 'DISABLED'], ['selectable', 'SELECTABLE'], ['readOnly', 'READ_ONLY'],
  ]) assert.equal(abi.A11Y_FLAG[k], a11yConsts.get(c), `${c} drift`)
  for (const [name, v] of a11yConsts) {
    assert.equal(abi.CTRL_OVERLAY & v, 0, `CTRL_OVERLAY collides with a11y.${name}`)
  }

  const roleMap = new Map()
  for (const m of a11y.matchAll(/ui\.engine\.Role\.(\w+)\s*=>\s*(\d+)u8/g)) {
    roleMap.set(m[1], Number(m[2]))
  }
  for (const [k, v] of [
    ['group', 'Group'], ['grid', 'Grid'], ['scrollView', 'ScrollView'], ['list', 'List'],
    ['listItem', 'ListItem'], ['heading', 'Heading'], ['label', 'Label'], ['button', 'Button'],
    ['textField', 'TextField'], ['switch', 'Switch'], ['dialog', 'Dialog'], ['embed', 'Embed'],
  ]) assert.equal(abi.ROLE[k], roleMap.get(v), `Role.${v} drift`)

  const evConsts = parseBloodConsts(shellCore)
  for (const [k, c] of [
    ['tick', 'EV_TICK'], ['resize', 'EV_RESIZE'], ['move', 'EV_MOVE'], ['down', 'EV_DOWN'],
    ['up', 'EV_UP'], ['scroll', 'EV_SCROLL'], ['key', 'EV_KEY'], ['text', 'EV_TEXT'],
    ['menu', 'EV_MENU'], ['quit', 'EV_QUIT'], ['hotkey', 'EV_HOTKEY'], ['blur', 'EV_BLUR'],
    ['focus', 'EV_FOCUS'], ['mods', 'EV_MODS'], ['preedit', 'EV_PREEDIT'],
    ['commit', 'EV_COMMIT'], ['a11yAction', 'EV_A11Y_ACTION'],
  ]) assert.equal(abi.EV[k], evConsts.get(c), `${c} drift`)
  for (const [k, c] of [
    ['press', 'A11Y_ACT_PRESS'], ['focus', 'A11Y_ACT_FOCUS'], ['voice', 'A11Y_ACT_VOICE'],
  ]) assert.equal(abi.A11Y_ACT[k], evConsts.get(c), `${c} drift`)

  const bindings = new Map()
  for (const m of wgsl.matchAll(/@group\(0\)\s*@binding\((\d+)\)\s*var(?:<[^>]+>)?\s+(\w+)\s*:/g)) {
    bindings.set(m[2], Number(m[1]))
  }
  const group0Bindings = [
    ['uniforms', 'u'], ['quads', 'quads'], ['glyphs', 'glyphs'], ['clips', 'clips'],
    ['strokes', 'strokes'], ['images', 'images'], ['atlas', 'atlas'],
    ['atlasSamp', 'atlas_samp'], ['triangles', 'triangles'], ['targetPx', 'target_px'],
  ]
  for (const [k, name] of group0Bindings) {
    assert.equal(abi.BINDING[k], bindings.get(name), `WGSL binding @group(0) ${name} drift`)
  }
  assert.equal(bindings.size, group0Bindings.length, 'WGSL @group(0) binding count drift')
  assert.equal(abi.STRIDE.targetPx, 8, 'target_px uniform byte size drift')
  assert.match(wgsl, /@group\(0\)\s*@binding\(9\)\s*var<uniform>\s+target_px\s*:\s*vec2<f32>;/, 'target_px WGSL type drift')

  // Verify decodeWakeup collapses flags into a single legal state (Quit wins over Now, Now over At).
  assert.deepEqual(abi.decodeWakeup(0, 0n), { kind: 'idle' })
  assert.deepEqual(abi.decodeWakeup(abi.FLAG_RING, 123n), { kind: 'idle' })
  assert.deepEqual(abi.decodeWakeup(abi.FLAG_BUSY | abi.FLAG_HAS_DEADLINE, 5_000_000n), { kind: 'at', deadline: 5 })
  assert.deepEqual(abi.decodeWakeup(abi.FLAG_BUSY | abi.FLAG_ANIMATING, 5_000_000n), { kind: 'now' })
  assert.deepEqual(abi.decodeWakeup(abi.FLAG_ANIMATING | abi.FLAG_HAS_DEADLINE, 5_000_000n), { kind: 'now' })
  assert.deepEqual(abi.decodeWakeup(abi.FLAG_QUIT | abi.FLAG_ANIMATING | abi.FLAG_HAS_DEADLINE, 5_000_000n), { kind: 'idle' })
}

if (process.argv[1] && resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  await assertAbiSync()
  console.log('abi_check: ok')
}
