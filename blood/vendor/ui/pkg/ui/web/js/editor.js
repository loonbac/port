// DOM selection is UTF-16, Blood uses UTF-8. Keep native clipboard, drag
// selection, autocorrect and preedit. Only the committed range mutates Blood.
import { EDIT_OP } from './abi.js'

const encode = new TextEncoder()
const decode = new TextDecoder('utf-8', { ignoreBOM: true })
const segmenter = typeof Intl !== 'undefined' && typeof Intl.Segmenter === 'function'
  ? new Intl.Segmenter('und', { granularity: 'grapheme' })
  : null
const bytesTo = (s, n) => encode.encode(s.slice(0, n)).length
const unitsTo = (s, n) => decode.decode(encode.encode(s).subarray(0, n)).length

function graphemes(s) {
  return [...segmenter.segment(s)].map(x => x.segment)
}

// Computes a UTF-8 byte splice `[startByte, endByte) -> replacement` aligned to
// whole grapheme clusters so Blood's boundary snapping never truncates a shared base
// scalar or emoji. Falls back to full-string replacement without `Intl.Segmenter`.
function diffGraphemes(prev, next) {
  if (!segmenter) return [0, encode.encode(prev).length, next]
  const prevG = graphemes(prev)
  const nextG = graphemes(next)
  const minLen = Math.min(prevG.length, nextG.length)
  let start = 0
  while (start < minLen && prevG[start] === nextG[start]) start++
  let suffix = 0
  const maxSuffix = minLen - start
  while (suffix < maxSuffix && prevG[prevG.length - 1 - suffix] === nextG[nextG.length - 1 - suffix]) suffix++
  const left = prevG.length - suffix
  const right = nextG.length - suffix
  const startByte = encode.encode(prevG.slice(0, start).join('')).length
  const endByte = encode.encode(prevG.slice(0, left).join('')).length
  return [startByte, endByte, nextG.slice(start, right).join('')]
}

