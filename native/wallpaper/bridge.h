#pragma once

namespace atrium::wallpaper {
// No window.chrome.webview bridge: the host only publishes values to the current document.
// Native visibility / suspension is the fallback for pages that ignore setPaused.
constexpr wchar_t kBridge[] = LR"JS((() => {
  'use strict';
  const raw = window.requestAnimationFrame.bind(window);
  const cancel = window.cancelAnimationFrame.bind(window);
  const pending = new Map();
  let id = 0, active = true, fps = 30, last = -Infinity, frame = 0, timer = 0, ticks = 0, audio;
  function schedule() {
    if (!active || frame || timer || !pending.size) return;
    const wait = 1000/fps - (performance.now()-last) - 7;
    if (wait > 1) timer = setTimeout(() => { timer=0; if (active) frame=raw(run); }, wait);
    else frame = raw(run);
  }
  function run(t) {
    frame=0;
    if (!active) return;
    if (t-last < 1000/fps - 1.5) { schedule(); return; }
    last=t;
    ticks++;
    for (const n of Array.from(pending.keys())) {
      const cb=pending.get(n);
      pending.delete(n);
      if (cb) { try { cb(t); } catch (e) { console.error(e); } }
    }
    schedule();
  }
  window.requestAnimationFrame = cb => { pending.set(++id,cb); schedule(); return id; };
  window.cancelAnimationFrame = n => pending.delete(n);
  window.wallpaperRegisterAudioListener = cb => { if (typeof cb==='function') audio=cb; };
  let previous=null, pressed=null, lastClick=null, moves=0, clicks=0, wheel=0, errors=0;
  let lastX=0, lastY=0;
  window.addEventListener?.('error', ()=>{ errors++; }, true);
  function input(kind,x,y,delta) {
    if (!active) return;
    // Never send other windows' coordinates to the local document.
    const px=kind==='leave'?lastX:x*innerWidth, py=kind==='leave'?lastY:y*innerHeight;
    lastX=px; lastY=py;
    const target=kind==='leave'?null:document.elementFromPoint(px,py);
    const send=(el,type,buttons,extra={})=>{
      if (!el) return;
      const init={clientX:px,clientY:py,buttons,button:0,bubbles:true,cancelable:true,
                  pointerId:1,pointerType:'mouse',isPrimary:true,...extra};
      const EventClass=type==='wheel'?WheelEvent:type.startsWith('pointer')?PointerEvent:MouseEvent;
      el.dispatchEvent(new EventClass(type,init));
    };
    // Resolve a press even when the pointer moves over an icon, a window or another monitor.
    if (!target && pressed) {
      send(pressed,'pointercancel',0);
      send(pressed,'pointerup',0);
      send(pressed,'mouseup',0);
      pressed=null;
    }
    if (target!==previous) {
      for (const type of ['pointerout','mouseout','pointerleave','mouseleave']) send(previous,type,0);
      for (const type of ['pointerover','mouseover','pointerenter','mouseenter']) send(target,type,pressed?1:0);
      previous=target;
    }
    if (!target) { lastClick=null; return; }
    if (kind==='move') { moves++; send(target,'pointermove',pressed?1:0); send(target,'mousemove',pressed?1:0); }
    if (kind==='down') { pressed=target; send(target,'pointerdown',1); send(target,'mousedown',1); }
    if ((kind==='up' || kind==='click') && pressed) {
      const down=pressed;
      pressed=null;
      send(down,'pointerup',0); send(down,'mouseup',0);
      if (kind==='click' && down===target) {
        const twice=delta===2 && lastClick===target;
        clicks++;
        send(target,'click',0,{detail:twice?2:1});
        if (twice) send(target,'dblclick',0,{detail:2});
        lastClick=twice?null:target;
      } else lastClick=null;
    }
    if (kind==='wheel') { wheel++; send(target,'wheel',0,{deltaY:-delta}); }
  }
  Object.defineProperty(window,'__atriumWall',{ value:Object.freeze({
    props(p) { window.wallpaperPropertyListener?.applyUserProperties?.(p); },
    rate(n) {
      if (active && n===0) input('leave',0,0,0);
      active=n>0; fps=n||30;
      if (!active) { clearTimeout(timer); cancel(frame); timer=frame=0; }
      try { window.wallpaperPropertyListener?.setPaused?.(!active); } catch {}
      if (active) schedule();
    },
    audio(a) { if(active && audio) audio(a); },
    input,
    stats() { return {ticks,moves,clicks,wheel,canvas:!!document.querySelector('canvas'),audioListener:!!audio,
                      properties:!!window.wallpaperPropertyListener, errors, ready:document.readyState==='complete'}; }
  })});
})())JS";
} // namespace atrium::wallpaper
