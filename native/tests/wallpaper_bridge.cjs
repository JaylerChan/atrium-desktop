// Exercise the actual document script in a synthetic DOM. No screen or sound device access.
const fs = require('node:fs')
const assert = require('node:assert/strict')
const vm = require('node:vm')
const header = fs.readFileSync(require.resolve('../wallpaper/bridge.h'), 'utf8')
const script = header.split('LR"JS(')[1].split(')JS"')[0]

const events = [], pauses = [], frames = new Map(), timers = new Map()
const canvas = { dispatchEvent(e) { events.push(e) } }
class MockEvent {
  constructor(type, values) { this.type = type; Object.assign(this, values) }
}
let serial = 0, now = 0, values
const window = {
  innerWidth: 1600, innerHeight: 900,
  performance: { now: () => now },
  requestAnimationFrame(f) { frames.set(++serial, f); return serial },
  cancelAnimationFrame: i => frames.delete(i),
  setTimeout(f) { timers.set(++serial, f); return serial },
  clearTimeout: i => timers.delete(i),
  document: { readyState: 'complete', elementFromPoint: () => canvas, querySelector: () => canvas },
  PointerEvent: MockEvent, MouseEvent: MockEvent, WheelEvent: MockEvent,
  wallpaperPropertyListener: {
    applyUserProperties(p) { values = p },
    setPaused(p) { pauses.push(p) }
  }
}
window.window = window
vm.runInNewContext(script, window, { timeout: 1000 })
const bridge = window.__atriumWall
const props = { theme_mode: { value: 'noc' } }
bridge.props(props)
assert.deepEqual(values, props)
bridge.input('move', 0.25, 0.75)
bridge.input('down', 0.25, 0.75)
bridge.input('click', 0.25, 0.75)
bridge.input('wheel', 0.25, 0.75, 120)
bridge.input('leave', 0, 0)
const click = events.find(e => e.type === 'click')
assert.deepEqual([click.clientX, click.clientY], [400, 675])
assert.equal(events.find(e => e.type === 'wheel').deltaY, -120)
assert.equal(events.filter(e => e.type === 'pointerleave').length, 1)
assert.equal(events.filter(e => e.type === 'pointermove').length, 1)
for (let i = 0; i < 10; ++i) {
  bridge.input('down', 0.55, 0.49)
  bridge.input('click', 0.55, 0.49, i % 2 + 1)
}
assert.equal(events.filter(e => e.type === 'click').length, 11)
assert.equal(events.filter(e => e.type === 'dblclick').length, 5)
bridge.input('down', 0.5, 0.3)
bridge.input('leave', 0, 0)
assert.equal(events.filter(e => e.type === 'pointercancel').length, 1)
assert.equal(events.filter(e => e.type === 'pointerup').length, 12)
bridge.input('down', 0.6, 0.5)
let calls = 0, audioCalls = 0
function animate() { calls++; window.requestAnimationFrame(animate) }
function dispatch(millis) {
  now = millis
  for (const [key, f] of [...timers]) { timers.delete(key); f() }
  for (const [key, f] of [...frames]) { frames.delete(key); f(now) }
}
window.wallpaperRegisterAudioListener(a => { assert.equal(a.length, 128); audioCalls++ })
bridge.rate(20)
window.requestAnimationFrame(animate)
const cancelled = window.requestAnimationFrame(() => { calls += 100 })
window.cancelAnimationFrame(cancelled)
dispatch(0)
dispatch(10)
assert.equal(calls, 1)
dispatch(50)
assert.equal(calls, 2)
bridge.rate(0)
dispatch(1000)
bridge.input('click', 0.5, 0.5)
bridge.audio(Array(128).fill(0))
assert.equal(bridge.stats().clicks, 11)
assert.equal(events.filter(e => e.type === 'pointerup').length, 13)
assert.equal(audioCalls, 0)
assert.equal(calls, 2)
bridge.rate(30)
dispatch(1033)
bridge.audio(Array(128).fill(0))
assert.equal(audioCalls, 1)
assert.equal(calls, 3)
assert.deepEqual(pauses, [false, true, false])
console.log('PASS: property delivery, pointer, click, wheel, pause, frame cap and spectrum callbacks')