export function bindEditor(b, id, commit, onCompositionSettled = null) {
  let composing = false, canceledComposition = false, reparenting = false, current = '', anchor = 0, caret = 0, rev = 0n
  let pendingSync = null
  b.autocomplete = 'off'
  b.spellcheck = false
  b.isComposing = () => composing
  b.setReparenting = v => { reparenting = !!v }
  const cancelComposition = (notify = true) => {
    if (!composing) return
    composing = false
    canceledComposition = true
    if (pendingSync) flushPending(false)
    else if (b.value !== current) b.value = current
    if (notify) onCompositionSettled?.()
  }
  b.cancelComposition = cancelComposition
  const range = () => {
    const a = bytesTo(current, b.selectionStart), z = bytesTo(current, b.selectionEnd)
    return b.selectionDirection === 'backward' ? [z, a] : [a, z]
  }
  const edit = (op, text = '') => commit(id, op, ...range(), text, rev)
  const isCompInput = e => !!e && (e.isComposing === true ||
    e.inputType === 'insertCompositionText' || e.inputType === 'deleteCompositionText' ||
    e.inputType === 'insertFromComposition' || e.inputType === 'deleteByComposition')
  const applySync = (value, focused, nextRev, nextAnchor, nextCaret, updateSelection = true) => {
    current = value
    if (b.value !== current) b.value = current
    rev = nextRev
    if (!focused) return
    anchor = nextAnchor
    caret = nextCaret
    if (!updateSelection || b.readOnly) return
    const a = unitsTo(current, anchor), z = unitsTo(current, caret)
    if (b.selectionStart !== Math.min(a, z) || b.selectionEnd !== Math.max(a, z) ||
        (a !== z && (b.selectionDirection === 'backward') !== (a > z))) {
      b.setSelectionRange(Math.min(a, z), Math.max(a, z), a > z ? 'backward' : 'forward')
    }
  }
  const flushPending = (updateSelection = true) => {
    if (!pendingSync) return
    const snap = pendingSync
    pendingSync = null
    applySync(snap.value, snap.focused, snap.rev, snap.anchor, snap.caret, updateSelection)
  }
  const select = () => {
    if (b.readOnly || composing || reparenting || document.activeElement !== b || current !== b.value) return
    const [a, z] = range()
    if (a !== anchor || z !== caret) commit(id, EDIT_OP.select, a, z, '', rev)
  }
  b.onselect = b.onselectionchange = select
  b.onkeydown = e => {
    if (b.readOnly || e.isComposing || composing || e.altKey || !(e.metaKey || e.ctrlKey)) return
    const key = e.key.toLowerCase()
    if (key === 'z' || key === 'y') {
      canceledComposition = false
      e.preventDefault()
      edit(key === 'y' || e.shiftKey ? EDIT_OP.redo : EDIT_OP.undo)
    }
  }
  b.onbeforeinput = e => {
    if (b.readOnly || composing || e.isComposing) return
    if (!isCompInput(e)) canceledComposition = false
    if (!e.cancelable) return
    const op = {
      insertText: EDIT_OP.type,
      deleteContentBackward: EDIT_OP.backspace,
      deleteContentForward: EDIT_OP.forwardDelete,
      deleteByCut: EDIT_OP.cut,
      historyUndo: EDIT_OP.undo,
      historyRedo: EDIT_OP.redo,
    }[e.inputType]
    if (op === undefined || (op === EDIT_OP.type && !e.data)) return
    e.preventDefault()
    edit(op, e.data ?? '')
  }
  b.onpaste = e => {
    if (b.readOnly || composing || !e.clipboardData) return
    canceledComposition = false
    e.preventDefault()
    edit(EDIT_OP.paste, e.clipboardData.getData('text/plain'))
  }
  // Native edits that cannot be cancelled (including IME) arrive as a full value.
  // Diff whole grapheme clusters against the revision `current` was last synced from.
  const reconcile = (fromComposition = false) => {
    if (composing) return
    if (b.readOnly || canceledComposition) {
      if (fromComposition) canceledComposition = false
      if (pendingSync) flushPending(false)
      else if (b.value !== current) b.value = current
      return
    }
    if (b.value === current) {
      flushPending(true)
      return
    }
    const [startByte, endByte, replacement] = diffGraphemes(current, b.value)
    const op = replacement.length === 0 ? EDIT_OP.cut : (fromComposition ? EDIT_OP.commit : EDIT_OP.paste)
    pendingSync = null
    commit(id, op, startByte, endByte, replacement, rev)
  }
  const finishComposition = () => {
    if (composing) return
    try { reconcile(true) } finally { onCompositionSettled?.() }
  }
  b.oninput = e => {
    if (reparenting) return
    if (canceledComposition && !b.readOnly && e && e.isComposing === false && !isCompInput(e)) {
      canceledComposition = false
    }
    reconcile(false)
  }
  b.oncompositionstart = () => {
    if (b.readOnly) return
    canceledComposition = false
    composing = true
  }
  b.oncompositionend = () => {
    composing = false
    if (reparenting) queueMicrotask(finishComposition)
    else finishComposition()
  }
  b.onblur = () => {
    if (reparenting) return
    canceledComposition = false
    if (!composing) return
    composing = false
    if (pendingSync) flushPending(false)
    else if (b.value !== current) b.value = current
    onCompositionSettled?.()
  }
  const sync = (c, frame) => {
    const focused = frame.focus === id
    const nextRev = focused ? (frame.focusRev ?? 0n) : (pendingSync ? pendingSync.rev : rev)
    const nextAnchor = focused ? frame.selection[0] : (pendingSync ? pendingSync.anchor : anchor)
    const nextCaret = focused ? frame.selection[1] : (pendingSync ? pendingSync.caret : caret)
    if (composing) {
      if (b.readOnly) {
        cancelComposition(false)
      } else {
        pendingSync = { value: c.value, focused, rev: nextRev, anchor: nextAnchor, caret: nextCaret }
        return
      }
    }
    pendingSync = null
    applySync(c.value, focused, nextRev, nextAnchor, nextCaret, true)
  }
  sync.rev = () => rev
  return sync
}
