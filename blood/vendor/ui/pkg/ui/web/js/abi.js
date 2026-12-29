// Single JS definition of the `pkg/ui/web` + `pkg/ui` wire contract.
// Verified directly against `pkg/ui/mac/ui_types.h`, `pkg/ui/*.blood`,
// `pkg/ui/linux/shaders.wgsl.inc`, and `pkg/ui/web/surface.blood` by `abi_check.js`.

export const ABI_VERSION = 2
export const HEADER_WORDS = 32
export const HEADER_BYTES = HEADER_WORDS * 4
export const MAX_EDIT_BYTES = 1048576

export const FLAG_BUSY = 1
export const FLAG_RING = 2
export const FLAG_ANIMATING = 4
export const FLAG_HAS_DEADLINE = 8
export const FLAG_QUIT = 16
export const FLAG_HAS_FOCUS_VALUE = 32
export const FLAG_MODAL = 64

export const SURFACE_VISIBLE = 1
export const SURFACE_OVERLAY = 2

export const CTRL_OVERLAY = 128

export const QUAD_KIND = Object.freeze({
  rect: 0,
  vibrancy: 1,
  glass: 2,
  glassPill: 3,
  glow: 4,
  gradient: 5,
})

export const STROKE_KIND = Object.freeze({
  line: 0,
  bezier: 1,
  arc: 2,
})

export const QUAD_OVERLAY = 4
export const QUAD_FROST = 16
export const QUAD_CLIP_INDEX = 32
export const QUAD_FIELD_MARK = 64
export const QUAD_OVERLAY_BAND_SHIFT = 8
export const QUAD_OVERLAY_BAND_MASK = 0xff00
export const CAP_ROUND = 1
export const CAP_DASH = 16
export const RUN_BANDED = 8
export const RUN_CLIP_INDEX = 64
export const RUN_OVERLAY = 128
export const NO_CLIP = 0xffffffff
export const ICON_CLIP_INDEX = 64

export const EDIT_OP = Object.freeze({
  select: 0,
  type: 1,
  paste: 2,
  backspace: 3,
  forwardDelete: 4,
  cut: 5,
  undo: 6,
  redo: 7,
  commit: 8,
})

export const HEADER = Object.freeze({
  abi: 0,
  flags: 4,
  quads: 8,
  tris: 12,
  icons: 16,
  runs: 20,
  glyphs: 24,
  strokes: 28,
  images: 32,
  clips: 36,
  textBytes: 40,
  controls: 44,
  nameBytes: 48,
  surfaces: 52,
  focus: 56,
  deadlineNs: 64,
  selectionAnchor: 72,
  selectionCaret: 76,
  glassLayers: 80,
  glyphLayers: 84,
  focusRev: 88,
  focusValueAt: 96,
  focusValueLen: 100,
})

export const STRIDE = Object.freeze({
  quad: 80,
  tri: 64,
  icon: 48,
  run: 64,
  glyph: 32,
  stroke: 64,
  image: 64,
  clip: 32,
  control: 64,
  surface: 64,
  uniforms: 16,
  targetPx: 8,
})

export const QUAD = Object.freeze({
  rect: 0,
  clip: 16,
  kind: 32,
  flags: 36,
  radii: 40,
  border: 48,
  fill: 56,
  secondInk: 64,
  shadow: 72,
})

export const RUN = Object.freeze({
  rect: 0,
  clip: 16,
  byteOff: 32,
  byteLen: 36,
  sizeMilli: 40,
  face: 42,
  align: 43,
  rgba: 44,
  shift: 48,
  loose: 56,
  fadeY: 60,
})

export const STROKE = Object.freeze({
  ctrl: 0,
  endW: 16,
  arc: 32,
  ink: 40,
  meta: 48,
})

export const CLIP = Object.freeze({
  rect: 0,
  radii: 16,
})

export const A11Y = Object.freeze({
  id: 0,
  parent: 8,
  x: 16,
  y: 20,
  w: 24,
  h: 28,
  labelAt: 32,
  labelLen: 36,
  valueAt: 40,
  valueLen: 44,
  posInSet: 48,
  setSize: 52,
  role: 56,
  flags: 57,
  reserved: 58,
  pad: 60,
})

export const SURFACE = Object.freeze({
  slotId: 0,
  flags: 4,
  x: 8,
  y: 12,
  w: 16,
  h: 20,
  tl: 24,
  tr: 28,
  br: 32,
  bl: 36,
  clipX: 40,
  clipY: 44,
  clipW: 48,
  clipH: 52,
  pad0: 56,
  pad1: 60,
})

export const ROLE = Object.freeze({
  group: 0,
  grid: 1,
  scrollView: 2,
  list: 3,
  listItem: 4,
  heading: 5,
  label: 6,
  button: 7,
  textField: 8,
  switch: 9,
  dialog: 10,
  embed: 11,
})

export const A11Y_FLAG = Object.freeze({
  checked: 1,
  expanded: 2,
  selected: 4,
  disabled: 8,
  selectable: 16,
  readOnly: 32,
})

export const FACE = Object.freeze({
  regular: 0,
  medium: 1,
  semibold: 2,
  bold: 3,
  mono: 4,
  light: 5,
  tabularMono: 6,
  user: 16,
})

export const EV = Object.freeze({
  tick: 1,
  resize: 2,
  move: 3,
  down: 4,
  up: 5,
  scroll: 6,
  key: 7,
  text: 8,
  menu: 9,
  quit: 10,
  hotkey: 11,
  blur: 12,
  focus: 13,
  mods: 14,
  preedit: 15,
  commit: 16,
  a11yAction: 17,
})

export const A11Y_ACT = Object.freeze({
  press: 1,
  focus: 2,
  voice: 3,
})

export const BINDING = Object.freeze({
  uniforms: 0,
  quads: 1,
  glyphs: 2,
  clips: 3,
  strokes: 4,
  images: 5,
  atlas: 6,
  atlasSamp: 7,
  triangles: 8,
  targetPx: 9,
})

// Decodes the ABI v2 header flag/deadline pair into a single wakeup union.
export function decodeWakeup(flags, deadlineNs) {
  if (flags & FLAG_QUIT) return { kind: 'idle' }
  if (flags & FLAG_ANIMATING) return { kind: 'now' }
  if (flags & FLAG_HAS_DEADLINE) return { kind: 'at', deadline: Number(deadlineNs) / 1e6 }
  return { kind: 'idle' }
}
