// Logical client tests: execute the shipped module with DOM/transport doubles.
// Actual browser layout and selection integration remain in web-browser.html.
export async function runWebCompletionTests(source, completionSource, promptSource, fixture, imagesSource, viewerSource, panelSource, transcriptsSource, dividerSource, motionSource, formsSource) {
  const checks = [];
  function assert(value, message) { if (!value) throw new Error(message); }
  class Target {
    constructor() { this.listeners = new Map(); }
    addEventListener(name, fn) { const list = this.listeners.get(name) || []; list.push(fn); this.listeners.set(name, list); }
    dispatchEvent(event) { return !this.fire(event.type, { detail: event.detail }).defaultPrevented; }
    fire(name, fields = {}) {
      const event = { target: this, key: '', altKey: false, shiftKey: false, ctrlKey: false, metaKey: false, isComposing: false, defaultPrevented: false, preventDefault() { this.defaultPrevented = true; }, stopPropagation() { this.stopped = true; }, stopImmediatePropagation() { this.stopped = true; }, ...fields };
      for (const fn of this.listeners.get(name) || []) { fn(event); if (event.stopped) break; }
      return event;
    }
  }
  class Element extends Target {
    constructor() {
      super(); this.value = ''; this.selectionStart = this.selectionEnd = 0;
      this.hidden = false; this.children = []; this.dataset = {}; this.options = [];
      this.style = {
        getPropertyValue(name) { return this[name] || ''; },
        setProperty(name, value) { this[name] = value; }
      };
      this.scrollHeight = this.clientHeight = 36; this.scrollTop = 0;
      this.classList = { add() {}, remove() {}, toggle() {}, contains() { return false; } };
    }
    setAttribute(name, value) { this[name] = value; }
    removeAttribute(name) { delete this[name]; }
    append(...values) { for (const value of values) this.insertBefore(value, null); }
    insertBefore(value, reference) {
      if (value && typeof value === 'object') { value.remove?.(); value.parent = this; }
      this.children.splice(reference === null ? this.children.length : this.children.indexOf(reference), 0, value);
    }
    replaceChildren(...values) { this.children = []; this.append(...values); }
    set textContent(text) { this.replaceChildren(String(text)); }
    get textContent() { return this.children.map(child => typeof child === 'string' ? child : child.textContent).join(''); }
    getBoundingClientRect() { return this.rect || { left: 0, top: 0, right: 400, bottom: 36, width: 400, height: 36 }; }
    getClientRects() { return this.rects || [this.getBoundingClientRect()]; }
    get childElementCount() { return this.children.length; }
    prepend(child) { child.parent = this; this.children.unshift(child); }
    focus(options) { this.focusOptions = options; if (this.ownerDocument) this.ownerDocument.activeElement = this; this.fire('focus'); }
    showModal() { this.beforeModal = this.ownerDocument?.activeElement; this.open = true; }
    close() { this.open = false; this.fire('close'); this.beforeModal?.focus(); }
    contains(other) { return this === other || this.children.some(child => typeof child === 'object' && (child === other || child.contains?.(other))); }
    querySelector(tag) {
      for (const child of this.children) {
        if (child.tagName === tag.toUpperCase()) return child;
        const found = child.querySelector?.(tag);
        if (found) return found;
      }
      return null;
    }
    closest(selector) {
      if (selector.split(',').some(part => part.startsWith('#') ? part.slice(1) === this.id : part.startsWith('.') ? !part.includes(' ') && (this.className || '').split(' ').includes(part.slice(1)) : part.startsWith('[contenteditable]') ? this.contenteditable !== undefined && this.contenteditable !== 'false' : part.toUpperCase() === this.tagName)) return this;
      return this.parent?.closest(selector) || null;
    }
    scrollIntoView() {}
    setPointerCapture(id) { this.capturedPointer = id; }
    hasPointerCapture(id) { return this.capturedPointer === id; }
    releasePointerCapture(id) { if (this.hasPointerCapture(id)) this.capturedPointer = null; }
    remove() { if (this.parent) this.parent.children = this.parent.children.filter(child => child !== this); }
    click() { this.fire('click'); }
    setSelectionRange(start, end) { this.selectionStart = start; this.selectionEnd = end; }
    setRangeText(text, start, end, mode) {
      const oldStart = this.selectionStart, oldEnd = this.selectionEnd, delta = text.length - end + start;
      this.value = this.value.slice(0, start) + text + this.value.slice(end);
      if (mode === 'end') this.selectionStart = this.selectionEnd = start + text.length;
      else {
        this.selectionStart = oldStart > end ? oldStart + delta : oldStart > start ? start : oldStart;
        this.selectionEnd = oldEnd > end ? oldEnd + delta : oldEnd > start ? start + text.length : oldEnd;
      }
    }
  }
  class Encoder { encode(text) { return Uint8Array.from(unescape(encodeURIComponent(text)), c => c.charCodeAt(0)); } }
  class Params {
    constructor(value = {}) {
      this.values = new Map(typeof value === 'string' ? value.split('&').filter(Boolean).map(part => { const at = part.indexOf('='); return [part.slice(0, at), decodeURIComponent(part.slice(at + 1).replace(/\+/g, ' '))]; }) : Object.entries(value));
    }
    get(key) { return this.values.get(key); }
    set(key, value) { this.values.set(key, value); }
    toString() { return [...this.values].map(([key, value]) => `${encodeURIComponent(key)}=${encodeURIComponent(value)}`).join('&'); }
  }
  const rows = fixture.split('\n').filter(line => line && !line.startsWith('#')).map(line => line.split('\t'));
  const policies = rows.filter(row => row[0] === 'provider');
  const catalog = new Map();
  for (const [, prefix, value] of rows.filter(row => row[0] === 'candidate')) {
    if (!catalog.has(prefix)) catalog.set(prefix, []);
    catalog.get(prefix).push(value);
  }
  const stripImports = source => source.replace(/^import[^\n]*\n/gm, '').replace(/^export /gm, '');
  const Completion = new Function(stripImports(completionSource) + '\nreturn Completion;')();
  const ImageViewer = new Function(stripImports(viewerSource) + '\nreturn ImageViewer;')();
  const PaneDivider = new Function(stripImports(dividerSource) + '\nreturn PaneDivider;')();
  const TerminalPanel = new Function('PaneDivider', stripImports(panelSource) + '\nreturn TerminalPanel;')(PaneDivider);
  const { ImagePreviews, imageReferences } = new Function('ImageViewer', stripImports(imagesSource) + '\nreturn { ImagePreviews, imageReferences };')(ImageViewer);
  async function boot(options = {}) {
    const elements = new Map(), timers = new Map(), frames = new Map(), observers = [];
    let serial = 0, now = 0, socket, previews;
    const document = new Target(), window = new Target(), revoked = [], blobs = [], copiedImages = [], clipboardCalls = [], canvases = [], decoded = [], pendingDecodes = [], opened = [];
    const terminals = [], animations = [], splits = [];
    const Terminal = class {
      constructor(options) {
        this.options = options; this.chunks = []; this.osc = new Set();
        this.parser = { registerOscHandler: (code, fn) => { if (fn()) this.osc.add(code); } };
        terminals.push(this);
      }
      open(stage) { this.element = document.createElement('div'); stage.append(this.element); }
      get rows() { return this.options.rows; }
      write(bytes, done) { this.chunks.push(bytes); if (!options.stallTranscript) done(); }
      resize(cols, rows) { this.options.cols = cols; this.options.rows = rows; }
      refresh() {}
      onScroll(fn) { this.scroll = fn; }
      onRender(fn) { this.render = fn; }
      onWriteParsed(fn) { this.parsed = fn; }
      scrollToBottom() { this.buffer.active.viewportY = this.buffer.active.baseY; }
      registerMarker(offset) {
        const buffer = this.buffer.active;
        return this.marker = { line: buffer.baseY + buffer.cursorY + offset, dispose() { this.line = -1; } };
      }
      dispose() { this.disposed = true; this.element?.remove(); }
    };
    let resolveRenderer, rejectRenderer;
    const rendererLoads = [];
    const BrowserTranscripts = new Function('PaneDivider', stripImports(transcriptsSource) + '\nreturn Transcripts;')(PaneDivider);
    const Transcripts = class extends BrowserTranscripts {
      constructor(document, window, renderer) {
        super(document, window, { ...renderer, Terminal: options.delayTranscript ? undefined : Terminal, loadRenderer: path => {
          rendererLoads.push(path);
          return new Promise((resolve, reject) => { resolveRenderer = resolve; rejectRenderer = reject; });
        } });
      }
    };
    window.getComputedStyle = () => ({ getPropertyValue: () => '#141414' });
    window.open = (...args) => opened.push(args);
    window.innerWidth = 1024; window.innerHeight = 768;
    const narrow = new Target();
    narrow.matches = false;
    const reduced = new Target(); reduced.matches = !!options.reducedMotion;
    window.matchMedia = query => query === '(prefers-reduced-motion: reduce)' ? reduced : narrow;
    document.getElementById = id => {
      if (!elements.has(id)) {
        const element = new Element(); element.id = id; element.ownerDocument = document;
        element.tagName = { prompt: 'TEXTAREA', 'queue-edit-text': 'TEXTAREA', theme: 'SELECT', font: 'SELECT', margin: 'SELECT', width: 'SELECT', 'image-input': 'INPUT', 'queue-editor': 'DIALOG', 'image-viewer': 'DIALOG' }[id] || 'DIV';
        elements.set(id, element);
      }
      return elements.get(id);
    };
    document.documentElement = { dataset: {} };
    document.baseURI = options.baseURI;
    document.body = document.getElementById('body');
    document.activeElement = options.initialFocus ? document.getElementById(options.initialFocus) : document.body;
    document.hidden = !!options.hidden;
    document.querySelector = selector => selector === 'dialog[open]' ? [...elements.values()].find(element => element.tagName === 'DIALOG' && element.open) || null : null;
    document.createElement = tag => {
      const element = new Element(); element.ownerDocument = document; element.tagName = tag.toUpperCase();
      if (tag === 'iframe') element.contentWindow = { messages: [], postMessage(data, origin) { this.messages.push({ data, origin }); }, focus() { element.focus(); } };
      if (tag === 'canvas') {
        canvases.push(element);
        element.getContext = () => options.noCanvas ? null : { drawImage: image => { element.drawn = image; } };
        element.toBlob = callback => {
          if (options.canvasFailure) throw new Error('Canvas is not readable.');
          callback(options.canvasNull ? null : new window.Blob(['pixels'], { type: 'image/png' }));
        };
      }
      return element;
    };
    document.createTextNode = text => ({
      data: text, get textContent() { return this.data; },
      remove() { if (this.parent) this.parent.children = this.parent.children.filter(child => child !== this); }
    });
    const get = document.getElementById;
    get('requests').append(get('request-list'), get('request-form'));
    const requestFooter = document.createElement('div');
    requestFooter.className = 'request-footer';
    requestFooter.append(get('request-back'), get('request-actions'));
    get('request-form').append(get('request-message'), get('request-fields'), get('request-error'), requestFooter);
    get('requests').hidden = get('request-form').hidden = true;
    get('transcripts').hidden = get('transcript-toggle').hidden = true;
    get('transcript-divider').hidden = get('terminal-divider').hidden = true;
    get('workspace').rect = { width: 1024, height: 704 };
    get('transcript-divider').rect = get('terminal-divider').rect = { width: 8, height: 8 };
    function recordAnimation(list, element, keyframes, timing) {
      let resolve, reject;
      const animation = {
        element, keyframes, timing,
        finished: new Promise((done, cancelled) => { resolve = done; reject = cancelled; }),
        finish() { resolve(); },
        cancel() { this.cancelled = true; reject(new Error('animation cancelled')); }
      };
      list.push(animation);
      return animation;
    }
    if (options.motion) for (const id of ['terminal-panel', 'terminal-divider', 'transcripts', 'transcript-divider']) {
      const element = get(id);
      element.getAnimations = () => splits.filter(animation => animation.element === element && !animation.cancelled);
      element.animate = (keyframes, timing) => recordAnimation(splits, element, keyframes, timing);
    }
    get('copy-icon').content = { cloneNode: () => document.createElement('svg') };
    get('transcripts').append(get('transcript-tabs'), get('transcript-close'), get('transcript-screen'));
    get('conversation-pane').rect = { top: 64, height: 704 };
    get('composer-area').rect = { top: 600, height: 120 };
    const welcome = get('welcome');
    welcome.append(get('banner'), get('welcome-text'));
    get('chat').append(welcome, get('composer-area'));
    welcome.rect = options.config?.banner || options.config?.welcome
      ? { left: 80, top: 190, width: 864, height: 90, bottom: 280 }
      : { height: 0, bottom: 0 };
    welcome.animate = (keyframes, timing) => recordAnimation(animations, welcome, keyframes, timing);
    if (options.motionLayout) {
      const chat = get('chat'), composer = get('composer-area');
      const classes = new Set();
      chat.classList = { add: name => classes.add(name), remove: name => classes.delete(name), contains: name => classes.has(name) };
      composer.getBoundingClientRect = () => ({ ...composer.rect, top: classes.has('welcome-state') ? 310 : composer.rect.top });
      composer.animate = (keyframes, timing) => animations.push({ keyframes, timing });
    }
    if (!options.dockedStartup) get('chat').classList.add('welcome-state');
    get('image-preview').append(get('image-preview-content'));
    get('theme').options = [{ value: 'default' }]; get('font').options = [{ value: 'sans' }];
    get('margin').options = ['none', 'small', 'medium', 'large', 'extra-large'].map(value => ({ value }));
    get('width').options = ['standard', 'medium', 'wide'].map(value => ({ value }));
    get('toolbar').append(get('brand'), get('theme'), get('font'), get('margin'), get('width'), get('transcript-toggle'), get('connection'));
    get('scroll-frame').append(get('scroll'));
    for (const id of ['completions', 'prompt-projection', 'queue', 'uploads', 'latest', 'toast', 'image-preview', 'terminal-panel', 'stop-response']) get(id).hidden = true;
    function event(value) {
      if (value.type === 'session' && options.images)
        value = { image_bytes: '33554432', ...value };
      socket.fire('message', { data: JSON.stringify(value) });
    }
    function reply(query, values, status = 'ok') {
      const prefix = query.get('resolve'), request = query.get('request');
      const items = values || (query.get('all') === '1' ? ['/approve', '/about', '@'] : catalog.get(prefix) || []);
      for (const candidate of items) event({
        type: 'complete', request, candidate, label: candidate,
        value: candidate.startsWith('@') && !candidate.endsWith('/') && candidate !== '@' ? candidate.slice(1) : candidate,
        start: query.get('all') === '1' ? '0' : query.get('start'),
        end: query.get('cursor'), continue: candidate.endsWith('/') || candidate === '@' ? '1' : '0'
      });
      event({ type: 'complete_end', request, status });
    }
    class Socket extends Target {
      static OPEN = 1;
      constructor(url) { super(); this.url = url; this.readyState = 1; this.bufferedAmount = 0; this.sent = []; this.binary = []; socket = this; }
      send(frame) {
        if (typeof frame !== 'string') { this.binary.push(frame); return; }
        const query = new Params(frame);
        if (options.failSimulationReports && query.get('action') === 'simulation_status') throw new Error('status write failed');
        this.sent.push(query);
        if (query.get('action') === 'complete' && !options.manual) Promise.resolve().then(() => reply(query, undefined, options.failure ? 'error' : 'ok'));
      }
      close() { this.readyState = 0; this.fire('close'); }
    }
    const preferences = new Map(Object.entries(options.preferences || {}));
    let resolveConfig;
    const env = {
      document, window, TerminalPanel, Transcripts, ImagePreviews: class extends ImagePreviews { constructor(...args) { super(...args); previews = this; } },
      WebSocket: Socket, TextEncoder: Encoder, TextDecoder: globalThis.TextDecoder, URLSearchParams: Params,
      URL: class extends globalThis.URL { static createObjectURL() { const url = 'blob:test-image-' + (++serial); blobs.push(url); return url; } static revokeObjectURL(url) { revoked.push(url); } }, location: { href: 'http://localhost/', protocol: 'http:', origin: 'http://localhost' },
      crypto: { getRandomValues(array) { return array.fill(++serial); } },
      localStorage: { getItem: name => preferences.get(name), setItem: (name, value) => preferences.set(name, value) },
      ResizeObserver: class { constructor(fn) { this.fn = fn; this.targets = []; observers.push(this); } observe(target) { this.targets.push(target); } },
      performance: { now: () => now },
      MarkdownStream: class {
        constructor(root) { this.root = root; }
        write(text) {
          if (this.root === get('welcome-text') || this.root === get('request-message'))
            this.root.append(text);
        }
        end() {}
      },
      fetch: async (_url, { signal } = {}) => {
        options.beforeConfig?.(document);
        const wait = () => new Promise((resolve, reject) => {
          resolveConfig = resolve;
          signal?.addEventListener('abort', () => reject(signal.reason), { once: true });
        });
        const ok = options.configMode === 'pending'
          ? await wait()
          : options.configMode !== 'failed';
        return { ok, json: async () => {
          if (options.configMode === 'pending-body') await wait();
          return options.config || {};
        } };
      },
      setTimeout: (fn, delay) => { const id = ++serial; timers.set(id, { fn, delay, due: now + delay }); return id; },
      clearTimeout: id => timers.delete(id)
    };
    window.URL = env.URL;
    window.location = env.location; window.ResizeObserver = env.ResizeObserver;
    window.setTimeout = env.setTimeout; window.clearTimeout = env.clearTimeout;
    window.requestAnimationFrame = callback => { const id = ++serial; frames.set(id, callback); return id; };
    window.cancelAnimationFrame = id => frames.delete(id);
    window.Blob = class { constructor(parts, settings) { this.parts = parts; this.type = settings.type; } };
    window.Image = class {
      constructor() { this.naturalWidth = 640; this.naturalHeight = 480; }
      decode() {
        decoded.push(this);
        if (options.decodeFailure) return Promise.reject(new Error('Image cannot be decoded.'));
        return options.holdDecode ? new Promise(resolve => pendingDecodes.push(resolve)) : Promise.resolve();
      }
    };
    window.ClipboardItem = class {
      constructor(data) { this.data = data; this.types = Object.keys(data); }
      getType(type) { return Promise.resolve(this.data[type]); }
    };
    const copiedText = [];
    window.navigator = env.navigator = { clipboard: { writeText: async text => copiedText.push(text), write: async items => {
      clipboardCalls.push(items);
      if (options.clipboardFailure) throw new Error('Clipboard access denied.');
      for (const item of items) copiedImages.push(await item.getType('image/png'));
    } } };
    if (options.noImageClipboard) delete window.navigator.clipboard.write;
    const names = Object.keys(env), values = Object.values(env);
    env.Prompt = new Function('Completion', ...names, stripImports(promptSource) + '\nreturn Prompt;')(Completion, ...values);
    env.FormPanel = new Function('TextEncoder', 'MarkdownStream',
      stripImports(formsSource) + '\nreturn FormPanel;')(Encoder, env.MarkdownStream);
    if (options.motion) new Function('document', 'window', 'performance', motionSource)(document, window, env.performance);
    const AsyncFunction = Object.getPrototypeOf(async function() {}).constructor;
    const startup = new AsyncFunction(...Object.keys(env), stripImports(source))(...Object.values(env));
    if (!options.configMode?.startsWith('pending')) await startup;
    socket.fire('open');
    if (!options.silentStart) {
      if (options.replaying) event({ type: 'replay_begin' });
      event({ type: 'session', id: 'initial' });
      if (!options.noProviders) {
        for (const [, trigger, scope, strip, expand] of policies) event({ type: 'completion_provider', trigger, scope, strip, expand });
      }
    }
    const prompt = get('prompt');
    function input(text, inputType = 'insertText') {
      const e = prompt.fire('beforeinput', { inputType, data: text, cancelable: true });
      if (!e.defaultPrevented) {
        prompt.setRangeText(text, prompt.selectionStart, prompt.selectionEnd, 'end');
        prompt.fire('input', { inputType, data: text });
      }
    }
    function key(key, fields = {}) {
      const e = prompt.fire('keydown', { key, ...fields });
      if (!e.defaultPrevented) {
        if (['ArrowLeft', 'ArrowRight', 'Home', 'End'].includes(key) && !fields.shiftKey) {
          const start = prompt.selectionStart, end = prompt.selectionEnd, text = prompt.value;
          let at = start;
          if (key === 'Home' || (fields.metaKey && key === 'ArrowLeft')) at = text.lastIndexOf('\n', start - 1) + 1;
          else if (key === 'End' || (fields.metaKey && key === 'ArrowRight')) { const next = text.indexOf('\n', end); at = next < 0 ? text.length : next; }
          else if (!fields.ctrlKey && !fields.altKey) at = key === 'ArrowLeft' ? start !== end ? start : Math.max(0, start - 1) : start !== end ? end : Math.min(text.length, end + 1);
          prompt.setSelectionRange(at, at);
        }
        if (key === ' ' || (key === 'Enter' && fields.shiftKey)) input(key === ' ' ? ' ' : '\n');
        if (key === 'Backspace' || key === 'Delete') {
          const start = prompt.selectionStart, end = prompt.selectionEnd, backward = key === 'Backspace';
          prompt.fire('beforeinput', { inputType: backward ? 'deleteContentBackward' : 'deleteContentForward' });
          prompt.setRangeText('', start === end && backward ? Math.max(0, start - 1) : start, start === end && !backward ? Math.min(prompt.value.length, end + 1) : end, 'end');
          prompt.fire('input', { inputType: backward ? 'deleteContentBackward' : 'deleteContentForward' });
        }
      }
      prompt.fire('keyup', { key, ...fields });
      return e;
    }
    async function idle() { for (let i = 0; i < 150; ++i) await Promise.resolve(); }
    async function type(text) { for (const c of text) { input(c); await idle(); } }
    function queries() { return socket.sent.filter(frame => frame.get('action') === 'complete'); }
    function sent(action = 'send') { return socket.sent.filter(frame => frame.get('action') === action).at(-1)?.get('text'); }
    async function beginUpload(name = 'test.jpg', type = 'image/jpeg', source = 'picker') {
      let read = false;
      const bytes = new Uint8Array(type === 'image/png' ? [137,80,78,71,13,10,26,10] : [255,216,255]);
      const file = {
        name, type, size: bytes.length, slice: () => ({ arrayBuffer: async () => bytes.buffer }),
        stream: () => ({ getReader: () => ({ read: async () => read ? { done: true } : (read = true, { done: false, value: bytes }), cancel: async () => {} }) })
      };
      if (source === 'paste') prompt.fire('paste', { clipboardData: { files: [file] } });
      else if (source === 'drop') get('composer').fire('drop', { dataTransfer: { files: [file] } });
      else {
        get('image-input').files = [file];
        get('image-input').fire('change');
      }
      await idle();
      const begin = socket.sent.filter(frame => frame.get('action') === 'image_begin').at(-1);
      assert(begin, 'image upload did not start');
      return { id: begin.get('id'), url: blobs.at(-1), file };
    }
    async function finishUpload({ id }, path) {
      event({ type: 'image_credit', id }); await idle();
      assert(socket.binary.length, 'image bytes did not use the upload stream');
      event({ type: 'image_credit', id }); await idle();
      assert(socket.sent.some(frame => frame.get('action') === 'image_end' && frame.get('id') === id), 'image stream did not finish');
      event({ type: 'image_done', id, path }); await idle();
    }
    async function upload(path, name, type) {
      const image = await beginUpload(name, type);
      await finishUpload(image, path);
      return image;
    }
    const ui = { get, prompt, input, type, key, idle, queries, reply, event, sent, get socket() { return socket; }, document, window, revoked, blobs, upload, beginUpload, finishUpload, previews, opened, terminals, animations, splits, reduced, preferences,
      socketURL: () => socket.url,
      finishConfig: async (ok = true) => { resolveConfig(ok); await startup; },
      finishRenderer: async () => { resolveRenderer({ Terminal }); await idle(); },
      failRenderer: async () => { rejectRenderer(new Error('renderer unavailable')); await idle(); }, rendererLoads,
      copiedImages, copiedText, clipboardCalls, canvases, decoded, narrow, finishDecode: () => pendingDecodes.shift()?.(),
      resize: target => { for (const observer of observers) if (observer.targets.includes(target)) observer.fn([{ target }]); },
      frame: () => {
        now += 16;
        for (const [id, callback] of [...frames]) if (frames.delete(id)) callback(now);
      },
      form: () => get('composer').fire('submit'), ghost: () => get('completion-ghost').textContent || '',
      timeout: delay => { for (const [id, timer] of [...timers]) if (timer.delay === delay) { timers.delete(id); timer.fn(); } },
      advance: delay => {
        const end = now + delay;
        for (;;) {
          const next = [...timers].filter(([, timer]) => timer.due <= end).sort((a, b) => a[1].due - b[1].due)[0];
          if (!next) break;
          const [id, timer] = next; now = timer.due; timers.delete(id); timer.fn();
        }
        now = end;
      } };
    return ui;
  }
  async function check(name, fn, options) {
    const ui = await boot(options);
    try { await fn(ui); }
    catch (error) { throw new Error(name + ': ' + error.message); }
    checks.push(name);
  }
  await check('form waits for full preview and explicit decision', async ui => {
    await ui.type('unsent');
    ui.prompt.setSelectionRange(1, 3);
    const id = 'send-1';
    ui.event({ type: 'form_begin', id, source: 'Nordhamn' });
    ui.event({ type: 'form_text', id, text: 'Subject: <b>literal</b>\n' });
    ui.event({ type: 'form_text', id, text: 'Attachment: agenda.pdf' });
    ui.event({ type: 'form_action', id, choice: 'yes', label: 'Approve send', kind: 'collect' });
    ui.event({ type: 'form_action', id, choice: 'no', label: 'Decline', kind: 'decline' });
    ui.event({ type: 'form_action', id, choice: 'stop', label: 'Cancel', kind: 'cancel' });
    const panel = ui.get('request-form');
    assert(ui.get('requests').hidden, 'an incomplete preview became actionable');
    ui.event({ type: 'form_end', id });
    assert(panel.hidden && ui.document.activeElement === ui.prompt, 'request stole chat focus');
    const request = ui.get('request-list').children[0];
    assert(request.textContent === 'Approval · Nordhamn', 'approval did not identify itself');
    request.click();
    assert(!panel.hidden && panel['aria-labelledby'] === request.id &&
      !panel.textContent.includes(request.textContent) &&
      ui.get('request-message').textContent === 'Subject: <b>literal</b>\nAttachment: agenda.pdf', 'review preview changed');
    const [approve, decline] = ui.get('request-actions').children;
    assert(approve.textContent === 'Approve send' &&
      panel.fire('keydown', { key: 'Enter', target: approve }).defaultPrevented &&
      panel.fire('keydown', { key: ' ', target: approve }).defaultPrevented,
      'Enter or Space could approve a focused button');
    panel.fire('keydown', { key: 'l', target: approve });
    assert(ui.document.activeElement === decline, 'l did not move to the next decision');
    panel.fire('keydown', { key: 'h', target: decline });
    assert(ui.document.activeElement === approve, 'h did not move to the previous decision');
    panel.fire('keydown', { key: 'x', repeat: true, target: decline });
    panel.fire('keydown', { key: 'x', altKey: true, target: decline });
    assert(!ui.socket.sent.some(frame => frame.get('action') === 'form_result'), 'repeat or Alt+X activated a decision');
    assert(panel.fire('keydown', { key: 'x', target: decline }).defaultPrevented,
      'x did not activate a focused button');
    approve.click();
    const replies = ui.socket.sent.filter(frame => frame.get('action') === 'form_result');
    assert(replies.length === 1 && replies[0].get('id') === id && replies[0].get('choice') === 'no', 'decision was duplicated or misrouted');
    ui.event({ type: 'form_dismiss', id: 'other' });
    assert(!panel.hidden, 'stale dismissal closed the review');
    ui.event({ type: 'form_dismiss', id });
    assert(panel.hidden && ui.prompt.value === 'unsent' &&
      ui.prompt.selectionStart === 1 && ui.prompt.selectionEnd === 3, 'draft or selection changed');
  });
  async function checkCancellation(kind, shortcut) {
    await check((shortcut.key === 'ç' ? 'Option+C' : 'Alt+C') + ' respects the host cancel action for ' + kind, async ui => {
      const id = 'pending', panel = ui.get('request-form');
      const answer = kind === 'question' || kind === 'preset';
      const results = () => ui.socket.sent.filter(frame => frame.get('action') === 'form_result');
      const cancel = (extra = {}) => panel.fire('keydown', {
        ...shortcut, altKey: true, target: ui.document.activeElement, ...extra
      });
      await ui.type('unsent');
      ui.event({ type: 'form_begin', id, source: 'Service' });
      if (answer || kind === 'form')
        ui.event({ type: 'form_field', id, field: 'name', kind: 'text', label: 'Name', required: '1' });
      if (kind === 'preset')
        ui.event({ type: 'form_option', id, field: 'name', option: 'a', label: 'Alpha' });
      ui.event({ type: 'form_action', id, choice: 'cancel', label: 'Respond', kind: answer ? 'answer' : 'collect' });
      if (kind !== 'no cancel')
        ui.event({ type: 'form_action', id, choice: 'exit', label: 'Never mind', kind: 'cancel' });
      ui.event({ type: 'form_end', id });
      const open = () => ui.get('request-list').children[0].click();
      open();
      panel.fire('keydown', { key: 'Escape', target: ui.document.activeElement });
      assert(panel.hidden && !results().length, 'Escape responded to the host');
      open();
      for (const extra of [{ repeat: true }, { ctrlKey: true }, { isComposing: true }, { altKey: false },
                           { shiftKey: true }, { metaKey: true }, { key: 'ç', code: 'KeyQ' },
                           { key: 'j', code: 'KeyC' }])
        cancel(extra);
      assert(!results().length, 'an unrelated key cancelled the form');
      if (kind === 'no cancel') {
        assert(!cancel().defaultPrevented && !results().length, 'cancel inferred from an action ID');
        return;
      }
      assert(cancel().defaultPrevented, 'Alt+C was ignored');
      cancel();
      const sent = results();
      assert(sent.length === 1 && sent[0].get('id') === id && sent[0].get('choice') === 'exit' &&
        sent[0].get('f_name') === undefined && ui.prompt.value === 'unsent', 'wrong cancellation result');
      assert(ui.get('request-actions').children[1]['aria-keyshortcuts'].includes('Alt+C'), 'cancel shortcut missing');
    });
  }
  for (const kind of ['approval', 'form', 'question', 'preset', 'no cancel']) {
    await checkCancellation(kind, { key: 'c', code: 'KeyI' });
    await checkCancellation(kind, { key: 'ç', code: 'KeyC' });
  }
  await check('a restored form is published only after replay finishes', ui => {
    const id = 'restored-form';
    const decisions = () => ui.socket.sent.filter(frame => frame.get('action') === 'form_result');
    ui.event({ type: 'form_begin', id, source: 'Test host' });
    ui.event({ type: 'form_action', id, choice: 'yes', label: 'Approve', kind: 'collect' });
    ui.event({ type: 'form_end', id });
    const cycle = ui.document.fire('keydown', { key: 'a', altKey: true, target: ui.prompt });
    assert(ui.get('requests').hidden && ui.get('request-form').hidden && !cycle.defaultPrevented,
      'replay exposed an incomplete form snapshot');
    ui.event({ type: 'replay_end' });
    assert(!ui.get('requests').hidden && !decisions().length && ui.document.activeElement === ui.prompt,
      'replay completion did not publish the restored form quietly');
    ui.get('request-list').children[0].click();
    ui.get('request-actions').children[0].click();
    assert(decisions().length === 1 && decisions()[0].get('id') === id, 'fresh approval did not submit the restored form');
  }, { replaying: true });
  await check('an interrupted form snapshot stays unavailable until a complete retry', async ui => {
    const id = 'pending-question';
    const chat = ui.get('chat');
    function question() {
      ui.event({ type: 'form_begin', id, source: 'Test host' });
      ui.event({ type: 'form_field', id, field: 'answer', kind: 'text', label: 'Answer' });
      ui.event({ type: 'form_action', id, choice: 'answer', label: 'Send answer', kind: 'answer' });
      ui.event({ type: 'form_end', id });
    }
    await ui.type('keep this chat draft');
    question();
    const cycle = () => ui.document.fire('keydown', { key: 'a', altKey: true, target: ui.prompt });
    assert(!cycle().defaultPrevented && ui.get('request-form').hidden && !ui.get('request-fields').children.length,
      'the incomplete snapshot let a user start an answer');
    ui.advance(10000);
    assert(ui.get('connection').textContent === 'Reconnecting' && ui.get('requests').hidden &&
      chat.classList.contains('welcome-state'), 'timeout showed a partial question or moved the composer');
    ui.advance(1000);
    ui.event({ type: 'replay_begin' });
    ui.event({ type: 'session', id: 'initial' });
    question();
    assert(ui.get('requests').hidden && !cycle().defaultPrevented, 'retry exposed a question before synchronization');
    ui.event({ type: 'replay_end' });
    assert(cycle().defaultPrevented && !chat.classList.contains('welcome-state') &&
      ui.prompt.value === 'keep this chat draft', 'synchronization lost the chat draft or failed to show the question');
    const input = ui.get('request-fields').children[0].children[1];
    input.value = 'Answer after synchronization';
    ui.get('request-actions').children[0].click();
    const result = ui.socket.sent.find(frame => frame.get('action') === 'form_result');
    assert(result?.get('f_answer') === input.value, 'the completed snapshot could not send an answer');
  }, { replaying: true, motionLayout: true });
  await check('form sends typed values and preserves input on field rejection', ui => {
    const id = 'question-1';
    ui.event({ type: 'form_begin', id, source: 'Test host' });
    for (const [field, kind, initial] of [
      ['answer', 'text', 'trunk'], ['amount', 'number', '1.5'], ['count', 'integer', '2'],
      ['flag', 'boolean', 'false'], ['target', 'select', 'b'], ['tags', 'multi', 'a\nb'],
    ]) {
      ui.event({ type: 'form_field', id, field, label: field, kind, initial, required: '1' });
      if (kind === 'select' || kind === 'multi') for (const option of ['a', 'b'])
        ui.event({ type: 'form_option', id, field, option, label: option.toUpperCase() });
    }
    ui.event({ type: 'form_action', id, choice: 'submit', label: 'Submit', kind: 'collect' });
    ui.event({ type: 'form_action', id, choice: 'exit', label: 'Cancel', kind: 'cancel' });
    ui.event({ type: 'form_end', id });
    ui.get('request-list').children[0].click();
    const [submit] = ui.get('request-actions').children;
    const [answer, amount] = ui.get('request-fields').children;
    const value = amount.children[1], error = amount.children[2];
    const results = () => ui.socket.sent.filter(frame => frame.get('action') === 'form_result');
    value.value = 'wrong';
    submit.click();
    assert(!results().length && error.textContent === 'Enter a number.', 'invalid number escaped form validation');
    value.value = '-3.5e1';
    submit.click();
    const received = results()[0];
    assert(received?.get('f_answer') === 'trunk' && received.get('f_amount') === '-3.5e1' &&
      received.get('f_count') === '2' && received.get('f_flag') === 'false' &&
      received.get('f_target') === 'b' && received.get('f_tags') === 'a\nb', 'typed values changed');
    ui.event({ type: 'form_error', id, field: 'amount', text: 'Use a positive amount.' });
    assert(!submit.disabled && error.textContent === 'Use a positive amount.' &&
      answer.children[1].value === 'trunk' && value.value === '-3.5e1', 'host error lost field contents');
    ui.get('request-actions').children[1].click();
    assert(results()[1]?.get('choice') === 'exit' && results()[1].get('f_answer') === undefined, 'cancel sent field values');
  });
  for (const [initial, expected] of [['', 'Beta'], ['Beta', 'Alpha'], ['custom', 'custom!'], ['', 'nhlp']]) {
    await check('one Enter submits choice question ' + expected, ui => {
      const id = 'choice', field = 'branch';
      ui.event({ type: 'form_begin', id, source: 'Chat' });
      ui.event({ type: 'form_field', id, field, label: 'Branch', initial, required: '1', kind: 'text' });
      for (const [option, label] of [['a', 'Alpha'], ['b', 'Beta']])
        ui.event({ type: 'form_option', id, field, option, label });
      ui.event({ type: 'form_action', id, choice: 'reply', label: 'Answer', kind: 'answer' });
      ui.event({ type: 'form_end', id });
      const panel = ui.get('request-form'), open = () => ui.get('request-list').children[0].click();
      const key = (key, ctrlKey = false) => panel.fire('keydown', { key, ctrlKey, target: ui.document.activeElement });
      const results = () => ui.socket.sent.filter(frame => frame.get('action') === 'form_result');
      open();
      const [, first, second, other] = ui.get('request-fields').children[0].children;
      const writeIn = other.querySelector('textarea');
      assert(first.textContent === 'Alpha' && second.textContent === 'Beta' &&
        !writeIn.hidden && writeIn.placeholder === 'Other…' && !other.textContent,
        'each answer needs a separate row and Other must be a placeholder only');
      if (expected === 'Beta') key('ArrowDown');
      if (expected === 'Alpha') key('p');
      if (expected === 'custom!') ui.document.activeElement.value += '!';
      if (expected === 'nhlp') {
        key('ArrowUp');
        assert(ui.document.activeElement.tagName === 'TEXTAREA', 'Other did not accept typing immediately');
        key('Enter');
        assert(!results().length, 'empty required answer sent');
        const error = ui.get('request-fields').children[0].querySelector('p');
        assert(writeIn['aria-invalid'] === 'true' && error.textContent, 'required write-in error missing');
        key('p', true);
        const radio = ui.document.activeElement;
        assert(writeIn['aria-invalid'] === 'false' && !error.textContent, 'preset retained the write-in error');
        ui.event({ type: 'form_error', id, field, text: 'Choose a different answer.' });
        assert(radio['aria-invalid'] === 'true' && error.textContent, 'preset error missing');
        writeIn.focus();
        assert(radio['aria-invalid'] === 'false' && !error.textContent, 'direct focus retained the preset error');
        ui.document.activeElement.value = expected;
        writeIn.setSelectionRange(1, 3);
        key('p', true);
        assert(ui.document.activeElement.checked, 'Ctrl+P did not select a preset');
        assert(!writeIn.hidden && writeIn.value === expected, 'switching hid the custom answer');
        ui.event({ type: 'form_begin', id: 'another', source: 'Chat' });
        ui.event({ type: 'form_action', id: 'another', choice: 'yes', label: 'Yes', kind: 'collect' });
        ui.event({ type: 'form_end', id: 'another' });
        ui.document.fire('keydown', { key: 'a', altKey: true });
        ui.document.fire('keydown', { key: 'a', altKey: true });
        assert(ui.document.activeElement.checked, 'cycling forgot the selected preset');
        key('Escape');
        open();
        key('n', true);
        assert(ui.document.activeElement.value === expected, 'switching lost the write-in draft');
        assert(ui.document.activeElement.selectionStart === 1 && ui.document.activeElement.selectionEnd === 3,
          'leaving on a preset lost the write-in selection');
      }
      const selected = ui.document.activeElement;
      key('Enter');
      assert(results().length === 1 && results()[0].get('f_branch') === expected, 'wrong answer');
      ui.event({ type: 'form_error', id, text: 'Choose another branch.' });
      assert(ui.document.activeElement === selected, 'form rejection lost answer focus');
      key(expected === 'Alpha' ? 'ArrowDown' : 'ArrowUp');
      key('Enter');
      assert(results().length === 2 && results()[1].get('f_branch') === (expected === 'Beta' ? 'Alpha' : 'Beta'),
        'could not change and resubmit the rejected answer with the keyboard');
      ui.prompt.focus();
      ui.event({ type: 'form_error', id, text: 'Please retry.' });
      assert(ui.document.activeElement === ui.prompt, 'late rejection stole chat focus');
    });
  }
  for (const [initial, height] of [['Option 1', 40], ['Option 24', 48], ['Option 24', 300], ['custom', 64]]) {
    await check('long question reveals ' + initial + ' at row height ' + height, ui => {
      const id = 'long-choice', field = 'answer', panel = ui.get('request-form');
      panel.rect = { top: 100, bottom: 300, height: 200 };
      panel.clientHeight = 200;
      panel.scrollHeight = 1600;
      const create = ui.document.createElement;
      ui.document.createElement = tag => {
        const element = create(tag);
        const bounds = element.getBoundingClientRect.bind(element);
        element.getBoundingClientRect = () => {
          if (!['answer-choice', 'request-field-error'].includes(element.className)) return bounds();
          const top = 140 + (element.parent.children.indexOf(element) - 1) * 40 - panel.scrollTop;
          const size = element.className === 'answer-choice' ? height : 32;
          return { top, bottom: top + size, height: size };
        };
        return element;
      };
      ui.event({ type: 'form_begin', id, source: 'Chat' });
      ui.event({ type: 'form_field', id, field, kind: 'text', label: 'Choose', initial });
      for (let i = 1; i <= 24; ++i)
        ui.event({ type: 'form_option', id, field, option: 'o' + i, label: 'Option ' + i });
      ui.event({ type: 'form_action', id, choice: 'reply', label: 'Answer', kind: 'answer' });
      ui.event({ type: 'form_end', id });
      const open = () => ui.get('request-list').children[0].click();
      const visible = () => {
        const row = ui.document.activeElement.closest('.answer-choice').getBoundingClientRect();
        assert(row.top >= panel.rect.top && row.top + Math.min(height, panel.clientHeight) <= panel.rect.bottom,
          'selected answer is outside the visible panel');
      };
      open();
      visible();
      const selected = ui.document.activeElement;
      panel.fire('keydown', { key: 'Enter', target: selected });
      panel.scrollTop = initial === 'Option 1' ? 600 : 0;
      ui.event({ type: 'form_error', id, field, text: 'Choose a different answer.' });
      const rejected = () => {
        const error = ui.get('request-fields').querySelector('p');
        const bounds = error.getBoundingClientRect();
        const row = ui.document.activeElement.closest('.answer-choice').getBoundingClientRect();
        assert(error.textContent && bounds.top >= panel.rect.top && bounds.bottom <= panel.rect.bottom,
          'rejection is outside the visible panel');
        assert(row.top >= panel.rect.top && row.top + 24 <= panel.rect.bottom,
          'rejection hid the selected input');
      };
      assert(ui.document.activeElement === selected, 'rejection moved focus away from the answer');
      rejected();
      panel.fire('keydown', { key: 'Escape', target: selected });
      open();
      rejected();
      panel.fire('keydown', { key: initial === 'custom' ? 'ArrowUp' : 'ArrowDown', target: ui.document.activeElement });
      panel.fire('keydown', { key: 'Escape', target: ui.document.activeElement });
      open();
      visible();
      assert((ui.document.activeElement.tagName === 'TEXTAREA') === (initial === 'Option 24'), 'wrong answer restored');
      panel.fire('keydown', { key: 'Enter', target: ui.document.activeElement });
      const notice = ui.get('request-error'), feed = ui.get('feed');
      const before = feed.scrollTop;
      notice.getBoundingClientRect = () => {
        const top = (notice.closest('fieldset')
          ? 140 + (notice.parent.children.indexOf(notice) - 1) * 40 : 1300) - panel.scrollTop;
        const height = initial === 'custom' ? 360 : 40;
        return { top, bottom: top + height, height };
      };
      ui.event({ type: 'form_error', id, text: 'Request could not be completed.' });
      const bounds = notice.getBoundingClientRect();
      assert(notice.textContent && bounds.top >= panel.rect.top &&
        bounds.top + Math.min(bounds.height, panel.clientHeight) <= panel.rect.bottom,
        'request rejection is outside the visible panel');
      assert(feed.scrollTop === before, 'request rejection scrolled the conversation');
      panel.fire('keydown', { key: 'Escape', target: ui.document.activeElement });
      ui.event({ type: 'form_error', id, text: 'Rejection while away' });
      open();
      const restored = notice.getBoundingClientRect();
      assert(notice.textContent === 'Rejection while away' && restored.top >= panel.rect.top &&
        restored.top + Math.min(restored.height, panel.clientHeight) <= panel.rect.bottom,
        'restored request rejection is outside the visible panel');
      const row = ui.document.activeElement.closest('.answer-choice').getBoundingClientRect();
      if (restored.height + 40 < panel.clientHeight)
        assert(row.top >= panel.rect.top && row.top + 24 <= panel.rect.bottom, 'restored rejection hid the answer');
      panel.fire('keydown', { key: 'ArrowDown', target: ui.document.activeElement });
      assert(!notice.textContent, 'request rejection remained beside the previous choice');
      visible();
      const other = ui.get('request-fields').querySelector('textarea');
      other.focus();
      ui.event({ type: 'form_error', id, text: 'Change the answer' });
      other.value = 'Updated answer';
      other.fire('input');
      assert(!notice.textContent, 'edited write-in retained the rejection');
    });
  }
  await check('ordered form draft checks read the current view without disclosing answers', async ui => {
    function question(id, initial, presets = false) {
      ui.event({ type: 'form_begin', id, source: 'Chat' });
      ui.event({ type: 'form_field', id, field: 'answer', label: 'Answer', kind: 'text', initial });
      if (presets) {
        ui.event({ type: 'form_option', id, field: 'answer', option: 'a', label: 'Alpha' });
        ui.event({ type: 'form_option', id, field: 'answer', option: 'b', label: 'Beta' });
      }
      ui.event({ type: 'form_action', id, choice: 'reply', label: 'Answer', kind: 'answer' });
      ui.event({ type: 'form_end', id });
    }
    let serial = 0;
    let view;
    function snapshot(id, state) {
      const request = `check-${++serial}`;
      ui.event({ type: 'form_draft_check', id, check: request });
      const response = ui.socket.sent.at(-1);
      assert(response?.get('action') === 'form_draft' && response.get('id') === id &&
        response.get('check') === request && response.get('state') === state,
        `expected ${state} for ${id}`);
      view ??= response.get('view');
      assert(view && response.get('view') === view &&
        response.get('f_answer') === undefined && response.get('text') === undefined,
        'draft reply lost its view or disclosed an answer');
    }
    const panel = ui.get('request-form'), list = ui.get('request-list');
    const key = name => panel.fire('keydown', { key: name, target: ui.document.activeElement });
    const text = () => ui.get('request-fields').querySelector('textarea');
    const edit = (value, inputType) => {
      text().value = value;
      text().fire('input', { inputType });
    };
    await ui.type('keep this chat draft');
    question('presets', 'Alpha', true);
    question('other', 'default');
    snapshot('presets', 'untouched');
    list.children[0].click();
    key('ArrowDown');
    snapshot('presets', 'untouched');
    key('x');
    snapshot('presets', 'draft');
    key('Escape');
    snapshot('presets', 'draft');
    list.children[0].click();
    const save = ui.get('request-fields').querySelector('button');
    save.focus();
    for (const extra of [{ repeat: true }, { ctrlKey: true }, { altKey: true }, { metaKey: true }, { shiftKey: true }])
      panel.fire('keydown', { key: 'x', target: save, ...extra });
    snapshot('presets', 'draft');
    assert(key('x').defaultPrevented && ui.document.activeElement.checked,
      'the focused save button ignored its shortcut or lost the answer focus');
    snapshot('presets', 'untouched');
    ui.prompt.focus();
    save.click();
    assert(ui.document.activeElement.checked, 'an unfocused pointer activation lost the answer focus');
    snapshot('presets', 'draft');
    key('x');
    snapshot('presets', 'untouched');

    key('ArrowDown');
    edit('private answer', 'insertFromPaste');
    text().setSelectionRange(2, 5);
    snapshot('presets', 'draft');
    list.children[1].click();
    snapshot('other', 'untouched');
    snapshot('presets', 'draft');
    key('Escape');
    list.children[0].click();
    assert(text().value === 'private answer' && text().selectionStart === 2 &&
      text().selectionEnd === 5, 'the probe or form switch moved the write-in caret');
    edit('', 'deleteContentBackward');
    snapshot('presets', 'untouched');
    edit('discard on interruption', 'insertText');
    ui.event({ type: 'form_dismiss', id: 'presets' });
    list.children[0].click();
    ui.event({ type: 'form_error', id: 'presets', text: 'Late rejection' });
    snapshot('presets', 'unavailable');
    snapshot('other', 'untouched');
    assert(text().value === 'default' && !ui.get('request-error').textContent &&
      ui.prompt.value === 'keep this chat draft' &&
      !ui.socket.sent.some(frame => frame.get('action') === 'form_result'),
      'checking or withdrawing a draft affected another answer or the chat');
  });
  await check('requests queue without stealing focus and Enter sends an answer', ui => {
    function show(id, answer = false) {
      ui.event({ type: 'form_begin', id, source: id });
      if (answer) ui.event({ type: 'form_text', id, text: 'Which branch?\n\nUse `trunk` if ready.' });
      if (answer) ui.event({ type: 'form_field', id, field: 'branch', label: 'Branch', initial: '', required: '1', kind: 'text' });
      ui.event({ type: 'form_action', id, choice: 'accept', label: answer ? 'Answer' : 'Approve', kind: answer ? 'answer' : 'collect' });
      ui.event({ type: 'form_end', id });
    }
    show('first');
    const panel = ui.get('request-form'), list = ui.get('request-list');
    const first = list.children[0];
    first.focus();
    show('second', true);
    assert(ui.document.activeElement === first && list.children[0] === first, 'arrival replaced the focused request');
    assert(panel.hidden && list.children.length === 2, 'forms did not queue');
    ui.document.fire('keydown', { key: 'a', altKey: true });
    assert(panel['aria-labelledby'] === first.id, 'Alt-A skipped the first request');
    ui.document.fire('keydown', { key: 'a', altKey: true });
    assert(panel['aria-labelledby'] === list.children[1].id, 'Alt-A did not select the second request');
    assert(ui.get('request-message').textContent === 'Which branch?\n\nUse `trunk` if ready.', 'the Markdown renderer missed the question');
    const input = ui.get('request-fields').children[0].children[1];
    assert(!panel.fire('keydown', { key: 'x', target: input }).defaultPrevented,
      'button shortcut intercepted a typed x');
    input.value = 'trunk';
    input.setSelectionRange(1, 3);
    ui.document.fire('keydown', { key: 'a', altKey: true });
    ui.document.fire('keydown', { key: 'a', altKey: true });
    const cycled = ui.get('request-fields').children[0].children[1];
    assert(cycled.value === 'trunk' && cycled.selectionStart === 1 && cycled.selectionEnd === 3, 'cycling lost the answer or selection');
    panel.fire('keydown', { key: 'Escape', target: cycled });
    assert(panel.hidden && ui.document.activeElement === ui.prompt, 'Escape did not return to chat');
    list.children[1].click();
    const resumed = ui.get('request-fields').children[0].children[1];
    assert(resumed.value === 'trunk', 'unfocused answer was lost');
    ui.event({ type: 'form_dismiss', id: 'first' });
    ui.document.fire('keydown', { key: 'a', altKey: true });
    assert(ui.document.activeElement === resumed && resumed.selectionStart === 1,
      'cycling the only question moved focus or its caret');
    panel.fire('keydown', { key: 'Enter', target: resumed });
    const sent = ui.socket.sent.filter(frame => frame.get('action') === 'form_result');
    assert(sent.length === 1 && sent[0].get('id') === 'second' && sent[0].get('f_branch') === 'trunk', 'Enter did not send the exact answer');
    ui.socket.fire('close');
    assert(panel.hidden && ui.get('requests').hidden, 'disconnected requests stayed actionable');
  });
  function queueState(ui, entries) {
    ui.event({ type: 'queue_begin' });
    for (const item of entries) ui.event({ type: 'queue_item', mode: 'queued', held: '1', text: 'Approval text', ...item });
    ui.event({ type: 'queue_end' });
  }
  await check('a saved paused edit can be sent without submitting the chat draft', async ui => {
    const queue = ui.get('queue'), older = { id: 'older', revision: 'v1', held: '0', stopped: '1' };
    const newest = { id: 'newest', revision: 'v2', held: '0', stopped: '1' };
    const controls = row => queue.children.find(item => item.dataset.id === row)?.children;
    const button = (row, label) => controls(row)?.find(item => item.textContent === label);
    ui.event({ type: 'capabilities', edit: '1' });
    ui.event({ type: 'status', busy: '1', text: 'Thinking...' });
    queueState(ui, [older, newest]); ui.advance(500);
    assert(button('newest', 'Send')?.disabled, 'the paused prompt could be sent during generation');
    ui.event({ type: 'status', busy: '0', text: 'Operation cancelled.' });
    await ui.type('keep this draft');
    button('newest', 'Edit').click();
    ui.get('queue-edit-text').value = 'Edited queued text';
    ui.get('queue-edit-form').fire('submit');
    const edit = ui.socket.sent.find(frame => frame.get('action') === 'edit');
    assert(edit?.get('text') === 'Edited queued text', 'the edited prompt was not saved');
    const stale = button('newest', 'Send');
    queueState(ui, [older, { ...newest, revision: 'v3', text: 'Edited queued text' }]);
    ui.event({ type: 'accepted', request: edit.get('request') });
    stale.click();
    assert(!ui.socket.sent.some(frame => frame.get('action') === 'promote'), 'an old row sent a changed prompt');
    ui.event({ type: 'prompt_state', disabled: '1' });
    assert(button('newest', 'Send').disabled, 'the prompt lock left Send available');
    ui.event({ type: 'prompt_state', disabled: '0' });
    button('newest', 'Send').click();
    const promotions = ui.socket.sent.filter(frame => frame.get('action') === 'promote');
    assert(promotions.length === 1 && promotions[0].get('id') === 'newest' &&
      promotions[0].get('revision') === 'v3' && ui.prompt.value === 'keep this draft' && !ui.sent(),
      'Send changed the draft or promoted the wrong revision');
    ui.event({ type: 'error', request: promotions[0].get('request'), text: 'Queue changed at the owner.' });
    assert(ui.get('toast').textContent === 'Queue changed at the owner.' && ui.prompt.value === 'keep this draft',
      'the owner rejection was hidden or changed the draft');
  });
  for (const [key, draft] of [['Enter', 'keep this draft'], ['Enter', ''], [' ', '@l']]) {
    await check(`${key === ' ' ? 'Space' : key} activates the focused queue Send button with ${draft ? 'a draft' : 'an empty composer'}`, async ui => {
      queueState(ui, [{ id: 'paused', revision: 'v1', held: '0', stopped: '1' }]);
      ui.advance(500);
      if (draft) await ui.type(draft);
      const row = ui.get('queue').children[0];
      const button = row.children.find(item => item.textContent === 'Send');
      button.focus();
      const event = row.fire('keydown', { key, target: button });
      if (!event.defaultPrevented) button.click();
      await ui.idle();
      const requests = ui.socket.sent.filter(frame => ['steer', 'send', 'promote'].includes(frame.get('action')));
      const [request] = requests;
      assert(requests.length === 1 && request.get('action') === 'promote' &&
        request.get('id') === 'paused' && request.get('revision') === 'v1' && ui.prompt.value === draft,
        'keyboard activation changed the draft or failed to send the selected row');
    });
  }
  await check('Response activity updates queue Send without moving Edit focus', async ui => {
    ui.event({ type: 'capabilities', edit: '1' });
    queueState(ui, [{ id: 'paused', revision: 'v1', held: '0', stopped: '1', text: 'edit this row' }]);
    ui.advance(500);
    ui.event({ type: 'status', busy: '1', generating: '1' });
    await ui.type('keep this draft');
    const row = ui.get('queue').children[0];
    const edit = row.children.find(item => item.textContent === 'Edit');
    const send = row.children.find(item => item.textContent === 'Send');
    assert(send.disabled, 'Send was enabled during generation');
    edit.focus();
    ui.event({ type: 'status', busy: '0', generating: '0' });
    assert(ui.document.activeElement === edit && !send.disabled, 'idle status displaced the focused Edit button');
    const key = row.fire('keydown', { key: 'Enter', target: edit });
    if (!key.defaultPrevented) edit.click();
    await ui.idle();
    assert(ui.get('queue-editor').open && ui.get('queue-edit-text').value === 'edit this row' &&
      ui.prompt.value === 'keep this draft' && !ui.sent(), 'Enter did not open the focused edit');
  });
  await check('A row without a browser send offer has no Send action or promotion shortcut', async ui => {
    queueState(ui, [
      { id: 'paused', revision: 'v1', held: '0', stopped: '1' },
      { id: 'shell', revision: 'v2', held: '0', stopped: '0', text: '!sh' }
    ]);
    ui.advance(500);
    const [paused, shell] = ui.get('queue').children;
    assert(shell.dataset.id === 'shell' && !shell.children.some(item => item.textContent === 'Send'),
      'a terminal-only row showed a Send button');
    ui.key('Enter', { altKey: true }); await ui.idle();
    assert(!ui.socket.sent.length, 'Alt+Enter sent a command or promoted another row');
    paused.children.find(item => item.textContent === 'Send').click();
    assert(ui.socket.sent[0]?.get('id') === 'paused', 'the allowed row lost its Send action');
  });
  await check('Alt+Enter promotes a paused item from an empty composer only after replay', async ui => {
    const entries = [
      { id: 'older', revision: 'v1', held: '0', stopped: '1' },
      { id: 'newest', revision: 'v2', held: '0', stopped: '1' }
    ];
    queueState(ui, entries);
    ui.key('Enter', { altKey: true }); await ui.idle();
    assert(!ui.socket.sent.length, 'Alt+Enter promoted during replay');
    ui.event({ type: 'replay_end' });
    ui.advance(500);
    ui.key('Enter'); await ui.idle();
    assert(!ui.socket.sent.length, 'plain Enter promoted a queued item');
    ui.key('Enter', { altKey: true, repeat: true }); await ui.idle();
    assert(!ui.socket.sent.length, 'key repeat promoted a queued item');
    ui.key('Enter', { altKey: true }); await ui.idle();
    const promotion = ui.socket.sent[0];
    assert(ui.socket.sent.length === 1 && promotion.get('action') === 'promote' &&
      promotion.get('id') === 'newest' && promotion.get('revision') === 'v2',
      'Alt+Enter did not promote the newest saved prompt');
  }, { replaying: true });
  await check('Alt+Enter waits for the newest paused row to become visible', async ui => {
    const older = { id: 'older', revision: 'v1', held: '0', stopped: '1' };
    const newest = { id: 'newest', revision: 'v2', held: '0', stopped: '1' };
    const promotions = () => ui.socket.sent.filter(frame => frame.get('action') === 'promote');
    queueState(ui, [older]);
    ui.advance(200);
    queueState(ui, [older, newest]);
    ui.advance(300);
    assert(ui.get('queue').children.length === 1 && ui.get('queue').children[0].dataset.id === 'older',
      'the fixture did not leave the newest paused row hidden');
    ui.key('Enter', { altKey: true }); await ui.idle();
    assert(!promotions().length, 'Alt+Enter sent a prompt while the newest row was hidden');
    ui.input('@l'); ui.key('Tab');
    ui.prompt.setSelectionRange(0, 2);
    ui.input('', 'deleteByCut');
    assert(ui.prompt.value === '' && ui.queries().length === 1, 'completion did not defer the shortcut');
    ui.key('Enter', { altKey: true });
    ui.advance(200);
    assert(ui.get('queue').children.at(-1)?.dataset.id === 'newest', 'the newest row did not appear');
    ui.reply(ui.queries()[0]); await ui.idle();
    assert(!promotions().length, 'the earlier shortcut was activated when the row appeared');
    ui.key('Enter', { altKey: true }); await ui.idle();
    const [sent] = promotions();
    assert(promotions().length === 1 && sent.get('id') === 'newest' && sent.get('revision') === 'v2',
      'a new keypress did not send the visible newest row');
  }, { manual: true });
  for (const unavailable of ['clipped', 'disabled']) await check(`Alt+Enter cannot arm a ${unavailable} Send button`, async ui => {
    queueState(ui, [{ id: 'target', revision: 'v2', held: '0', stopped: '1' }]);
    ui.advance(500);
    const queue = ui.get('queue');
    const button = queue.children[0].children.find(control => control.textContent === 'Send');
    ui.input('@l'); ui.key('Tab');
    ui.prompt.setSelectionRange(0, 2);
    ui.input('', 'deleteByCut');
    assert(!ui.prompt.value && ui.queries().length === 1, 'completion did not defer Alt+Enter');
    if (unavailable === 'clipped') button.rect = { left: 250, right: 310, top: 50, bottom: 76 };
    else ui.event({ type: 'status', busy: '1', generating: '1' });
    ui.key('Enter', { altKey: true });
    button.rect = undefined;
    ui.event({ type: 'status', busy: '0' });
    ui.reply(ui.queries()[0]); await ui.idle();
    const promotions = () => ui.socket.sent.filter(frame => frame.get('action') === 'promote');
    assert(!promotions().length, 'Alt+Enter used a Send button unavailable at keypress');
    ui.key('Enter', { altKey: true }); await ui.idle();
    assert(promotions().length === 1, 'a visible, enabled Send button could not be used');
  }, { manual: true });
  await check('Alt+Enter waits for input queued behind completion before choosing delivery', async ui => {
    queueState(ui, [{ id: 'paused', revision: 'v1', held: '0', stopped: '1' }]);
    ui.advance(500);
    ui.input('@l'); ui.key('Tab');
    ui.prompt.setSelectionRange(0, 2);
    ui.input('', 'deleteByCut');
    ui.input('replacement draft');
    assert(ui.prompt.value === '', 'fixture did not leave the replacement queued');
    ui.key('Enter', { altKey: true });
    assert(!ui.socket.sent.some(frame => frame.get('action') === 'promote' || frame.get('action') === 'steer'),
      'Alt+Enter acted before the earlier editor input');
    ui.reply(ui.queries()[0]); await ui.idle();
    assert(ui.sent('steer') === 'replacement draft' && !ui.socket.sent.some(frame => frame.get('action') === 'promote'),
      'Alt+Enter sent the paused item instead of the replacement draft');
  }, { manual: true });
  await check('Repeated Alt+Enter on a visible draft cannot send a paused item', async ui => {
    queueState(ui, [{ id: 'paused', revision: 'v1', held: '0', stopped: '1' }]);
    ui.advance(500);
    ui.input('@l'); ui.key('Tab');
    assert(ui.prompt.value === '@l' && ui.queries().length === 1,
      'the fixture did not leave the draft visible during completion');
    ui.key('Enter', { altKey: true });
    ui.key('Enter', { altKey: true });
    const submissions = () => ui.socket.sent.filter(frame => ['steer', 'send', 'promote'].includes(frame.get('action')));
    assert(!submissions().length, 'Alt+Enter ran before completion settled');
    ui.reply(ui.queries()[0]); await ui.idle();
    const [request] = submissions();
    assert(submissions().length === 1 && request.get('action') === 'steer' && request.get('text') && !ui.prompt.value,
      'repeated Alt+Enter did not steer exactly one draft and preserve the queue');
  }, { manual: true });
  for (const [label, change, original] of [
    ['unrelated removal', {}],
    ['changed revision', { revision: 'v3' }],
    ['new approval hold', { held: '1' }],
    ['released stop', { stopped: '0' }],
    ['newly paused row', { stopped: '1' }, { stopped: '0' }],
    ['consumed row', null]
  ]) await check(`Deferred Alt+Enter revalidates the selected row after ${label}`, async ui => {
    const target = { id: 'target', revision: 'v2', held: '0', stopped: '1' };
    queueState(ui, [{ ...target, id: 'older', revision: 'v1' }, { ...target, ...original }]);
    ui.advance(500);
    ui.input('@l'); ui.key('Tab');
    ui.prompt.setSelectionRange(0, 2);
    ui.input('', 'deleteByCut');
    assert(ui.prompt.value === '' && ui.queries().length === 1,
      'the fixture did not leave an empty draft behind pending completion');
    ui.key('Enter', { altKey: true });
    const promotions = () => ui.socket.sent.filter(frame => frame.get('action') === 'promote');
    assert(!promotions().length, 'Alt+Enter ran before completion settled');
    queueState(ui, change ? [{ ...target, ...change }] : []);
    ui.reply(ui.queries()[0]); await ui.idle();
    if (label === 'unrelated removal') {
      const [sent] = promotions();
      assert(promotions().length === 1 && sent.get('id') === 'target' && sent.get('revision') === 'v2',
        'the unrelated queue update lost the intended send');
    } else {
      assert(!promotions().length, 'the deferred send acted on a changed or unavailable row');
    }
  }, { manual: true });
  await check('Edit Send can retry from the revision saved by a failed send', async ui => {
    ui.event({ type: 'capabilities', edit: '1', edit_promote: '1' });
    queueState(ui, [{ id: 'target', revision: 'v1', held: '0', stopped: '1' }]);
    ui.advance(500);
    ui.get('queue').children[0].children.find(button => button.textContent === 'Edit').click();
    const dialog = ui.get('queue-editor'), input = ui.get('queue-edit-text');
    const send = ui.get('queue-edit-send');
    input.value = 'changed prompt';
    send.click();
    const edits = () => ui.socket.sent.filter(frame => frame.get('action') === 'edit');
    const [first] = edits();
    assert(first?.get('revision') === 'v1', 'the original edit did not target the displayed row');
    ui.event({ type: 'error', request: first.get('request'), revision: 'v2', text: 'Saved, but could not send.' });
    assert(dialog.open && !send.disabled && input.value === 'changed prompt' &&
      ui.get('queue-edit-error').textContent === 'Saved, but could not send.', 'a partial edit left the dialog unusable');
    send.click();
    assert(edits()[1]?.get('revision') === 'v2', 'retry targeted the old revision');
    ui.event({ type: 'accepted', request: edits()[1].get('request') });
    assert(!dialog.open, 'successful retry did not close the editor');
  });
  for (const control of ['Enter', 'Alt+Enter', 'Send']) {
    await check(control + ' in the queue editor uses the expected delivery intent', async ui => {
      ui.event({ type: 'capabilities', edit: '1', edit_promote: '1' });
      ui.event({ type: 'status', busy: '1', text: 'Thinking...' });
      queueState(ui, [{ id: 'target', revision: 'v4', held: '0', stopped: '1' }]);
      await ui.type('keep this draft');
      ui.advance(500);
      ui.get('queue').children[0].children.find(button => button.textContent === 'Edit').click();
      const input = ui.get('queue-edit-text'), send = ui.get('queue-edit-send');
      assert(!send.hidden && !send.disabled, 'Send was unavailable while a response was active');
      if (control !== 'Alt+Enter') input.value = 'Updated text';
      input.fire('keydown', { key: 'Enter', altKey: true, repeat: true });
      assert(!ui.socket.sent.length, 'key repeat submitted an edit');
      if (control === 'Send') send.click();
      else input.fire('keydown', { key: 'Enter', altKey: control === 'Alt+Enter' });
      const [edit] = ui.socket.sent;
      assert(ui.socket.sent.length === 1 && edit.get('action') === 'edit' &&
        edit.get('id') === 'target' && edit.get('revision') === 'v4' &&
        edit.get('text') === input.value && (edit.get('promote') || '') === (control === 'Enter' ? '' : '1'),
        'the edit and its delivery intent were not sent together');
      ui.event({ type: 'accepted', request: edit.get('request') });
      assert(!ui.get('queue-editor').open && ui.prompt.value === 'keep this draft',
        'the edit changed the composer draft or left the dialog open');
    });
  }
  await check('F9 and the actions menu hide and restore the toolbar without losing the draft', async ui => {
    const toolbar = ui.get('toolbar');
    await ui.type('preserve the draft'); ui.prompt.setSelectionRange(2, 6);
    ui.get('margin').focus();
    assert(!toolbar.hidden && !ui.window.fire('keydown', { key: 'F9', altKey: true }).defaultPrevented, 'modified F9 changed the toolbar');
    assert(ui.window.fire('keydown', { key: 'F9' }).defaultPrevented && toolbar.hidden &&
      ui.document.activeElement === ui.prompt && ui.preferences.get('softline.toolbarHidden') === '1', 'F9 did not hide the toolbar, restore focus or save the preference');
    ui.window.fire('keydown', { key: 'F9', repeat: true });
    assert(toolbar.hidden && ui.prompt.value === 'preserve the draft' && ui.prompt.selectionStart === 2 && ui.prompt.selectionEnd === 6, 'key repeat or focus transfer changed the draft');
    ui.event({ type: 'prompt_state', disabled: '1' });
    ui.get('plus').click();
    const restore = ui.get('completions').children.find(item => item.textContent.includes('Show toolbar'));
    assert(restore && !ui.get('plus').disabled, 'hidden toolbar could not be restored during a host lock');
    restore.click();
    assert(!toolbar.hidden && ui.get('plus').disabled && ui.prompt.readOnly &&
      ui.preferences.get('softline.toolbarHidden') === '0', 'menu restore changed the prompt lock or missed the preference');
  });
  await check('appearance controls load and save browser preferences', async ui => {
    const margin = ui.get('margin'), width = ui.get('width');
    assert(ui.get('toolbar').hidden && margin.options.length === 5 && margin.value === 'large' &&
      ui.document.documentElement.dataset.margin === 'large', 'saved appearance was not applied at startup');
    assert(width.value === 'wide' && ui.document.documentElement.dataset.width === 'wide', 'saved content width was not applied');
    ui.window.fire('keydown', { key: 'F9' });
    margin.value = 'small'; margin.fire('change');
    assert(ui.document.documentElement.dataset.margin === 'small' && ui.preferences.get('softline.margin') === 'small', 'margin change did not update or persist');
    width.value = 'medium'; width.fire('change');
    assert(ui.document.documentElement.dataset.width === 'medium' && ui.preferences.get('softline.width') === 'medium', 'width change did not update or persist');
  }, { preferences: { 'softline.toolbarHidden': '1', 'softline.margin': 'large', 'softline.width': 'wide' } });
  await check('an invalid saved width falls back to Standard', async ui => {
    assert(ui.get('width').value === 'standard' && ui.document.documentElement.dataset.width === 'standard', 'invalid width escaped the preset list');
  }, { preferences: { 'softline.width': 'other' } });
  for (const motion of [true, false]) await check(`top scroll edge follows overflow in the ${motion ? 'animated' : 'plain'} page`, async ui => {
    const scroll = ui.get('scroll'), frame = ui.get('scroll-frame');
    scroll.scrollHeight = 1000;
    scroll.scrollTop = 140; scroll.fire('scroll');
    assert(frame.dataset.scrolled === (motion ? '1' : undefined) && !ui.get('latest').hidden, 'scrolling did not expose the expected edges or jump arrow');
    ui.get('latest').click(); scroll.fire('scroll');
    assert(frame.dataset.scrolled === (motion ? '1' : undefined) && ui.get('latest').hidden, 'jump-to-latest retained the bottom edge trigger');
    scroll.scrollTop = 0; scroll.fire('scroll');
    assert(frame.dataset.scrolled === (motion ? '0' : undefined), 'top edge covered the start of the conversation');
  }, { motion });
  await check('streamed lines ease the feed toward its latest height without unlatching follow', async ui => {
    const scroll = ui.get('scroll'), latest = ui.get('latest');
    scroll.scrollHeight = 1000; scroll.clientHeight = 250; scroll.scrollTop = 750;
    scroll.scrollHeight += 24;
    ui.event({ type: 'delta', id: 'reply', role: 'assistant', text: 'One line\n' });
    assert(scroll.scrollTop === 750, 'the first line snapped the viewport');
    ui.frame();
    assert(scroll.scrollTop > 750 && scroll.scrollTop < 774, 'the first frame missed the intermediate scroll position');
    scroll.scrollHeight += 96;
    ui.event({ type: 'delta', id: 'reply', role: 'assistant', text: 'Several more lines\n' });
    ui.resize(ui.get('messages'));
    scroll.fire('scroll');
    assert(latest.hidden, 'a catch-up frame turned follow off');
    const firstStep = scroll.scrollTop;
    ui.frame();
    assert(scroll.scrollTop > firstStep && scroll.scrollTop < 870, 'new growth snapped or restarted the scroll');
    for (let i = 0; i < 16; ++i) { scroll.fire('scroll'); ui.frame(); }
    assert(scroll.scrollTop === 870 && latest.hidden, 'the feed did not reach the new bottom');
  }, { motion: true });
  await check('the jump arrow smoothly resumes following across a long feed', async ui => {
    const scroll = ui.get('scroll'), latest = ui.get('latest');
    scroll.scrollHeight = 5024; scroll.clientHeight = 250; scroll.scrollTop = 4750;
    ui.event({ type: 'delta', id: 'reply', role: 'assistant', text: 'One line\n' }); ui.frame();
    scroll.scrollTop = 400; ui.frame(); scroll.fire('scroll');
    scroll.scrollHeight += 24;
    ui.event({ type: 'delta', id: 'reply', role: 'assistant', text: 'Another line\n' }); ui.frame();
    assert(scroll.scrollTop === 400 && !latest.hidden, 'streaming pulled the reader back to the bottom');
    latest.click();
    assert(scroll.scrollTop === 400 && latest.hidden, 'click snapped the viewport');
    ui.frame();
    assert(scroll.scrollTop > 400 && scroll.scrollTop < 4798, 'long scroll skipped its intermediate positions');
    const intermediate = scroll.scrollTop;
    scroll.clientHeight -= 50; ui.resize(scroll);
    assert(scroll.scrollTop === intermediate, 'resizing the feed snapped the viewport');
    for (let i = 0; i < 50; ++i) { scroll.fire('scroll'); ui.frame(); }
    assert(scroll.scrollTop === 4848 && latest.hidden, 'the scroll missed the resized feed bottom');
  }, { motion: true });
  await check('manual scrolling interrupts a smooth jump to the latest output', async ui => {
    const scroll = ui.get('scroll'), latest = ui.get('latest');
    scroll.scrollHeight = 5000; scroll.clientHeight = 250;
    scroll.scrollTop = 400; scroll.fire('scroll');
    latest.click(); ui.frame();
    assert(scroll.scrollTop > 400 && scroll.scrollTop < 4750, 'jump did not begin easing');
    scroll.scrollTop = 220; scroll.fire('scroll');
    ui.event({ type: 'delta', id: 'reply', role: 'assistant', text: 'More output\n' }); ui.frame();
    assert(scroll.scrollTop === 220 && !latest.hidden, 'the jump overrode manual scrolling');
  }, { motion: true });
  await check('the feed reaches the bottom and stops requesting frames when scroll writes round in place', async ui => {
    const scroll = ui.get('scroll');
    scroll.scrollHeight = 1000; scroll.clientHeight = 200;
    let position = 400, writes = 0;
    Object.defineProperty(scroll, 'scrollTop', {
      get: () => position,
      set: value => { ++writes; position = Math.min(800, Math.round(value / 8) * 8); }
    });
    scroll.fire('scroll'); ui.get('latest').click();
    for (let i = 0; i < 50; ++i) { ui.frame(); scroll.fire('scroll'); }
    assert(position === 800, 'scroll rounding stalled the jump above the bottom');
    const finished = writes;
    ui.frame();
    assert(writes === finished && ui.get('latest').hidden, 'the completed jump kept animating');
  }, { motion: true });
  for (const [motion, reducedMotion] of [[false, false], [true, true]]) await check(`feed scrolls immediately with ${motion ? 'reduced motion' : 'plain assets'}`, async ui => {
    const scroll = ui.get('scroll');
    scroll.scrollHeight = 1024; scroll.clientHeight = 250; scroll.scrollTop = 750;
    ui.event({ type: 'delta', id: 'reply', role: 'assistant', text: 'One line\n' });
    assert(scroll.scrollTop === scroll.scrollHeight, 'feed waited for motion');
    scroll.scrollTop = 100; scroll.fire('scroll'); ui.get('latest').click();
    assert(scroll.scrollTop === scroll.scrollHeight && ui.get('latest').hidden, 'the arrow waited for motion');
  }, { motion, reducedMotion });
  await check('the optional motion module docks the composer once after a successful first send', async ui => {
    await ui.type('initial draft');
    assert(!ui.animations.length && ui.get('chat').classList.contains('welcome-state'), 'typing moved the composer');
    ui.socket.close(); ui.key('Enter'); await ui.idle();
    assert(!ui.animations.length && ui.prompt.value === 'initial draft', 'failed send moved the composer or lost the draft');
    ui.timeout(1000); ui.event({ type: 'session', id: 'initial' });
    ui.key('Enter'); await ui.idle();
    assert(ui.sent() === 'initial draft' && ui.prompt.value === '' && ui.animations.length === 1, 'first send did not dock the composer');
    const { keyframes, timing } = ui.animations[0];
    assert(keyframes[0].translate === '0 -290px' && keyframes[1].translate === '0 0' && timing.duration === 540, 'dock did not animate from the measured welcome position');
    await ui.type('next prompt'); ui.key('Enter'); await ui.idle();
    assert(ui.sent() === 'next prompt' && ui.animations.length === 1, 'subsequent sends animated the already docked composer');
  }, { motion: true, motionLayout: true });
  const brandedMotion = {
    motion: true, motionLayout: true,
    config: { banner: '<svg aria-label="Example"></svg>', welcome: 'Welcome' }
  };
  await check('the welcome pulls down before accelerating out of the viewport', async ui => {
    await ui.type('initial draft'); ui.key('Enter'); await ui.idle();
    const welcome = ui.get('welcome'), exit = ui.animations[0];
    assert(ui.animations.length === 2 && exit.element === welcome && welcome.parent === ui.document.body &&
      welcome.dataset.leaving !== undefined && welcome.inert, 'welcome was clipped on the first send');
    const [start, pull, release] = exit.keyframes;
    assert(start.left === '80px' && start.top === '190px' && start.width === '864px' &&
      pull.translate === '0 12px' && pull.offset > 0 && pull.offset < .5 &&
      release.translate === '0 -284px', 'welcome did not dip or clear the viewport');
    assert(exit.timing.duration === ui.animations[1].timing.duration, 'welcome and composer transitions diverged');
    exit.finish(); await ui.idle();
    assert(exit.cancelled && welcome.parent === ui.get('chat') && welcome.dataset.leaving === undefined &&
      !welcome.inert, 'finished welcome remained visible or inert');
  }, brandedMotion);
  for (const preserve of [true, false]) await check(`scripted banner ${preserve ? 'moves with its frame intact' : 'docks without reloading on older browsers'}`, async ui => {
    const welcome = ui.get('welcome'), chat = ui.get('chat'), body = ui.document.body;
    ui.get('banner').append(ui.document.createElement('iframe'));
    ui.window.getComputedStyle = () => ({ getPropertyValue: name => name === '--welcome-banner-gap' ? '29px' : '' });
    const moves = [];
    if (preserve) for (const parent of [body, chat]) parent.moveBefore = (element, before) => {
      moves.push(parent);
      parent.insertBefore(element, before);
    };
    await ui.type('first prompt'); ui.key('Enter'); await ui.idle();
    assert(!chat.classList.contains('welcome-state'), 'scripted banner blocked docking');
    if (!preserve) {
      assert(welcome.parent === chat && ui.animations.length === 1 &&
        ui.animations[0].keyframes[0].translate === '0 -290px', 'framed welcome reloaded while docking');
      return;
    }
    const exit = ui.animations[0];
    assert(exit.element === welcome && exit.keyframes[0].height === '90px' && moves[0] === body,
      'framed welcome did not preserve its document and height');
    assert(exit.keyframes.every(frame => frame['--welcome-banner-gap'] === '29px'),
      'framed welcome lost spacing when moving out of the chat');
    exit.finish(); await ui.idle();
    assert(moves[1] === chat && welcome.parent === chat, 'framed welcome reloaded on return');
  }, brandedMotion);
  await check('reset and reduced motion release a departing welcome', async ui => {
    await ui.type('initial draft'); ui.key('Enter'); await ui.idle();
    const welcome = ui.get('welcome'), first = ui.animations[0];
    ui.event({ type: 'reset' }); await ui.idle();
    assert(first.cancelled && ui.get('chat').classList.contains('welcome-state') &&
      welcome.dataset.leaving === undefined && !welcome.inert, 'reset kept the outgoing animation');
    await ui.type('next draft'); ui.key('Enter'); await ui.idle();
    const second = ui.animations.filter(animation => animation.element === welcome).at(-1);
    assert(second !== first && welcome.inert, 'welcome did not animate on the next start');
    ui.reduced.matches = true; ui.reduced.fire('change'); await ui.idle();
    assert(second.cancelled && welcome.dataset.leaving === undefined && !welcome.inert, 'reduced motion left a welcome in flight');
  }, brandedMotion);
  for (const [name, motion, reducedMotion] of [['plain page', false, false], ['reduced motion', true, true]]) {
    await check(`${name} docks the composer immediately`, async ui => {
      await ui.type('initial draft'); ui.key('Enter'); await ui.idle();
      assert(ui.sent() === 'initial draft' && !ui.animations.length && !ui.get('chat').classList.contains('welcome-state'), 'submit did not dock without animation');
    }, { ...brandedMotion, motion, reducedMotion });
  }
  for (const [source, entry] of [
    ['a prompt from another client', { type: 'delta', role: 'user', text: 'Remote prompt' }],
    ['assistant output', { type: 'begin', role: 'assistant' }],
    ['a plain feed note', { type: 'delta', role: 'note', text: 'Host output' }]
  ]) await check(`${source} dismisses the welcome without changing the local draft`, async ui => {
    await ui.type('unsent draft'); ui.prompt.setSelectionRange(2, 5);
    assert(ui.get('chat').classList.contains('welcome-state') && !ui.animations.length, 'local typing dismissed the welcome');
    ui.event({ ...entry, id: 'first' }); await ui.idle();
    assert(!ui.get('chat').classList.contains('welcome-state') && ui.animations.length === 2 &&
      ui.animations[0].element === ui.get('welcome'), 'incoming feed did not animate the welcome and composer');
    assert(ui.prompt.value === 'unsent draft' && ui.prompt.selectionStart === 2 &&
      ui.prompt.selectionEnd === 5 && !ui.sent(), 'incoming feed changed or sent the local draft');
    ui.event({ type: 'delta', id: 'second', text: 'Next output' });
    ui.key('Enter'); await ui.idle();
    assert(ui.sent() === 'unsent draft' && ui.animations.length === 2, 'an already docked composer took the welcome flight');
  }, brandedMotion);
  await check('an empty replay shows the welcome and still animates on the first live message', async ui => {
    const chat = ui.get('chat');
    ui.event({ type: 'reset' }); queueState(ui, []); ui.advance(5000); await ui.idle();
    assert(chat.classList.contains('welcome-state') && !ui.animations.length && ui.get('send').disabled,
      'empty replay moved the composer or enabled sending');
    ui.event({ type: 'replay_end' }); await ui.idle();
    assert(chat.classList.contains('welcome-state') && ui.get('banner').innerHTML.includes('<svg') &&
      ui.get('welcome-text').textContent === 'Welcome' && !ui.animations.length, 'empty chat lost its welcome');
    ui.event({ type: 'delta', id: 'live', role: 'user', text: 'First prompt' }); await ui.idle();
    assert(!chat.classList.contains('welcome-state') && ui.animations.length === 2 &&
      ui.animations[0].element === ui.get('welcome'), 'the first live message skipped the welcome motion');
  }, { ...brandedMotion, replaying: true });
  for (const content of ['history', 'approval', 'queued prompt']) await check(`replayed ${content} keeps a reloaded composer docked`, async ui => {
    const chat = ui.get('chat');
    assert(!chat.classList.contains('welcome-state'), 'welcome appeared before replay');
    ui.event({ type: 'reset' }); await ui.idle();
    assert(!chat.classList.contains('welcome-state'), 'replay reset showed the welcome');
    if (content === 'history') ui.event({ type: 'delta', id: 'history', role: 'user', text: 'Earlier prompt' });
    else queueState(ui, [{ id: 'waiting', held: content === 'approval' ? '1' : '0', revision: '1' }]);
    await ui.idle();
    assert(!chat.classList.contains('welcome-state') && !ui.animations.length,
      'restored content moved the composer during replay');
    ui.event({ type: 'replay_end' }); await ui.idle();
    assert(!chat.classList.contains('welcome-state') && !ui.animations.length,
      'populated replay did not keep the chat docked');
    if (content === 'history') assert(ui.get('messages').textContent.includes('Earlier prompt'), 'history was not restored');
    else {
      if (content === 'queued prompt') ui.advance(500);
      assert(!ui.get('queue').hidden && !ui.animations.length, 'restored queue did not appear quietly');
    }
  }, { ...brandedMotion, replaying: true, dockedStartup: true });
  await check('interrupted queued replay opens docked without motion', async ui => {
    const chat = ui.get('chat'), queue = ui.get('queue');
    queueState(ui, [{ id: 'waiting', held: '0', revision: '1' }]);
    assert(queue.hidden, 'queued item skipped the display delay');
    ui.socket.fire('close');
    assert(!chat.classList.contains('welcome-state'),
      'disconnect revealed the welcome over a restored queue');
    ui.advance(500); await ui.idle();
    assert(!queue.hidden && !ui.animations.length, 'restored queue animated the composer');
  }, { ...brandedMotion, replaying: true });
  await check('a silent socket allows drafting and retries', async ui => {
    const chat = ui.get('chat'), silent = ui.socket;
    await ui.type('keep this draft');
    ui.advance(9999);
    assert(chat.classList.contains('welcome-state') && ui.get('send').disabled && silent.readyState === 1,
      'silent connection timed out before the startup deadline');
    ui.advance(1);
    assert(silent.readyState === 0 && chat.classList.contains('welcome-state') &&
      ui.get('connection').textContent === 'Reconnecting', 'silent connection moved the composer');
    ui.advance(1000);
    const retry = ui.socket;
    assert(retry !== silent, 'silent connection was not retried');
    retry.fire('open');
    ui.event({ type: 'session', id: 'initial' });
    ui.advance(10000);
    assert(ui.socket === retry && retry.readyState === 1 && ui.prompt.value === 'keep this draft',
      'a live-only session did not cancel the timeout or retain the draft');
  }, { ...brandedMotion, silentStart: true });
  await check('startup submit feedback clears when the draft can be sent', async ui => {
    const notice = ui.get('toast'), send = ui.get('send');
    await ui.type('keep this draft');
    ui.key('Enter'); await ui.idle();
    assert(!notice.hidden && notice.textContent === 'Synchronizing. Your draft is kept.' &&
      send.disabled && !ui.sent(), 'a pending connection reported a disconnect or sent the draft');
    ui.event({ type: 'replay_begin' });
    ui.event({ type: 'session', id: 'initial' });
    assert(!notice.hidden && send.disabled, 'the session showed readiness before replay finished');
    ui.event({ type: 'replay_end' });
    await ui.idle();
    assert(notice.hidden && !send.disabled && ui.prompt.value === 'keep this draft' && !ui.sent(),
      'readiness left stale feedback or discarded or sent the draft');
    ui.key('Enter'); await ui.idle();
    assert(ui.sent() === 'keep this draft', 'the ready connection did not accept a new Enter press');
  }, { silentStart: true });
  await check('reconnecting clears offline feedback and preserves host notices', async ui => {
    const notice = ui.get('toast');
    ui.socket.close();
    await ui.type('keep this draft');
    ui.key('Enter'); await ui.idle();
    assert(!notice.hidden && notice.textContent === 'Disconnected. Your draft is kept.' &&
      !ui.sent(), 'a lost connection did not explain why Enter was blocked');
    ui.advance(1000);
    ui.socket.fire('open');
    ui.event({ type: 'session', id: 'initial' });
    assert(notice.hidden && ui.prompt.value === 'keep this draft', 'reconnect left a disconnect notice or lost the draft');

    ui.socket.close();
    ui.key('Enter'); await ui.idle();
    ui.advance(1000);
    ui.socket.fire('open');
    ui.event({ type: 'replay_begin' });
    ui.event({ type: 'session', id: 'initial' });
    ui.event({ type: 'error', text: 'Host notice' });
    ui.event({ type: 'replay_end' });
    assert(!notice.hidden && notice.textContent === 'Host notice', 'readiness hid an unrelated notice');
  });
  await check('stalled replay keeps the draft and retries from a fresh snapshot', async ui => {
    const chat = ui.get('chat'), stalled = ui.socket;
    let closing = false;
    stalled.close = () => { closing = true; };
    await ui.type('keep this draft');
    ui.key('Enter'); await ui.idle();
    assert(ui.prompt.value === 'keep this draft' && ui.get('send').disabled && !ui.sent() &&
      ui.get('connection').textContent === 'Synchronizing', 'replay allowed sending or looked ready');
    ui.advance(9999);
    ui.event({ type: 'delta', id: 'partial', role: 'user', text: 'Partial replay', seq: 'initial.3' });
    ui.advance(9999);
    assert(chat.classList.contains('welcome-state') && !closing, 'replay progress moved the composer or failed to extend the deadline');
    ui.advance(1);
    assert(closing && !chat.classList.contains('welcome-state') &&
      ui.get('connection').textContent === 'Reconnecting', 'stalled replay did not show the partial conversation');
    assert(ui.get('send').disabled, 'the stalled connection could still send');
    stalled.fire('message', { data: JSON.stringify({ type: 'end', id: 'partial', seq: 'initial.4' }) });
    ui.advance(1000);
    const retry = ui.socket;
    assert(retry !== stalled && new URL(ui.socketURL()).searchParams.get('after') === '',
      'reconnect used a cursor from the partial replay');
    stalled.fire('close');
    ui.event({ type: 'replay_begin' });
    ui.event({ type: 'session', id: 'initial' });
    ui.event({ type: 'delta', id: 'partial', role: 'user', text: 'Partial replay', seq: 'initial.3' });
    ui.event({ type: 'delta', id: 'partial', text: ' completed', seq: 'initial.4' });
    ui.event({ type: 'replay_end' });
    ui.advance(10000);
    assert(ui.socket === retry && retry.readyState === 1 && ui.prompt.value === 'keep this draft' &&
      ui.get('messages').textContent === 'Partial replay completed', 'a full retry lost the draft or duplicated the feed');
    assert(ui.get('connection').textContent === 'Connected' && !ui.get('send').disabled,
      'completed replay did not enable sending or update the status');
  }, { ...brandedMotion, replaying: true });
  await check('a closed incremental replay retries from the beginning without duplicating output', async ui => {
    const append = (text, seq) => ui.event({ type: 'delta', id: 'stream', role: 'user', text, seq: 'initial.' + seq });
    append('First', 1);
    ui.socket.fire('close'); ui.advance(1000);
    assert(ui.socketURL().searchParams.get('after') === 'initial.1', 'ordinary reconnect lost the retained cursor');
    ui.event({ type: 'replay_begin' });
    ui.event({ type: 'session', id: 'initial' });
    append(' second', 2);
    assert(ui.get('messages').textContent === 'First second', 'incremental replay discarded retained output');
    ui.socket.fire('close'); ui.advance(1000);
    assert(ui.socketURL().searchParams.get('after') === '', 'interrupted reconnect reused a partial cursor');
    ui.event({ type: 'replay_begin' });
    ui.event({ type: 'session', id: 'initial' });
    append('First', 1); append(' second', 2); append(' third', 3);
    ui.event({ type: 'replay_end' });
    assert(ui.get('messages').textContent === 'First second third', 'reset-free replay duplicated or dropped output');
    ui.event({ type: 'reset' });
    ui.socket.fire('close'); ui.advance(1000);
    assert(ui.socketURL().searchParams.get('after') === '', 'reset kept the discarded conversation cursor');
  });
  await check('the first approval shows and dismisses the welcome immediately', async ui => {
    queueState(ui, [{ id: 'approval', revision: '1' }]); await ui.idle();
    const queue = ui.get('queue');
    assert(!queue.hidden && queue.children[0].dataset.id === 'approval', 'approval waited for the queue delay');
    assert(!ui.get('chat').classList.contains('welcome-state') && ui.animations.length === 2 &&
      ui.animations[0].element === ui.get('welcome'), 'approval did not animate the welcome and composer');
  }, brandedMotion);
  await check('an ordinary remote queue entry dismisses the welcome when it becomes visible', async ui => {
    const chat = ui.get('chat'), queue = ui.get('queue');
    queueState(ui, [{ id: 'transient', held: '0' }]); ui.advance(50);
    queueState(ui, []); ui.advance(500); await ui.idle();
    assert(queue.hidden && chat.classList.contains('welcome-state') && !ui.animations.length, 'a consumed entry dismissed the welcome');
    queueState(ui, [{ id: 'waiting', held: '0', mode: 'steer' }]); ui.advance(499);
    assert(queue.hidden && chat.classList.contains('welcome-state') && !ui.animations.length, 'debounced entry dismissed the welcome before appearing');
    ui.advance(1); await ui.idle();
    assert(!queue.hidden && !chat.classList.contains('welcome-state') && ui.animations.length === 2 &&
      ui.animations[0].element === ui.get('welcome'), 'visible queue did not animate the welcome and composer');
  }, brandedMotion);
  await check('a drained queue never appears and the next arrivals age independently', async ui => {
    const queue = ui.get('queue'), queued = { id: 'queued', held: '0' }, steer = { id: 'steer', held: '0', mode: 'steer' };
    await ui.type('sent immediately'); ui.key('Enter'); await ui.idle();
    assert(ui.sent() === 'sent immediately', 'display delay blocked prompt delivery');
    queueState(ui, [{ ...queued, id: 'quick' }]); ui.advance(30);
    assert(queue.hidden, 'short-lived entry appeared');
    queueState(ui, []); ui.advance(500);
    assert(queue.hidden, 'a consumed row appeared on its deadline');
    queueState(ui, [queued]); ui.advance(100); queueState(ui, [queued, steer]); ui.advance(399);
    assert(queue.hidden, 'queue appeared before 500 ms');
    ui.advance(1);
    assert(queue.children.length === 1 && queue.children[0].dataset.id === 'queued', 'first arrival did not age independently');
    const pending = { id: 'pending', held: '0', mode: 'pending' };
    queueState(ui, [steer, pending]);
    assert(queue.children.length === 1 && queue.children[0].dataset.id === 'pending', 'a visible queue delayed its newest arrival');
    ui.advance(100);
    assert(queue.children.length === 2, 'the older steering entry lost its original deadline');
  });
  await check('a custom delay starts when the complete queue snapshot arrives', async ui => {
    const queue = ui.get('queue');
    ui.event({ type: 'queue_begin' });
    ui.event({ type: 'queue_item', id: 'slow', held: '0', mode: 'pending' });
    ui.advance(125);
    ui.event({ type: 'queue_end' }); ui.advance(124);
    assert(queue.hidden, 'the timer elapsed while the snapshot was incomplete');
    ui.advance(1);
    assert(!queue.hidden && queue.children[0].dataset.id === 'slow', 'configured delay did not reveal a pending row');
  }, { config: { queue_delay: '125' } });
  await check('zero delay shows ordinary queue rows immediately', async ui => {
    queueState(ui, [{ id: 'queued', held: '0' }]);
    assert(!ui.get('queue').hidden, 'zero delay held a queue row');
  }, { config: { queue_delay: '0' } });
  for (const delay of [0, 175, 750]) await check(`Late queue settings apply ${delay} ms from each snapshot's arrival`, async ui => {
    const first = { id: 'first', held: '0' }, second = { id: 'second', held: '0' };
    const visible = () => ui.get('queue').children.map(row => row.dataset.id).join(',');
    queueState(ui, [first]);
    ui.advance(50);
    queueState(ui, [first, second]);
    const settingsAt = delay === 750 ? 600 : 100;
    ui.advance(settingsAt - 50);
    assert(!visible(), 'a row appeared while the initial settings were pending');
    await ui.finishConfig();
    if (!delay) {
      assert(visible() === 'first,second', 'zero delay did not reveal the pending snapshot immediately');
      return;
    }
    ui.advance(delay - settingsAt - 1);
    assert(!visible(), 'late settings revealed a row before its revised deadline');
    ui.advance(1);
    assert(visible() === 'first', 'the first row did not use its original arrival time');
    ui.advance(49);
    assert(visible() === 'first', 'the second row lost its independent deadline');
    ui.advance(1);
    assert(visible() === 'first,second', 'the second row did not use its own arrival time');
  }, { configMode: 'pending', config: { queue_delay: String(delay) } });
  await check('failed startup settings use the default delay from the original queue arrival', async ui => {
    const queue = ui.get('queue');
    queueState(ui, [{ id: 'queued', held: '0' }]);
    ui.advance(600);
    assert(queue.hidden, 'the fallback revealed a row before the settings request failed');
    await ui.finishConfig(false);
    assert(queue.children[0]?.dataset.id === 'queued', 'the fallback restarted the elapsed delay');
  }, { configMode: 'pending' });
  for (const [phase, configMode] of [['headers', 'pending'], ['body', 'pending-body']]) {
    await check(`Stalled settings ${phase} cannot hide a paused queue`, async ui => {
      const current = ui.socket;
      queueState(ui, [{ id: 'paused', revision: 'v1', held: '0', stopped: '1' }]);
      await ui.idle();
      ui.advance(750);
      assert(ui.get('queue').hidden && ui.get('connection').textContent === 'Connected',
        'waiting for settings exposed provisional rows or blocked the session');
      ui.advance(10000); await ui.idle();
      const send = ui.get('queue').children[0]?.children.find(item => item.textContent === 'Send');
      assert(!ui.get('queue').hidden && send && !send.disabled && ui.socket === current,
        'stalled settings hid the paused row or disturbed its connection');
      send.click();
      assert(current.sent.some(frame => frame.get('action') === 'promote' && frame.get('id') === 'paused'),
        'the fallback row could not be sent');
    }, { configMode });
  }
  await check('a waiting approval and connection errors bypass the queue delay', async ui => {
    queueState(ui, [{ id: 'approval', revision: '1' }, { id: 'queued', held: '0' }]);
    ui.event({ type: 'error', text: 'Connection failed' });
    assert(ui.get('queue').children.length === 1 && ui.get('queue').children[0].dataset.id === 'approval', 'approval was delayed');
    assert(!ui.get('toast').hidden && ui.get('toast').textContent === 'Connection failed', 'connection error was delayed');
  });
  const shortcut = (ui, action, extra = {}) => ui.key({ approvals: '!', approve: '@', reject: '#', edit: 'Enter', terminal: '`', stash: '&', append: '*' }[action],
    { ctrlKey: true, shiftKey: action !== 'terminal', code: { approvals: 'Digit1', approve: 'Digit2', reject: 'Digit3', edit: 'Enter', terminal: 'Backquote', stash: 'Digit7', append: 'Digit8' }[action], ...extra });
  await check('startup focuses the prompt before configuration or connection finishes', async ui => {
    assert(ui.document.activeElement === ui.prompt && ui.prompt.focusOptions.preventScroll, 'startup did not focus the prompt without scrolling');
  }, { beforeConfig(document) { assert(document.activeElement === document.getElementById('prompt'), 'startup focus waited for configuration'); } });
  function simulate(ui, text, pace, mode, id) {
    ui.event({ type: 'simulate_begin', start: '1000', pace, submit: '2000', mode, id });
    ui.event({ type: 'simulate_text', text, id });
    ui.event({ type: 'simulate_end', id });
  }
  function simulationReports(ui, id) {
    return ui.socket.sent.filter(frame => frame.get('action') === 'simulation_status' &&
      (id === undefined || frame.get('id') === id));
  }
  for (const id of [undefined, 'replayed_simulation']) await check(`${id ? 'tracked' : 'untracked'} simulation is declined during replay`, async ui => {
    simulate(ui, 'early simulation', '0', 'q', id);
    await ui.idle(); ui.advance(4000); await ui.idle();
    const reports = simulationReports(ui, id);
    assert(!ui.prompt.value && !ui.sent() && !ui.get('composer').dataset.simulating &&
      ui.get('toast').textContent.includes('synchronizing'), 'simulation changed the draft or gave no explanation');
    assert(id ? reports.length === 1 && reports[0].get('status') === 'declined' &&
      reports[0].get('reason') === 'synchronizing' : !reports.length, 'incorrect feedback for a declined simulation');
    ui.event({ type: 'replay_end' });
    simulate(ui, 'live simulation', '0', 'q', id);
    ui.timeout(1000); ui.timeout(2000); await ui.idle();
    assert(ui.sent() === 'live simulation' && !ui.prompt.value, 'simulation stayed blocked after replay');
  }, { replaying: true });
  await check('simulated browser typing waits, inserts graphemes and steers once', async ui => {
    simulate(ui, 'e\u0301x', '30', 's');
    assert(!ui.prompt.value && !ui.sent('steer') && !ui.animations.length, 'initial grace was skipped');
    ui.timeout(1000);
    assert(ui.prompt.value === 'e\u0301', 'first visible character was split');
    ui.timeout(30);
    assert(ui.prompt.value === 'e\u0301x' && !ui.sent('steer') && !ui.animations.length, 'pre-submit grace was skipped or typing moved the composer');
    ui.timeout(2000); await ui.idle();
    assert(ui.sent('steer') === 'e\u0301x' && !ui.prompt.value &&
      ui.socket.sent.filter(frame => frame.get('action') === 'steer').length === 1,
      'simulation did not use the normal steer submission');
    assert(!simulationReports(ui).length, 'untracked simulation sent feedback');
    assert(ui.animations.length === 1, 'simulated submit did not use the normal composer motion');
  }, { motion: true, motionLayout: true });
  await check('tracked simulation reports scheduling and correlates the ordinary submission', async ui => {
    simulate(ui, 'tracked reply', '0', 's', 'run_17');
    await ui.idle();
    assert(simulationReports(ui, 'run_17').map(report => report.get('status')).join(',') === 'started' && !ui.prompt.value,
      'started was not reported during the grace period');
    ui.timeout(1000);
    assert(ui.prompt.value === 'tracked reply' && !ui.sent('steer'), 'feedback changed submission timing');
    ui.timeout(2000); await ui.idle();
    const reports = simulationReports(ui, 'run_17');
    const submitted = ui.socket.sent.find(frame => frame.get('action') === 'steer');
    assert(reports.length === 2 && reports[1].get('status') === 'submitted' &&
      submitted?.get('text') === 'tracked reply' && reports[1].get('request') === submitted.get('request') &&
      ui.socket.sent.indexOf(reports[1]) > ui.socket.sent.indexOf(submitted), 'feedback lost the normal submission identity or order');
    ui.event({ type: 'simulate_cancel', id: 'run_17' }); await ui.idle();
    assert(simulationReports(ui, 'run_17').length === 2 && ui.sent('steer') === 'tracked reply', 'late cancellation affected a submitted job');
  });
  await check('a tracked simulation reports a real draft without changing it', async ui => {
    await ui.type('keep this');
    simulate(ui, 'discard this', '0', 'q', 'occupied');
    await ui.idle();
    const reports = simulationReports(ui, 'occupied');
    assert(reports.length === 1 && reports[0].get('status') === 'declined' &&
      reports[0].get('reason') === 'draft_present' && ui.prompt.value === 'keep this' && !ui.sent(),
      'draft was changed or the decline was ambiguous');
  });
  await check('only matching frames and cancellation affect a tracked simulation', async ui => {
    ui.event({ type: 'simulate_begin', start: '1000', pace: '50', submit: '2000', mode: 'q', id: 'current' });
    ui.event({ type: 'simulate_text', text: 'wrong', id: 'stale' });
    ui.event({ type: 'simulate_end', id: 'stale' });
    ui.event({ type: 'simulate_text', text: 'abc', id: 'current' });
    ui.event({ type: 'simulate_end', id: 'current' });
    ui.timeout(1000);
    assert(ui.prompt.value === 'a', 'unrelated frames changed or started the draft');
    ui.event({ type: 'simulate_cancel', id: 'stale' }); ui.timeout(50);
    assert(ui.prompt.value === 'ab', 'stale cancellation stopped the active simulation');
    ui.event({ type: 'simulate_cancel', id: 'current' });
    ui.event({ type: 'simulate_cancel', id: 'current' });
    ui.timeout(50); ui.timeout(2000); await ui.idle();
    const reports = simulationReports(ui, 'current');
    assert(reports.map(report => report.get('status')).join(',') === 'started,cancelled' &&
      reports[1].get('reason') === 'host_cancelled' && !simulationReports(ui, 'stale').length &&
      ui.prompt.value === 'ab' && !ui.sent() && ui.get('toast').hidden,
      'cancellation discarded the text, sent it, emitted a toast or reported twice');
  });
  await check('host can cancel a tracked simulation before the last frame arrives', async ui => {
    ui.prompt.value = ' \t';
    ui.event({ type: 'simulate_begin', start: '1000', pace: '0', submit: '2000', mode: 'q', id: 'pending' });
    ui.event({ type: 'simulate_cancel', id: 'pending' });
    ui.event({ type: 'simulate_text', text: 'late text', id: 'pending' });
    ui.event({ type: 'simulate_end', id: 'pending' });
    ui.timeout(1000); ui.timeout(2000); await ui.idle();
    assert(ui.prompt.value === ' \t' && !ui.sent() &&
      simulationReports(ui, 'pending').map(report => report.get('status')).join(',') === 'cancelled',
      'incomplete cancelled job cleared the composer, started or submitted');
  });
  for (const congested of [false, true]) await check(`feedback ${congested ? 'backpressure' : 'write failure'} leaves submission alone`, async ui => {
    if (congested) ui.socket.bufferedAmount = 64 * 1024;
    simulate(ui, 'normal send', '0', 'q', 'best-effort');
    await ui.idle(); ui.timeout(1000); ui.timeout(2000); await ui.idle();
    assert(ui.sent() === 'normal send' && !simulationReports(ui).length && ui.get('toast').hidden,
      'failed telemetry interfered with normal submission or the UI');
  }, { failSimulationReports: !congested });
  await check('disconnect drops pending feedback and cancels automatic submission', async ui => {
    simulate(ui, 'kept draft', '0', 'q', 'interrupted'); ui.timeout(1000);
    ui.socket.close(); ui.timeout(1000); ui.event({ type: 'session', id: 'new-epoch' });
    ui.timeout(2000); await ui.idle();
    assert(!simulationReports(ui).length && !ui.sent() && ui.prompt.value === 'kept draft',
      'an obsolete report escaped into the new session or the draft was lost');
  });
  await check('tracked input takeover reports one cancellation and keeps the edited text', async ui => {
    simulate(ui, 'typed', '0', 'q', 'manual'); ui.timeout(1000); ui.input('!');
    ui.timeout(2000); await ui.idle();
    const reports = simulationReports(ui, 'manual');
    assert(reports.map(report => report.get('status')).join(',') === 'started,cancelled' &&
      reports[1].get('reason') === 'manual_input' && ui.prompt.value === 'typed!' && !ui.sent(),
      'manual takeover lost the draft or reported the wrong outcome');
  });
  await check('opening the terminal and moving the cursor leave a paced prompt running', async ui => {
    ui.event({ type: 'capabilities', terminal: '/terminal' });
    const text = '@README.md';
    simulate(ui, text, '50', 'q', 'shell'); ui.timeout(1000);
    shortcut(ui, 'terminal');
    ui.event({ type: 'terminal_state', active: '1', disable_prompt: '0' });
    assert(!ui.get('terminal-panel').hidden && ui.get('composer').dataset.simulating === '1', 'the terminal shortcut cancelled typing');
    for (let i = 1; i < text.length; ++i) ui.timeout(50);
    ui.prompt.fire('input', { inputType: 'insertCompositionText', isComposing: true });
    ui.prompt.focus(); ui.key('ArrowLeft'); ui.prompt.fire('click'); ui.key('End'); ui.key('Tab');
    ui.prompt.fire('compositionstart'); ui.prompt.fire('compositionend');
    ui.prompt.fire('beforeinput', { inputType: 'deleteContentForward', cancelable: true });
    ui.prompt.fire('input', { inputType: 'deleteContentForward' });
    assert(ui.prompt.value === text && !ui.queries().length && ui.get('composer').dataset.simulating === '1', 'cursor movement, composition or a no-op edit took over the simulated draft');
    ui.timeout(2000); await ui.idle();
    assert(ui.sent() === text && simulationReports(ui, 'shell').map(report => report.get('status')).join(',') === 'started,submitted', 'chat did not submit while the terminal remained open');
  });
  await check('a separate queue editor leaves the simulated composer available', async ui => {
    ui.event({ type: 'capabilities', edit: '1' });
    queueState(ui, [{ id: 'edit-existing', revision: '1' }]);
    simulate(ui, 'background prompt', '0', 's');
    shortcut(ui, 'edit');
    ui.timeout(1000); ui.timeout(2000); await ui.idle();
    assert(ui.get('queue-editor').open && ui.sent('steer') === 'background prompt', 'queue editing stopped a prompt in the separate composer');
  });
  await check('a simulated prompt stops on a real queued newline edit', async ui => {
    simulate(ui, 'typed', '0', 'q', 'newline'); ui.timeout(1000);
    ui.key('Enter', { shiftKey: true }); await ui.idle();
    ui.timeout(2000); await ui.idle();
    assert(ui.prompt.value === 'typed\n' && !ui.sent() &&
      simulationReports(ui, 'newline').at(-1)?.get('reason') === 'manual_input', 'queued edit did not stop auto-submit or retain the newline');
  });
  await check('a simulated prompt stops when native IME input changes the draft', async ui => {
    simulate(ui, 'typed', '0', 'q', 'ime'); ui.timeout(1000);
    ui.prompt.value += 'あ';
    ui.prompt.fire('input', { inputType: 'insertCompositionText', isComposing: true });
    ui.timeout(2000); await ui.idle();
    assert(ui.prompt.value === 'typedあ' && !ui.sent() &&
      simulationReports(ui, 'ime').at(-1)?.get('reason') === 'manual_input', 'IME composition hid a real draft edit');
  });
  await check('Enter only takes over a simulation when it submits a prompt', async ui => {
    simulate(ui, 'type this', '0', 's', 'send');
    ui.key('Enter'); await ui.idle();
    assert(ui.get('composer').dataset.simulating === '1' && !ui.sent(), 'empty Enter cancelled the initial delay');
    ui.timeout(1000); ui.key('Enter'); await ui.idle();
    ui.timeout(2000); await ui.idle();
    assert(ui.sent() === 'type this' && !ui.sent('steer') && simulationReports(ui, 'send').at(-1)?.get('reason') === 'manual_input', 'manual send did not replace automatic submission');
  });
  await check('Escape deliberately cancels a simulated draft', async ui => {
    simulate(ui, 'discard this', '0', 'q', 'escape'); ui.timeout(1000);
    ui.key('Escape'); ui.timeout(2000); await ui.idle();
    assert(!ui.prompt.value && !ui.sent() && simulationReports(ui, 'escape').at(-1)?.get('reason') === 'user_cancelled', 'Escape did not cancel and clear simulated text');
  });
  await check('simulated characters resize the composer only when they need more room', async ui => {
    let height = ui.prompt.style.height;
    const changes = [];
    Object.defineProperty(ui.prompt.style, 'height', {
      get: () => height, set: value => { height = value; changes.push(value); }
    });
    simulate(ui, 'abc', '50', 'q');
    assert(!changes.length && !ui.prompt.value, 'arming the simulation resized the composer during grace');
    ui.timeout(1000);
    assert(!changes.length, 'a character on the same line reset the height');
    ui.prompt.scrollHeight = 60;
    ui.timeout(50); ui.timeout(50);
    assert(changes.join(',') === '60px', 'composer did not grow once at the wrap');
  });
  await check('the simulated caret follows the draft through both grace periods', async ui => {
    const composer = ui.get('composer'), before = ui.get('projection-before'), scroll = ui.get('scroll');
    scroll.focus();
    simulate(ui, 'a\nb', '50', 'q');
    assert(composer.dataset.simulating === '1' && !before.textContent, 'caret was absent at the start of grace');
    ui.timeout(1000); ui.timeout(50);
    assert(before.textContent === 'a\n', 'caret did not follow the newline');
    ui.timeout(50);
    assert(composer.dataset.simulating === '1' && before.textContent === 'a\nb' && !ui.sent(), 'caret was absent while waiting to submit');
    assert(ui.document.activeElement === scroll, 'simulated caret moved keyboard focus');
    ui.timeout(2000); await ui.idle();
    assert(composer.dataset.simulating !== '1' && ui.sent() === 'a\nb', 'caret stayed active after submission');
  });
  await check('a long simulated draft scrolls its caret into view', async ui => {
    ui.prompt.clientHeight = 200;
    simulate(ui, 'lines\n'.repeat(12), '0', 'q');
    ui.prompt.scrollHeight = 320;
    ui.timeout(1000);
    assert(ui.prompt.scrollTop > 0 && ui.get('prompt-projection').scrollTop === ui.prompt.scrollTop,
      'caret projection did not follow the scrolling textarea');
  });
  await check('a simulated send preserves the reading position and focus', async ui => {
    const scroll = ui.get('scroll');
    scroll.scrollHeight = 1000; scroll.clientHeight = 250; scroll.scrollTop = 123;
    scroll.fire('scroll'); scroll.focus();
    simulate(ui, 'read without jumping', '0', 'q');
    ui.timeout(1000); ui.timeout(2000); await ui.idle();
    ui.event({ type: 'begin', id: 'echo', role: 'user' }); ui.resize(scroll);
    assert(ui.sent() === 'read without jumping' && scroll.scrollTop === 123 &&
      ui.document.activeElement === scroll, 'automatic send moved the reader');
  });
  await check('unpaced browser simulation inserts all text and queues once', async ui => {
    simulate(ui, 'paste everything', '0', 'q');
    ui.timeout(1000);
    assert(ui.prompt.value === 'paste everything' && !ui.sent(), 'unpaced insertion or grace was wrong');
    ui.timeout(2000); await ui.idle();
    assert(ui.sent() === 'paste everything' && !ui.prompt.value, 'normal queue submission was skipped');
  });
  await check('simulation replaces a whitespace-only draft and sends its own text once', async ui => {
    ui.prompt.value = ' \t\n\u00a0 ';
    ui.prompt.setSelectionRange(ui.prompt.value.length, ui.prompt.value.length);
    simulate(ui, 'send this', '0', 'q');
    assert(!ui.prompt.value && ui.prompt.selectionStart === 0 && ui.get('toast').hidden,
      'whitespace was treated as a draft or the composer was not reset');
    assert(!ui.sent(), 'simulation skipped its initial grace');
    ui.timeout(1000);
    assert(ui.prompt.value === 'send this' && !ui.sent(), 'simulation kept old whitespace or skipped submit grace');
    ui.timeout(2000); await ui.idle();
    assert(ui.sent() === 'send this' && ui.socket.sent.filter(frame => frame.get('action') === 'send').length === 1,
      'simulation did not send exactly the supplied prompt once');
  });
  await check('an empty simulation leaves the composer alone', async ui => {
    ui.prompt.value = ' \t';
    simulate(ui, ' \n', '0', 'q');
    ui.timeout(1000); ui.timeout(2000); await ui.idle();
    assert(ui.prompt.value === ' \t' && !ui.sent(), 'an invalid simulation changed the composer');
  });
  await check('manual input and socket closure cancel simulated auto-submit', async ui => {
    simulate(ui, 'follows', '0', 'q');
    ui.timeout(1000); ui.input('!');
    ui.timeout(2000); await ui.idle();
    assert(!ui.sent() && ui.prompt.value === 'follows!', 'manual edit was submitted or lost');
    assert(ui.get('composer').dataset.simulating !== '1', 'manual input left the simulated caret visible');
    ui.prompt.value = '';
    simulate(ui, 'disconnecting', '0', 'q');
    ui.timeout(1000); ui.socket.close();
    assert(ui.get('composer').dataset.simulating !== '1', 'disconnect left the simulated caret visible');
    ui.timeout(1000);
    ui.event({ type: 'session', id: 'initial' });
    ui.timeout(2000); await ui.idle();
    assert(!ui.sent(), 'reconnection resumed unfinished automation');
  });
  await check('a prompt lock cancels simulation and existing drafts take priority', async ui => {
    await ui.type('keep this');
    simulate(ui, 'different', '0', 'q');
    ui.timeout(1000); ui.timeout(2000);
    assert(ui.prompt.value === 'keep this' && !ui.sent(), 'simulation replaced a draft');
    ui.prompt.value = '';
    simulate(ui, 'typing finished', '0', 'q');
    ui.timeout(1000);
    ui.event({ type: 'prompt_state', disabled: '1' });
    assert(ui.get('composer').dataset.simulating !== '1', 'prompt lock left the simulated caret visible');
    ui.event({ type: 'prompt_state', disabled: '0' });
    ui.timeout(2000); await ui.idle();
    assert(ui.prompt.value === 'typing finished' && !ui.sent(), 'unlock resumed cancelled submission');
  });
  for (const id of ['theme', 'font', 'queue-edit-text']) await check('startup and window return preserve focus on ' + id, async ui => {
    assert(ui.document.activeElement === ui.get(id), 'startup stole existing focus');
    ui.window.fire('focus');
    assert(ui.document.activeElement === ui.get(id), 'window return stole control focus');
    ui.event({ type: 'status', busy: '1', text: 'Thinking' });
    ui.event({ type: 'session', id: 'initial' });
    assert(ui.document.activeElement === ui.get(id), 'server updates stole focus');
  }, { initialFocus: id });
  await check('returning to an idle page restores prompt focus without altering its selection', async ui => {
    await ui.type('keep this draft'); ui.prompt.setSelectionRange(2, 7);
    ui.document.body.focus(); ui.window.fire('focus');
    assert(ui.document.activeElement === ui.prompt && ui.prompt.value === 'keep this draft' && ui.prompt.selectionStart === 2 && ui.prompt.selectionEnd === 7, 'window return altered the draft or selection');
  });
  await check('hidden pages wait until window return before focusing the prompt', async ui => {
    assert(ui.document.activeElement === ui.document.body, 'hidden startup focused the prompt');
    ui.document.hidden = false; ui.window.fire('focus');
    assert(ui.document.activeElement === ui.prompt, 'visible window did not regain prompt focus');
  }, { hidden: true });
  await check('Escape focuses the prompt first and cancels from the prompt', async ui => {
    await ui.type('keep this draft'); ui.prompt.setSelectionRange(2, 7);
    ui.event({ type: 'status', busy: '1', generating: '1', text: 'Thinking' });
    ui.get('scroll').scrollTop = 123; ui.get('scroll').focus();
    const event = ui.document.fire('keydown', { target: ui.get('scroll'), key: 'Escape' });
    assert(event.defaultPrevented && ui.document.activeElement === ui.prompt && ui.prompt.focusOptions.preventScroll, 'Escape did not focus without scrolling');
    assert(ui.prompt.value === 'keep this draft' && ui.prompt.selectionStart === 2 && ui.prompt.selectionEnd === 7 && ui.get('scroll').scrollTop === 123, 'Escape changed the draft, selection or conversation scroll');
    assert(!ui.socket.sent.some(frame => frame.get('action') === 'cancel'), 'returning focus cancelled generation');
    ui.get('scroll').focus();
    assert(ui.document.fire('keydown', { key: 'Escape' }).defaultPrevented && ui.document.activeElement === ui.prompt, 'document-level Escape failed to focus');
    ui.key('Escape');
    assert(ui.socket.sent.filter(frame => frame.get('action') === 'cancel').length === 1 &&
      ui.prompt.value === 'keep this draft', 'Escape in the prompt did not cancel or changed the draft');
  });
  await check('Escape cancels a busy-only response while Stop stays hidden', async ui => {
    await ui.type('keep this draft');
    ui.event({ type: 'status', busy: '1', text: 'Thinking' });
    const stop = ui.get('stop-response');
    stop.click();
    assert(stop.hidden && !ui.socket.sent.some(frame => frame.get('action') === 'cancel'),
      'busy-only status exposed Stop');
    ui.key('Escape');
    assert(ui.socket.sent.filter(frame => frame.get('action') === 'cancel').length === 1 &&
      ui.prompt.value === 'keep this draft', 'Escape failed to cancel a busy-only response');
  });
  await check('Stop response cancels the turn and returns to the intact draft', async ui => {
    const stop = ui.get('stop-response'), send = ui.get('send');
    assert(stop.hidden, 'Stop appeared while idle');
    ui.event({ type: 'status', busy: '1', generating: '1', text: 'Thinking' });
    assert(!stop.hidden && send.disabled, 'Stop was unavailable with an empty draft');
    await ui.type('keep this draft');
    ui.prompt.setSelectionRange(2, 7);
    assert(!stop.hidden && !send.disabled, 'typing removed Stop or disabled Send');
    stop.focus(); stop.click();
    assert(ui.socket.sent.filter(frame => frame.get('action') === 'cancel').length === 1 &&
      !ui.sent() && !ui.sent('steer'), 'Stop did not send exactly one cancellation');
    ui.event({ type: 'status', busy: '0' });
    assert(stop.hidden && ui.document.activeElement === ui.prompt &&
      ui.prompt.value === 'keep this draft' && ui.prompt.selectionStart === 2 && ui.prompt.selectionEnd === 7,
      'stopping lost focus, draft, or selection');
  });
  await check('Stop and Escape send one cancellation until generation ends', async ui => {
    await ui.type('keep this draft');
    const stop = ui.get('stop-response');
    const cancels = () => ui.socket.sent.filter(frame => frame.get('action') === 'cancel').length;
    ui.event({ type: 'status', busy: '1', generating: '1', text: 'Thinking' });
    stop.focus(); stop.click(); stop.click();
    assert(cancels() === 1 && ui.document.activeElement === stop &&
      stop['aria-disabled'] === 'true', 'repeated Stop moved focus or sent another cancel');
    ui.event({ type: 'status', busy: '1', generating: '1', text: 'Reasoning' });
    ui.prompt.focus();
    ui.key('Escape');
    assert(cancels() === 1 && ui.prompt.value === 'keep this draft',
      'Escape repeated the cancellation or changed the draft');
    ui.event({ type: 'status', busy: '1', generating: '0', text: 'Uploading' });
    ui.event({ type: 'status', busy: '1', generating: '1', text: 'New response' });
    ui.key('Escape'); stop.click();
    assert(cancels() === 2, 'a new response could not be cancelled exactly once');
    ui.socket.close(); ui.advance(1000);
    ui.event({ type: 'session', id: 'initial' });
    ui.event({ type: 'status', busy: '1', generating: '1', text: 'After reconnect' });
    stop.click();
    assert(cancels() === 1, 'a pending cancellation survived the connection that sent it');
  });
  await check('Only a matching Stop rejection allows cancellation to be retried', async ui => {
    ui.event({ type: 'status', busy: '1', generating: '1' });
    const stop = ui.get('stop-response');
    const cancels = () => ui.socket.sent.filter(frame => frame.get('action') === 'cancel');
    stop.click();
    const request = cancels()[0]?.get('request');
    assert(request, 'Stop had no request identity for the host to report');
    ui.event({ type: 'error', request: 'unrelated', text: 'Another action failed.' });
    stop.click();
    assert(cancels().length === 1, 'an unrelated failure re-enabled Stop');
    ui.event({ type: 'error', request, text: 'Could not stop the response.' });
    stop.click();
    const retry = cancels()[1]?.get('request');
    assert(retry && retry !== request, 'an explicit retry did not get a fresh request identity');
    ui.event({ type: 'error', request, text: 'Delayed rejection.' });
    stop.click();
    assert(cancels().length === 2, 'a stale rejection re-enabled Stop');
  });
  await check('Stop and Escape target the displayed generation', async ui => {
    const stop = ui.get('stop-response');
    const cancels = () => ui.socket.sent.filter(frame => frame.get('action') === 'cancel');
    ui.event({ type: 'status', busy: '1', generating: '1', generation: 'r1' });
    stop.click();
    assert(cancels()[0]?.get('generation') === 'r1', 'Stop did not identify its response');
    ui.event({ type: 'status', busy: '1', generating: '1', generation: 'r2' });
    assert(stop.fire('keydown', { key: 'Enter', repeat: true }).defaultPrevented,
      'holding Enter on Stop could cancel the new response');
    ui.key('Escape');
    assert(cancels().length === 2 && cancels()[1].get('generation') === 'r2',
      'a new generation could not be cancelled without an intermediate idle status');
  });
  await check('Holding Enter on Stop preserves the draft after focus returns', async ui => {
    ui.event({ type: 'status', busy: '1', generating: '1', text: 'Thinking' });
    await ui.type('keep this draft');
    const stop = ui.get('stop-response');
    stop.focus(); stop.click();
    ui.event({ type: 'status', busy: '0', generating: '0', text: 'Operation cancelled.' });
    assert(stop.hidden && ui.document.activeElement === ui.prompt, 'Stop did not return focus');
    ui.key('Enter', { repeat: true }); await ui.idle();
    assert(ui.socket.sent.filter(frame => frame.get('action') === 'cancel').length === 1 &&
      !ui.sent() && ui.prompt.value === 'keep this draft', 'key repeat sent the draft after cancellation');
    ui.key('Enter'); await ui.idle();
    assert(ui.sent() === 'keep this draft', 'a new Enter press did not send the draft');
  });
  await check('Stop response waits for replay and clears on disconnect or reset', async ui => {
    const stop = ui.get('stop-response');
    ui.event({ type: 'status', busy: '1', generating: '1', text: 'Thinking' });
    stop.click();
    assert(stop.hidden && !ui.socket.sent.some(frame => frame.get('action') === 'cancel'),
      'Stop could cancel based on a partial replay');
    ui.event({ type: 'replay_end' });
    assert(!stop.hidden, 'replay completion did not reveal Stop for the active turn');
    ui.socket.close();
    assert(stop.hidden, 'Stop stayed visible while disconnected');
    ui.advance(1000);
    ui.socket.fire('open');
    ui.event({ type: 'session', id: 'initial' });
    assert(stop.hidden, 'reconnect offered to stop a stale turn');
    ui.event({ type: 'status', busy: '1', generating: '1' });
    assert(!stop.hidden, 'the reconnected host could not offer Stop');
    ui.event({ type: 'reset' });
    assert(stop.hidden, 'reset retained Stop for the previous conversation');
  }, { replaying: true });
  await check('Stop response follows generation while other activity stays busy', async ui => {
    const stop = ui.get('stop-response');
    ui.event({ type: 'status', busy: '1', generating: '0', text: 'Uploading image...' });
    stop.click();
    ui.key('Escape');
    assert(stop.hidden && !ui.socket.sent.some(frame => frame.get('action') === 'cancel'),
      'upload-only activity could stop the response or pause the backlog');
    ui.event({ type: 'status', busy: '1', generating: '1', text: 'Uploading image...' });
    assert(!stop.hidden, 'generation during an upload did not offer Stop');
    ui.event({ type: 'status', busy: '1', generating: '0', text: 'Uploading image...' });
    assert(stop.hidden, 'Stop stayed visible after generation ended');
  });
  await check('Escape leaves other editors, selectors, modifiers and composition alone', async ui => {
    for (const id of ['theme', 'font', 'queue-edit-text', 'image-input', 'host-editable']) {
      const control = ui.get(id);
      if (id === 'host-editable') control.setAttribute('contenteditable', 'true');
      control.focus();
      const event = ui.document.fire('keydown', { target: control, key: 'Escape' });
      assert(!event.defaultPrevented && ui.document.activeElement === control, 'Escape stole focus from ' + id);
    }
    for (const fields of [{ ctrlKey: true }, { altKey: true }, { metaKey: true }, { shiftKey: true }, { isComposing: true }, { defaultPrevented: true }]) {
      ui.get('scroll').focus();
      ui.document.fire('keydown', { target: ui.get('scroll'), key: 'Escape', ...fields });
      assert(ui.document.activeElement === ui.get('scroll'), 'modified or handled Escape stole focus');
    }
  });
  for (const id of ['queue-editor', 'image-viewer']) await check('open ' + id + ' keeps focus during window return and Escape', async ui => {
    const dialog = ui.get(id); dialog.showModal(); dialog.focus();
    ui.window.fire('focus');
    const event = ui.document.fire('keydown', { target: dialog, key: 'Escape' });
    assert(!event.defaultPrevented && dialog.open && ui.document.activeElement === dialog, 'focus recovery interfered with the modal');
  });
  function openTerminal(ui) {
    ui.event({ type: 'capabilities', terminal: '/terminal', edit: '1' }); shortcut(ui, 'terminal');
    return ui.get('terminal-panel').children[0];
  }
  function terminalEvent(ui, data, source = ui.get('terminal-panel').children[0]?.contentWindow, origin = 'http://localhost') {
    ui.window.fire('message', { data, source, origin });
  }
  function transcript(ui, id, type = 'open', fields = {}) {
    ui.event({ type: 'transcript_' + type, id, title: id, rows: '24', columns: '80', ...fields });
  }
  await check('chat appearance changes preserve terminal and transcript visibility', async ui => {
    const frame = openTerminal(ui), terminal = ui.get('terminal-panel'), viewer = ui.get('transcripts');
    transcript(ui, 'log'); ui.get('transcript-toggle').click();
    const margin = ui.get('margin'), width = ui.get('width');
    margin.value = 'extra-large'; margin.fire('change');
    width.value = 'wide'; width.fire('change');
    assert(!terminal.hidden && terminal.children[0] === frame && !viewer.hidden, 'chat appearance changed an open pane');
    shortcut(ui, 'terminal');
    assert(terminal.hidden && !viewer.hidden, 'margin coupled the terminal and transcript');
    ui.get('transcript-close').click();
    assert(viewer.hidden && ui.document.documentElement.dataset.margin === 'extra-large' &&
      ui.document.documentElement.dataset.width === 'wide', 'closing a pane reset chat appearance');
  });
  await check('animated shell close stops the transport immediately and protects a reopened split', async ui => {
    const shell = openTerminal(ui), panel = ui.get('terminal-panel'), divider = ui.get('terminal-divider');
    terminalEvent(ui, { type: 'softline-terminal-size', rowHeight: 18, chromeHeight: 40 });
    panel.rect = { height: 170 };
    shortcut(ui, 'terminal');
    assert(shell.contentWindow.messages.some(message => message.data.type === 'softline-terminal-stop') &&
      !panel.hidden && panel.inert && divider.inert && panel.children[0] === shell, 'closing delayed shell shutdown or lost the outgoing frame');
    assert(ui.document.activeElement === ui.prompt && ui.splits[0].keyframes[0].flexBasis === '170px' &&
      ui.splits[0].keyframes[1].flexBasis === '0px', 'close did not start from the current split or restore focus');
    panel.rect.height = 95;
    const replacement = openTerminal(ui);
    await ui.idle();
    assert(ui.splits[0].cancelled && ui.splits[2].keyframes[0].flexBasis === '95px' &&
      panel.children[0] === replacement && !panel.inert, 'reopening snapped the split or lost the replacement');
    terminalEvent(ui, { type: 'softline-terminal-closed' }, shell.contentWindow);
    assert(panel.children[0] === replacement, 'late exit from the stopped shell closed its replacement');
    shortcut(ui, 'terminal');
    assert(!panel.children.length && !panel.hidden, 'closing before mount retained a frame that could still start a shell');
    ui.splits.slice(-2).forEach(animation => animation.finish()); await ui.idle();
    assert(panel.hidden && divider.hidden, 'finished close left the split in the layout');
  }, { motion: true });
  await check('animated transcript close retains the screen until it hides and can reverse into another tab', async ui => {
    transcript(ui, 'first'); transcript(ui, 'second');
    const panel = ui.get('transcripts'), toggle = ui.get('transcript-toggle');
    const [first, second] = ui.get('transcript-screen').children;
    toggle.click(); toggle.click();
    ui.get('transcript-close').click();
    assert(!panel.hidden && panel.inert && !second.hidden && toggle['aria-expanded'] === 'false', 'closing lost the outgoing screen or left it interactive');
    toggle.click(); await ui.idle();
    assert(ui.splits[0].cancelled && second.hidden && !first.hidden && !panel.inert, 'reopening exposed an old transcript or kept the pane inert');
    ui.get('transcript-close').click();
    ui.reduced.matches = true; ui.reduced.fire('change'); await ui.idle();
    assert(panel.hidden && ui.get('transcript-divider').hidden && first.hidden, 'enabling reduced motion did not finish closing');
    toggle.click(); ui.get('transcript-close').click();
    assert(panel.hidden && ui.splits.length === 6, 'reduced motion delayed closing a new split');
  }, { motion: true });
  await check('shell exit and host transcript removal animate independently in the same workspace', async ui => {
    openTerminal(ui);
    terminalEvent(ui, { type: 'softline-terminal-size', rowHeight: 18, chromeHeight: 40 });
    transcript(ui, 'log'); ui.get('transcript-toggle').click();
    const shell = ui.get('terminal-panel'), viewer = ui.get('transcripts');
    terminalEvent(ui, { type: 'softline-terminal-closed' });
    transcript(ui, 'log', 'remove');
    assert(shell.inert && viewer.inert && !shell.hidden && !viewer.hidden && ui.terminals[0].disposed, 'host cleanup or split exit was skipped');
    ui.splits.slice(2, 4).forEach(animation => animation.finish()); await ui.idle();
    assert(viewer.hidden && !shell.hidden, 'closing the transcript hid the shell before its own animation finished');
    ui.splits.slice(0, 2).forEach(animation => animation.finish()); await ui.idle();
    assert(shell.hidden && !shell.children.length, 'shell exit left a frame behind');
  }, { motion: true });
  await check('read-only transcripts retain independent geometry and do not interrupt chat', async ui => {
    const decode = bytes => Array.from(bytes, byte => String.fromCharCode(byte)).join('');
    assert(ui.get('transcript-toggle').hidden && !ui.window.fire('keydown', { key: 'F8' }).defaultPrevented, 'empty registry intercepted F8');
    transcript(ui, 'invalid', 'open', { rows: '201' });
    transcript(ui, 'log'); transcript(ui, 'pty', 'open', { rows: '40', columns: '140' });
    const [log, pty] = ui.terminals;
    const [logTab, ptyTab] = ui.get('transcript-tabs').children;
    assert(ui.terminals.length === 2 && log.options.disableStdin && pty.options.disableStdin && pty.osc.has(52) && pty.osc.has(8), 'viewer accepted input or unsafe side effects');
    transcript(ui, 'log', 'data', { text: 'line\n\x00next' });
    transcript(ui, 'pty', 'data', { encoding: 'base64', data: btoa('\x1b[?1049h') });
    assert(decode(log.chunks[0]) === 'line\r\nnext' && decode(pty.chunks[0]) === '\x1b[?1049h', 'text and VT routing lost bytes');
    ui.prompt.value = 'unsent draft';
    assert(ui.window.fire('keydown', { key: 'F8' }).defaultPrevented && logTab['aria-selected'] === 'true', 'F8 failed to open first transcript');
    assert(!ui.get('transcripts').hidden && ui.get('transcript-toggle')['aria-expanded'] === 'true', 'transcript panel did not open');
    ui.get('transcript-toggle').click();
    assert(ptyTab['aria-selected'] === 'true' && pty.options.cols === 140 && pty.options.rows === 40, 'cycling changed the source geometry');
    transcript(ui, 'pty', 'resize', { rows: '25', columns: '110' });
    assert(pty.options.cols === 110 && pty.options.rows === 25, 'producer resize was lost');
    ui.event({ type: 'delta', id: 'm', role: 'user', text: 'chat stayed live' });
    assert(ui.get('messages').children.at(-1).children[0].textContent === 'chat stayed live' && ui.prompt.value === 'unsent draft' && !ui.prompt.readOnly, 'transcript interrupted chat');
    ui.window.fire('keydown', { key: 'F8' });
    assert(ui.get('transcripts').hidden && !ui.get('transcript-toggle').hidden, 'cycling did not return to chat');
    transcript(ui, 'log', 'remove');
    assert(log.disposed, 'removed transcript retained its terminal');
    ui.event({ type: 'session', id: 'restarted' });
    assert(pty.disposed && ui.get('transcript-toggle').hidden, 'old transcript survived host restart');
  });
  await check('transcript tabs switch by mouse and keyboard and close the pane without interrupting output', async ui => {
    transcript(ui, 'log', 'open', { title: 'Run log' });
    transcript(ui, 'pty', 'open', { title: 'Worker screen' });
    const toggle = ui.get('transcript-toggle');
    const [log, pty] = ui.get('transcript-tabs').children;
    const [logPanel, ptyPanel] = ui.get('transcript-screen').children;
    toggle.click();
    assert(log.textContent === 'Run log' && pty.textContent === 'Worker screen', 'tabs did not use the host titles');
    assert(pty.role === 'tab' && pty['aria-controls'] === ptyPanel.id &&
      ptyPanel.role === 'tabpanel' && ptyPanel['aria-labelledby'] === pty.id, 'tab and panel were not associated');
    pty.click();
    assert(logPanel.hidden && !ptyPanel.hidden && log.tabIndex === -1 && pty.tabIndex === 0, 'click failed to switch the visible panel');
    pty.focus();
    assert(pty.fire('keydown', { key: 'ArrowRight' }).defaultPrevented &&
      ui.document.activeElement === log && log['aria-selected'] === 'true', 'arrow key failed to wrap to the first tab');
    log.fire('keydown', { key: 'End' });
    assert(ui.document.activeElement === pty && pty['aria-selected'] === 'true', 'End failed to select the last tab');
    ui.get('transcript-close').click();
    assert(ui.get('transcripts').hidden && toggle['aria-expanded'] === 'false' &&
      ui.document.activeElement === toggle, 'close failed to hide the pane and return focus');
    transcript(ui, 'pty', 'data', { text: 'still running' });
    const terminal = ui.terminals[1];
    toggle.click();
    pty.click();
    assert(!ptyPanel.hidden && terminal.chunks.length === 1 && !terminal.disposed, 'closing the pane interrupted the transcript');
  });
  await check('read-only transcript bounds pending bytes and recovers on host reset', async ui => {
    transcript(ui, 'log');
    ui.window.fire('keydown', { key: 'F8' });
    for (let i = 0; i < 17; i++) transcript(ui, 'log', 'data', { text: 'x'.repeat(16 * 1024) });
    const old = ui.terminals[0];
    assert(old.disposed && old.chunks.length === 16 && ui.get('transcript-screen').textContent.includes('fell behind'), 'bounded delivery failed');
    transcript(ui, 'log', 'reset');
    transcript(ui, 'log', 'data', { text: 'replayed' });
    const current = ui.terminals[1];
    assert(current.element && current.chunks.length === 1 &&
      ui.get('transcript-tabs').children[0]['aria-selected'] === 'true', 'reset did not restore the selected viewer');
  }, { stallTranscript: true });
  for (const failed of [false, true]) await check(`${failed ? 'Failed' : 'Cold'} transcript renderer overflow requests a full replay`, async ui => {
    let socket = ui.socket;
    await ui.type('keep this draft');
    ui.event({ type: 'delta', id: 'chat', role: 'user', text: 'Retained chat', seq: 'initial.1' });
    const ids = ['log', 'worker'];
    const chunks = Array.from({ length: 53 }, (_, index) => `${index} ${'x'.repeat(5100)}\n`);
    for (const id of ids) {
      transcript(ui, id);
      if (failed && id === 'log') await ui.failRenderer();
      for (const text of chunks) transcript(ui, id, 'data', { text });
    }
    assert(!ui.terminals.length && socket.readyState === 1, 'replay restarted before the renderer was ready');
    if (failed) {
      socket.close(); ui.advance(1000);
      socket = ui.socket;
      ui.event({ type: 'session', id: 'initial' });
    }
    await ui.finishRenderer();
    ui.advance(1000);
    const retry = ui.socket;
    assert(retry !== socket && ui.socketURL().searchParams.get('after') === '',
      'renderer readiness did not request a fresh replay');
    ui.event({ type: 'replay_begin' });
    ui.event({ type: 'session', id: 'initial' });
    ui.event({ type: 'delta', id: 'chat', role: 'user', text: 'Retained chat', seq: 'initial.1' });
    for (const id of ids) {
      transcript(ui, id);
      for (const text of chunks) transcript(ui, id, 'data', { text });
    }
    ui.event({ type: 'replay_end' });
    ui.advance(10000);
    assert(ui.socket === retry && retry.readyState === 1 && ui.terminals.length === 2,
      'renderer recovery entered a reconnect loop or restored an extra viewer');
    assert(ui.terminals.every(terminal => terminal.chunks.length === chunks.length &&
      terminal.chunks.every((bytes, index) => new TextDecoder().decode(bytes) === chunks[index].replace('\n', '\r\n'))),
      'the recovered terminals lost or duplicated transcript chunks');
    assert(ui.get('messages').textContent === 'Retained chat' && ui.prompt.value === 'keep this draft',
      'transcript recovery duplicated the chat or lost the draft');
  }, { delayTranscript: true });
  await check('Cold transcript overflow recovers on a live-only reconnect', async ui => {
    await ui.type('keep this draft');
    transcript(ui, 'healthy');
    transcript(ui, 'healthy', 'data', { text: 'already received' });
    transcript(ui, 'overflow');
    for (let i = 0; i < 17; i++) transcript(ui, 'overflow', 'data', { text: 'x'.repeat(16 * 1024) });
    const socket = ui.socket;
    await ui.finishRenderer();
    ui.advance(1000);
    assert(ui.socket !== socket, 'the renderer did not request recovery');
    ui.event({ type: 'session', id: 'initial' });
    transcript(ui, 'healthy');
    transcript(ui, 'overflow');
    transcript(ui, 'overflow', 'data', { text: 'fresh transcript' });
    const [healthy, recovered] = ui.terminals;
    assert(ui.get('transcript-tabs').children.length === 2 &&
      !ui.get('transcript-screen').textContent.includes('Loading transcript') &&
      !healthy.disposed && ui.terminals.length === 2 &&
      new TextDecoder().decode(healthy.chunks[0]) === 'already received' &&
      new TextDecoder().decode(recovered.chunks[0]) === 'fresh transcript' &&
      ui.prompt.value === 'keep this draft', 'live-only recovery lost a transcript or the draft');
  }, { delayTranscript: true });
  for (const [label, mode, epoch, message, keep] of [
    ['live-only reconnect', 'live', 'initial', 'Which branch?', true],
    ['ordinary disconnect', 'socket', 'initial', 'Which branch?', true],
    ['full replay', 'replay', 'initial', 'Which branch?', true],
    ['interrupted replay', 'timeout', 'initial', 'Which branch?', true],
    ['interrupted live-only reconnect', 'partial', 'initial', 'Which branch?', true],
    ['disconnect after the matching form returns', 'restored', 'initial', 'Which branch?', true],
    ['completed replay omits the original form', 'absent', 'initial', 'Which branch?', false],
    ['same ID with a changed question', 'replay', 'initial', 'Which tag?', false],
    ['same ID on a different host session', 'replay', 'new-host', 'Which branch?', false],
    ['an answer already sent', 'submitted', 'initial', 'Which branch?', false]
  ]) await check(`Transcript recovery preserves only matching unsent form drafts after ${label}`, async ui => {
    const id = 'pending-question';
    const question = text => {
      ui.event({ type: 'form_begin', id, source: 'Test host' });
      ui.event({ type: 'form_text', id, text });
      ui.event({ type: 'form_field', id, field: 'answer', kind: 'text', label: 'Answer', initial: 'default' });
      ui.event({ type: 'form_action', id, choice: 'answer', label: 'Send answer', kind: 'answer' });
      ui.event({ type: 'form_end', id });
    };
    const open = () => {
      ui.get('request-list').children[0].click();
      return ui.get('request-fields').children[0].children[1];
    };
    await ui.type('keep this chat draft');
    question('Which branch?');
    const original = open();
    original.value = 'partially typed answer';
    original.fire('input', { inputType: 'insertText' });
    original.setSelectionRange(2, 9);
    if (mode === 'submitted') ui.get('request-actions').children[0].click();
    const socket = ui.socket;
    if (mode === 'socket') socket.close();
    else {
      transcript(ui, 'overflow');
      for (let i = 0; i < 17; i++) transcript(ui, 'overflow', 'data', { text: 'x'.repeat(16 * 1024) });
      await ui.finishRenderer();
    }
    assert(ui.get('requests').hidden && ui.get('request-form').hidden &&
      socket.sent.length === (mode === 'submitted' ? 1 : 0),
      'disconnect exposed the form or submitted an answer');
    ui.advance(1000);
    if (mode === 'timeout') {
      ui.event({ type: 'replay_begin' });
      ui.event({ type: 'session', id: epoch });
      question(message);
      ui.advance(11000);
    }
    if (mode === 'partial' || mode === 'restored') {
      ui.event({ type: 'session', id: epoch });
      if (mode === 'restored') question(message);
      else ui.event({ type: 'form_begin', id, source: 'Test host' });
      ui.socket.close();
      ui.advance(1000);
    }
    const replay = mode !== 'live' && mode !== 'socket';
    if (replay) ui.event({ type: 'replay_begin' });
    ui.event({ type: 'session', id: epoch });
    if (mode !== 'absent') question(message);
    if (replay) ui.event({ type: 'replay_end' });
    if (mode === 'absent') question(message);
    assert(ui.get('request-form').hidden && ui.document.activeElement === ui.prompt &&
      ui.prompt.value === 'keep this chat draft', 'recovery stole focus or lost the chat draft');
    const restored = open();
    assert(restored.value === (keep ? 'partially typed answer' : 'default'),
      'the recovered form discarded its own draft or inherited a different request’s draft');
    if (keep) assert(restored.selectionStart === 2 && restored.selectionEnd === 9,
      'the recovered form lost its answer selection');
    assert(!ui.socket.sent.length, 'recovery sent a form result');
    ui.event({ type: 'form_draft_check', id, check: 'reconnect-check' });
    const snapshot = ui.socket.sent.at(-1);
    assert(snapshot?.get('action') === 'form_draft' &&
      snapshot.get('state') === (keep ? 'draft' : 'untouched'), 'recovery restored the wrong draft state');
  }, { delayTranscript: true });
  await check('A host reset or removal supersedes cold transcript overflow', async ui => {
    const socket = ui.socket;
    for (const id of ['reset', 'removed']) {
      transcript(ui, id);
      for (let i = 0; i < 17; i++) transcript(ui, id, 'data', { text: 'x'.repeat(16 * 1024) });
    }
    transcript(ui, 'reset', 'reset');
    transcript(ui, 'reset', 'data', { text: 'replacement' });
    transcript(ui, 'removed', 'remove');
    await ui.finishRenderer();
    ui.advance(1000);
    assert(ui.socket === socket && socket.readyState === 1 && ui.terminals.length === 1 &&
      new TextDecoder().decode(ui.terminals[0].chunks[0]) === 'replacement',
      'obsolete overflow interrupted a healthy connection or restored stale content');
  }, { delayTranscript: true });
  await check('Transcript renderer load retries once on reconnect and preserves the draft', async ui => {
    await ui.type('keep this draft');
    transcript(ui, 'log');
    await ui.failRenderer();
    const screen = ui.get('transcript-screen');
    assert(screen.textContent.includes('Could not load the transcript renderer'), 'renderer failure was not visible');
    transcript(ui, 'log', 'reset');
    transcript(ui, 'worker');
    assert(ui.rendererLoads.length === 1, 'a stream event retried the failed module');
    ui.socket.close(); ui.advance(1000);
    ui.event({ type: 'replay_begin' });
    ui.event({ type: 'session', id: 'initial' });
    transcript(ui, 'log');
    transcript(ui, 'worker');
    transcript(ui, 'log', 'data', { text: 'replayed after retry' });
    transcript(ui, 'worker', 'data', { text: 'worker after retry' });
    ui.event({ type: 'replay_end' });
    assert(ui.rendererLoads.length === 2 && ui.rendererLoads[0] !== ui.rendererLoads[1],
      'reconnect did not start exactly one fresh module request');
    await ui.finishRenderer();
    assert(!screen.textContent.includes('Could not load') && ui.terminals.length === 2 &&
      new TextDecoder().decode(ui.terminals[0].chunks[0]) === 'replayed after retry' &&
      new TextDecoder().decode(ui.terminals[1].chunks[0]) === 'worker after retry' &&
      ui.prompt.value === 'keep this draft', 'the retry failed to replay both renderers or lost the draft');
  }, { delayTranscript: true });
  await check('An incremental reconnect restores transcript data buffered across a renderer failure', async ui => {
    await ui.type('keep this draft');
    transcript(ui, 'log');
    transcript(ui, 'log', 'data', { text: 'before failure', seq: 'initial.1' });
    await ui.failRenderer();
    transcript(ui, 'log', 'data', { text: 'after failure', seq: 'initial.2' });
    ui.socket.close(); ui.advance(1000);
    const retry = ui.socket;
    assert(ui.socketURL().searchParams.get('after') === 'initial.2', 'the fixture did not reconnect incrementally');
    ui.event({ type: 'replay_begin' });
    ui.event({ type: 'session', id: 'initial' });
    transcript(ui, 'log', 'data', { text: 'after reconnect', seq: 'initial.3' });
    ui.event({ type: 'replay_end' });
    await ui.finishRenderer();
    const restored = ui.terminals[0].chunks.map(bytes => new TextDecoder().decode(bytes));
    assert(restored.join(',') === 'before failure,after failure,after reconnect',
      'incremental recovery dropped or reordered buffered bytes');
    ui.advance(10000);
    assert(ui.socket === retry && retry.readyState === 1 && ui.prompt.value === 'keep this draft',
      'incremental recovery restarted the connection or lost the chat draft');
  }, { delayTranscript: true });
  await check('transcript scrollback fills a taller viewport and pages without resizing the source VT', async ui => {
    transcript(ui, 'short', 'open', { rows: '4', columns: '140' });
    const screen = ui.get('transcript-screen'), panel = ui.get('transcripts');
    const terminal = ui.terminals[0];
    const normal = { type: 'normal', baseY: 100, cursorY: 3, viewportY: 100 };
    const alternate = { type: 'alternate', baseY: 0, cursorY: 0, viewportY: 0 };
    terminal.buffer = { active: normal };
    screen.clientHeight = 160;
    Object.defineProperty(screen, 'scrollHeight', { get: () => Math.max(160, (terminal.buffer.active.baseY + 4) * 16) });
    terminal._core = {
      _renderService: { _renderer: { value: {
        dimensions: { css: { cell: { height: 16, width: 8 }, canvas: { width: 1120 } } },
        _bufferService: { buffer: { lines: { get: index => 'line ' + index } } },
        _rowContainer: { style: { lineHeight: 'normal', letterSpacing: '1px' } },
        _rowFactory: { createRow: (line, index, cursor) => {
          assert(!cursor && line === 'line ' + index, 'history row had live cursor or wrong buffer index');
          const cell = ui.document.createElement('span');
          cell.textContent = line;
          cell.className = 'xterm-fg-2';
          return [cell];
        } }
      } } }
    };
    ui.get('transcript-toggle').click();
    const [history] = terminal.element.children;
    const [rows] = history.children;
    assert(rows.children.length === 7 && rows.children[1].textContent === 'line 94' &&
      rows.children[0].children[0].className === 'xterm-fg-2', 'viewport did not show formatted history above the four-row grid');
    const wheel = screen.fire('wheel');
    assert(terminal.rows === 4 && terminal.options.cols === 140 && wheel.stopped &&
      !wheel.defaultPrevented, 'projection changed source geometry or prevented native wheel scrolling');
    const page = (key, fields) => panel.fire('keydown', { target: screen, key, ...fields });
    assert(!page('PageUp', { shiftKey: true }).defaultPrevented &&
      !page('PageUp', { target: ui.prompt }).defaultPrevented, 'pager captured a modified or chat key');
    assert(page('PageUp').defaultPrevented && screen.scrollTop === 84 * 16, 'Page Up did not move a full visible page');
    screen.fire('scroll');
    assert(rows.children[1].textContent === 'line 84' && rows.children.length === 11, 'did not replace just the visible history rows');
    normal.baseY += 2; normal.viewportY += 2;
    terminal.parsed(); ui.frame();
    assert(screen.scrollTop === 84 * 16, 'live output moved the scrolled position');
    terminal.marker.line--;
    terminal.parsed(); ui.frame();
    assert(screen.scrollTop === 83 * 16, 'history eviction did not keep the same row visible');
    terminal.buffer.active = alternate; terminal.render(); ui.frame();
    assert(rows.children.length === 0 && screen.scrollTop === 0, 'alternate screen showed normal scrollback');
    terminal.buffer.active = normal; terminal.render(); ui.frame();
    assert(screen.scrollTop === 83 * 16, 'leaving alternate screen lost scroll position');
    assert(page('PageDown', { target: ui.get('transcript-tabs').children[0] }).defaultPrevented &&
      screen.scrollTop === 93 * 16, 'Page Down from the tab did not move a full visible page');
  });
  await check('docked terminal leaves prompt and conversation live', async ui => {
    const frame = openTerminal(ui);
    assert(frame && !ui.opened.length && !ui.prompt.readOnly && !ui.get('terminal-panel').hidden, 'terminal opening blocked prompt or opened another tab');
    assert(ui.document.activeElement === frame && frame.focusOptions.preventScroll, 'opening did not focus its terminal without scrolling');
    ui.prompt.focus();
    await ui.type('chat while shell runs'); ui.key('Enter'); await ui.idle();
    assert(ui.sent() === 'chat while shell runs' && ui.get('terminal-panel').children[0] === frame, 'sending interfered with shell');
    ui.event({ type: 'delta', id: 'live', role: 'user', text: 'feed continues' });
    assert(ui.get('messages').children.at(-1).children[0].textContent === 'feed continues', 'terminal paused the feed');
  });
  const paneSize = pane => pane.style.getPropertyValue('--pane-size');
  await check('opening the shell from the welcome screen moves the composer from its current position', async ui => {
    await ui.type('keep this draft');
    const frame = openTerminal(ui);
    await ui.idle();
    const panel = ui.get('terminal-panel');
    assert(panel.children[0] === frame && paneSize(panel) === '490px' && ui.prompt.value === 'keep this draft', 'welcome split changed the shell or draft');
    assert(ui.animations.length === 2 && ui.animations[0].element === ui.get('welcome') &&
      ui.animations[1].keyframes[0].translate === '0 -290px', 'welcome or composer snapped as the split opened');
  }, brandedMotion);
  await check('terminal uses 25 measured rows or one third of the viewport without hiding the prompt', async ui => {
    openTerminal(ui);
    const panel = ui.get('terminal-panel');
    assert(paneSize(panel) === '490px', 'initial panel still reserves the old header');
    terminalEvent(ui, { type: 'softline-terminal-size', rowHeight: 17, chromeHeight: 58 });
    assert(paneSize(panel) === '483px', 'panel did not reserve 25 measured rows plus chrome');
    ui.window.innerHeight = 1800; ui.get('conversation-pane').rect.height = 1736; ui.window.fire('resize');
    assert(paneSize(panel) === '600px', 'large viewport did not reserve a third');
    ui.window.innerHeight = 420; ui.get('conversation-pane').rect.height = 356; ui.window.fire('resize');
    assert(parseFloat(paneSize(panel)) <= 165, 'short viewport hid the prompt');
    ui.get('composer-area').rect.height = 200; ui.resize(ui.get('composer-area'));
    assert(parseFloat(paneSize(panel)) <= 85, 'growing prompt overflowed the viewport');
  });
  await check('terminal stays below the prompt when the transcript stacks above chat', async ui => {
    openTerminal(ui);
    transcript(ui, 'log');
    ui.get('transcript-toggle').click();
    const conversation = ui.get('conversation-pane');
    conversation.rect = { top: 350, height: 240 };
    ui.resize(conversation);
    assert(paneSize(ui.get('terminal-panel')) === '64px', 'terminal sized itself against the whole viewport');
    assert(!ui.get('transcripts').hidden && !ui.prompt.readOnly, 'opening both panes disabled the prompt');
  });
  function pointer(handle, type, position) {
    return handle.fire(type, { isPrimary: true, button: 0, pointerId: 3, ...position });
  }
  await check('transcript divider adjusts the shared conversation and shell column and keeps separate mobile sizing', async ui => {
    const frame = openTerminal(ui);
    transcript(ui, 'log');
    ui.get('transcript-toggle').click();
    const handle = ui.get('transcript-divider'), panel = ui.get('transcripts');
    const workspace = ui.get('workspace'), shell = ui.get('terminal-panel');
    assert(!handle.hidden && handle['aria-orientation'] === 'vertical' && paneSize(panel) === '430px', 'desktop divider did not appear');
    assert(pointer(handle, 'pointerdown', { clientX: 586 }).defaultPrevented &&
      handle.hasPointerCapture(3) && workspace.dataset.paneResizing === 'x', 'drag did not capture across the shell');
    pointer(handle, 'pointermove', { clientX: 486 });
    assert(paneSize(panel) === '530px' && shell.children[0] === frame && paneSize(shell) === '490px', 'desktop drag changed the terminal session or height');
    pointer(handle, 'pointermove', { clientX: 0 });
    assert(paneSize(panel) === '696px', 'transcript could squeeze out the conversation');
    pointer(handle, 'pointerup', { clientX: 0 });
    handle.fire('keydown', { key: 'ArrowRight', shiftKey: true });
    assert(paneSize(panel) === '656px' && !workspace.dataset.paneResizing, 'keyboard resize or drag cleanup failed');
    ui.narrow.matches = true;
    ui.narrow.fire('change');
    const start = parseInt(paneSize(panel));
    assert(handle['aria-orientation'] === 'horizontal' && start === 267, 'mobile divider did not switch axes');
    pointer(handle, 'pointerdown', { clientY: 267 });
    pointer(handle, 'pointermove', { clientY: 313 });
    assert(paneSize(panel) === '313px', 'stacked divider did not grow the transcript downwards');
    ui.narrow.matches = false;
    ui.narrow.fire('change');
    assert(paneSize(panel) === '656px' && !handle.hasPointerCapture(3) && !workspace.dataset.paneResizing, 'axis change left a drag active or lost desktop size');
    ui.get('transcript-close').click();
    assert(handle.hidden && shell.children[0] === frame, 'closing the transcript hid the terminal or left its divider visible');
  });
  await check('terminal divider can shrink and grow the same shell and reserves room for the composer', async ui => {
    const frame = openTerminal(ui), panel = ui.get('terminal-panel'), handle = ui.get('terminal-divider');
    const workspace = ui.get('workspace');
    assert(!handle.hidden && handle['aria-orientation'] === 'horizontal', 'terminal did not show its divider');
    pointer(handle, 'pointerdown', { clientY: 278 });
    pointer(handle, 'pointermove', { clientY: 368 });
    pointer(handle, 'pointercancel', { clientY: 368 });
    assert(paneSize(panel) === '400px' && panel.children[0] === frame &&
      !workspace.dataset.paneResizing && !handle.hasPointerCapture(3), 'terminal drag replaced the shell or left the drag active');
    terminalEvent(ui, { type: 'softline-terminal-size', rowHeight: 17, chromeHeight: 58 });
    assert(paneSize(panel) === '400px', 'shell measurement overrode the dragged size');
    handle.fire('keydown', { key: 'ArrowUp' });
    assert(paneSize(panel) === '410px', 'Arrow Up did not grow the terminal');
    handle.fire('keydown', { key: 'End' });
    assert(paneSize(panel) === '496px', 'End did not use the largest size available');
    ui.get('composer-area').rect.height = 200;
    ui.resize(ui.get('composer-area'));
    assert(paneSize(panel) === '416px', 'resized terminal crowded out the composer');
    pointer(handle, 'pointerdown', { clientY: 278 });
    terminalEvent(ui, { type: 'softline-terminal-closed' });
    assert(handle.hidden && !workspace.dataset.paneResizing, 'shell exit leaked the divider or capture');
  });
  await check('response copy belongs to the message and returns the available Markdown throughout streaming', async ui => {
    ui.event({ type: 'begin', id: 'reply', role: 'assistant' });
    const message = ui.get('messages').children[0];
    const copy = message.children[1].children[0];
    assert(copy['aria-label'] === 'Copy response', 'begin did not create a response copy action');
    ui.event({ type: 'delta', id: 'reply', role: 'assistant', text: 'First **bold**\n' });
    copy.click(); await ui.idle();
    ui.event({ type: 'delta', id: 'reply', role: 'assistant', text: '\n`code`' });
    ui.event({ type: 'end', id: 'reply' });
    copy.click(); await ui.idle();
    assert(ui.copiedText[0] === 'First **bold**\n' &&
      ui.copiedText[1] === 'First **bold**\n\n`code`' && message.children[1].children.length === 1, 'copy depends on rendering or end duplicated the action');
  });
  await check('copy defaults to assistant Markdown and can be controlled per message', async ui => {
    for (const [id, role, format, copy, expected] of [
      ['note', 'note', undefined, undefined, false],
      ['user', 'user', undefined, undefined, false],
      ['text', 'assistant', 'text', undefined, false],
      ['diff', 'assistant', 'diff', undefined, false],
      ['private', 'assistant', 'markdown', '0', false],
      ['opt-in', 'note', 'markdown', '1', true]
    ]) {
      ui.event({ type: 'begin', id, role, format, copy });
      ui.event({ type: 'delta', id, text: '**message**' });
      ui.event({ type: 'end', id });
      const message = ui.get('messages').children.at(-1);
      assert((message.children[1]?.className === 'message-tools') === expected, 'wrong copy action for ' + id);
    }
  });
  await check('literal output can start with a replay delta and copy its original whitespace and markup', async ui => {
    const first = '  **literal**\t<img src=x>\n', last = '\t  tail';
    ui.event({ type: 'delta', id: 'replay', role: 'note', format: 'text', copy: '1', text: first });
    ui.event({ type: 'delta', id: 'replay', text: last });
    ui.event({ type: 'end', id: 'replay' });
    const message = ui.get('messages').children[0], block = message.children[0].children[0];
    assert(block.tagName === 'PRE' && block.className === 'feed-text' &&
      block.textContent === first + last && block.children.every(child => typeof child === 'string'),
      'literal content was rendered as markup or whitespace changed');
    const copy = message.children[1].children[0];
    assert(copy['aria-label'] === 'Copy output', 'literal copy had the wrong label');
    copy.click(); await ui.idle();
    assert(ui.copiedText[0] === first + last, 'literal copy changed the streamed text');
  });
  await check('diff rows retain their kind across fragments and split UTF-8', async ui => {
    const id = 'patch';
    ui.event({ type: 'begin', id, role: 'note', format: 'diff', copy: '1' });
    for (const chunk of [
      { kind: 'header', text: 'config.ini\n' },
      { kind: 'removed', text: '  1 - old' },
      { text: ' value\n' },
      { kind: 'added', text: '  1 + caf' },
      { encoding: 'base64', data: 'ww==' },
      { encoding: 'base64', data: 'qQ==' },
      { kind: 'context', text: '\n\n' },
      { kind: 'unrecognized', text: '  2   <tag>' }
    ]) ui.event({ type: 'delta', id, ...chunk });
    ui.event({ type: 'end', id });
    const message = ui.get('messages').children[0], block = message.children[0].children[0];
    assert(block.tagName === 'PRE' && block.className === 'feed-diff', 'diff block missing');
    const rows = [['header', 'config.ini'], ['removed', '  1 - old value'],
      ['added', '  1 + café'], ['context', ''], ['context', '  2   <tag>']];
    assert(block.children.length === rows.length, 'diff line breaks changed row count');
    for (const [index, [kind, text]] of rows.entries()) {
      const row = block.children[index];
      assert(row.className === 'diff-row ' + kind && row.textContent === text &&
        row.children.every(child => typeof child === 'string'), 'wrong diff row ' + index);
    }
    message.children[1].children[0].click(); await ui.idle();
    assert(ui.copiedText[0] === rows.map(row => row[1]).join('\n'), 'diff copy lost the original stream');
  });
  await check('labeled command output and receipts keep their chronological positions in live and replayed feeds', async ui => {
    const feed = ui.get('messages');
    const start = { type: 'begin', id: 'running', role: 'note', format: 'text', label: 'Running cat <file>', tone: 'info', timestamp: '23:16:08 +0200', copy: '1' };
    const events = [start,
      { type: 'delta', id: 'running', text: '# Hello\n' },
      { type: 'end', id: 'running' },
      { type: 'delta', id: 'busy', role: 'note', label: 'Busy', tone: 'warning', text: 'Already running.' },
      { type: 'end', id: 'busy' },
      { type: 'delta', id: 'steer', role: 'user', text: 'Check it.' },
      { type: 'end', id: 'steer' },
      { type: 'begin', id: 'resumed', role: 'note', format: 'text', label: 'Output from cat <file>' },
      { type: 'delta', id: 'resumed', text: '\tLater ' },
      { type: 'delta', id: 'resumed', text: 'output\n' },
      { type: 'end', id: 'resumed' },
      { type: 'begin', id: 'ran', role: 'note', label: 'Ran cat <file> (35 ms)', tone: 'success' },
      { type: 'end', id: 'ran' },
      { type: 'delta', id: 'patch', role: 'note', format: 'diff', label: 'Changes', tone: 'unknown', kind: 'added', text: '  2 + verified\n' },
      { type: 'end', id: 'patch' }];
    events.slice(0, 2).forEach(ui.event);
    const [entry] = feed.children, [stamp, card] = entry.children, [header, body, tools] = card.children;
    assert(stamp.className === 'feed-timestamp' && stamp.textContent === start.timestamp && card.dataset.tone === 'info' &&
      header.textContent === start.label && body.textContent === '# Hello\n', 'running entry did not stream literal text');
    events.slice(2).forEach(ui.event);
    const verifyFeed = () => {
      assert(feed.children.map(child => child.dataset.message).join(' ') === 'running busy steer resumed ran patch', 'later output was backfilled');
      const [, busy, steer, resumed, ran, patch] = feed.children;
      assert(busy.children[0].dataset.tone === 'warning' && steer.children[0].className === 'body', 'the busy or steer entry was misplaced');
      assert(resumed.children[0].children[1].textContent === '\tLater output\n', 'resumed chunks did not stream into their own entry');
      assert(ran.children[0].dataset.tone === 'success' && ran.textContent === 'Ran cat <file> (35 ms)', 'completion receipt was not header-only');
      const diff = patch.children[0];
      assert(!diff.dataset.tone && diff.children[1].children[0].children[0].className === 'diff-row added', 'invalid tone or lost diff row style');
    };
    verifyFeed();
    assert(feed.children[0] === entry && body.textContent === '# Hello\n', 'later events changed earlier output');
    tools.children[0].click(); await ui.idle();
    assert(ui.copiedText[0] === '# Hello\n', 'copy included header, timestamp, or later output');
    for (const boundary of [{ type: 'reset' }, { type: 'session', id: 'replacement' }]) {
      ui.event(boundary);
      assert(feed.children.length === 0, 'clearing a conversation retained labeled output');
      events.forEach(ui.event);
      verifyFeed();
      assert(feed.children[0] !== entry && feed.children[0].textContent === entry.textContent, 'fresh replay did not reconstruct the first entry');
    }
  });
  await check('timestamps are optional on replies and output and omitted from user prompts', async ui => {
    const feed = ui.get('messages'), timestamp = '<231608> UTC+02';
    ui.event({ type: 'begin', id: 'empty', role: 'assistant', timestamp: '' });
    ui.event({ type: 'begin', id: 'omitted', role: 'note' });
    ui.event({ type: 'begin', id: 'user-live', role: 'user', timestamp });
    ui.event({ type: 'delta', id: 'user-replay', role: 'user', timestamp, text: 'hello' });
    for (const message of feed.children) assert(message.children[0].className === 'body', 'a user or undated message added a timestamp row');
    for (const [role, format] of [['assistant', 'markdown'], ['note', 'text'], ['note', 'diff']]) {
      const id = `dated-${role}-${format}`;
      ui.event({ type: 'delta', id, role, format, timestamp, text: 'content' });
      ui.event({ type: 'delta', id, timestamp, text: ' continues' });
      ui.event({ type: 'end', id });
      const [stamp, body, tools] = feed.children.at(-1).children;
      assert(stamp.className === 'feed-timestamp' && stamp.textContent === timestamp &&
        stamp.children.every(child => typeof child === 'string') && body.className === 'body', 'timestamp was reinterpreted or duplicated');
      if (role === 'assistant') tools.children[0].click();
    }
    await ui.idle();
    assert(ui.copiedText[0] === 'content continues', 'copy included timestamp metadata');
  });
  await check('terminal messages validate source origin and bounded measurements', async ui => {
    const frame = openTerminal(ui), panel = ui.get('terminal-panel'), height = paneSize(panel);
    for (const data of [{ type: 'softline-terminal-size', rowHeight: Infinity, chromeHeight: 20 }, { type: 'softline-terminal-size', rowHeight: 0, chromeHeight: 20 }, { type: 'softline-terminal-size', rowHeight: 18, chromeHeight: -2 }]) terminalEvent(ui, data);
    terminalEvent(ui, { type: 'softline-terminal-closed' }, frame.contentWindow, 'http://other.example');
    terminalEvent(ui, { type: 'softline-terminal-closed' }, {});
    assert(panel.children[0] === frame && paneSize(panel) === height, 'untrusted event affected the panel');
    terminalEvent(ui, { type: 'softline-terminal-closed' });
    assert(ui.get('terminal-panel').hidden && !ui.get('terminal-panel').children.length && ui.document.activeElement === ui.prompt, 'shell exit did not remove the panel and return focus');
    assert(frame.contentWindow.messages.some(message => message.data.type === 'softline-terminal-stop'), 'closing did not request transport teardown');
  });
  await check('F9 from the live terminal toggles the toolbar without leaving the shell', async ui => {
    const frame = openTerminal(ui), toolbar = ui.get('toolbar');
    const toggle = { type: 'softline-toggle-toolbar' };
    terminalEvent(ui, toggle, {});
    terminalEvent(ui, toggle, frame.contentWindow, 'http://other.example');
    assert(!toolbar.hidden, 'untrusted terminal message changed the toolbar');
    terminalEvent(ui, toggle);
    assert(toolbar.hidden && ui.document.activeElement === frame && ui.get('terminal-panel').children[0] === frame, 'toolbar shortcut moved focus or closed the shell');
  });
  await check('terminal follows theme changes and closing invalidates stale frame messages', async ui => {
    const frame = openTerminal(ui); frame.fire('load');
    assert(frame.contentWindow.messages.at(-1).data.theme === 'default', 'initial panel theme not synchronized');
    ui.get('theme').value = 'monogreen'; ui.get('theme').fire('change');
    assert(frame.contentWindow.messages.at(-1).data.theme === 'monogreen', 'live theme did not reach terminal');
    shortcut(ui, 'terminal'); const replacement = openTerminal(ui);
    terminalEvent(ui, { type: 'softline-terminal-closed' }, frame.contentWindow);
    assert(ui.get('terminal-panel').children[0] === replacement, 'old shell exit closed its replacement');
  });
  for (const motion of [false, true]) await check(`changing chat height follows the latest output only while follow is enabled with ${motion ? 'animated' : 'plain'} assets`, async ui => {
    openTerminal(ui);
    const scroll = ui.get('scroll'); scroll.scrollHeight = 1000; scroll.clientHeight = 250;
    ui.resize(scroll); assert(scroll.scrollTop === 1000, 'opening panel lost latest-output following');
    scroll.scrollTop = 100; scroll.fire('scroll');
    scroll.clientHeight = 200; ui.resize(scroll);
    assert(scroll.scrollTop === 100, 'resizing panel moved the reader away from older content');
  }, { motion });
  await check('embedded chat uses its document base for mounted conversation and terminal routes', async ui => {
    assert(ui.socketURL().pathname === '/nested/events', 'conversation endpoint ignored document base');
    ui.event({ type: 'capabilities', terminal: '/nested/terminal' }); shortcut(ui, 'terminal');
    assert(ui.get('terminal-panel').children[0].src === 'http://localhost/nested/terminal', 'terminal ignored mounted route');
  }, { baseURI: 'http://localhost/nested/' });
  await check('host prompt lock preserves the draft and scrolling while blocking sends edits and new images', async ui => {
    await ui.type('keep this draft'); ui.prompt.setSelectionRange(2, 7);
    ui.event({ type: 'prompt_state', disabled: '1', text: 'Agent waiting for shell' });
    assert(ui.prompt.readOnly && ui.prompt.title === 'Agent waiting for shell' && ui.get('composer').dataset.disabled === '1' && ui.get('plus').disabled && ui.get('send').disabled, 'host lock did not dim/disable controls');
    ui.input('discard'); ui.key('Enter'); ui.form(); ui.key('Enter', { shiftKey: true }); ui.get('plus').click();
    ui.get('composer').fire('drop', { dataTransfer: { files: [{ name: 'ignored.png' }] } }); await ui.idle();
    assert(ui.prompt.value === 'keep this draft' && ui.prompt.selectionStart === 2 && ui.prompt.selectionEnd === 7 && !ui.sent() && ui.get('completions').hidden, 'locked prompt changed or submitted');
    assert(!ui.socket.sent.some(frame => frame.get('action') === 'image_begin'), 'locked prompt accepted an image');
    ui.get('scroll').focus(); ui.get('scroll').scrollTop = 10; ui.document.fire('keydown', { key: 'Escape' });
    assert(ui.document.activeElement === ui.get('scroll') && ui.get('scroll').scrollTop === 10, 'prompt lock interfered with scrolling/focus');
    ui.event({ type: 'delta', id: 'locked-feed', role: 'user', text: 'still live' });
    assert(ui.get('messages').children.at(-1).children[0].textContent === 'still live', 'lock stopped conversation updates');
    ui.event({ type: 'prompt_state', disabled: '0' }); ui.prompt.setSelectionRange(15, 15); ui.key('Enter'); await ui.idle();
    assert(ui.sent() === 'keep this draft' && !ui.prompt.readOnly && !ui.get('plus').disabled, 'host unlock did not restore input');
  }, { images: true });
  const terminalState = (ui, active, enabled) => ui.event({ type: 'terminal_state', active: String(active), disable_prompt: enabled ? '1' : '0' });
  await check('terminal policy defaults to concurrent input and can change while shells run', async ui => {
    await ui.type('independent draft');
    terminalState(ui, 2, false); assert(!ui.prompt.readOnly, 'default terminal policy disabled input');
    terminalState(ui, 2, true); assert(ui.prompt.readOnly && ui.get('terminal-panel').hidden, 'another view handoff did not lock this prompt');
    terminalState(ui, 2, false); assert(!ui.prompt.readOnly && ui.prompt.value === 'independent draft', 'live policy change failed to restore the draft');
    terminalState(ui, 2, true); assert(ui.prompt.readOnly, 'live policy change did not relock');
    terminalState(ui, 1, true); assert(ui.prompt.readOnly, 'first shell exit unlocked another active handoff');
    terminalState(ui, 0, true); assert(!ui.prompt.readOnly, 'last shell exit retained automatic lock');
  });
  await check('terminal policy and explicit host locks remain independent', async ui => {
    ui.event({ type: 'prompt_state', disabled: '1', text: 'Host maintenance' });
    terminalState(ui, 1, true); terminalState(ui, 0, true);
    assert(ui.prompt.readOnly && ui.prompt.title === 'Host maintenance', 'shell exit cleared explicit lock');
    terminalState(ui, 1, true); ui.event({ type: 'prompt_state', disabled: '0' });
    assert(ui.prompt.readOnly, 'clearing explicit lock overrode terminal policy');
    terminalState(ui, 1, false); assert(!ui.prompt.readOnly, 'disabling automatic policy retained its lock');
  });
  await check('unregistered slash and at-sign input stays literal and has no candidates', async ui => {
    await ui.type('/custom @path'); await ui.idle();
    assert(!ui.queries().length && !ui.ghost(), 'unregistered text triggered completion');
    ui.get('plus').click(); ui.reply(ui.queries()[0], []);
    assert(ui.get('completions').children.every(item => !/^[/@]/u.test(item.children[1].textContent)), 'menu invented a command');
    ui.form(); await ui.idle();
    assert(ui.sent() === '/custom @path', 'unregistered input was interpreted locally');
    terminalState(ui, 1, true);
    assert(ui.get('plus').disabled, 'UI supplied a built-in unlock command');
  }, { manual: true, noProviders: true });
  await check('reconnect drops trigger registrations the host no longer publishes', async ui => {
    await ui.type('@l'); await ui.idle();
    assert(ui.ghost(), 'initial host registration did not provide a candidate');
    ui.socket.close(); ui.timeout(1000);
    ui.event({ type: 'session', id: 'initial' }); await ui.idle();
    assert(!ui.queries().length && !ui.ghost(), 'reconnect reused the old registration');
    ui.form(); await ui.idle();
    assert(ui.sent() === '@l', 'removed registration stripped the at-sign');
    await ui.type('/ap'); await ui.idle();
    assert(!ui.queries().length && !ui.ghost(), 'reconnect reused the old slash registration');
  });
  for (const replaying of [false, true]) await check(`the locked menu submits a host command ${replaying ? 'after replay' : 'verbatim'} and preserves the draft`, async ui => {
    const command = 'resume-composer allow';
    await ui.type('keep this draft'); ui.prompt.setSelectionRange(2, 7);
    terminalState(ui, 1, true);
    ui.event({ type: 'capabilities', terminal_unlock_command: 'resume\ncomposer' });
    assert(ui.get('plus').disabled, 'menu accepted a multiline command');
    ui.event({ type: 'capabilities', terminal_unlock_command: command });
    assert(ui.prompt.readOnly && !ui.get('plus').disabled && ui.get('send').disabled, 'locked prompt stranded its own policy control');
    ui.get('plus').click();
    if (replaying) {
      const commandButton = ui.get('completions').children[0];
      assert(commandButton.disabled, 'the locked menu could send before replay completed');
      commandButton.click();
      assert(!ui.sent(), 'the host command was sent during replay');
      ui.event({ type: 'replay_end' });
    }
    const items = ui.get('completions').children;
    assert(items.length === 1 && items[0].children[1].textContent === command, 'locked menu did not show the host command');
    if (!replaying) assert(ui.document.activeElement === items[0], 'keyboard focus did not enter the locked menu');
    items[0].click();
    assert(ui.sent() === command && ui.prompt.readOnly, 'menu did not send the host text or wait for its policy');
    terminalState(ui, 1, false);
    assert(!ui.prompt.readOnly && ui.prompt.value === 'keep this draft' && ui.prompt.selectionStart === 2 && ui.prompt.selectionEnd === 7, 'policy command lost the draft or selection');
    terminalState(ui, 1, true); ui.event({ type: 'prompt_state', disabled: '1' });
    assert(ui.get('plus').disabled, 'terminal command bypassed an explicit host lock');
  }, { images: true, replaying });
  await check('closing a browser panel cannot unlock a handoff in another view', async ui => {
    openTerminal(ui); terminalState(ui, 2, true);
    terminalEvent(ui, { type: 'softline-terminal-closed' });
    assert(ui.prompt.readOnly, 'panel closure bypassed server state');
    terminalState(ui, 1, true); assert(ui.prompt.readOnly, 'remaining native handoff lost its lock');
    terminalState(ui, 0, true); assert(!ui.prompt.readOnly && ui.document.activeElement === ui.prompt, 'last handoff failed to restore prompt');
  });
  await check('late join and same-host reconnect use the shared terminal snapshot', async ui => {
    terminalState(ui, 3, true);
    ui.socket.close(); ui.timeout(1000); ui.event({ type: 'session', id: 'initial' });
    assert(ui.prompt.readOnly, 'same-host reconnect cleared active handoffs');
    terminalState(ui, 0, true); assert(!ui.prompt.readOnly, 'current replay snapshot did not unlock');
    terminalState(ui, 1, true); ui.event({ type: 'session', id: 'replacement-host' });
    assert(!ui.prompt.readOnly, 'new host inherited old active handoffs/policy');
    terminalState(ui, 0, false); assert(!ui.prompt.readOnly, 'new host default was not concurrent');
  });
  await check('invalid terminal snapshots cannot bypass the automatic lock', async ui => {
    terminalState(ui, 1, true);
    for (const fields of [{ active: '-1', disable_prompt: '1' }, { active: '0oops', disable_prompt: '0' }, { active: '9007199254740992', disable_prompt: '0' }, { active: '0' }, { active: '0', disable_prompt: 'false' }]) {
      ui.event({ type: 'terminal_state', ...fields }); assert(ui.prompt.readOnly, 'invalid state cleared lock');
    }
    ui.event({ type: 'terminal_state', active: '0', disable_prompt: '0', view: 'different-view' });
    assert(ui.prompt.readOnly, 'another view override cleared lock');
    terminalState(ui, 0, true); assert(!ui.prompt.readOnly, 'valid final snapshot did not unlock');
  });
  await check('host lock invalidates pending completion edits across an unlock', async ui => {
    ui.input('@R'); ui.key('Tab'); ui.key(' ');
    const pending = ui.queries()[0];
    ui.event({ type: 'prompt_state', disabled: '1' });
    ui.event({ type: 'prompt_state', disabled: '0' });
    ui.reply(pending); await ui.idle();
    assert(ui.prompt.value === '@R', 'late completion or queued input changed the suspended draft');
  }, { manual: true });
  for (const automatic of [false, true]) await check((automatic ? 'automatic' : 'explicit') + ' lock retains literal filename completion metadata', async ui => {
    ui.get('plus').click(); await ui.idle();
    ui.event({ type: 'complete', request: ui.queries().at(-1).get('request'), label: '@literal.txt', value: '@literal.txt', start: '0', end: '0', continue: '0' });
    ui.get('completions').children.find(item => item.textContent.includes('@literal.txt')).click(); await ui.idle();
    assert(ui.prompt.value === '@literal.txt', 'literal filename fixture did not insert');
    if (automatic) {
      ui.event({ type: 'capabilities', terminal_unlock_command: '/resume-composer' });
      terminalState(ui, 1, true);
      ui.get('plus').click(); ui.get('completions').children[0].click();
      terminalState(ui, 1, false);
    } else {
      ui.event({ type: 'prompt_state', disabled: '1' });
      ui.event({ type: 'prompt_state', disabled: '0' });
    }
    await ui.idle();
    ui.form(); await ui.idle();
    assert(ui.sent() === '@literal.txt', 'lock/unlock turned a literal filename into completion syntax');
  });
  await check('unlock after shell exit leaves subsequently focused controls alone', async ui => {
    openTerminal(ui); ui.event({ type: 'prompt_state', disabled: '1' });
    terminalEvent(ui, { type: 'softline-terminal-closed' });
    ui.get('font').focus(); ui.event({ type: 'prompt_state', disabled: '0' });
    assert(ui.document.activeElement === ui.get('font'), 'delayed host unlock stole user-selected focus');
  });
  await check('only the host unlocks a terminal-paused prompt and a new host clears stale locks', async ui => {
    const frame = openTerminal(ui);
    ui.event({ type: 'prompt_state', disabled: '1' });
    terminalEvent(ui, { type: 'softline-terminal-closed' });
    assert(ui.prompt.readOnly && ui.get('terminal-panel').hidden && ui.document.activeElement === ui.get('scroll'), 'shell exit overrode the host lock');
    ui.event({ type: 'prompt_state', disabled: '0' });
    assert(ui.document.activeElement === ui.prompt, 'unlock after terminal exit did not restore prompt focus');
    ui.event({ type: 'prompt_state', disabled: '1' });
    openTerminal(ui); ui.event({ type: 'session', id: 'new-host' });
    assert(ui.get('terminal-panel').hidden && !ui.prompt.readOnly && !ui.get('plus').disabled, 'host restart retained old terminal or lock');
    terminalEvent(ui, { type: 'softline-terminal-closed' }, frame.contentWindow);
    ui.event({ type: 'prompt_state', disabled: '1', view: 'another-browser' });
    assert(!ui.prompt.readOnly, 'another view locked this prompt');
  });
  await check('Escape closes the plus menu and its focus action restores the prompt', async ui => {
    ui.get('plus').focus(); ui.get('plus').click(); await ui.idle();
    const item = ui.get('completions').children.find(item => item.textContent.includes('Focus prompt'));
    assert(item?.textContent.includes('Esc'), 'focus action or shortcut hint missing');
    item.focus(); item.click();
    assert(ui.document.activeElement === ui.prompt && ui.get('completions').hidden, 'focus action did not close the menu and restore focus');
    ui.get('plus').focus(); ui.get('plus').click(); await ui.idle();
    const event = ui.document.fire('keydown', { target: ui.get('plus'), key: 'Escape' });
    assert(event.defaultPrevented && ui.document.activeElement === ui.prompt && ui.get('completions').hidden, 'Escape left the plus menu focused/open');
  });
  await check('sending through the form returns focus to the prompt', async ui => {
    await ui.type('send this'); ui.get('send').focus(); ui.form(); await ui.idle();
    assert(ui.sent() === 'send this' && !ui.prompt.value && ui.document.activeElement === ui.prompt, 'successful send did not return focus');
  });
  await check('returning focus stays immediate while a completion provider is pending', async ui => {
    ui.input('@R'); ui.key('Tab'); ui.get('scroll').focus();
    const event = ui.document.fire('keydown', { target: ui.get('scroll'), key: 'Escape' });
    assert(event.defaultPrevented && ui.document.activeElement === ui.prompt && ui.prompt.value === '@R', 'pending completion delayed focus or changed the draft');
    ui.reply(ui.queries()[0]); await ui.idle();
    assert(ui.document.activeElement === ui.prompt, 'late completion displaced prompt focus');
  }, { manual: true });
  await check('native navigation collapses selections and preserves platform modifiers', async ui => {
    await ui.type('abcdefghij');
    ui.prompt.setSelectionRange(2, 7);
    assert(!ui.key('ArrowRight').defaultPrevented && ui.prompt.selectionStart === 7, 'Right did not use native selection collapse');
    ui.prompt.setSelectionRange(2, 7);
    assert(!ui.key('ArrowLeft').defaultPrevented && ui.prompt.selectionStart === 2, 'Left did not use native selection collapse');
    assert(!ui.key('ArrowLeft', { metaKey: true }).defaultPrevented && ui.prompt.selectionStart === 0, 'Cmd+Left was intercepted');
    assert(!ui.key('ArrowRight', { ctrlKey: true }).defaultPrevented, 'native word navigation was intercepted');
    assert(!ui.key('ArrowRight', { shiftKey: true }).defaultPrevented, 'native selection extension was intercepted');
  });
  for (const type of ['deleteByCut', 'deleteWordBackward', 'historyUndo']) await check(type + ' remains native during pending completion', async ui => {
    ui.input('@l'); ui.key('Tab');
    ui.prompt.setSelectionRange(0, 2);
    const event = ui.prompt.fire('beforeinput', { inputType: type, cancelable: true });
    assert(!event.defaultPrevented, 'unreplayable edit was swallowed');
    ui.prompt.setRangeText('', 0, 2, 'end'); ui.prompt.fire('input', { inputType: type });
    ui.reply(ui.queries()[0]); await ui.idle();
    assert(ui.prompt.value === '' && !ui.ghost(), 'late completion overwrote native deletion');
  }, { manual: true });
  await check('approval shortcuts require focus, retain FIFO order and ignore repeat', async ui => {
    queueState(ui, [{ id: 'a', revision: '1' }, { id: 'b', revision: '2' }]);
    shortcut(ui, 'approve');
    assert(!ui.socket.sent.some(frame => frame.get('action') === 'approve'), 'unfocused request was approved');
    shortcut(ui, 'approvals');
    assert(ui.document.activeElement?.dataset.id === 'a', 'oldest approval did not receive focus');
    shortcut(ui, 'approve', { repeat: true });
    assert(!ui.socket.sent.some(frame => frame.get('action') === 'approve'), 'key repeat approved a request');
    shortcut(ui, 'approve');
    const approved = ui.socket.sent.filter(frame => frame.get('action') === 'approve');
    assert(approved.length === 1 && approved[0].get('id') === 'a' && approved[0].get('revision') === '1', 'approval lost its identity/revision');
    shortcut(ui, 'reject');
    assert(!ui.socket.sent.some(frame => frame.get('action') === 'reject'), 'decision retained focus for another action');
    shortcut(ui, 'approvals'); ui.key('Escape'); shortcut(ui, 'reject');
    assert(!ui.socket.sent.some(frame => frame.get('action') === 'reject'), 'Escape retained approval focus');
    shortcut(ui, 'approvals'); queueState(ui, [{ id: 'a', revision: '3' }]); shortcut(ui, 'approve');
    assert(ui.socket.sent.filter(frame => frame.get('action') === 'approve').length === 1, 'stale focus approved a changed request');
  });
  await check('approval focus survives unrelated queue redraws and returns to prompt after invalidation', async ui => {
    queueState(ui, [{ id: 'a', revision: '1' }]); shortcut(ui, 'approvals');
    queueState(ui, [{ id: 'a', revision: '1' }, { id: 'b', revision: '2' }]);
    assert(ui.document.activeElement === ui.get('queue').children[0], 'redraw left keyboard focus on a detached row');
    queueState(ui, [{ id: 'a', revision: 'changed' }]);
    assert(ui.document.activeElement === ui.prompt, 'changed approval retained unsafe focus');
  });
  function beginQueueReplay(ui) {
    ui.event({ type: 'delta', id: 'm1', role: 'user', text: 'Earlier message', seq: 'initial.1' });
    ui.socket.close(); ui.advance(1000);
    assert(ui.socketURL().searchParams.get('after') === 'initial.1', 'fixture did not reconnect incrementally');
    ui.socket.fire('open');
    ui.event({ type: 'replay_begin' });
    ui.event({ type: 'session', id: 'initial' });
  }
  for (const action of ['approve', 'reject']) await check(`${action} waits for the restored approval revision to be shown and focused`, async ui => {
    const decisions = () => ui.socket.sent.filter(frame => frame.get('action') === action);
    queueState(ui, [{ id: 'a', revision: '1', text: 'Original approval' }]);
    shortcut(ui, 'approvals');
    beginQueueReplay(ui);
    const queue = ui.get('queue'), oldRow = queue.children[0];
    queueState(ui, [{ id: 'a', revision: '2', text: 'Updated approval' }]);
    assert(ui.document.activeElement === oldRow && oldRow.textContent.includes('Original approval'),
      'fixture did not keep the old approval visible and focused');
    shortcut(ui, action);
    assert(!decisions().length, 'a shortcut sent a decision for an unseen revision');
    shortcut(ui, 'approvals');
    ui.event({ type: 'replay_end' });
    const row = queue.children[0];
    assert(row.textContent.includes('Updated approval') && ui.document.activeElement === ui.prompt,
      'replay did not show the new revision and clear stale focus');
    shortcut(ui, action);
    oldRow.children.find(button => button.textContent.toLowerCase() === action).click();
    assert(!decisions().length, 'the stale shortcut or row could still send a decision');
    shortcut(ui, 'approvals'); shortcut(ui, action);
    assert(decisions().length === 1 && decisions()[0].get('revision') === '2', 'fresh focus did not send the visible revision');
  });
  await check('replay disables queue decision, focus, and edit actions until the queue is rendered', async ui => {
    const entry = { id: 'a', revision: '1' };
    ui.event({ type: 'capabilities', edit: '1' });
    queueState(ui, [entry]);
    shortcut(ui, 'approvals');
    beginQueueReplay(ui);
    ui.event({ type: 'capabilities', edit: '1' });
    const row = ui.get('queue').children[0];
    assert(row.children.slice(2).every(button => button.disabled), 'replay left row buttons enabled');
    // The rendered row still matches the current item before the snapshot arrives.
    row.children[2].click(); row.children[4].click();
    shortcut(ui, 'edit');
    assert(!ui.get('queue-editor').open &&
      !ui.socket.sent.some(frame => ['approve', 'reject'].includes(frame.get('action'))), 'queue action ran during replay');
    ui.get('plus').click(); await ui.idle();
    const actions = ui.get('completions').children.filter(item =>
      /(?:Focus approvals|Approve focused|Reject focused|Edit queued)/u.test(item.textContent));
    assert(actions.length === 4 && actions.every(item => item.disabled), 'the actions menu enabled queue controls during replay');
    queueState(ui, [entry]); ui.event({ type: 'replay_end' });
    assert(ui.get('queue').children[0].children.slice(2).every(button => !button.disabled),
      'the synchronized queue stayed disabled');
  });
  await check('an open queue edit keeps its text when Save is attempted during replay', async ui => {
    const entry = { id: 'a', revision: '1' };
    ui.event({ type: 'capabilities', edit: '1' });
    queueState(ui, [entry]); shortcut(ui, 'edit');
    const input = ui.get('queue-edit-text');
    input.value = 'Edited approval';
    beginQueueReplay(ui);
    ui.event({ type: 'capabilities', edit: '1' });
    input.fire('keydown', { key: 'Enter' });
    assert(!ui.socket.sent.some(frame => frame.get('action') === 'edit') &&
      ui.get('queue-editor').open && input.value === 'Edited approval', 'Save sent or discarded an edit during replay');
    queueState(ui, [entry]); ui.event({ type: 'replay_end' });
    assert(!ui.socket.sent.some(frame => frame.get('action') === 'edit'), 'replay submitted a blocked edit');
    input.fire('keydown', { key: 'Enter' });
    const edit = ui.socket.sent.find(frame => frame.get('action') === 'edit');
    assert(edit?.get('text') === input.value && edit.get('revision') === '1', 'fresh Save did not use the edited revision');
  });
  await check('Ctrl+Right remains native with an active completion', async ui => {
    await ui.type('@l');
    assert(!ui.key('ArrowRight', { ctrlKey: true }).defaultPrevented, 'word navigation accepted a ghost');
    await ui.idle(); assert(ui.prompt.value === '@l', 'word navigation inserted a completion');
  });
  await check('paste without replayable text stays native during pending completion', async ui => {
    ui.input('@l'); ui.key('Tab');
    const before = ui.prompt.fire('beforeinput', { inputType: 'insertFromPaste', data: null, cancelable: true });
    assert(!before.defaultPrevented, 'paste was cancelled without available text');
    ui.prompt.setRangeText(' pasted', ui.prompt.selectionStart, ui.prompt.selectionEnd, 'end');
    ui.prompt.fire('input', { inputType: 'insertFromPaste' });
    ui.reply(ui.queries()[0]); await ui.idle();
    assert(ui.prompt.value === '@l pasted', 'pending completion changed native pasted text');
  }, { manual: true });
  await check('approval buttons are Approve Edit Reject and edit preserves the independent draft', async ui => {
    ui.event({ type: 'capabilities', edit: '1' });
    await ui.type('independent unsent draft');
    queueState(ui, [{ id: 'a', revision: '1' }, { id: 'b', revision: '2' }]);
    const rows = ui.get('queue').children;
    assert(rows[0].children.slice(2).map(button => button.textContent).join(',') === 'Approve,Edit,Reject', 'approval actions have the wrong order');
    assert(rows[1].children.slice(2).every(button => button.disabled), 'later approval actions bypass FIFO');
    rows[0].children[3].click();
    assert(ui.get('queue-editor').open && ui.get('queue-edit-text').value === 'Approval text', 'Edit did not open the separate editor');
    ui.get('queue-edit-text').value = 'changed approval'; ui.get('queue-edit-form').fire('submit');
    const request = ui.socket.sent.filter(frame => frame.get('action') === 'edit').at(-1);
    assert(request?.get('id') === 'a' && request.get('revision') === '1' && request.get('text') === 'changed approval', 'edit lost queue identity/revision');
    assert(ui.prompt.value === 'independent unsent draft', 'queue edit overwrote prompt');
    ui.event({ type: 'error', request: request.get('request'), text: 'Entry changed' });
    assert(ui.get('queue-editor').open && ui.get('queue-edit-text').value === 'changed approval' && !ui.get('queue-edit-save').disabled, 'conflict discarded edit or prevented retry');
    ui.get('queue-edit-form').fire('submit');
    const retry = ui.socket.sent.filter(frame => frame.get('action') === 'edit').at(-1);
    ui.event({ type: 'accepted', request: retry.get('request') });
    assert(!ui.get('queue-editor').open && ui.prompt.value === 'independent unsent draft', 'successful edit lost independent draft');
  });
  await check('Enter closes an unchanged approval edit without submitting a queue mutation', async ui => {
    ui.event({ type: 'capabilities', edit: '1' }); await ui.type('independent draft');
    queueState(ui, [{ id: 'a', revision: '1' }]); shortcut(ui, 'edit');
    // Other queue metadata can change while this harmless, unchanged form is open.
    queueState(ui, [{ id: 'a', revision: '2' }]);
    const enter = ui.get('queue-edit-text').fire('keydown', { key: 'Enter' });
    assert(enter.defaultPrevented && !ui.get('queue-editor').open, 'Enter did not finish an unchanged edit');
    assert(!ui.socket.sent.some(frame => frame.get('action') === 'edit') && ui.prompt.value === 'independent draft', 'unchanged edit mutated queue or draft');
  });
  await check('Enter saves changed approval text, while Shift+Enter and composition stay native', async ui => {
    ui.event({ type: 'capabilities', edit: '1' });
    queueState(ui, [{ id: 'a', revision: '1' }]); shortcut(ui, 'edit');
    const input = ui.get('queue-edit-text'); input.value = 'updated approval';
    assert(!input.fire('keydown', { key: 'Enter', shiftKey: true }).defaultPrevented, 'Shift+Enter could not insert a newline');
    assert(!input.fire('keydown', { key: 'Enter', isComposing: true }).defaultPrevented, 'composition submitted an edit');
    input.fire('keydown', { key: 'Enter' });
    const edit = ui.socket.sent.find(frame => frame.get('action') === 'edit');
    assert(edit?.get('text') === 'updated approval' && !edit.get('original') && ui.get('queue-editor').open, 'Enter did not submit the edited text or wait for admission');
    ui.event({ type: 'accepted', request: edit.get('request') });
    assert(!ui.get('queue-editor').open, 'accepted edit left the form open');
  });
  await check('plus actions expose shortcuts and terminal is enabled only by the host', async ui => {
    ui.get('plus').click(); await ui.idle();
    let items = ui.get('completions').children;
    assert(items.some(item => item.textContent.includes('Focus approvals') && item.textContent.includes('Ctrl+Shift+1')), 'approval shortcut is undiscoverable');
    assert(items.find(item => item.textContent.includes('Open terminal')).disabled, 'unavailable terminal was enabled');
    shortcut(ui, 'terminal'); assert(ui.get('terminal-panel').hidden, 'terminal launched without host support');
    ui.event({ type: 'capabilities', edit: '1', terminal: '/terminal' });
    shortcut(ui, 'terminal'); assert(!ui.get('terminal-panel').hidden && ui.get('terminal-panel').children[0]?.src === 'http://localhost/terminal' && !ui.opened.length, 'terminal did not dock the host endpoint');
    shortcut(ui, 'terminal'); assert(ui.get('terminal-panel').hidden, 'terminal shortcut did not close its panel');
    queueState(ui, [{ id: 'a', revision: '1', held: '0' }]);
    shortcut(ui, 'edit'); assert(ui.get('queue-editor').open, 'edit shortcut did not open newest entry');
    ui.get('queue-edit-cancel').click();
    ui.get('plus').click(); await ui.idle();
    ui.get('completions').children.find(item => item.textContent.includes('Edit queued message')).click();
    assert(ui.get('queue-editor').open, '+ action and keyboard binding differ');
  });
  await check('draft stash shortcuts keep exact text and append at the end', async ui => {
    const saved = ' first line\nβeta  ';
    ui.input(saved, 'insertFromPaste');
    ui.prompt.setSelectionRange(1, 4);
    assert(!shortcut(ui, 'stash', { isComposing: true }).defaultPrevented && ui.prompt.value === saved, 'stash interrupted composition');
    assert(shortcut(ui, 'stash').defaultPrevented && ui.prompt.value === '', 'stash did not cut the entire draft');
    const whitespace = ' \t\n';
    ui.input(whitespace, 'insertFromPaste');
    ui.prompt.setSelectionRange(1, 2);
    shortcut(ui, 'stash');
    assert(ui.prompt.value === whitespace && ui.prompt.selectionStart === 1 && ui.prompt.selectionEnd === 2, 'whitespace stash changed the draft or selection');
    assert(shortcut(ui, 'append').defaultPrevented && ui.prompt.value === whitespace + saved &&
      ui.prompt.selectionStart === ui.prompt.value.length && ui.prompt.selectionEnd === ui.prompt.value.length, 'append replaced the selection or changed the saved text');
    shortcut(ui, 'append', { repeat: true });
    assert(ui.prompt.value === whitespace + saved, 'held shortcut appended again');
    shortcut(ui, 'append');
    assert(ui.prompt.value === whitespace + saved + saved, 'append consumed the stash');
    shortcut(ui, 'stash');
    ui.input('another prompt');
    ui.key('Enter'); await ui.idle();
    shortcut(ui, 'append');
    assert(ui.sent() === 'another prompt' && ui.prompt.value === whitespace + saved + saved, 'sending cleared the most recent stash');
  });
  await check('draft stash menu works offline and respects the host prompt lock', async ui => {
    const item = label => ui.get('completions').children.find(candidate => candidate.textContent.includes(label));
    const menu = () => ui.get('plus').click();
    ui.socket.close();
    shortcut(ui, 'append');
    assert(ui.prompt.value === '', 'empty stash inserted text');
    menu();
    assert(item('Stash draft')?.disabled && item('Append stashed draft')?.disabled, 'unavailable stash actions were enabled');
    ui.input('offline draft', 'insertFromPaste');
    menu();
    assert(item('Stash draft')?.textContent.includes('Ctrl+Shift+7'), 'stash shortcut is undiscoverable');
    item('Stash draft').click();
    menu();
    assert(item('Append stashed draft')?.textContent.includes('Ctrl+Shift+8'), 'append shortcut is undiscoverable');
    item('Append stashed draft').click();
    assert(ui.prompt.value === 'offline draft' && ui.document.activeElement === ui.prompt, 'menu did not restore the draft and focus');
    ui.timeout(1000);
    ui.event({ type: 'session', id: 'initial' });
    ui.event({ type: 'prompt_state', disabled: '1' });
    shortcut(ui, 'stash'); shortcut(ui, 'append');
    assert(ui.prompt.readOnly && ui.prompt.value === 'offline draft', 'stash shortcut changed a locked draft');
  }, { noProviders: true });
  await check('oversized stash operations preserve the draft and saved text', async ui => {
    ui.input('saved'); shortcut(ui, 'stash');
    const full = 'é'.repeat(64 * 1024);
    ui.input(full, 'insertFromPaste');
    shortcut(ui, 'append');
    assert(ui.prompt.value === full && ui.get('toast').textContent.includes('128 KiB'), 'oversized append lost draft or feedback');
    ui.input('x');
    shortcut(ui, 'stash');
    assert(ui.prompt.value === full + 'x', 'unrestorable oversized draft was cleared');
    ui.prompt.setSelectionRange(0, ui.prompt.value.length);
    ui.input('new ', 'insertFromPaste');
    shortcut(ui, 'append');
    assert(ui.prompt.value === 'new saved', 'failed operation lost the stash');
  }, { noProviders: true });
  await check('draft stash follows pending completion edits and stays in its own tab', async ui => {
    ui.input('@l'); ui.key('Tab'); shortcut(ui, 'stash'); ui.input('X');
    assert(ui.prompt.value === '@l', 'stash raced pending completion acceptance');
    ui.reply(ui.queries()[0]); await ui.idle();
    assert(ui.prompt.value === 'X', 'stash captured the subsequent keystroke');
    shortcut(ui, 'append');
    assert(ui.prompt.value === 'X@lua/', 'stash did not retain the accepted completion');
    const other = await boot({ noProviders: true });
    shortcut(other, 'append');
    assert(other.prompt.value === '', 'draft stash leaked into another tab');
  }, { manual: true });
  await check('approval menu actions and reject shortcut use the same focused identity', async ui => {
    queueState(ui, [{ id: 'a', revision: '1' }]);
    ui.get('plus').click(); await ui.idle();
    ui.get('completions').children.find(item => item.textContent.includes('Focus approvals')).click();
    ui.get('plus').click(); await ui.idle();
    ui.get('completions').children.find(item => item.textContent.includes('Approve focused request')).click();
    assert(ui.socket.sent.some(frame => frame.get('action') === 'approve' && frame.get('id') === 'a'), 'menu approval did not dispatch');
    shortcut(ui, 'approvals'); shortcut(ui, 'reject');
    assert(ui.socket.sent.some(frame => frame.get('action') === 'reject' && frame.get('id') === 'a' && frame.get('revision') === '1'), 'reject shortcut lost focused identity');
  });
  await check('approval actions do not wait for completion and survive provider failure', async ui => {
    queueState(ui, [{ id: 'a', revision: '1' }]);
    ui.input('@l'); ui.key('Tab'); ui.get('plus').click();
    ui.get('completions').children.find(item => item.textContent.includes('Focus approvals')).click();
    shortcut(ui, 'approve');
    assert(ui.socket.sent.some(frame => frame.get('action') === 'approve'), 'completion blocked approval');
    ui.get('plus').click();
    const menu = ui.queries().findLast(query => query.get('all') === '1');
    ui.reply(menu, [], 'error');
    assert(!ui.get('completions').hidden && ui.get('completions').textContent.includes('Focus approvals'), 'provider failure hid host actions');
    ui.reply(ui.queries()[0]); await ui.idle();
  }, { manual: true });
  await check('terminal host paths cannot open an external origin', async ui => {
    for (const terminal of ['//external.test/terminal', '/\\external.test/terminal', 'https://external.test/terminal', '/terminal\n']) {
      ui.event({ type: 'capabilities', terminal }); shortcut(ui, 'terminal');
    }
    assert(!ui.opened.length, 'unvalidated terminal path opened');
  });
  await check('reconnect actions wait for session synchronization', async ui => {
    await ui.type('draft'); ui.socket.close(); ui.timeout(1000);
    ui.key('Enter'); await ui.idle();
    assert(ui.prompt.value === 'draft', 'unsynchronized connection consumed draft');
    ui.event({ type: 'session', id: 'initial' }); ui.key('Enter'); await ui.idle();
    assert(ui.sent() === 'draft', 'synchronized connection could not submit');
  });
  await check('same-epoch reconnect retries by default with the original request identity', async ui => {
    await ui.type('send once'); ui.key('Enter'); await ui.idle();
    const sent = ui.socket.sent.find(frame => frame.get('action') === 'send');
    ui.socket.close(); ui.timeout(1000); ui.event({ type: 'session', id: 'initial' });
    const retry = ui.socket.sent.find(frame => frame.get('action') === 'send');
    assert(retry?.toString() === sent?.toString() && retry, 'default retry changed or lost the original request');
    ui.event({ type: 'accepted', request: sent.get('request') });
    ui.socket.close(); ui.timeout(1000); ui.event({ type: 'session', id: 'initial' });
    assert(!ui.sent(), 'confirmed request was retried');
  });
  await check('interrupted replay defers unconfirmed prompts, steers and edits until a complete replay', async ui => {
    const requests = () => ui.socket.sent.filter(frame => ['send', 'steer', 'edit'].includes(frame.get('action')));
    await ui.type('Prompt'); ui.key('Enter'); await ui.idle();
    await ui.type('Steer'); ui.key('Enter', { altKey: true }); await ui.idle();
    ui.event({ type: 'capabilities', edit: '1' });
    queueState(ui, [{ id: 'a', revision: '1' }]); shortcut(ui, 'edit');
    ui.get('queue-edit-text').value = 'Edited approval'; ui.get('queue-edit-form').fire('submit');
    const original = requests();
    assert(original.length === 3, 'fixture did not send all three requests');
    beginQueueReplay(ui);
    assert(!requests().length, 'session retried requests while the queue was still synchronizing');
    ui.socket.close(); ui.advance(1000);
    ui.event({ type: 'replay_begin' });
    ui.event({ type: 'session', id: 'initial' });
    ui.event({ type: 'accepted', request: original[0].get('request') });
    queueState(ui, [{ id: 'a', revision: '1' }]);
    assert(!requests().length, 'replay retried requests before delivering the complete snapshot');
    ui.event({ type: 'replay_end' });
    ui.event({ type: 'replay_end' });
    assert(requests().map(frame => frame.toString()).join('\n') === original.slice(1).map(frame => frame.toString()).join('\n'),
      'completed replay retried confirmed work or changed the retry identity or order');
  });
  await check('the reconnecting host can park prompts, steers and edits as delivery unconfirmed', async ui => {
    await ui.type('Run the tests.'); ui.key('Enter'); await ui.idle();
    await ui.type('Use the debug build.'); ui.key('Enter', { altKey: true }); await ui.idle();
    await ui.type('Independent draft');
    ui.event({ type: 'capabilities', edit: '1' });
    queueState(ui, [{ id: 'a', revision: '1' }]); shortcut(ui, 'edit');
    ui.get('queue-edit-text').value = 'Updated approval'; ui.get('queue-edit-form').fire('submit');
    const original = ui.socket.sent.filter(frame => ['send', 'steer', 'edit'].includes(frame.get('action')));
    assert(original.map(frame => frame.get('action')).join(',') === 'send,steer,edit', 'fixture did not send all three actions');
    ui.socket.close(); ui.timeout(1000);
    ui.event({ type: 'session', id: 'initial', disable_auto_resend: '1' });
    assert(!ui.socket.sent.length, 'a potentially accepted action was automatically resent');
    assert(!ui.get('queue-editor').open && ui.prompt.value === 'Independent draft', 'reconnect blocked recovery or overwrote the draft');
    ui.socket.close(); ui.timeout(1000); ui.event({ type: 'session', id: 'initial' });
    assert(!ui.socket.sent.length, 'a later reconnect retried a recovered action');
    ui.get('plus').click(); await ui.idle();
    const recovery = () => ui.get('completions').children.filter(item => item.textContent.includes('Delivery unconfirmed.'));
    assert(recovery().length === 3, 'unconfirmed requests are missing from recovery');
    ui.event({ type: 'accepted', request: original[0].get('request') });
    assert(recovery().length === 2, 'a late receipt left a confirmed prompt in recovery');
    ui.event({ type: 'error', request: original[1].get('request'), text: 'Steer rejected' });
    assert(recovery().length === 1 && ui.get('completions').textContent.includes('Recover unsent prompt'), 'a late rejection did not retain the text as a failed request');
    assert(recovery()[0].textContent.includes('Updated approval'), 'recovery lost the edited text');
    recovery()[0].click(); await ui.idle();
    assert(ui.prompt.value === 'Independent draft\nUpdated approval', 'manual recovery did not preserve both texts');
    assert(!ui.socket.sent.some(frame => ['send', 'steer', 'edit'].includes(frame.get('action'))), 'manual recovery submitted an action');
  });
  await check('a host epoch change preserves a full batch of unconfirmed requests', async ui => {
    for (let i = 0; i < 32; ++i) {
      ui.input(`Prompt number ${i}.`); ui.key('Enter'); await ui.idle();
    }
    const original = ui.socket.sent.filter(frame => frame.get('action') === 'send');
    assert(original.length === 32, 'fixture did not fill the pending request window');
    ui.event({ type: 'capabilities', edit: '1' });
    queueState(ui, [{ id: 'a', revision: '1' }]); shortcut(ui, 'edit');
    ui.get('queue-edit-text').value = 'Keep this edit'; ui.get('queue-edit-form').fire('submit');
    assert(!ui.socket.sent.some(frame => frame.get('action') === 'edit') && ui.get('queue-edit-text').value === 'Keep this edit' &&
      ui.get('queue-edit-error').textContent.includes('pending requests'), 'a full pending window did not leave the unsent edit available');
    ui.get('queue-edit-cancel').click();
    ui.socket.close(); ui.timeout(1000); ui.event({ type: 'session', id: 'new' });
    assert(!ui.socket.sent.length, 'a request crossed into a new epoch');
    ui.get('plus').click(); await ui.idle();
    const recovery = () => ui.get('completions').children.filter(item => item.textContent.includes('Delivery unconfirmed.'));
    assert(recovery().length === 32, 'recovery dropped part of the pending batch');
    ui.event({ type: 'accepted', request: original[0].get('request') });
    assert(recovery().length === 32, 'a new epoch changed the outcome of an old request');
  });
  await check('host epoch changes reset conversation IDs, queue and reasoning while retaining the draft', async ui => {
    ui.event({ type: 'session', id: 'old' }); await ui.type('keep this draft');
    ui.event({ type: 'delta', id: 'm1', role: 'user', text: 'old conversation', seq: 'old.20' });
    queueState(ui, [{ id: 'old-approval', revision: '1' }]);
    ui.event({ type: 'status', busy: '1', text: 'old reasoning' });
    ui.socket.close(); ui.timeout(1000);
    assert(ui.socketURL().searchParams.get('after') === 'old.20', 'reconnect lost epoch-bound cursor');
    ui.event({ type: 'session', id: 'new' });
    assert(!ui.get('messages').children.length && ui.get('queue').hidden && !ui.get('activity').textContent, 'new epoch retained old conversation state');
    ui.event({ type: 'delta', id: 'm1', role: 'user', text: 'new conversation' });
    assert(ui.get('messages').textContent === 'new conversation' && ui.prompt.value === 'keep this draft', 'reused message ID merged sessions or draft was lost');
  });
  await check('host restart invalidates an open edit target even when queue IDs are reused', async ui => {
    ui.event({ type: 'capabilities', edit: '1' });
    queueState(ui, [{ id: 'a', revision: '1' }]); shortcut(ui, 'edit');
    ui.get('queue-edit-text').value = 'keep this edited text';
    ui.event({ type: 'session', id: 'restarted' });
    ui.event({ type: 'capabilities', edit: '1' });
    queueState(ui, [{ id: 'a', revision: '1', text: 'unrelated new request' }]);
    ui.get('queue-edit-form').fire('submit');
    assert(!ui.socket.sent.some(frame => frame.get('action') === 'edit'), 'old edit was applied to a new conversation');
    assert(ui.get('queue-editor').open && ui.get('queue-edit-text').value === 'keep this edited text' && ui.get('queue-edit-save').disabled, 'restart discarded edit text or left stale saving enabled');
    ui.get('queue-edit-cancel').click(); shortcut(ui, 'edit');
    assert(ui.get('queue-edit-text').value === 'unrelated new request' && !ui.get('queue-edit-save').disabled, 'new session could not start a deliberate edit');
  });
  for (const [, name, script, expected] of rows.filter(row => row[0] === 'case')) {
    await check('native parity: ' + name, async ui => {
      for (const token of script.match(/<[^>]+>|[^<]/gu)) {
        const keys = { '<Enter>': 'Enter', '<Tab>': 'Tab', '<Space>': ' ', '<Right>': 'ArrowRight', '<Left>': 'ArrowLeft', '<Home>': 'Home', '<End>': 'End', '<Backspace>': 'Backspace', '<Delete>': 'Delete' };
        if (token === '<CtrlF>') ui.key('f', { ctrlKey: true });
        else if (keys[token]) ui.key(keys[token]);
        else ui.input(token);
        await ui.idle();
        assert(ui.get('completions').hidden, 'typing or a completion key opened a popup');
      }
      assert(ui.sent() === expected, 'got [' + ui.sent() + '], expected [' + expected + ']');
    });
  }
  await check('ghost is inline, display-only and follows typing without repeated queries', async ui => {
    ui.input('@'); await ui.idle();
    assert(ui.prompt.value === '@' && ui.ghost() === 'lua/', 'ghost mutated draft or was missing');
    ui.input('l'); await ui.idle();
    assert(ui.ghost() === 'ua/' && ui.queries().length === 1, 'provider snapshot was not reused');
    ui.input('i'); await ui.idle();
    assert(ui.ghost() === 'b/', 'typed prefix did not rematch cached inventory');
    ui.key('Enter'); await ui.idle(); assert(ui.sent() === '@li', 'Enter changed an unaccepted ghost');
  });
  await check('committing directory previews children without a popup or insertion', async ui => {
    await ui.type('@l'); ui.key('Tab'); await ui.idle(); ui.key('ArrowRight'); await ui.idle();
    assert(ui.prompt.value === '@lua/' && ui.ghost() === 'source.c', 'Right inserted child or lost preview');
    assert(ui.get('completions').hidden && ui.queries().length === 2, 'continuation opened popup or eagerly resolved descendants');
  });
  await check('Tab cycle stays in parent inventory and never resolves children', async ui => {
    await ui.type('@l'); ui.key('Tab'); await ui.idle(); ui.key('Tab'); await ui.idle();
    assert(ui.prompt.value === '@lib/' && ui.queries().length === 1, 'Tab descended or lost original prefix');
  });
  await check('native Escape clears cycling without reverting inserted text', async ui => {
    await ui.type('@l'); ui.key('Tab'); await ui.idle(); ui.key('Escape');
    assert(ui.prompt.value === '@lua/', 'Escape reverted accepted text');
    ui.key('Enter'); await ui.idle(); assert(ui.sent() === 'lua/', 'Escape retained trigger');
  });
  await check('Enter submits immediately before root reply arrives', async ui => {
    ui.input('@README.md'); ui.key('Enter'); await ui.idle();
    assert(ui.sent() === '@README.md', 'Enter waited for or changed an unresolved token');
    ui.reply(ui.queries()[0]); await ui.idle(); assert(!ui.ghost(), 'stale result reactivated submitted draft');
  }, { manual: true });
  await check('pending Tab preserves fast subsequent typing and submission order', async ui => {
    ui.input('@l'); ui.key('Tab'); ui.input('X'); ui.key('Enter');
    assert(ui.sent() === undefined, 'submission raced completion acceptance');
    ui.reply(ui.queries()[0]); await ui.idle(); assert(ui.sent() === '@lua/X', 'queued editor input was lost or reordered');
  }, { manual: true });
  for (const [source, action, request] of [
    ['Enter', 'send', ui => ui.key('Enter')],
    ['Alt+Enter', 'steer', ui => ui.key('Enter', { altKey: true })],
    ['form submission', 'send', ui => ui.form()]
  ]) await check(`${source} during replay cannot send after a pending completion`, async ui => {
    ui.input('@l'); ui.key('Tab');
    const completion = ui.queries()[0];
    assert(completion && ui.prompt.value === '@l' && ui.get('send').disabled, 'fixture did not hold completion during replay');
    request(ui);
    ui.event({ type: 'replay_end' });
    ui.reply(completion); await ui.idle();
    assert(!ui.sent('send') && !ui.sent('steer') && ui.prompt.value === '@lua/' && !ui.get('send').disabled,
      'the early request sent or consumed the completed draft');
    request(ui); await ui.idle();
    assert(ui.sent(action) === 'lua/' && !ui.prompt.value, 'a fresh request did not send the completed draft');
  }, { manual: true, replaying: true });
  await check('clicking away cancels pending acceptance', async ui => {
    ui.input('@l'); ui.key('Tab'); ui.prompt.setSelectionRange(0, 0); ui.prompt.fire('click');
    ui.reply(ui.queries()[0]); await ui.idle();
    assert(ui.prompt.value === '@l', 'late acceptance overwrote moved draft');
  }, { manual: true });
  await check('provider timeout releases pending editor input without losing typed text', async ui => {
    ui.input('@l'); ui.key('Tab'); ui.input('X'); ui.key('Enter'); ui.timeout(3000); await ui.idle();
    assert(ui.sent() === '@lX', 'failed provider changed trigger or lost subsequent input');
  }, { manual: true });
  await check('failed root provider preserves literal trigger', async ui => {
    await ui.type('@REA'); ui.form(); await ui.idle(); assert(ui.sent() === '@REA', 'failed provider stripped trigger');
  }, { failure: true });
  await check('literal pasted text does not activate any provider', async ui => {
    ui.input('literal @mention user@example.com @README.md', 'insertFromPaste'); ui.form(); await ui.idle();
    assert(ui.sent() === 'literal @mention user@example.com @README.md' && !ui.queries().length, 'paste was treated as completion syntax');
  });
  for (const [pasted, expected] of [['X', '@README.mdX'], [' tail', 'README.md tail']]) {
    await check('pasting ' + JSON.stringify(pasted) + ' uses the resulting completion token', async ui => {
      await ui.type('@REA'); ui.key('Tab'); await ui.idle();
      ui.input(pasted, 'insertFromPaste'); ui.form(); await ui.idle();
      assert(ui.sent() === expected, 'paste did not preserve the resulting token');
    });
  }
  await check('a bare trigger submits as literal text', async ui => {
    ui.input('@'); ui.form(); await ui.idle(); assert(ui.sent() === '@', 'bare trigger was lost');
  });
  await check('steering strips only active trigger', async ui => {
    await ui.type('email user@example.com @icon@2'); ui.key('Enter', { altKey: true }); await ui.idle();
    assert(ui.sent('steer') === 'email user@example.com @icon@2', 'steer changed literal at-signs');
  });
  await check('Space and Enter preserve an exact token before its reply', async ui => {
    ui.input('@README.md');
    const query = ui.queries()[0];
    ui.key(' ');
    assert(ui.prompt.value === '@README.md ', 'Space waited for the provider');
    ui.key('Enter'); await ui.idle();
    assert(ui.sent() === '@README.md ', 'submission waited or stripped unresolved text');
    ui.reply(query); await ui.idle();
    assert(!ui.ghost() && ui.sent() === '@README.md ', 'late reply changed submitted text');
  }, { manual: true });
  await check('host decline preserves shell text including an exact candidate', async ui => {
    ui.input('!echo '); ui.input('@README.md');
    const query = ui.queries()[0];
    assert(query.get('text') === '!echo @README.md', 'host could not inspect the draft');
    ui.reply(query, [], 'declined'); await ui.idle();
    assert(!ui.ghost(), 'declined provider offered a candidate');
    ui.key('Enter', { altKey: true }); await ui.idle();
    assert(ui.sent('steer') === '!echo @README.md', 'declined token changed on steer');
  }, { manual: true });
  await check('input-method separator follows the phrase completion rule', async ui => {
    await ui.type('@README.md'); ui.input(' '); ui.input('next'); ui.form(); await ui.idle();
    assert(ui.sent() === 'README.md next', 'input-method separator did not commit active trigger');
  });
  await check('new line commits current completion and keeps ordinary text', async ui => {
    await ui.type('@README.md'); ui.key('Enter', { shiftKey: true }); ui.input('next'); ui.form(); await ui.idle();
    assert(ui.sent() === 'README.md\nnext', 'newline lost text or retained trigger');
  });
  await check('replacement draft cannot retain an old activation', async ui => {
    await ui.type('@REA'); ui.prompt.setSelectionRange(0, ui.prompt.value.length); ui.input('plain user@example.com');
    ui.form(); await ui.idle(); assert(ui.sent() === 'plain user@example.com', 'old activation changed replacement');
  });
  await check('Unicode text surrounding a completed word is preserved', async ui => {
    ui.input('€  tail', 'insertFromPaste'); ui.prompt.setSelectionRange(2, 2);
    await ui.type('@REA'); ui.key('Tab'); await ui.idle(); ui.form(); await ui.idle();
    assert(ui.sent() === '€ README.md tail', 'completion changed surrounding Unicode or suffix');
  });
  await check('plus is the only explicit menu and directory choice returns to inline completion', async ui => {
    assert(ui.get('completions').hidden, 'menu visible initially');
    ui.get('plus').click(); await ui.idle();
    assert(!ui.get('completions').hidden, '+ did not open menu');
    ui.get('completions').children.at(-1).click(); await ui.idle();
    assert(ui.prompt.value === '@' && ui.get('completions').hidden && ui.ghost() === 'lua/', 'directory choice retained popup');
    ui.key('Tab'); await ui.idle(); ui.form(); await ui.idle(); assert(ui.sent() === 'lua/', 'plus choice retained trigger');
  }, { images: true });
  for (const configMode of ['pending', 'failed']) await check(`Session allows images when settings are ${configMode}`, async ui => {
    const image = await ui.beginUpload('session.jpg', 'image/jpeg', 'paste');
    await ui.finishUpload(image, '/session.jpg');
    assert(ui.prompt.value === '/session.jpg', 'the session upload depended on page settings');
  }, { images: true, configMode, replaying: true });
  await check('ID-only sessions use the public image settings after the page connects', async ui => {
    assert(ui.get('connection').textContent === 'Connected', 'page settings blocked the WebSocket');
    await ui.finishConfig();
    const image = await ui.beginUpload('configured.jpg', 'image/jpeg', 'paste');
    await ui.finishUpload(image, '/configured.jpg');
    ui.prompt.fire('paste', { clipboardData: { files: [{ name: 'large.jpg', size: 4, type: 'image/jpeg' }] } });
    await ui.idle();
    assert(ui.socket.sent.filter(frame => frame.get('action') === 'image_begin').length === 1 &&
      ui.get('toast').textContent.startsWith('Image exceeds') && ui.prompt.value === '/configured.jpg',
      'the upload did not honor the configured byte limit');
  }, { configMode: 'pending', config: { images: '1', image_bytes: '3' } });
  await check('an explicit session image limit overrides the public image settings', async ui => {
    ui.event({ type: 'session', id: 'initial', image_bytes: '0' });
    await ui.finishConfig();
    ui.prompt.fire('paste', { clipboardData: { files: [{ name: 'test.jpg', size: 3, type: 'image/jpeg' }] } });
    await ui.idle();
    assert(!ui.socket.sent.some(frame => frame.get('action') === 'image_begin') &&
      ui.get('toast').textContent === 'This host does not accept images.',
      'late page settings overrode an explicit disabled session');
    ui.event({ type: 'session', id: 'initial', image_bytes: '8' });
    const image = await ui.beginUpload('session.png', 'image/png');
    await ui.finishUpload(image, '/session.png');
    assert(ui.prompt.value === '/session.png', 'the page settings overrode a larger session limit');
  }, { configMode: 'pending', config: { images: '1', image_bytes: '3' } });
  for (const source of ['picker', 'paste', 'drop']) await check(`${source} can attach an image while replay is still synchronizing`, async ui => {
    await ui.type('Describe');
    const image = await ui.beginUpload('review.png', 'image/png', source);
    assert(!ui.socket.binary.length, 'upload sent binary data before receiving credit');
    await ui.finishUpload(image, '/review.png');
    assert(ui.socket.binary.map(bytes => bytes.join(',')).join('|') === '137,80,78,71,13,10,26,10',
      'replay changed the image bytes or duplicated a chunk');
    assert(ui.prompt.value === 'Describe /review.png' && ui.get('uploads').hidden && ui.get('toast').hidden,
      'replay dropped the attachment or left the upload pending');
    assert(ui.get('send').disabled && ui.get('connection').textContent === 'Synchronizing', 'image upload enabled prompt submission during replay');
    ui.key('Enter'); await ui.idle();
    ui.event({ type: 'replay_end' });
    assert(!ui.sent() && !ui.get('send').disabled, 'replay consumed the draft or kept Send disabled');
    ui.key('Enter'); await ui.idle();
    assert(ui.sent() === 'Describe /review.png', 'the completed draft did not submit with its attachment');
  }, { replaying: true, images: true });
  await check('an image can be cancelled during replay without changing the draft', async ui => {
    await ui.type('Keep this');
    const image = await ui.beginUpload();
    ui.get('uploads').children[0].children[2].click();
    const cancel = ui.socket.sent.find(frame => frame.get('action') === 'image_cancel');
    assert(cancel?.get('id') === image.id, 'replay blocked the image cancellation frame');
    ui.event({ type: 'image_done', id: image.id, path: '/late.jpg' }); await ui.idle();
    assert(ui.prompt.value === 'Keep this' && ui.get('uploads').hidden && !ui.socket.binary.length,
      'a cancelled upload changed the draft or sent binary data');
  }, { replaying: true, images: true });
  await check('same-position marker removal does not cancel an image upload', async ui => {
    ui.get('image-input').files = [{ name: 'test.jpg', size: 3, slice: () => ({ arrayBuffer: async () => new Uint8Array([255,216,255]).buffer }) }];
    ui.get('image-input').fire('change'); await ui.idle();
    assert(ui.socket.sent.some(frame => frame.get('action') === 'image_begin'), 'image upload did not begin');
    await ui.type('@README.md'); ui.key(' '); await ui.idle();
    assert(!ui.socket.sent.some(frame => frame.get('action') === 'image_cancel'), 'syntax-only commit cancelled image');
    ui.key('c', { ctrlKey: true }); await ui.idle();
    assert(ui.socket.sent.some(frame => frame.get('action') === 'image_cancel'), 'Ctrl-C did not cancel image');
  }, { images: true });
  for (const [label, edit, expected] of [
    ['insert before', ui => { ui.prompt.setSelectionRange(0, 0); ui.input('a'); }, 'aaa /review.jpg aa'],
    ['insert at', ui => ui.input('a'), 'aa /review.jpg aaa'],
    ['backspace before', ui => { ui.prompt.setSelectionRange(1, 1); ui.key('Backspace'); }, 'a /review.jpg aa'],
    ['replace before', ui => { ui.prompt.setSelectionRange(0, 1); ui.input('aa'); }, 'aaa /review.jpg aa']
  ]) await check(label + ' an image anchor in repeated text', async ui => {
    ui.input('aaaa'); ui.prompt.setSelectionRange(2, 2);
    const image = await ui.beginUpload();
    edit(ui);
    await ui.finishUpload(image, '/review.jpg');
    assert(ui.prompt.value === expected, 'image was inserted at the wrong offset: ' + ui.prompt.value);
  }, { images: true });
  await check('a native cut cancels only the upload whose anchor it removes', async ui => {
    ui.input('aaaa'); ui.prompt.setSelectionRange(2, 2);
    const removed = await ui.beginUpload();
    ui.prompt.setSelectionRange(4, 4);
    const queued = ui.beginUpload();
    ui.prompt.setSelectionRange(1, 3);
    const cut = ui.prompt.fire('beforeinput', { inputType: 'deleteByCut', cancelable: true });
    assert(!cut.defaultPrevented, 'cut was intercepted');
    ui.prompt.setRangeText('', 1, 3, 'end');
    ui.prompt.fire('input', { inputType: 'deleteByCut' });
    const remaining = await queued;
    const cancellations = ui.socket.sent.filter(frame => frame.get('action') === 'image_cancel');
    assert(cancellations.length === 1 && cancellations[0].get('id') === removed.id && remaining.id !== removed.id,
      'cut did not cancel the covered anchor and preserve the queued upload');
    await ui.finishUpload(remaining, '/review.jpg');
    assert(ui.prompt.value === 'aa /review.jpg', 'surviving upload did not follow the cut');
  }, { images: true });
  await check('queued typing uses its actual insertion range after completion', async ui => {
    ui.input('aaaa @l', 'insertFromPaste'); ui.prompt.setSelectionRange(2, 2);
    const image = await ui.beginUpload();
    ui.prompt.setSelectionRange(7, 7); ui.input('u'); ui.key('Tab');
    assert(ui.queries().length === 1, 'completion did not defer the next edit');
    ui.prompt.setSelectionRange(0, 0); ui.input('a');
    assert(ui.prompt.value === 'aaaa @lu', 'queued typing changed the draft before completion resolved');
    ui.reply(ui.queries()[0]); await ui.idle();
    await ui.finishUpload(image, '/review.jpg');
    assert(ui.prompt.value === 'aaa /review.jpg aa @lu', 'queued edit misplaced the image');
  }, { images: true, manual: true });
  for (const [label, change] of [
    ['host draft replacement', ui => ui.event({ type: 'draft', text: 'aaaaa' })],
    ['undo without a native edit range', ui => {
      ui.prompt.fire('beforeinput', { inputType: 'historyUndo' });
      ui.prompt.setRangeText('', 0, 1, 'end');
      ui.prompt.fire('input', { inputType: 'historyUndo' });
    }]
  ]) await check(label + ' invalidates a pending image anchor', async ui => {
    ui.input('aaaa'); ui.prompt.setSelectionRange(4, 4);
    const image = await ui.beginUpload();
    change(ui); await ui.idle();
    assert(ui.socket.sent.some(frame => frame.get('action') === 'image_cancel' && frame.get('id') === image.id),
      'an edit without a usable anchor left the upload pending');
    ui.event({ type: 'image_done', id: image.id, path: '/review.jpg' });
    assert(!ui.prompt.value.includes('/review.jpg'), 'late acknowledgement inserted a cancelled image');
  }, { images: true });
  await check('a complete provider snapshot can exceed 256 candidates', async ui => {
    ui.input('@item299');
    ui.reply(ui.queries()[0], Array.from({ length: 300 }, (_, n) => '@item' + String(n).padStart(3, '0') + '.txt'));
    await ui.idle(); assert(ui.ghost() === '.txt', 'inventory was truncated');
    ui.key('Tab'); await ui.idle(); ui.form(); await ui.idle();
    assert(ui.sent() === 'item299.txt', 'candidate beyond old cutoff was lost');
  }, { manual: true });
  await check('invalid provider strings fail without accepting or stripping syntax', async ui => {
    ui.input('@l'); ui.reply(ui.queries()[0], ['@lua/\u0000bad']); await ui.idle();
    assert(!ui.ghost(), 'invalid candidate rendered');
    ui.form(); await ui.idle(); assert(ui.sent() === '@l', 'invalid provider stripped marker');
  }, { manual: true });
  await check('selecting text hides the ghost and collapsing selection restores it', async ui => {
    await ui.type('@l'); ui.prompt.setSelectionRange(1, 2); ui.prompt.fire('select');
    assert(!ui.ghost() && ui.prompt.value === '@l', 'selection retained a display-only suggestion');
    ui.prompt.setSelectionRange(2, 2); ui.prompt.fire('select');
    assert(ui.ghost() === 'ua/', 'selection collapse did not rematch cached inventory');
  });
  await check('host output remains live while Tab waits for its provider', async ui => {
    ui.input('@l'); ui.key('Tab');
    ui.event({ type: 'status', busy: '1', text: 'Still streaming' });
    assert(ui.get('activity').textContent === 'Still streaming', 'pending editor key blocked host output');
    ui.reply(ui.queries()[0]); await ui.idle(); ui.form(); await ui.idle();
    assert(ui.sent() === 'lua/', 'provider completion failed after live host event');
  }, { manual: true });
  await check('late Right completion cannot move the cursor after a click elsewhere', async ui => {
    ui.input('@l'); ui.key('ArrowRight'); ui.prompt.setSelectionRange(0, 0); ui.prompt.fire('click');
    ui.reply(ui.queries()[0]); await ui.idle();
    assert(ui.prompt.value === '@l' && ui.prompt.selectionStart === 0, 'pending Right moved the new insertion point or changed the literal');
  }, { manual: true });
  await check('toolbar branding is hidden and empty by default', async ui => {
    assert(ui.get('brand').hidden && ui.get('brand').innerHTML === '', 'default toolbar included branding');
  });
  await check('missing welcome text stays blank', async ui => {
    assert(ui.get('welcome-text').textContent === '', 'browser supplied a default welcome');
  });
  const banner = '<svg aria-label="Welcome banner"></svg>';
  await check('a banner can appear without welcome text', async ui => {
    assert(ui.get('welcome-text').textContent === '', 'blank welcome was replaced');
    assert(ui.get('banner').innerHTML === banner, 'banner was lost');
  }, { config: { welcome: '', banner } });
  await check('configured welcome goes through Markdown', async ui => {
    assert(ui.get('welcome-text').textContent === '**Hello**', 'host welcome was not rendered');
  }, { config: { welcome: '**Hello**' } });
  const header = '<a href="./"><svg aria-label="My project"></svg><img src="./logo.svg" alt="Logo"></a>';
  await check('trusted custom header HTML is visible independently of welcome branding', async ui => {
    assert(!ui.get('brand').hidden && ui.get('brand').innerHTML === header, 'host header HTML was lost or hidden');
    assert(ui.get('banner').innerHTML === '<b>Welcome banner</b>', 'header replaced the welcome banner');
  }, { config: { header, banner: '<b>Welcome banner</b>' } });
  await check('whitespace header does not reserve a toolbar branding slot', async ui => {
    assert(ui.get('brand').hidden, 'empty host branding took toolbar space');
  }, { config: { header: ' \n\t' } });
  const imagePath = '/backend/softline-image-€ image.png';
  await check('acknowledged image keeps its local preview while only the path is sent', async ui => {
    const { url } = await ui.upload(imagePath);
    assert(ui.prompt.value === imagePath && ui.get('uploads').hidden, 'completed upload did not leave just the path');
    assert(!ui.revoked.includes(url) && ui.get('image-preview').hidden, 'preview was revoked or shown permanently');
    const span = ui.get('projection-before').children.find(child => child.dataset?.imagePath);
    assert(span?.textContent === imagePath, 'draft path did not retain a preview reference');
    span.rects = [{ left: 10, top: 4, right: 200, bottom: 24 }];
    ui.prompt.fire('pointermove', { clientX: 20, clientY: 10 });
    assert(!ui.get('image-preview').hidden && ui.get('image-preview-content').src === url, 'hover did not show local upload');
    ui.prompt.fire('pointerleave'); ui.timeout(150); assert(ui.get('image-preview').hidden, 'preview remained after leaving path');
    ui.form(); await ui.idle(); assert(ui.sent() === imagePath, 'preview changed the actual submitted prompt');
  }, { images: true });
  await check('a wrapped draft path previews only inside the visible editor', async ui => {
    await ui.upload(imagePath);
    const span = ui.get('projection-before').children.find(child => child.dataset?.imagePath);
    span.rects = [{ left: 350, top: 4, right: 400, bottom: 24 }, { left: 0, top: 24, right: 200, bottom: 44 }];
    ui.prompt.fire('pointermove', { clientX: 20, clientY: 30 });
    assert(!ui.get('image-preview').hidden, 'second wrapped path segment did not preview');
    ui.prompt.fire('pointermove', { clientX: 20, clientY: 40 });
    assert(ui.get('image-preview').hidden, 'offscreen path segment opened a preview');
    ui.prompt.fire('pointermove', { clientX: 360, clientY: 10, buttons: 1 });
    assert(ui.get('image-preview').hidden, 'dragging a text selection opened a preview');
  }, { images: true });
  await check('editing the final path invalidates its draft preview without changing text', async ui => {
    await ui.upload(imagePath);
    ui.prompt.setSelectionRange(ui.prompt.value.length, ui.prompt.value.length); ui.input('x');
    assert(!ui.get('projection-before').children.some(child => child.dataset?.imagePath), 'edited filename retained a stale reference');
    ui.form(); await ui.idle(); assert(ui.sent() === imagePath + 'x', 'preview normalization rewrote edited path');
  }, { images: true });
  await check('streamed user paths link across every possible chunk boundary', async ui => {
    const { url } = await ui.upload(imagePath);
    for (let cut = 1; cut < imagePath.length; ++cut) {
      const id = 'image-cut-' + cut, source = 'See (' + imagePath + ') please';
      ui.event({ type: 'begin', id, role: 'user' });
      ui.event({ type: 'delta', id, role: 'user', text: 'See (' + imagePath.slice(0, cut) });
      const body = ui.get('messages').children.at(-1).children[0];
      assert(body.textContent === 'See (' + imagePath.slice(0, cut), 'unfinished path bytes were hidden');
      ui.event({ type: 'delta', id, role: 'user', text: imagePath.slice(cut) + ') please' });
      ui.event({ type: 'end', id });
      assert(body.textContent === source, 'path decoration changed streamed text');
      const reference = body.children.find(child => child.dataset?.imagePath);
      assert(reference?.textContent === imagePath, 'split path was not recognized');
      reference.fire('focus');
      assert(ui.get('image-preview-content').src === url && !ui.get('image-preview').hidden, 'keyboard focus lost the local preview');
      reference.fire('blur'); assert(ui.get('image-preview').hidden, 'blur did not dismiss preview');
    }
  }, { images: true });
  await check('a path at the end of a streamed user message links on END', async ui => {
    await ui.upload(imagePath);
    ui.event({ type: 'delta', id: 'last-path', role: 'user', text: imagePath });
    const body = ui.get('messages').children.at(-1).children[0];
    assert(body.textContent === imagePath, 'pending final path was not visible');
    ui.event({ type: 'end', id: 'last-path' });
    assert(body.children.some(child => child.dataset?.imagePath === imagePath), 'final path was not linked');
  }, { images: true });
  await check('stream boundaries cannot turn an embedded filename substring into a reference', async ui => {
    await ui.upload(imagePath);
    for (const text of ['prefix', imagePath, ' ', imagePath]) ui.event({ type: 'delta', id: 'path-boundary', role: 'user', text });
    ui.event({ type: 'end', id: 'path-boundary' });
    const body = ui.get('messages').children.at(-1).children[0];
    assert(body.textContent === 'prefix' + imagePath + ' ' + imagePath, 'boundary tracking changed text');
    assert(body.children.filter(child => child.dataset?.imagePath).length === 1, 'chunk boundary created a false path reference');
  }, { images: true });
  await check('unknown paths never fetch backend files or become image references', async ui => {
    ui.input('/private/unknown.png'); ui.form(); await ui.idle();
    ui.event({ type: 'delta', id: 'unknown-path', role: 'user', text: '/private/unknown.png' });
    ui.event({ type: 'end', id: 'unknown-path' });
    const body = ui.get('messages').children.at(-1).children[0];
    assert(!body.children.some(child => child.dataset?.imagePath) && !ui.get('image-preview-content').src, 'unknown server file was treated as a local upload');
  });
  await check('preview placement stays within viewport and Escape dismisses it', async ui => {
    await ui.upload(imagePath);
    ui.get('image-preview').rect = { width: 200, height: 160 };
    ui.previews.show(imagePath, { left: 1000, top: 740, bottom: 760 });
    assert(ui.get('image-preview').style.left === '816px' && ui.get('image-preview').style.top === '570px', 'preview overflowed viewport');
    const event = ui.document.fire('keydown', { key: 'Escape' });
    assert(event.defaultPrevented && event.stopped && ui.get('image-preview').hidden, 'Escape did not consume preview dismissal');
  }, { images: true });
  await check('replay reset hides the layer but preserves local previews for replayed paths', async ui => {
    const { url } = await ui.upload(imagePath);
    ui.previews.show(imagePath, { left: 10, top: 100, bottom: 120 });
    ui.event({ type: 'reset' });
    assert(ui.get('image-preview').hidden && !ui.revoked.includes(url), 'replay lost local image ownership');
    ui.event({ type: 'delta', id: 'replayed-path', role: 'user', text: imagePath }); ui.event({ type: 'end', id: 'replayed-path' });
    const reference = ui.get('messages').children[0].children[0].children.find(child => child.dataset?.imagePath);
    reference.fire('pointerenter');
    assert(ui.get('image-preview-content').src === url, 'replayed path cannot show retained local preview');
  }, { images: true });
  await check('local preview cache revokes evicted URLs and cleans up on page departure', async ui => {
    for (let i = 0; i < 64; ++i) ui.previews.remember('/cache/' + i, 'blob:cache-' + i, 'image');
    ui.previews.show('/cache/0', { left: 10, top: 100, bottom: 120 }); ui.previews.hide();
    ui.previews.remember('/cache/64', 'blob:cache-64', 'image');
    assert(ui.revoked.length === 1 && ui.revoked[0] === 'blob:cache-1', 'cache did not retain recently previewed images');
    ui.window.fire('pagehide', { persisted: true });
    assert(ui.revoked.length === 1, 'back-forward cache revoked still-live files');
    ui.window.fire('pagehide', { persisted: false });
    assert(ui.revoked.length === 65 && new Set(ui.revoked).size === 65, 'leaving page leaked or double-revoked local files');
  });
  await check('failed uploads revoke their temporary URL without retaining a preview', async ui => {
    ui.get('image-input').files = [{ name: 'test.jpg', size: 3, slice: () => ({ arrayBuffer: async () => new Uint8Array([255,216,255]).buffer }) }];
    ui.get('image-input').fire('change'); await ui.idle();
    const begin = ui.socket.sent.find(frame => frame.get('action') === 'image_begin');
    ui.event({ type: 'image_error', id: begin.get('id'), text: 'Rejected' }); await ui.idle();
    assert(ui.revoked.includes(ui.blobs[0]) && !ui.prompt.value && ui.get('image-preview').hidden, 'failed upload retained image ownership');
  }, { images: true });
  for (const width of [1, 2, 7, 8192]) {
    const path = '/backend/my € image.png', source = 'prefix' + path + ' then ' + path + ' suffix ' + '/unrelated.png '.repeat(1000);
    let pending = '', output = '', references = 0, previous = '';
    for (let at = 0; at < source.length; at += width) {
      const result = imageReferences(pending + source.slice(at, at + width), [path], false, previous);
      output += result.parts.map(part => part.text).join('');
      references += result.parts.filter(part => part.path).length; pending = result.tail; previous = result.previous;
      assert(pending.length <= path.length, 'stream parser accumulated more than a candidate prefix');
      assert(output + pending === source.slice(0, Math.min(source.length, at + width)), 'incremental path parser lost visible text');
    }
    const result = imageReferences(pending, [path], true, previous);
    assert(output + result.parts.map(part => part.text).join('') === source && references === 1, 'stream parser changed text or matched unrelated paths');
    checks.push('bounded image path parsing with ' + width + '-character chunks');
  }
  await check('clicking a hover thumbnail opens an inset viewer and close releases only its own URL', async ui => {
    const { url } = await ui.upload(imagePath, 'picture.png', 'image/png');
    ui.previews.show(imagePath, { left: 10, top: 100, bottom: 120 });
    ui.get('image-preview').click();
    const pinned = ui.get('image-viewer-content').src;
    assert(ui.get('image-viewer').open && ui.get('image-preview').hidden, 'thumbnail did not become a modal viewer');
    assert(ui.get('image-viewer-title').textContent === 'picture.png' && pinned !== url, 'viewer did not pin the uploaded image');
    assert(ui.prompt.value === imagePath, 'opening the image changed the draft');
    ui.get('image-viewer-close').click();
    assert(!ui.get('image-viewer').open && ui.revoked.includes(pinned) && !ui.revoked.includes(url), 'close leaked its image or discarded the cached preview');
  }, { images: true });
  await check('the hover thumbnail stays available while crossing the gap to click it', async ui => {
    await ui.upload(imagePath);
    ui.previews.show(imagePath, { left: 10, top: 100, bottom: 120 });
    ui.prompt.fire('pointerleave'); ui.get('image-preview').fire('pointerenter'); ui.timeout(150);
    assert(!ui.get('image-preview').hidden, 'hover layer vanished while entering it');
    ui.get('image-preview').click(); assert(ui.get('image-viewer').open, 'retained thumbnail did not open');
  }, { images: true });
  await check('posted path keyboard activation opens the viewer and Escape restores focus', async ui => {
    await ui.upload(imagePath);
    ui.event({ type: 'delta', id: 'open-posted-image', role: 'user', text: imagePath });
    ui.event({ type: 'end', id: 'open-posted-image' });
    const reference = ui.get('messages').children.at(-1).children[0].children.find(child => child.dataset?.imagePath);
    reference.focus(); reference.fire('keydown', { key: 'Enter' });
    assert(ui.get('image-viewer').open && ui.document.activeElement === ui.get('image-viewer-close'), 'viewer did not take keyboard focus');
    const cancel = ui.get('image-viewer').fire('cancel');
    assert(cancel.defaultPrevented && !ui.get('image-viewer').open && ui.document.activeElement === reference, 'Escape did not restore focus');
  }, { images: true });
  await check('an uploading thumbnail can be inspected and copied after the upload is cancelled', async ui => {
    const file = { name: 'uploading.png', type: 'image/png', size: 8,
      slice: () => ({ arrayBuffer: async () => new Uint8Array([137,80,78,71,13,10,26,10]).buffer }) };
    ui.get('image-input').files = [file]; ui.get('image-input').fire('change'); await ui.idle();
    const image = ui.get('uploads').children[0].children[0], original = image.src;
    image.click(); const pinned = ui.get('image-viewer-content').src;
    const begin = ui.socket.sent.find(frame => frame.get('action') === 'image_begin');
    ui.event({ type: 'image_error', id: begin.get('id'), text: 'Cancelled' }); await ui.idle();
    assert(ui.revoked.includes(original) && !ui.revoked.includes(pinned) && ui.get('image-viewer').open, 'upload cancellation revoked the inspected image');
    assert(await ui.previews.viewer.copy() && ui.copiedImages[0] === file, 'cancelled upload could not be copied from its retained file');
    ui.get('image-viewer-close').click(); assert(ui.revoked.includes(pinned), 'viewer did not release its upload pin');
  }, { images: true });
  await check('PNG copy writes image pixels immediately in the click gesture without re-encoding', async ui => {
    const { file } = await ui.upload(imagePath, 'image.png', 'image/png');
    ui.previews.open(imagePath);
    const copied = ui.previews.viewer.copy();
    assert(ui.clipboardCalls.length === 1 && ui.clipboardCalls[0][0].data['image/png']?.then, 'clipboard write waited for preparation or used text instead of image data');
    assert(await copied && ui.copiedImages[0] === file && !ui.canvases.length, 'PNG copy re-encoded or replaced the original pixels');
    assert(ui.get('image-viewer-copy').dataset.copied === '1' && !ui.get('image-viewer-copy').disabled, 'copy feedback did not recover the control');
  }, { images: true });
  await check('JPEG copy converts to PNG and frees its temporary bitmap and URL', async ui => {
    const { url } = await ui.upload(imagePath);
    ui.previews.open(imagePath); const pinned = ui.get('image-viewer-content').src;
    assert(await ui.previews.viewer.copy(), 'JPEG image was not copied');
    assert(ui.copiedImages[0].type === 'image/png' && ui.canvases[0].drawn === ui.decoded[0], 'JPEG copy did not rasterize the original image');
    assert(ui.canvases[0].width === 0 && ui.canvases[0].height === 0, 'JPEG conversion retained its pixel allocation');
    assert(ui.revoked.includes(ui.decoded[0].src) && !ui.revoked.includes(url) && !ui.revoked.includes(pinned), 'JPEG conversion leaked a URL or revoked a live image');
  }, { images: true });
  await check('signature-validated PNG with missing file MIME retains the correct clipboard type', async ui => {
    const { file } = await ui.upload(imagePath, 'image.png', 'image/png');
    file.type = '';
    ui.previews.open(imagePath); assert(await ui.previews.viewer.copy(), 'PNG with missing metadata was not copied');
    assert(ui.copiedImages[0].type === 'image/png' && ui.copiedImages[0].parts[0] === file && !ui.canvases.length, 'PNG MIME repair materialized or converted the original file');
  }, { images: true });
  await check('rendered conversation images open and copy through the same viewer', async ui => {
    const image = ui.document.createElement('img');
    image.src = 'https://images.example/picture.jpg'; image.alt = 'Rendered picture';
    image.closest = selector => selector === '.message .body img' ? image : null;
    const click = ui.document.fire('click', { target: image });
    assert(click.defaultPrevented && ui.get('image-viewer').open && ui.get('image-viewer-content').src === image.src, 'rendered message image did not open');
    assert(await ui.previews.viewer.copy() && ui.copiedImages[0].type === 'image/png', 'rendered image could not be copied');
    assert(ui.decoded[0].crossOrigin === 'anonymous' && ui.decoded[0].src === image.src, 'image copy bypassed ordinary browser image permissions');
  });
  await check('missing image clipboard support gives a visible error while keeping the viewer usable', async ui => {
    await ui.upload(imagePath); ui.previews.open(imagePath);
    assert(!await ui.previews.viewer.copy() && ui.get('toast').textContent.includes('Image copying is unavailable'), 'missing clipboard support was silent');
    assert(ui.get('image-viewer').open && !ui.get('image-viewer-copy').disabled && !ui.copiedImages.length, 'unsupported clipboard damaged viewer state');
  }, { images: true, noImageClipboard: true });
  for (const failure of ['clipboardFailure', 'decodeFailure', 'noCanvas', 'canvasFailure', 'canvasNull']) {
    await check('failed image copy recovers controls and resources: ' + failure, async ui => {
      const { url } = await ui.upload(imagePath); ui.previews.open(imagePath);
      const pinned = ui.get('image-viewer-content').src;
      assert(!await ui.previews.viewer.copy(), 'image copy unexpectedly succeeded');
      await ui.idle();
      assert(ui.get('image-viewer').open && !ui.get('image-viewer-copy').disabled && !ui.copiedImages.length, 'copy failure left unusable controls or wrong clipboard data');
      assert(ui.get('toast').textContent.includes('Could not copy'), 'copy failure was not reported');
      assert(!ui.revoked.includes(url) && !ui.revoked.includes(pinned), 'copy failure revoked the live image');
      for (const decoded of ui.decoded) assert(ui.revoked.includes(decoded.src), 'copy failure leaked its temporary URL');
    }, { images: true, [failure]: true });
  }
  await check('switching viewer images during a pending copy cannot corrupt the new viewer', async ui => {
    await ui.upload(imagePath); ui.previews.open(imagePath);
    const copied = ui.previews.viewer.copy();
    assert(ui.clipboardCalls.length === 1 && ui.get('image-viewer-copy').disabled, 'copy was not dispatched before decoding');
    const temporary = ui.decoded[0].src;
    ui.previews.viewer.open({ url: 'https://images.example/new.png', name: 'New image' });
    assert(!ui.revoked.includes(temporary), 'switching images cancelled the original copy source');
    ui.finishDecode(); assert(await copied, 'pending copy did not complete');
    assert(ui.get('image-viewer-title').textContent === 'New image' && ui.get('image-viewer-copy').dataset.copied === '0' && !ui.get('image-viewer-copy').disabled, 'old copy completion changed the new viewer');
    assert(ui.revoked.includes(temporary), 'completed copy retained its conversion URL');
  }, { images: true, holdDecode: true });
  await check('an inspected image survives preview-cache eviction until its viewer closes', async ui => {
    const { url } = await ui.upload(imagePath, 'image.png', 'image/png'); ui.previews.open(imagePath);
    const pinned = ui.get('image-viewer-content').src;
    for (let i = 0; i < 64; ++i) ui.previews.remember('/evict/' + i, 'blob:evict-' + i, 'image');
    assert(ui.revoked.includes(url) && !ui.revoked.includes(pinned), 'cache eviction revoked the viewer pin');
    assert(await ui.previews.viewer.copy(), 'evicted image lost its retained pixel source');
    ui.previews.viewer.close(); assert(ui.revoked.includes(pinned), 'closing an evicted image leaked its viewer URL');
  }, { images: true });
  await check('reset and image-load failures close the modal and release its retained URL', async ui => {
    await ui.upload(imagePath); ui.previews.open(imagePath);
    const first = ui.get('image-viewer-content').src;
    ui.event({ type: 'reset' });
    assert(!ui.get('image-viewer').open && ui.revoked.includes(first), 'host reset retained the viewer');
    ui.previews.open(imagePath); const second = ui.get('image-viewer-content').src;
    ui.get('image-viewer-content').fire('error');
    assert(!ui.get('image-viewer').open && ui.revoked.includes(second) && ui.get('toast').textContent.includes('could not be loaded'), 'image failure retained a broken modal');
  }, { images: true });
  await check('only clicking the actual backdrop closes the viewer', async ui => {
    await ui.upload(imagePath); ui.previews.open(imagePath);
    ui.get('image-viewer').fire('click', { target: ui.get('image-viewer-content') });
    assert(ui.get('image-viewer').open, 'image inspection closed the viewer');
    ui.get('image-viewer').fire('click', { target: ui.get('image-viewer') });
    assert(!ui.get('image-viewer').open, 'backdrop click retained the viewer');
  }, { images: true });
  return checks;
}
