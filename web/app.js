'use strict';
(function () {
  // ------------------------------------------------------------ helpers
  const $ = (id) => document.getElementById(id);
  const S = {
    state: null, tab: 'now', player: 0, fails: 0, authed: false, pinRequired: false,
    cfg: null, keymap: null, gamesLoaded: false,
  };

  function h(tag, props, ...kids) {
    const e = document.createElement(tag);
    if (props) {
      for (const k of Object.keys(props)) {
        const v = props[k];
        if (v === null || v === undefined || v === false) continue;
        if (k === 'class') e.className = v;
        else if (k === 'text') e.textContent = v;
        else if (k.startsWith('on')) e.addEventListener(k.slice(2), v);
        else if (k === 'value' || k === 'checked' || k === 'disabled' || k === 'hidden' || k === 'selected' || k === 'type' || k === 'title') e[k] = v;
        else e.setAttribute(k, v === true ? '' : String(v));
      }
    }
    const add = (c) => {
      if (c === null || c === undefined || c === false) return;
      if (Array.isArray(c)) { c.forEach(add); return; }
      e.appendChild(c instanceof Node ? c : document.createTextNode(String(c)));
    };
    kids.forEach(add);
    return e;
  }
  function clear(el) { while (el.firstChild) el.removeChild(el.firstChild); return el; }

  function toast(msg, kind) {
    const t = h('div', { class: 'toast ' + (kind || ''), text: msg });
    $('toasts').appendChild(t);
    setTimeout(() => t.remove(), kind === 'bad' ? 7000 : 3500);
  }

  class ApiFail extends Error {
    constructor(msg, status, data) { super(msg); this.status = status; this.data = data || {}; }
  }

  async function api(method, path, body, opts) {
    opts = opts || {};
    const ctl = new AbortController();
    const timer = setTimeout(() => ctl.abort(), opts.timeout || 20000);
    let res;
    try {
      const init = { method, credentials: 'same-origin', signal: ctl.signal, headers: {}, cache: 'no-store' };
      if (method === 'POST') {
        init.headers['Content-Type'] = 'application/json';
        init.body = JSON.stringify(body || {});
        if (opts.keepalive) init.keepalive = true;
      }
      res = await fetch(path, init);
    } catch (e) {
      throw new ApiFail(e.name === 'AbortError' ? 'The device did not answer in time' : 'Cannot reach the device', 0);
    } finally { clearTimeout(timer); }
    let data = null;
    try { data = await res.json(); } catch (e) { data = null; }
    if (res.status === 401 && data && data.pin_required) { showPin(); }
    if (!res.ok) throw new ApiFail((data && data.error) || ('Error ' + res.status), res.status, data);
    return data || {};
  }
  const get = (p) => api('GET', p);
  const post = (p, b, o) => api('POST', p, b, o);

  // a call that may answer with a job to wait for
  async function waitJob(first) {
    let j = first;
    for (let i = 0; i < 600 && j && j.state === 'running'; i++) {
      await sleep(i < 5 ? 600 : 1500);
      j = await get('/api/jobs/' + j.id);
    }
    if (j && j.state === 'error') throw new ApiFail(j.error, 400);
    return j ? j.result : null;
  }
  const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
  const safe = (fn) => async (...a) => { try { return await fn(...a); } catch (e) { toast(e.message, 'bad'); } };

  function confirmBox(title, text, okLabel, danger) {
    return new Promise((resolve) => {
      const m = $('modal');
      const done = (v) => { m.hidden = true; clear(m); resolve(v); };
      clear(m).appendChild(h('div', { class: 'box', role: 'dialog', 'aria-modal': 'true' },
        h('h3', { text: title }), h('p', { text: text }),
        h('div', { class: 'actions' },
          h('button', { class: 'btn', type: 'button', text: 'Cancel', onclick: () => done(false) }),
          h('button', { class: 'btn ' + (danger ? 'danger' : 'primary'), type: 'button', text: okLabel || 'OK', onclick: () => done(true), id: 'confirm-ok' }))));
      m.hidden = false;
      $('confirm-ok').focus();
    });
  }

  function fmtSignal(n) { return n == null ? '' : n + '%'; }
  function sameJSON(a, b) { return JSON.stringify(a) === JSON.stringify(b); }

  // ------------------------------------------------------------ tabs
  const loaders = {};
  function showTab(name) {
    S.tab = name;
    document.querySelectorAll('.tab').forEach((s) => { s.hidden = s.dataset.tab !== name; });
    document.querySelectorAll('.tabbtn').forEach((b) => b.classList.toggle('active', b.dataset.tab === name));
    document.body.className = document.body.className.replace(/tab-\w+-active/g, '').trim() + ' tab-' + name + '-active';
    if (location.hash !== '#' + name) history.replaceState(null, '', '#' + name);
    if (name !== 'now') Mixer.releaseAll();
    if (loaders[name]) loaders[name]();
    Preview.kick();
    window.scrollTo(0, 0);
  }
  document.querySelectorAll('.tabbtn').forEach((b) => b.addEventListener('click', () => showTab(b.dataset.tab)));

  // ------------------------------------------------------------ state polling
  function renderState(st) {
    const game = st.screen === 'game';
    $('now-what').textContent = st.screen === 'menu' ? 'The menu' : game ? st.game.name : 'Nothing (the menu is not running)';
    $('now-sub').textContent = st.screen === 'menu' ? 'Pick a game on the screen or in Games' : game ? 'A game is running' : 'Start PiDen on the device';
    const chip = $('chip');
    chip.textContent = game ? 'Playing ' + st.game.name : st.screen === 'menu' ? 'In the menu' : 'Menu not running';
    chip.className = 'chip' + (game ? ' game' : '');
    $('back-top').hidden = !game;
    $('btn-back').textContent = game ? 'Back to menu' : 'Home screen';
    $('btn-back').disabled = st.screen === 'off';
    const pv = $('pv-on');
    if (!st.preview_enabled) { pv.disabled = true; pv.checked = false; } else { pv.disabled = false; }
    S.state = st;
  }
  let prevScreen = null;
  async function poll() {
    try {
      const st = await api('GET', '/api/state', null, { timeout: 5000 });
      S.fails = 0;
      $('banner').hidden = true;
      renderState(st);
      const key = st.screen + ':' + (st.game ? st.game.id : '');
      if (key !== prevScreen) {
        if (prevScreen !== null && S.tab === 'games') loadGames();
        prevScreen = key;
        Preview.modeChanged();
      }
    } catch (e) {
      if (e.status === 401) { S.fails = 0; } else if (++S.fails >= 2) $('banner').hidden = false;
    }
    setTimeout(poll, 2000);
  }

  const doBack = safe(async () => {
    await post('/api/exit', {});
    toast('Going back to the menu', 'ok');
  });
  $('btn-back').addEventListener('click', doBack);
  $('back-top').addEventListener('click', doBack);

  // ------------------------------------------------------------ PIN
  function showPin(msg) {
    const w = $('pinwall');
    if (!w.hidden) { if (msg) $('pin-err').textContent = msg; return; }
    S.authed = false;
    const input = h('input', { type: 'password', id: 'pin-input', autocomplete: 'current-password', 'aria-label': 'PIN', inputmode: 'text' });
    const err = h('p', { id: 'pin-err', class: 'small', text: msg || '' });
    const submit = async () => {
      try {
        await post('/api/login', { pin: input.value });
        w.hidden = true; clear(w); S.authed = true;
        startApp();
      } catch (e) { err.textContent = e.message; input.value = ''; input.focus(); }
    };
    input.addEventListener('keydown', (e) => { if (e.key === 'Enter') submit(); });
    clear(w).appendChild(h('div', { class: 'box' }, h('h3', { text: 'PIN needed' }),
      h('p', { class: 'dim', text: 'Enter the PIN for this PiDen.' }), input, err,
      h('div', { class: 'actions' }, h('button', { class: 'btn primary', type: 'button', text: 'Unlock', onclick: submit }))));
    w.hidden = false;
    input.focus();
  }

  // ------------------------------------------------------------ pad mixing and transport
  const BIT = { A: 1, B: 2, X: 4, Y: 8, LB: 16, RB: 32, BACK: 64, START: 128, UP: 256, DOWN: 512, LEFT: 1024, RIGHT: 2048, LS: 4096, RS: 8192 };
  const blank = () => ({ lx: 0, ly: 0, rx: 0, ry: 0, lt: 0, rt: 0, held: 0 });
  // the same mapping the default bindings give a real pad
  const ACTIONS = {
    a: (s) => { s.held |= BIT.A; }, b: (s) => { s.held |= BIT.X; },
    z: (s) => { s.lt = 1; }, r: (s) => { s.rt = 1; }, l: (s) => { s.held |= BIT.BACK; },
    start: (s) => { s.held |= BIT.START; },
    dup: (s) => { s.held |= BIT.UP; }, ddown: (s) => { s.held |= BIT.DOWN; },
    dleft: (s) => { s.held |= BIT.LEFT; }, dright: (s) => { s.held |= BIT.RIGHT; },
    cup: (s) => { s.ry = -1; }, cdown: (s) => { s.ry = 1; }, cleft: (s) => { s.rx = -1; }, cright: (s) => { s.rx = 1; },
    stick_up: (s) => { s.ly = -1; }, stick_down: (s) => { s.ly = 1; }, stick_left: (s) => { s.lx = -1; }, stick_right: (s) => { s.lx = 1; },
  };

  const Link = {
    ws: null, open: false, client: Math.random().toString(36).slice(2, 12), pending: [], busy: false, timer: null,
    start() { this.connect(); setInterval(() => this.beat(), 700); },
    connect() {
      if (!('WebSocket' in window)) return this.label();
      clearTimeout(this.timer);
      if (S.pinRequired && !S.authed) { this.timer = setTimeout(() => this.connect(), 3000); return; }
      let ws;
      try { ws = new WebSocket((location.protocol === 'https:' ? 'wss://' : 'ws://') + location.host + '/ws'); } catch (e) { return this.label(); }
      this.ws = ws;
      ws.onopen = () => { this.open = true; this.label(); };
      ws.onclose = () => { if (this.ws === ws) { this.open = false; this.ws = null; this.label(); this.timer = setTimeout(() => this.connect(), 4000); } };
      ws.onerror = () => {};
    },
    label() { $('pad-link').textContent = this.open ? 'Controller link: fast (WebSocket)' : 'Controller link: standard'; },
    send(line) {
      if (this.open && this.ws && this.ws.readyState === 1) { try { this.ws.send(line); return; } catch (e) { /* fall through */ } }
      this.post(line);
    },
    post(line) {
      this.pending.push(line);
      if (!this.busy) this.flush();
    },
    async flush() {
      this.busy = true;
      while (this.pending.length) {
        // keep only the newest state per pad, release lines stay in order
        const out = []; const seen = new Set();
        for (let i = this.pending.length - 1; i >= 0; i--) {
          const l = this.pending[i];
          if (l[0] === 'p') { const k = l.split(' ')[1]; if (seen.has(k)) continue; seen.add(k); }
          out.unshift(l);
        }
        this.pending = [];
        try { await post('/api/pad', { client: this.client, lines: out.slice(-60) }, { timeout: 4000 }); } catch (e) { /* the heartbeat keeps trying */ }
      }
      this.busy = false;
    },
    beat() { if (Mixer.present.size) this.send('h'); },
  };

  const Mixer = {
    srcs: new Map(),      // 'player|name' -> state
    present: new Set(), last: new Map(), queued: false,
    set(player, name, st) { this.srcs.set(player + '|' + name, st); this.queue(); },
    drop(name) { for (const k of [...this.srcs.keys()]) if (k.endsWith('|' + name)) this.srcs.delete(k); this.queue(); },
    queue() { if (!this.queued) { this.queued = true; setTimeout(() => { this.queued = false; this.flush(); }, 0); } },
    flush() {
      for (let p = 0; p < 4; p++) {
        let out = null;
        for (const [k, s] of this.srcs) {
          if (k.split('|')[0] != p) continue;
          if (!out) out = blank();
          out.held |= s.held;
          for (const a of ['lx', 'ly', 'rx', 'ry']) if (Math.abs(s[a]) > Math.abs(out[a])) out[a] = s[a];
          out.lt = Math.max(out.lt, s.lt); out.rt = Math.max(out.rt, s.rt);
        }
        if (!out) continue;
        const f = (v) => (Math.round(v * 1000) / 1000).toFixed(3);
        const line = 'p ' + p + ' ' + f(out.lx) + ' ' + f(out.ly) + ' ' + f(out.rx) + ' ' + f(out.ry) + ' ' + f(out.lt) + ' ' + f(out.rt) + ' ' + out.held;
        if (this.last.get(p) !== line) { this.last.set(p, line); this.present.add(p); Link.send(line); }
      }
    },
    releaseAll() {
      this.srcs.clear();
      for (const p of this.present) Link.send('P ' + p);
      this.present.clear(); this.last.clear();
      Touch.reset(); Keys.reset();
    },
    releasePlayer(p) {
      for (const k of [...this.srcs.keys()]) if (k.split('|')[0] == p) this.srcs.delete(k);
      if (this.present.has(p)) Link.send('P ' + p);
      this.present.delete(p); this.last.delete(p);
    },
  };

  // ---- on-screen controller (pointer events; every finger tracked by pointerId)
  const Touch = {
    ptrs: new Map(), rects: null, down: new Set(), stickPtr: null, vec: { x: 0, y: 0 },
    init() {
      const pad = $('pad');
      this.pad = pad; this.btns = [...pad.querySelectorAll('[data-btn]')];
      this.dpad = $('dpad'); this.stick = $('stick'); this.knob = $('knob');
      pad.addEventListener('pointerdown', (e) => this.onDown(e));
      pad.addEventListener('pointermove', (e) => this.onMove(e));
      for (const t of ['pointerup', 'pointercancel', 'lostpointercapture']) pad.addEventListener(t, (e) => this.onUp(e));
      pad.addEventListener('contextmenu', (e) => e.preventDefault());
      window.addEventListener('resize', () => { this.rects = null; });
      window.addEventListener('orientationchange', () => { this.rects = null; });
    },
    measure() {
      if (this.rects) return this.rects;
      const r = (el) => el.getBoundingClientRect();
      const sr = r(this.stick);
      this.rects = {
        btns: this.btns.map((b) => [b.dataset.btn, b, r(b)]),
        dpad: r(this.dpad), stick: sr,
        sc: { x: sr.left + sr.width / 2, y: sr.top + sr.height / 2, R: sr.width / 2 * 0.62, zone: sr.width / 2 * 1.35 },
      };
      return this.rects;
    },
    reset() {
      this.ptrs.clear(); this.stickPtr = null; this.vec = { x: 0, y: 0 };
      this.apply();
    },
    onDown(e) {
      if (e.pointerType === 'mouse' && e.button !== 0) return;
      e.preventDefault();
      this.rects = null;
      try { this.pad.setPointerCapture(e.pointerId); } catch (err) { /* ignore */ }
      const m = this.measure();
      const p = { x: e.clientX, y: e.clientY, stick: false };
      if (this.stickPtr === null && Math.hypot(p.x - m.sc.x, p.y - m.sc.y) <= m.sc.zone) { p.stick = true; this.stickPtr = e.pointerId; }
      this.ptrs.set(e.pointerId, p);
      this.apply();
    },
    onMove(e) {
      const p = this.ptrs.get(e.pointerId);
      if (!p) return;
      e.preventDefault();
      p.x = e.clientX; p.y = e.clientY;
      this.apply();
    },
    onUp(e) {
      if (!this.ptrs.has(e.pointerId)) return;
      this.ptrs.delete(e.pointerId);
      if (this.stickPtr === e.pointerId) this.stickPtr = null;
      this.apply();
    },
    apply() {
      const m = this.measure();
      const st = blank();
      const pressed = new Set();
      let vec = { x: 0, y: 0 };
      for (const [id, p] of this.ptrs) {
        if (p.stick) {
          let dx = p.x - m.sc.x, dy = p.y - m.sc.y;
          const d = Math.hypot(dx, dy);
          if (d > m.sc.R) { dx = dx / d * m.sc.R; dy = dy / d * m.sc.R; }
          vec = { x: dx / m.sc.R, y: dy / m.sc.R, px: dx, py: dy };
          continue;
        }
        for (const [name, el, r] of m.btns) {
          const pad = 2;
          if (p.x >= r.left - pad && p.x <= r.right + pad && p.y >= r.top - pad && p.y <= r.bottom + pad) pressed.add(name);
        }
        const d = m.dpad;
        if (p.x >= d.left - 8 && p.x <= d.right + 8 && p.y >= d.top - 8 && p.y <= d.bottom + 8) {
          const cx = d.left + d.width / 2, cy = d.top + d.height / 2, t = d.width * 0.16;
          if (p.y - cy < -t) pressed.add('dup');
          if (p.y - cy > t) pressed.add('ddown');
          if (p.x - cx < -t) pressed.add('dleft');
          if (p.x - cx > t) pressed.add('dright');
        }
      }
      for (const name of pressed) if (ACTIONS[name]) ACTIONS[name](st);
      // the stick: small dead zone, then full N64-like range
      const mag = Math.hypot(vec.x, vec.y);
      if (mag > 0.08) {
        const k = Math.min(1, (mag - 0.08) / 0.92) / mag;
        st.lx = vec.x * k; st.ly = vec.y * k;
      }
      this.knob.style.transform = 'translate(-50%, -50%) translate(' + (vec.px || 0) + 'px, ' + (vec.py || 0) + 'px)';
      this.stick.classList.toggle('on', this.stickPtr !== null);
      // visual state and a small tick on a new press
      let fresh = false;
      for (const [name, el] of m.btns.map((b) => [b[0], b[1]])) {
        const on = pressed.has(name);
        if (on && !this.down.has(name)) fresh = true;
        el.classList.toggle('on', on);
      }
      for (const [name, cls] of [['dup', 'u'], ['ddown', 'd'], ['dleft', 'l'], ['dright', 'r']]) {
        const on = pressed.has(name);
        if (on && !this.down.has(name)) fresh = true;
        this.dpad.querySelector('.' + cls).classList.toggle('on', on);
      }
      this.down = pressed;
      if (fresh && navigator.vibrate) { try { navigator.vibrate(8); } catch (e) { /* ignore */ } }
      Mixer.set(S.player, 'touch', st);
    },
  };

  // ---- keyboard
  const DEFAULT_KEYS = {
    a: ['KeyX'], b: ['KeyC', 'Backspace', 'Escape'], z: ['KeyZ'], l: ['KeyA'], r: ['KeyS'], start: ['Enter'],
    dup: ['KeyT'], ddown: ['KeyG'], dleft: ['KeyF'], dright: ['KeyH'],
    cup: ['KeyI'], cdown: ['KeyK'], cleft: ['KeyJ'], cright: ['KeyL'],
    stick_up: ['ArrowUp'], stick_down: ['ArrowDown'], stick_left: ['ArrowLeft'], stick_right: ['ArrowRight'],
  };
  function sdlToCode(n) {
    n = n.trim();
    if (/^[A-Za-z]$/.test(n)) return 'Key' + n.toUpperCase();
    if (/^[0-9]$/.test(n)) return 'Digit' + n;
    const map = { Return: 'Enter', Up: 'ArrowUp', Down: 'ArrowDown', Left: 'ArrowLeft', Right: 'ArrowRight', Space: 'Space', Tab: 'Tab', Backspace: 'Backspace', Escape: 'Escape', 'Left Shift': 'ShiftLeft', 'Right Shift': 'ShiftRight', 'Left Ctrl': 'ControlLeft', 'Right Ctrl': 'ControlRight' };
    return map[n] || null;
  }
  async function loadKeymap() {
    const km = {};
    for (const a of Object.keys(DEFAULT_KEYS)) km[a] = DEFAULT_KEYS[a].slice();
    try {
      const d = await get('/api/bindings?scope=default');
      for (const b of d.bindings) {
        if (!b.action.startsWith('key.')) continue;
        const act = b.action.slice(4);
        if (!(act in km)) continue;
        const codes = b.sources.split(',').map((s) => s.trim()).filter((s) => s.startsWith('key:')).map((s) => sdlToCode(s.slice(4))).filter(Boolean);
        km[act] = codes;
      }
      if (!km.b.includes('Escape')) km.b.push('Escape');
      if (!km.b.includes('Backspace')) km.b.push('Backspace');
    } catch (e) { /* keep defaults */ }
    S.keymap = km;
  }
  const Keys = {
    down: new Set(),
    reset() { this.down.clear(); this.apply(); },
    actionsFor(code) {
      const km = S.keymap || DEFAULT_KEYS;
      const out = [];
      const inMenu = S.state && S.state.screen === 'menu';
      if (code === 'Enter' || code === 'NumpadEnter') { out.push(inMenu ? 'a' : 'start'); return out; }
      for (const a of Object.keys(km)) if (km[a].includes(code)) out.push(a);
      return out;
    },
    apply() {
      const st = blank();
      for (const code of this.down) for (const a of this.actionsFor(code)) ACTIONS[a](st);
      Mixer.set(S.player, 'kbd', st);
    },
    init() {
      const typing = (e) => { const t = e.target; return t && (t.tagName === 'INPUT' || t.tagName === 'SELECT' || t.tagName === 'TEXTAREA' || t.isContentEditable); };
      window.addEventListener('keydown', (e) => {
        if (S.tab !== 'now' || typing(e) || e.ctrlKey || e.metaKey || e.altKey) return;
        if (!$('modal').hidden || !$('pinwall').hidden) return;
        if (!this.actionsFor(e.code).length) return;
        e.preventDefault();
        if (e.repeat) return;
        this.down.add(e.code); this.apply();
      });
      window.addEventListener('keyup', (e) => {
        if (this.down.delete(e.code)) { e.preventDefault(); this.apply(); }
      });
      window.addEventListener('blur', () => this.reset());
    },
  };

  // ---- hardware gamepads through the browser (standard mapping)
  const Pads = {
    raf: 0, names: new Map(), lastSig: new Map(),
    init() {
      window.addEventListener('gamepadconnected', () => this.update());
      window.addEventListener('gamepaddisconnected', (e) => { Mixer.drop('gp' + e.gamepad.index); this.lastSig.delete(e.gamepad.index); this.update(); });
      this.tick = this.tick.bind(this);
      this.raf = requestAnimationFrame(this.tick);
    },
    list() { try { return [...(navigator.getGamepads ? navigator.getGamepads() : [])].filter((g) => g && g.connected && g.mapping === 'standard'); } catch (e) { return []; } },
    update() {
      const l = this.list();
      const el = $('pad-gp');
      el.hidden = !l.length;
      el.textContent = l.length ? 'Gamepad: ' + l.map((g) => g.id.replace(/\s*\(.*$/, '').slice(0, 28)).join(', ') : '';
    },
    tick() {
      this.raf = requestAnimationFrame(this.tick);
      if (S.tab !== 'now' || document.hidden) return;
      const l = this.list();
      l.forEach((g, k) => {
        const b = (i) => (g.buttons[i] ? g.buttons[i] : { pressed: false, value: 0 });
        const st = blank();
        const bits = [BIT.A, BIT.B, BIT.X, BIT.Y, BIT.LB, BIT.RB, 0, 0, BIT.BACK, BIT.START, BIT.LS, BIT.RS, BIT.UP, BIT.DOWN, BIT.LEFT, BIT.RIGHT];
        bits.forEach((bit, i) => { if (bit && b(i).pressed) st.held |= bit; });
        st.lt = b(6).value; st.rt = b(7).value;
        st.lx = g.axes[0] || 0; st.ly = g.axes[1] || 0; st.rx = g.axes[2] || 0; st.ry = g.axes[3] || 0;
        const q = (v) => Math.round(v * 50) / 50;
        const sig = [st.held, q(st.lx), q(st.ly), q(st.rx), q(st.ry), q(st.lt), q(st.rt)].join(',');
        if (this.lastSig.get(g.index) === sig) return;
        this.lastSig.set(g.index, sig);
        Mixer.set((S.player + k) % 4, 'gp' + g.index, st);
      });
    },
  };

  $('player').addEventListener('change', (e) => {
    Mixer.releasePlayer(S.player);
    Touch.reset(); Keys.reset();
    S.player = parseInt(e.target.value, 10) || 0;
    try { localStorage.setItem('piden.player', String(S.player)); } catch (err) { /* ignore */ }
  });
  document.addEventListener('visibilitychange', () => { if (document.hidden) Mixer.releaseAll(); });
  window.addEventListener('pagehide', () => Mixer.releaseAll());

  // full screen (not offered where the browser cannot do it, e.g. iPhone Safari)
  (function () {
    const el = document.documentElement;
    const can = el.requestFullscreen || el.webkitRequestFullscreen;
    if (!can) return;
    const btn = $('btn-full');
    btn.hidden = false;
    btn.addEventListener('click', async () => {
      try {
        if (document.fullscreenElement || document.webkitFullscreenElement) { (document.exitFullscreen || document.webkitExitFullscreen).call(document); return; }
        await (el.requestFullscreen || el.webkitRequestFullscreen).call(el);
        if (screen.orientation && screen.orientation.lock) { try { await screen.orientation.lock('landscape'); } catch (e) { /* not allowed here */ } }
      } catch (e) { toast('Full screen is not available here', 'bad'); }
    });
  })();

  // ------------------------------------------------------------ preview
  const Preview = {
    timer: 0, busy: false, loadedAt: 0,
    want() {
      if (!S.state || !S.state.preview_enabled || S.tab !== 'now' || document.hidden) return false;
      return $('pv-on').checked;
    },
    init() {
      let saved = null; try { saved = localStorage.getItem('piden.preview'); } catch (e) { /* ignore */ }
      this.userSet = saved !== null;
      $('pv-on').checked = saved === '1';
      try { const s = localStorage.getItem('piden.pvsize'); if (s) $('pv-size').value = s; const r = localStorage.getItem('piden.pvrate'); if (r) $('pv-rate').value = r; } catch (e) { /* ignore */ }
      $('pv-on').addEventListener('change', () => { this.userSet = true; try { localStorage.setItem('piden.preview', $('pv-on').checked ? '1' : '0'); } catch (e) { /* ignore */ } this.kick(); });
      $('pv-size').addEventListener('change', () => { try { localStorage.setItem('piden.pvsize', $('pv-size').value); } catch (e) { /* ignore */ } });
      $('pv-rate').addEventListener('change', () => { try { localStorage.setItem('piden.pvrate', $('pv-rate').value); } catch (e) { /* ignore */ } this.kick(); });
      const img = $('preview');
      img.addEventListener('load', () => { this.busy = false; this.show(true); this.next(); });
      img.addEventListener('error', () => { this.busy = false; this.show(false, 'No picture yet. The menu or game has not sent one.'); this.next(800); });
    },
    modeChanged() {
      // off by default while a game runs, to save CPU on the device; on in the menu
      if (!this.userSet && S.state) $('pv-on').checked = S.state.screen === 'menu';
      this.kick();
    },
    show(ok, msg) {
      $('stage').classList.toggle('on', this.want());
      $('preview').hidden = !ok;
      const m = $('preview-msg');
      m.hidden = ok || !this.want(); m.textContent = msg || '';
      if (!ok && this.want() && !$('stage').contains(m)) $('stage').appendChild(m);
    },
    kick() {
      $('stage').classList.toggle('on', this.want());
      if (!this.want()) { clearTimeout(this.timer); this.busy = false; return; }
      if (!this.busy) this.fetchNow();
    },
    fetchNow() {
      if (!this.want()) return;
      this.busy = true; this.t0 = Date.now();
      $('preview').src = '/api/frame.bmp?w=' + $('pv-size').value + '&t=' + this.t0;
    },
    next(min) {
      clearTimeout(this.timer);
      if (!this.want()) return;
      const gap = Math.max(min || 0, 1000 / parseInt($('pv-rate').value, 10) - (Date.now() - this.t0));
      this.timer = setTimeout(() => { if (!this.busy) this.fetchNow(); }, Math.max(0, gap));
    },
  };

  // ------------------------------------------------------------ uploads
  const EXTS = ['.z64', '.n64', '.v64', '.rom', '.zip', '.tar.gz', '.tgz'];
  function uploadFile(file, onProgress) {
    return new Promise((resolve, reject) => {
      const low = file.name.toLowerCase();
      if (!EXTS.some((x) => low.endsWith(x))) return reject(new Error('Only ' + EXTS.join(' ') + ' files can be uploaded'));
      if (file.size > 600 * 1024 * 1024) return reject(new Error('The file is bigger than 600 MB'));
      const xhr = new XMLHttpRequest();
      xhr.open('POST', '/api/upload?name=' + encodeURIComponent(file.name));
      xhr.setRequestHeader('Content-Type', 'application/octet-stream');
      xhr.upload.onprogress = (e) => { if (e.lengthComputable && onProgress) onProgress(e.loaded / e.total, false); };
      xhr.upload.onload = () => { if (onProgress) onProgress(1, true); };
      xhr.onerror = () => reject(new Error('The upload was interrupted'));
      xhr.onload = async () => {
        let d = {};
        try { d = JSON.parse(xhr.responseText); } catch (e) { /* ignore */ }
        if (xhr.status === 401) showPin();
        if (xhr.status >= 400) return reject(new Error(d.error || 'The upload failed (' + xhr.status + ')'));
        try { resolve(d.state === 'done' ? d.result : await waitJob(d)); } catch (e) { reject(e); }
      };
      xhr.send(file);
    });
  }

  // ------------------------------------------------------------ games tab
  const STATUS = { ready: ['Ready', 'ok'], 'need-rom': ['ROM needed', 'warn'], 'need-build': ['Needs a build', 'warn'], unsupported: ['Not set up', 'bad'] };

  function gameCard(g) {
    const canPlay = g.status === 'ready' && S.state && S.state.screen === 'menu';
    const st = STATUS[g.status] || [g.status, ''];
    const opts = h('div', { class: 'opts', hidden: true });
    const play = h('button', { type: 'button', class: 'btn primary', text: 'Play', disabled: !canPlay, 'data-play': g.id,
      title: g.status !== 'ready' ? g.detail : (S.state && S.state.screen === 'game' ? 'A game is already running' : ''),
      onclick: safe(async () => { await post('/api/launch', { id: g.id }); toast('Starting ' + g.name, 'ok'); showTab('now'); }) });
    const more = h('button', { type: 'button', class: 'btn', text: 'Options', 'data-opts': g.id,
      onclick: () => { opts.hidden = !opts.hidden; if (!opts.hidden) loadGameOptions(g.id, opts); } });
    return h('article', { class: 'gcard', 'data-game': g.id },
      h('div', { class: 'cover' }, g.cover ? h('img', { src: '/covers/' + encodeURIComponent(g.id) + '.png', alt: '', loading: 'lazy', onerror: (e) => e.target.remove() }) : null),
      h('div', { class: 'body' },
        h('h3', { text: g.name }),
        h('div', { class: 'row' }, h('span', { class: 'tag ' + st[1], text: st[0] }), h('span', { class: 'dim small', text: g.detail })),
        h('div', { class: 'row' }, play, more),
        opts));
  }

  async function loadGameOptions(id, box) {
    clear(box).appendChild(h('p', { class: 'dim', text: 'Loading...' }));
    let d;
    try { d = await get('/api/games/' + id); } catch (e) { clear(box).appendChild(h('p', { text: e.message })); return; }
    const info = d.game;
    clear(box);
    if (info.description) box.appendChild(h('p', { class: 'dim', text: info.description }));
    // ROM
    const romOK = info.status !== 'need-rom';
    const fileIn = h('input', { type: 'file', accept: '.z64,.n64,.v64,.rom,.zip', hidden: true });
    const romMsg = h('div', { class: 'small' });
    fileIn.addEventListener('change', async () => {
      const f = fileIn.files[0]; if (!f) return;
      const prog = h('progress', { max: 1, value: 0 });
      romMsg.textContent = ''; romMsg.appendChild(prog);
      try {
        const r = await uploadFile(f, (p) => { prog.value = p; });
        toast(r.message, 'ok'); loadGames();
      } catch (e) { clear(romMsg).appendChild(document.createTextNode(e.message)); toast(e.message, 'bad'); }
    });
    box.appendChild(h('div', { class: 'field' }, h('span', { text: 'ROM' }),
      h('div', { class: 'row' },
        h('span', { class: 'tag ' + (romOK ? 'ok' : 'warn'), text: romOK ? (info.rom ? 'Found: ' + info.rom : (info.rom_at_runtime === 'yes' ? 'Found' : 'Not needed right now')) : 'Missing' }),
        romOK ? null : h('span', { class: 'dim small', text: info.detail }),
        !romOK ? h('button', { type: 'button', class: 'btn small primary', text: 'Upload ROM', onclick: () => fileIn.click() }) : null,
        fileIn), romMsg));
    // render size
    const sel = h('select', { 'aria-label': 'Picture size' });
    const groups = { native: 'Native', '16:9': 'Wide (16:9)', '4:3': 'Classic (4:3)' };
    for (const gk of Object.keys(groups)) {
      const og = h('optgroup', { label: groups[gk] });
      for (const r of d.res.filter((x) => x.group === gk)) og.appendChild(h('option', { value: r.value, text: r.label, selected: !!r.current }));
      if (og.children.length) sel.appendChild(og);
    }
    sel.addEventListener('change', safe(async () => { await post('/api/games/' + id, { res: sel.value }); toast('Picture size saved', 'ok'); }));
    box.appendChild(h('div', { class: 'field' }, h('span', { text: 'Picture size' }), sel));
    // filter
    const seg = h('div', { class: 'seg', role: 'group', 'aria-label': 'Picture style' });
    for (const [v, t] of [['smooth', 'Smooth'], ['nearest', 'Sharp pixels']]) {
      const b = h('button', { type: 'button', class: info.filter === v ? 'on' : '', text: t, 'data-filter': v,
        onclick: safe(async () => { await post('/api/games/' + id, { filter: v }); seg.querySelectorAll('button').forEach((x) => x.classList.toggle('on', x === b)); toast('Saved', 'ok'); }) });
      seg.appendChild(b);
    }
    box.appendChild(h('div', { class: 'field' }, h('span', { text: 'Picture style' }), seg));
    // mods
    if (d.mods.length) {
      box.appendChild(h('div', { class: 'label', text: 'Modifications' }));
      for (const m of d.mods) {
        const cb = h('input', { type: 'checkbox', checked: m.on && m.available, disabled: !m.available, 'data-mod': m.id });
        cb.addEventListener('change', safe(async () => {
          try { await post('/api/games/' + id, { mod: m.id, on: cb.checked }); toast(m.name + (cb.checked ? ' is on' : ' is off'), 'ok'); } catch (e) { cb.checked = !cb.checked; throw e; }
        }));
        box.appendChild(h('label', { class: 'mod' + (m.available ? '' : ' off') }, cb,
          h('span', null, h('strong', { text: m.name }), h('br'), h('span', { class: 'dim small', text: m.description + (m.available ? '' : ' (not available in this build)') }))));
      }
    }
  }

  async function loadGames() {
    const box = $('games');
    try {
      const d = await get('/api/games');
      const open = new Set([...box.querySelectorAll('.opts:not([hidden])')].map((o) => o.parentNode.parentNode.dataset.game));
      clear(box);
      if (!d.games.length) box.appendChild(h('p', { class: 'dim', text: 'No games are installed.' }));
      for (const g of d.games) {
        const c = gameCard(g); box.appendChild(c);
        if (open.has(g.id)) { const o = c.querySelector('.opts'); o.hidden = false; loadGameOptions(g.id, o); }
      }
    } catch (e) { if (!box.firstChild) box.appendChild(h('p', { text: e.message })); toast(e.message, 'bad'); }
  }
  loaders.games = loadGames;

  // ------------------------------------------------------------ files tab
  function addUpload(file) {
    const prog = h('progress', { max: 1, value: 0 });
    const info = h('div', { class: 'small dim', text: 'Uploading...' });
    const box = h('div', { class: 'upitem' }, h('strong', { text: file.name }), prog, info);
    $('up-list').prepend(box);
    return uploadFile(file, (p, done) => { prog.value = p; info.textContent = done ? 'Uploaded. Checking the file...' : Math.round(p * 100) + '%'; })
      .then((r) => { prog.hidden = true; info.className = 'msg ok'; info.textContent = r.message; loadRoms(); loadGames_if(); })
      .catch((e) => { prog.hidden = true; info.className = 'msg bad'; info.textContent = e.message; });
  }
  function loadGames_if() { if (S.tab === 'games') loadGames(); }
  async function addFiles(files) { for (const f of files) await addUpload(f); }
  (function () {
    const drop = $('drop'), file = $('file');
    $('pick').addEventListener('click', () => file.click());
    file.addEventListener('change', () => { addFiles([...file.files]); file.value = ''; });
    for (const ev of ['dragenter', 'dragover']) drop.addEventListener(ev, (e) => { e.preventDefault(); drop.classList.add('over'); });
    for (const ev of ['dragleave', 'drop']) drop.addEventListener(ev, (e) => { e.preventDefault(); drop.classList.remove('over'); });
    drop.addEventListener('drop', (e) => { if (e.dataTransfer && e.dataTransfer.files.length) addFiles([...e.dataTransfer.files]); });
    window.addEventListener('dragover', (e) => e.preventDefault());
    window.addEventListener('drop', (e) => e.preventDefault());
    $('roms-refresh').addEventListener('click', () => loadRoms());
  })();
  async function loadRoms() {
    const box = $('roms');
    try {
      const d = await get('/api/roms');
      clear(box);
      if (!d.roms.length) { box.appendChild(h('p', { class: 'dim', text: 'No ROMs found yet.' })); return; }
      const list = h('div', { class: 'list' });
      for (const r of d.roms) {
        list.appendChild(h('div', { class: 'item' },
          h('div', { class: 'grow' }, h('strong', { text: r.game_name || r.label || 'Unknown ROM' }), h('br'), h('span', { class: 'dim small', text: r.file + ' - ' + r.sha1.slice(0, 8) })),
          h('span', { class: 'tag ' + (r.game ? 'ok' : 'warn'), text: r.game ? 'Recognised' : 'Not recognised' })));
      }
      box.appendChild(list);
    } catch (e) { clear(box).appendChild(h('p', { text: e.message })); }
  }
  loaders.files = loadRoms;

  // ------------------------------------------------------------ settings tab
  async function renderWifi() {
    const box = $('set-wifi');
    let d;
    try { d = await get('/api/wifi'); } catch (e) { clear(box).appendChild(h('div', null, h('h3', { text: 'Wi-Fi' }), h('p', { text: e.message }))); return; }
    const st = d.status;
    clear(box);
    box.appendChild(h('h3', { text: 'Wi-Fi' }));
    box.appendChild(h('p', { text: st.state === 'connected' ? 'Connected to ' + st.ssid + (st.ip ? ' (' + st.ip + ')' : '') + (st.signal != null ? ', signal ' + st.signal + '%' : '') : 'Not connected (' + st.state + ')' }));
    box.appendChild(h('div', { class: 'warnbox', text: 'Changing the network can cut this very connection. If this page stops answering, look at the device screen for its new address.' }));
    const scanBtn = h('button', { type: 'button', class: 'btn', text: 'Scan for networks', onclick: safe(async () => {
      scanBtn.disabled = true; scanBtn.textContent = 'Scanning...';
      try { const j = await post('/api/wifi/scan', {}); if (j.state === 'running') await waitJob(j); } finally { await renderWifi(); }
    }) });
    box.appendChild(h('div', { class: 'row' }, scanBtn));
    const list = h('div', { class: 'list' });
    for (const n of d.networks) {
      const pskIn = h('input', { type: 'password', placeholder: 'Password', 'aria-label': 'Password for ' + n.ssid, autocomplete: 'off', hidden: true });
      const connect = async () => {
        const secured = n.security !== 'open';
        if (secured && !n.known && pskIn.hidden) { pskIn.hidden = false; pskIn.focus(); return; }
        if (!(await confirmBox('Join ' + n.ssid + '?', 'This can cut the connection to this page. If it does, use the address shown on the device.', 'Join'))) return;
        toast('Connecting to ' + n.ssid + '...');
        const j = await post('/api/wifi/connect', { ssid: n.ssid, psk: pskIn.value || '' });
        await (j.state === 'running' ? waitJob(j) : null);
        toast('Connected to ' + n.ssid, 'ok'); renderWifi();
      };
      list.appendChild(h('div', { class: 'item' },
        h('div', { class: 'grow' }, h('strong', { text: n.ssid }), h('br'),
          h('span', { class: 'dim small', text: fmtSignal(n.signal) + ' ' + (n.security === 'open' ? 'open' : 'secured') })),
        n.active ? h('span', { class: 'tag ok', text: 'Connected' }) : n.known ? h('span', { class: 'tag', text: 'Saved' }) : null,
        pskIn,
        n.active ? null : h('button', { type: 'button', class: 'btn small', text: 'Connect', onclick: safe(connect) }),
        n.known ? h('button', { type: 'button', class: 'btn small', text: 'Forget', onclick: safe(async () => {
          if (!(await confirmBox('Forget ' + n.ssid + '?', 'The saved password is removed.', 'Forget', true))) return;
          await post('/api/wifi/forget', { ssid: n.ssid }); renderWifi();
        }) }) : null));
    }
    box.appendChild(list);
    // another network by name
    const ss = h('input', { type: 'text', placeholder: 'Network name', 'aria-label': 'Network name', maxlength: 64 });
    const pp = h('input', { type: 'password', placeholder: 'Password', 'aria-label': 'Password', autocomplete: 'off' });
    box.appendChild(h('div', { class: 'row' }, ss, pp, h('button', { type: 'button', class: 'btn small', text: 'Join', onclick: safe(async () => {
      if (!ss.value) { toast('Type the network name', 'bad'); return; }
      if (!(await confirmBox('Join ' + ss.value + '?', 'This can cut the connection to this page.', 'Join'))) return;
      const j = await post('/api/wifi/connect', { ssid: ss.value, psk: pp.value });
      await (j.state === 'running' ? waitJob(j) : null);
      toast('Connected', 'ok'); renderWifi();
    }) })));
  }

  async function renderBt() {
    const box = $('set-bt');
    let d;
    try { d = await get('/api/bt'); } catch (e) { clear(box).appendChild(h('div', null, h('h3', { text: 'Bluetooth' }), h('p', { text: e.message }))); return; }
    clear(box).appendChild(h('h3', { text: 'Bluetooth' }));
    const pw = h('label', { class: 'check' }, h('input', { type: 'checkbox', checked: !!d.status.powered, id: 'bt-power', onchange: safe(async (e) => {
      try { await post('/api/bt/power', { on: e.target.checked }); } finally { renderBt(); }
    }) }), h('span', { text: 'Bluetooth is on' }));
    const secs = h('select', { 'aria-label': 'Scan time' }, [5, 8, 15, 25].map((s) => h('option', { value: s, text: s + ' s', selected: s === 8 })));
    const scan = h('button', { type: 'button', class: 'btn', text: 'Scan for controllers', onclick: safe(async () => {
      scan.disabled = true; scan.textContent = 'Scanning...';
      try { const j = await post('/api/bt/scan', { seconds: parseInt(secs.value, 10) }); await waitJob(j); } finally { renderBt(); }
    }) });
    box.appendChild(h('div', { class: 'row' }, pw, secs, scan));
    box.appendChild(h('p', { class: 'dim small', text: 'Put the controller in pairing mode first, then scan.' }));
    const dev = (x, found) => h('div', { class: 'item' },
      h('div', { class: 'grow' }, h('strong', { text: x.name || x.mac }), h('br'), h('span', { class: 'dim small', text: x.mac + ' - ' + x.kind })),
      x.connected ? h('span', { class: 'tag ok', text: 'Connected' }) : x.paired ? h('span', { class: 'tag', text: 'Paired' }) : null,
      found ? h('button', { type: 'button', class: 'btn small primary', text: 'Pair', onclick: safe(async () => {
        toast('Pairing ' + (x.name || x.mac) + '...'); const j = await post('/api/bt/pair', { mac: x.mac }); await (j.state === 'running' ? waitJob(j) : null); toast('Paired', 'ok'); renderBt();
      }) }) : [
        x.connected ? null : h('button', { type: 'button', class: 'btn small', text: 'Connect', onclick: safe(async () => {
          const j = await post('/api/bt/connect', { mac: x.mac }); await (j.state === 'running' ? waitJob(j) : null); toast('Connected', 'ok'); renderBt();
        }) }),
        h('button', { type: 'button', class: 'btn small', text: 'Remove', onclick: safe(async () => {
          if (!(await confirmBox('Remove ' + (x.name || x.mac) + '?', 'It will have to be paired again.', 'Remove', true))) return;
          const j = await post('/api/bt/remove', { mac: x.mac }); await (j.state === 'running' ? waitJob(j) : null); renderBt();
        }) })]);
    box.appendChild(h('div', { class: 'label', text: 'Your devices' }));
    const l1 = h('div', { class: 'list' }); d.devices.forEach((x) => l1.appendChild(dev(x, false)));
    if (!d.devices.length) l1.appendChild(h('p', { class: 'dim', text: 'None yet.' }));
    box.appendChild(l1);
    const found = d.found.filter((x) => !d.devices.some((y) => y.mac === x.mac));
    if (found.length) {
      box.appendChild(h('div', { class: 'label', text: 'Found nearby' }));
      const l2 = h('div', { class: 'list' }); found.forEach((x) => l2.appendChild(dev(x, true))); box.appendChild(l2);
    }
  }

  const COMBOS = [['guide', 'The Guide / Home button'], ['start+back', 'Start and Back together'], ['l+r+start', 'L, R and Start together']];
  async function renderPlayer() {
    const box = $('set-player');
    let c;
    try { c = await get('/api/config'); } catch (e) { clear(box).appendChild(h('div', null, h('h3', { text: 'Player and controls' }), h('p', { text: e.message }))); return; }
    S.cfg = c;
    const name = h('input', { type: 'text', value: c.player_name, maxlength: 15, 'aria-label': 'Player name', id: 'cfg-name' });
    const hold = h('input', { type: 'number', min: 0.3, max: 10, step: 0.1, value: (parseInt(c.home_hold_ms, 10) / 1000).toFixed(1), 'aria-label': 'Hold time in seconds', id: 'cfg-hold' });
    const active = c.home_combo.split(',');
    const combos = COMBOS.map(([v, t]) => ({ v, el: h('input', { type: 'checkbox', checked: active.includes(v), 'data-combo': v }), t }));
    const prev = h('input', { type: 'checkbox', checked: c.remote_preview === '1', id: 'cfg-preview' });
    const save = h('button', { type: 'button', class: 'btn primary', id: 'cfg-save', text: 'Save', onclick: safe(async () => {
      const chosen = combos.filter((x) => x.el.checked).map((x) => x.v);
      if (!chosen.length) { toast('Pick at least one way to go back to the menu', 'bad'); return; }
      await post('/api/config', { player_name: name.value, home_combo: chosen, home_hold_ms: Math.round(parseFloat(hold.value) * 1000), remote_preview: prev.checked });
      toast('Saved', 'ok'); renderPlayer();
    }) });
    const pin = h('input', { type: 'password', placeholder: c.pin_set ? 'New PIN' : 'Choose a PIN', maxlength: 16, autocomplete: 'new-password', 'aria-label': 'PIN', id: 'cfg-pin' });
    clear(box).appendChild(h('div', null,
      h('h3', { text: 'Player and controls' }),
      h('label', { class: 'field' }, h('span', { text: 'Player name (shown in online games)' }), name),
      h('div', { class: 'field' }, h('span', { text: 'Ways to go back to the menu from a game' }), combos.map((x) => h('label', { class: 'check' }, x.el, h('span', { text: x.t })))),
      h('label', { class: 'field' }, h('span', { text: 'Hold time before leaving (seconds)' }), hold),
      h('label', { class: 'check' }, prev, h('span', { text: 'Allow the screen preview in this remote' })),
      h('div', { class: 'row' }, save),
      h('hr'),
      h('h3', { text: 'PIN for this remote' }),
      h('p', { class: 'dim small', text: c.pin_set ? 'A PIN is set. Everyone who opens this page has to enter it.' : 'No PIN is set. Anyone on your network can use this remote.' }),
      h('div', { class: 'row' }, pin,
        h('button', { type: 'button', class: 'btn', text: c.pin_set ? 'Change PIN' : 'Set PIN', onclick: safe(async () => {
          if (!pin.value) { toast('Type a PIN first', 'bad'); return; }
          await post('/api/config', { web_pin: pin.value }); toast('PIN saved', 'ok'); renderPlayer();
        }) }),
        c.pin_set ? h('button', { type: 'button', class: 'btn', text: 'Remove PIN', onclick: safe(async () => {
          if (!(await confirmBox('Remove the PIN?', 'Anyone on your network will be able to use this remote.', 'Remove', true))) return;
          await post('/api/config', { web_pin: '' }); toast('PIN removed', 'ok'); renderPlayer();
        }) }) : null)));
  }

  async function renderOc() {
    const box = $('set-oc');
    let d;
    try { d = await get('/api/oc'); } catch (e) { clear(box).appendChild(h('div', null, h('h3', { text: 'Speed' }), h('p', { text: e.message }))); return; }
    clear(box).appendChild(h('h3', { text: 'Speed (overclock)' }));
    box.appendChild(h('p', { class: 'dim small', text: 'A faster setting gives smoother games but makes the board hotter. A restart is needed to apply a change.' }));
    let chosen = d.current;
    const group = h('div', { class: 'list' });
    for (const p of d.presets) {
      group.appendChild(h('label', { class: 'item' },
        h('input', { type: 'radio', name: 'oc', value: p.preset, checked: p.preset === d.current, onchange: () => { chosen = p.preset; } }),
        h('div', { class: 'grow' }, h('strong', { text: p.label }), p.preset === d.current ? h('span', { class: 'tag ok', text: ' Current' }) : null, h('br'), h('span', { class: 'dim small', text: p.detail }))));
    }
    box.appendChild(group);
    box.appendChild(h('button', { type: 'button', class: 'btn primary', text: 'Apply', id: 'oc-apply', onclick: safe(async () => {
      if (chosen === d.current) { toast('That is already the current setting'); return; }
      const r = await post('/api/oc', { preset: chosen });
      toast('Saved', 'ok');
      if (r.reboot_required && await confirmBox('Restart now?', 'The new speed is used after a restart.', 'Restart now', true)) await post('/api/sys', { action: 'reboot' });
      renderOc();
    }) }));
  }

  const Upd = { polling: false };
  async function renderUpdate(fresh) {
    const box = $('set-update');
    let d;
    try { d = await get('/api/update' + (fresh ? '?fresh=1' : '')); } catch (e) {
      clear(box).appendChild(h('div', null, h('h3', { text: 'Update' }), h('p', { text: e.message }), h('button', { type: 'button', class: 'btn', text: 'Try again', onclick: () => renderUpdate(true) })));
      return;
    }
    const u = d.data || {};
    const log = h('pre', { class: 'log', id: 'upd-log', hidden: true });
    const apply = h('button', { type: 'button', class: 'btn primary', id: 'upd-apply', text: 'Install the update', disabled: !u.available || d.applying, onclick: safe(async () => {
      if (!(await confirmBox('Install the update?', 'The menu restarts when it is done. This takes a few minutes.', 'Install'))) return;
      await post('/api/update/apply', {});
      follow(log, apply);
    }) });
    clear(box).appendChild(h('div', null, h('h3', { text: 'Update' }),
      h('p', { text: u.available ? 'An update is available (now ' + u.current + ', new ' + u.latest + ').' : 'PiDen is up to date (' + (u.current || 'unknown') + ').' }),
      h('div', { class: 'row' }, apply, h('button', { type: 'button', class: 'btn', text: 'Check again', onclick: safe(() => renderUpdate(true)) })),
      log));
    if (d.applying) follow(log, apply);
  }
  async function follow(log, btn) {
    if (Upd.polling) return;
    Upd.polling = true; log.hidden = false; btn.disabled = true;
    let since = 0;
    try {
      for (;;) {
        let r;
        try { r = await get('/api/update/log?since=' + since); } catch (e) { await sleep(1500); continue; }
        if (r.lines.length) { log.textContent += r.lines.join('\n') + '\n'; log.scrollTop = log.scrollHeight; }
        since = r.next;
        if (!r.running) { toast(r.ok ? 'Update finished' : 'The update failed', r.ok ? 'ok' : 'bad'); break; }
        await sleep(1000);
      }
    } finally { Upd.polling = false; }
  }

  async function renderSys() {
    const box = $('set-sys');
    let d;
    try { d = await get('/api/sysinfo'); } catch (e) { clear(box).appendChild(h('div', null, h('h3', { text: 'System' }), h('p', { text: e.message }))); return; }
    const NAMES = { version: 'PiDen version', model: 'Board', os: 'System', kernel: 'Kernel', memory_total: 'Memory', memory_free: 'Memory free', throttled: 'Power and heat', uptime: 'Running for' };
    const tb = h('table', { class: 'kv' });
    for (const r of d.info) tb.appendChild(h('tr', null, h('td', { text: NAMES[r.key] || r.key }), h('td', { text: r.value })));
    if (d.temp) tb.appendChild(h('tr', null, h('td', { text: 'Temperature' }), h('td', { text: d.temp + ' C' })));
    const power = (action, title, text, label) => h('button', { type: 'button', class: 'btn', 'data-sys': action, text: label, onclick: safe(async () => {
      if (!(await confirmBox(title, text, label, true))) return;
      await post('/api/sys', { action });
      toast(action === 'restart-ui' ? 'Restarting the menu' : 'Done. This page will stop answering for a while.', 'ok');
    }) });
    clear(box).appendChild(h('div', null, h('h3', { text: 'System' }), tb,
      h('div', { class: 'row', 'data-role': 'power' },
        power('restart-ui', 'Restart the menu?', 'A running game is closed.', 'Restart menu'),
        power('reboot', 'Restart the Pi?', 'Everything stops and starts again. This takes about a minute.', 'Restart Pi'),
        power('poweroff', 'Shut down the Pi?', 'You will need to unplug and plug it in again to turn it on.', 'Shut down'))));
  }

  loaders.settings = () => { renderWifi(); renderBt(); renderPlayer(); renderOc(); renderUpdate(false); renderSys(); };

  // ------------------------------------------------------------ start
  let started = false;
  function startApp() {
    if (started) return;
    started = true;
    try { S.player = Math.max(0, Math.min(3, parseInt(localStorage.getItem('piden.player') || '0', 10) || 0)); } catch (e) { /* ignore */ }
    $('player').value = String(S.player);
    Touch.init(); Keys.init(); Pads.init(); Preview.init(); Link.start();
    loadKeymap();
    poll();
    const t = location.hash.slice(1);
    showTab(['now', 'games', 'files', 'settings'].includes(t) ? t : 'now');
  }
  (async function init() {
    try {
      const a = await api('GET', '/api/auth');
      S.pinRequired = a.pin_required; S.authed = a.authed;
      if (a.pin_required && !a.authed) { showPin(); return; }
    } catch (e) { /* the banner will say so */ }
    startApp();
  })();
})();
