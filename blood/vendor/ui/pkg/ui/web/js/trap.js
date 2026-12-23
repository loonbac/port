const decoder = new TextDecoder()

// Reads `@__blood_last_trap = { i32 kind, i32 expr_id, ptr fn_name_or_id, i32 fn_len }`
// from freestanding wasm32 linear memory (16 bytes, align 4).
export function decodeTrap(exports) {
  if (!exports || typeof exports.__blood_last_trap_ptr !== 'function' || !exports.memory) return null
  const ptr = exports.__blood_last_trap_ptr() >>> 0
  const buf = exports.memory.buffer
  if (!ptr || ptr + 16 > buf.byteLength) return null
  const view = new DataView(buf, ptr, 16)
  const kind = view.getUint32(0, true)
  const exprId = view.getUint32(4, true)
  const fnWord = view.getUint32(8, true)
  const fnLen = view.getUint32(12, true)
  let fn = ''
  if (fnLen > 0 && fnWord + fnLen <= buf.byteLength) {
    fn = decoder.decode(new Uint8Array(buf, fnWord, fnLen))
  }
  return { kind, exprId, fnWord, fnLen, fn }
}

export function formatTrap(exports, err) {
  const trap = decodeTrap(exports)
  if (!trap || (!trap.kind && !trap.exprId && !trap.fnWord && !trap.fnLen)) {
    return err instanceof Error ? err : Error(String(err))
  }
  const where = trap.fn ? ` in ${trap.fn}` : trap.fnWord ? ` (fn #${trap.fnWord})` : ''
  return Error(`Blood Wasm trap kind=${trap.kind} expr=${trap.exprId}${where}`)
}