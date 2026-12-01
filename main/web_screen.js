// SPDX-License-Identifier: GPL-2.0-or-later
// The Mac's screen on the settings page (web_screen.c has the other side).
// The screen only watches until it's clicked; then the mouse and keys go to
// the Mac. Keys go as USB key codes, which the Mini turns into Mac keys.
(function () {
  "use strict";
  var $ = function (id) { return document.getElementById(id); };
  var desk = $("desk"), mac = $("mac"), shot = $("shot"), cv = $("scr"), pill = $("pill");
  var cmd = $("cmd"), fsb = $("fs"), kb = $("kb"), kbin = $("kbin"), clipin = $("clipin"), ask = $("ask");
  var cx = cv.getContext("2d");
  var W = 640, H = 480, img = cx.createImageData(W, H), pal = new Uint8Array(768);
  var ws = null, using = false, cmdOn = false, ctl = false, leaving = false, queue = Promise.resolve();
  var ownScreen = false;
  // Using the Mac carries over a reload of this tab (saving the settings reloads it)
  var wanted = false;
  try { wanted = sessionStorage.getItem("using") === "1"; } catch (e) {}
  function want(on) { wanted = on; try { sessionStorage.setItem("using", on ? "1" : ""); } catch (e) {} }
  var touch = matchMedia("(pointer: coarse)").matches;
  var WATCH = (touch ? "Tap" : "Click") + " to use your Mac";
  var TAKEN = "Your Mac is in use from another browser. " + (touch ? "Tap" : "Click") + " to use it here.";
  var LOST = "Can't reach your Mini. Trying again…";
  var RESTARTING = "Restarting…";
  // What Restart does, as the Mini says: "now" restarts it at once, "asks" asks
  // Mac OS first (through Maclock Status), "busy" while Mac OS is restarting
  var restart = "now";
  var ASK = {
    now: ["Restart your Mac? Anything not saved will be lost.", "Restart"],
    asks: ["Restart your Mac? Open applications will quit first and ask you to save any changes.", "Restart"],
    busy: ["Your Mac is still restarting. Restart it now? Anything not saved will be lost.", "Restart now"]
  };

  if (touch) document.body.classList.add("coarse");
  if (touch) cmd.textContent = "⌘";
  if (!(document.fullscreenEnabled || document.webkitFullscreenEnabled)) fsb.hidden = true;

  // ------------------------------------------------------------ size
  // Whole-number scales keep the Mac's pixels sharp; smaller screens fit.
  function fit() {
    var full = (document.fullscreenElement || document.webkitFullscreenElement) === shot;
    // Room left for the screen: the page's margins, the bezel, the buttons
    // below it and, side by side, the Settings window
    var aw, ah, side = innerWidth - 430 >= 640;
    if (full) { aw = innerWidth; ah = innerHeight; }
    else if (side) { aw = innerWidth - 430; ah = innerHeight - 160; }
    else { aw = Math.min(innerWidth, document.documentElement.clientWidth) - (innerWidth > 700 ? 76 : 56); ah = Infinity; }
    desk.className = side || full ? "side" : "stack";
    var s = Math.min(aw / W, ah / H);
    if (s >= 1) s = Math.floor(s);
    cv.style.width = Math.round(W * s) + "px";
    cv.style.height = Math.round(H * s) + "px";
    cv.style.imageRendering = s >= 1 ? "pixelated" : "auto";
  }
  addEventListener("resize", fit);
  document.addEventListener("fullscreenchange", function () { fit(); cv.focus(); });
  document.addEventListener("webkitfullscreenchange", fit);
  fit();

  // ------------------------------------------------------------ screen
  function screen(buf) {
    var z = new Uint8Array(buf, 1);
    queue = queue.then(function () {
      return new Response(new Blob([z]).stream().pipeThrough(new DecompressionStream("deflate"))).arrayBuffer();
    }).then(draw).catch(function (e) { console.log("screen:", e); });
  }

  function draw(ab) {
    var d = new Uint8Array(ab), v = new DataView(ab);
    var bits = d[0], flags = d[1], w = v.getUint16(2, true), h = v.getUint16(4, true);
    var rb = v.getUint16(6, true), n = v.getUint16(8, true), o = 10, i, y;
    if (w !== W || h !== H) {
      W = w; H = h; cv.width = W; cv.height = H; img = cx.createImageData(W, H); fit();
    }
    if (flags & 1) { pal.set(d.subarray(o, o + 768)); o += 768; }
    // The Mini's own screen (the Mac is paused for a disk copy): nothing to click
    var own = !!(flags & 2);
    if (own !== ownScreen) { ownScreen = own; if (own) show(""); else if (!using) show(WATCH); }
    var runs = [];
    for (i = 0; i < n; i++, o += 4) runs.push([v.getUint16(o, true), v.getUint16(o + 2, true)]);
    var top = H, bottom = -1;
    for (i = 0; i < n; i++) {
      var y0 = runs[i][0], c = runs[i][1];
      top = Math.min(top, y0); bottom = Math.max(bottom, y0 + c - 1);
      for (y = y0; y < y0 + c; y++, o += rb) row(d, o, flags & 2 ? 565 : bits, y * W * 4);
    }
    if (bottom >= top) cx.putImageData(img, 0, 0, 0, top, W, bottom - top + 1);
  }

  function row(d, o, bits, p) {
    var px = img.data, x, c, k;
    if (bits === 565) {	// the Mini's own picture: little-endian RRRRRGGGGGGBBBBB
      for (x = 0; x < W; x++, o += 2, p += 4) {
        c = d[o] | d[o + 1] << 8;
        px[p] = (c >> 11) * 8.23; px[p + 1] = (c >> 5 & 63) * 4.05; px[p + 2] = (c & 31) * 8.23; px[p + 3] = 255;
      }
      return;
    }
    if (bits === 16) {	// big-endian 0RRRRRGGGGGBBBBB
      for (x = 0; x < W; x++, o += 2, p += 4) {
        c = d[o] << 8 | d[o + 1];
        px[p] = (c >> 10 & 31) * 8.23; px[p + 1] = (c >> 5 & 31) * 8.23; px[p + 2] = (c & 31) * 8.23; px[p + 3] = 255;
      }
      return;
    }
    var per = 8 / bits, mask = (1 << bits) - 1;
    for (x = 0; x < W; x++, p += 4) {
      k = (d[o + (x / per | 0)] >> (8 - bits * (x % per + 1)) & mask) * 3;
      px[p] = pal[k]; px[p + 1] = pal[k + 1]; px[p + 2] = pal[k + 2]; px[p + 3] = 255;
    }
  }

  // ------------------------------------------------------------ connection
  function send(s) { if (ws && ws.readyState === 1) ws.send(s); }

  var shown = "";
  function show(text) {
    shown = text || "";
    var t = restart === "busy" && shown !== LOST ? RESTARTING : shown;
    pill.textContent = t;
    pill.hidden = !t;
  }

  function state(s) {
    using = s === "using";
    mac.classList.toggle("using", using);
    if (using) { want(true); show(""); cv.focus(); }
    else {
      if (s === "taken") want(false);
      cmdUp();
      mods = { 225: false, 226: false, 224: false };
      show(ownScreen ? "" : s === "taken" ? TAKEN : WATCH);
    }
  }

  // The Mini says something at least every 2 s; a board that restarts never
  // closes the connection, so silence is how the page knows it's gone
  var heard = 0;
  function connect() {
    if (ws || document.hidden) return;
    ws = new WebSocket((location.protocol === "https:" ? "wss://" : "ws://") + location.host + "/screen");
    ws.binaryType = "arraybuffer";
    heard = performance.now();
    ws.onopen = function () { heard = performance.now(); if (wanted) send("use"); };
    ws.onmessage = function (m) {
      heard = performance.now();
      shot.classList.remove("lost");
      if (m.data === ".") return;
      if (typeof m.data !== "string") screen(m.data);
      else if (m.data.slice(0, 8) === "restart ") { restart = m.data.slice(8); show(shown); if (ask.open) asking(); }
      else state(m.data);
    };
    ws.onclose = lost;
  }
  function lost() {
    if (ws) { ws.onclose = ws.onmessage = null; try { ws.close(); } catch (e) {} ws = null; }
    using = false; mac.classList.remove("using"); cmdUp();
    shot.classList.add("lost");
    show(LOST);
    setTimeout(connect, 2000);
  }
  // 10 s, not less: a settings page fetching a chime holds up the server meanwhile
  setInterval(function () { if (ws && performance.now() - heard > 10000) lost(); }, 1000);

  // A page out of sight (another tab, a phone asleep) lets go of the screen at
  // once, before a phone stops it, so it doesn't keep one of the Mini's few
  // connections; back in sight, it picks it up again, and the Mac too if it was
  // using it
  document.addEventListener("visibilitychange", function () {
    if (!document.hidden) { connect(); return; }
    if (!ws) return;
    ws.onclose = ws.onmessage = null;
    try { ws.close(); } catch (e) {}
    ws = null;
    using = false; mac.classList.remove("using"); cmdUp();
  });

  function take() { send("use"); }

  // ------------------------------------------------------------ mouse
  function at(e) {
    var r = cv.getBoundingClientRect();
    var x = (e.clientX - r.left) * W / r.width | 0, y = (e.clientY - r.top) * H / r.height | 0;
    return [Math.max(0, Math.min(W - 1, x)), Math.max(0, Math.min(H - 1, y))];
  }
  var moved = null, raf = 0;
  function flush() { raf = 0; if (moved) { send("m " + moved[0] + " " + moved[1]); moved = null; } }

  cv.addEventListener("pointermove", function (e) {
    if (!using) return;
    moved = at(e);
    if (!raf) raf = requestAnimationFrame(flush);
  });
  cv.addEventListener("pointerdown", function (e) {
    e.preventDefault();
    if (!using) { take(); return; }	// the click that takes the Mac doesn't click it
    cv.focus();
    cv.setPointerCapture(e.pointerId);
    moved = at(e); flush();
    if (e.button === 2) { send("k 224 1"); ctl = true; }	// right click: Mac OS 8's Control-click
    send("b 1");
  });
  function release() {
    if (!using) return;
    flush();
    send("b 0");
    if (ctl) { send("k 224 0"); ctl = false; }
    cmdUp();
  }
  cv.addEventListener("pointerup", release);
  cv.addEventListener("pointercancel", release);	// a pinch, or the browser took the touch
  cv.addEventListener("lostpointercapture", release);
  cv.addEventListener("contextmenu", function (e) { e.preventDefault(); });

  // ------------------------------------------------------------ keys
  var K = {}, i, az = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
  for (i = 0; i < 26; i++) K["Key" + az[i]] = 4 + i;
  for (i = 1; i < 10; i++) K["Digit" + i] = 29 + i;
  for (i = 1; i < 13; i++) K["F" + i] = 57 + i;
  for (i = 1; i < 10; i++) K["Numpad" + i] = 88 + i;
  var more = {
    Digit0: 39, Enter: 40, Escape: 41, Backspace: 42, Tab: 43, Space: 44, Minus: 45, Equal: 46,
    BracketLeft: 47, BracketRight: 48, Backslash: 49, IntlHash: 50, Semicolon: 51, Quote: 52,
    Backquote: 53, Comma: 54, Period: 55, Slash: 56, CapsLock: 57, PrintScreen: 70, ScrollLock: 71,
    Pause: 72, Insert: 73, Help: 73, Home: 74, PageUp: 75, Delete: 76, End: 77, PageDown: 78,
    ArrowRight: 79, ArrowLeft: 80, ArrowDown: 81, ArrowUp: 82, NumLock: 83, NumpadDivide: 84,
    NumpadMultiply: 85, NumpadSubtract: 86, NumpadAdd: 87, NumpadEnter: 88, Numpad0: 98,
    NumpadDecimal: 99, IntlBackslash: 100, NumpadEqual: 103,
    ControlLeft: 224, ShiftLeft: 225, AltLeft: 226, MetaLeft: 227,
    ControlRight: 228, ShiftRight: 229, AltRight: 230, MetaRight: 231
  };
  for (var k in more) K[k] = more[k];

  function ours() {
    var a = document.activeElement;
    return using && (a === cv || a === clipin || (document.fullscreenElement || document.webkitFullscreenElement) === shot);
  }
  function tap(u) { send("k " + u + " 1"); setTimeout(function () { send("k " + u + " 0"); }, 50); }

  // Shift, Option and Control as the browser says they are with each key, in
  // case their own presses were missed (held before the page had the keys)
  var mods = { 225: false, 226: false, 224: false };
  function syncMods(e) {
    var now = { 225: e.shiftKey, 226: e.altKey, 224: e.ctrlKey };
    for (var m in now) if (now[m] !== mods[m]) { send("k " + m + (now[m] ? " 1" : " 0")); mods[m] = now[m]; }
  }

  // Keys other than modifiers the Mac has down. While Command is down, a Mac's
  // browser never says a key went up, so those are let go when Command goes
  // down or up, and keys pressed with Command are tapped
  var downKeys = {};
  function upAll() { for (var d in downKeys) send("k " + d + " 0"); downKeys = {}; }
  function isCommand(u) { return u === 227 || u === 231; }
  // Caps lock: a Mac's key stays down while locked. Browsers on a Mac already
  // send it that way; elsewhere it's down and up per press, so ask its state
  function caps(e) { send("k 57 " + (e.getModifierState && e.getModifierState("CapsLock") ? 1 : 0)); }

  // Paste: the browser's own paste keys (Command-V on a Mac, Control-V
  // elsewhere) land in a hidden text box, so the page gets the clipboard; the
  // text goes to the Mini, then the Mac gets Command-V (clip_esp32.cpp)
  var macHost = /Mac|iPhone|iPad|iPod/.test(navigator.platform || navigator.userAgent);
  var pasting = 0;
  function isPaste(e) {
    return e.code === "KeyV" && !e.altKey && (macHost ? e.metaKey && !e.ctrlKey : e.ctrlKey && !e.metaKey);
  }
  function macPaste(text) {
    if (text) send("p " + text.slice(0, 32000));
    if (macHost) tap(25);	// Command is already down on the Mac
    else { send("k 224 0"); mods[224] = false; send("k 227 1"); tap(25); setTimeout(function () { send("k 227 0"); }, 100); }
  }
  document.addEventListener("paste", function (e) {
    if (!using || !pasting) return;
    e.preventDefault();
    clearTimeout(pasting);
    pasting = 0;
    macPaste(e.clipboardData && e.clipboardData.getData("text/plain"));
    clipin.value = "";
    cv.focus();
  });

  document.addEventListener("keydown", function (e) {
    if (!ours()) return;
    var u = K[e.code];
    if (u === undefined) return;
    if (isPaste(e)) {
      if (e.repeat || pasting) return;
      // Not preventDefault: the browser pastes, into the box. Set before the
      // focus moves, so the canvas losing it doesn't let go of Command
      pasting = setTimeout(function () { pasting = 0; cv.focus(); }, 1000);
      clipin.focus();
      return;
    }
    e.preventDefault();
    if (e.repeat) return;	// the Mac repeats keys itself
    if (u === 57) { caps(e); return; }
    if (isCommand(u)) upAll();
    if (u >= 224) { if (mods[u & ~4] !== undefined) mods[u & ~4] = true; }
    else syncMods(e);
    if ((e.metaKey || cmdOn) && u < 224) { tap(u); setTimeout(cmdUp, 60); return; }
    send("k " + u + " 1");
    if (u < 224) downKeys[u] = 1;
  });
  document.addEventListener("keyup", function (e) {
    if (!ours()) return;	// losing the keyboard already let everything go
    var u = K[e.code];
    if (u === undefined) return;
    e.preventDefault();
    if (u === 57) { caps(e); return; }
    if (isCommand(u)) upAll();
    if (u >= 224 && mods[u & ~4] !== undefined) mods[u & ~4] = false;
    send("k " + u + " 0");	// the Mini ignores keys that aren't down
    delete downKeys[u];
  });
  // Anything held when the page loses the keyboard is let go
  function letGo() { send("r"); mods = { 225: false, 226: false, 224: false }; downKeys = {}; }
  cv.addEventListener("blur", function () { if (using && !cmdOn && !pasting) letGo(); });
  addEventListener("blur", function () { if (using) { letGo(); cmdUp(); } });

  // The on-screen Command key: down until the next key or click
  function cmdUp() {
    if (!cmdOn) return;
    cmdOn = false; cmd.classList.remove("on");
    send("k 227 0");
  }
  cmd.addEventListener("click", function () {
    if (!using) take();
    if (cmdOn) cmdUp();
    else { cmdOn = true; cmd.classList.add("on"); send("k 227 1"); }
    if (!touch) cv.focus();
  });

  // ------------------------------------------------------------ buttons
  // The open dialog changes with what Restart does, so it never promises what won't happen
  function asking() {
    var a = ASK[restart] || ASK.now;
    ask.querySelector("p").textContent = a[0];
    $("yes").textContent = a[1];
  }
  $("restart").addEventListener("click", function () { asking(); ask.showModal(); });
  $("no").addEventListener("click", function () { ask.close(); });
  $("yes").addEventListener("click", function () {
    ask.close();
    send("use"); send("restart");
  });

  fsb.addEventListener("click", function () {
    if (!using) take();
    var go = shot.requestFullscreen ? shot.requestFullscreen() : (shot.webkitRequestFullscreen && shot.webkitRequestFullscreen());
    if (go && go.then) go.then(function () {
      // Chrome can let a full-screen page have the keys it normally keeps (Command-W)
      if (navigator.keyboard && navigator.keyboard.lock) navigator.keyboard.lock().catch(function () {});
    }).catch(function () {});
  });

  // A phone's keyboard, through a hidden text field that always holds one space
  kbin.value = " ";
  kb.addEventListener("click", function () { if (!using) take(); kbin.focus(); });
  kbin.addEventListener("input", function (e) {
    var t = kbin.value;
    if (t.length < 1) tap(42);	// the space went: delete
    else if (e.inputType === "insertFromPaste" || t.length > 3) {	// pasted: a real paste
      send("k 227 1"); macPaste(t.slice(1)); setTimeout(function () { send("k 227 0"); }, 100);
    }
    else for (var j = 1; j < t.length; j++) { var c = t.charCodeAt(j); if (c < 128) send("c " + c); }
    kbin.value = " ";
    if (cmdOn) setTimeout(cmdUp, 60);
  });
  kbin.addEventListener("keydown", function (e) { if (e.key === "Enter") { e.preventDefault(); tap(40); } });

  // Closing the tab while using the Mac asks first; saving the settings doesn't
  document.addEventListener("submit", function () { leaving = true; });
  addEventListener("beforeunload", function (e) { if (using && !leaving) { e.preventDefault(); e.returnValue = ""; } });

  show(WATCH);
  connect();
})();
