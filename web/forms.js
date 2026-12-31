import { MarkdownStream } from './markdown.js';

const validId = id => typeof id === 'string' && /^[A-Za-z0-9_-]{1,62}$/u.test(id);
const fieldTypes = new Set(['text', 'number', 'integer', 'boolean', 'select', 'multi']);
const actionKinds = new Set(['collect', 'decline', 'cancel', 'answer']);
const numberPattern = /^-?(?:0|[1-9]\d*)(?:\.\d+)?(?:[eE][+-]?\d+)?$/u;
const integerPattern = /^-?(?:0|[1-9]\d*)$/u;
const encoder = new TextEncoder();

function formSignature(form) {
  return JSON.stringify([form.source, form.message,
    [...form.fields.values()].map(({ field, kind, label, required, initial, options }) =>
      [field, kind, label, required, initial, options]),
    form.actions]);
}

export class FormPanel {
  constructor(document, send, focusPrompt, isReady) {
    this.document = document;
    this.send = send;
    this.focusPrompt = focusPrompt;
    this.isReady = isReady;
    this.requests = new Map();
    this.drafts = new Map();
    this.buttons = new Map();
    this.section = document.getElementById('requests');
    this.list = document.getElementById('request-list');
    this.panel = document.getElementById('request-form');
    this.message = document.getElementById('request-message');
    this.fields = document.getElementById('request-fields');
    this.actions = document.getElementById('request-actions');
    this.error = document.getElementById('request-error');
    document.getElementById('request-back').addEventListener('click', () => this.leave(true));
    this.panel.addEventListener('keydown', event => {
      if (event.isComposing) return;
      // Match the logical letter. Only use the physical C key to disambiguate
      // macOS Option+C (ç) from a layout with a separate ç key.
      if (event.altKey && !event.ctrlKey && !event.metaKey && !event.shiftKey &&
          (event.key.toLowerCase() === 'c' || (event.key === 'ç' && event.code === 'KeyC'))) {
        const cancel = this.active?.actions.find(action => action.kind === 'cancel');
        if (!cancel || !this.isReady()) return;
        event.preventDefault();
        event.stopPropagation();
        if (!event.repeat) this.choose(cancel);
        return;
      }
      if (event.key === 'Escape') {
        event.preventDefault();
        event.stopPropagation();
        this.leave(true);
        return;
      }
      if (['h', 'l', 'ArrowLeft', 'ArrowRight'].includes(event.key) &&
          !event.altKey && !event.ctrlKey && !event.metaKey && !event.shiftKey &&
          (event.target === this.message || this.actions.contains(event.target))) {
        const buttons = this.active?.actions.map(action => action.button).filter(button => !button.disabled) || [];
        if (buttons.length) {
          const index = buttons.indexOf(event.target);
          const next = index < 0 ? 0 : (index + (['h', 'ArrowLeft'].includes(event.key) ? buttons.length - 1 : 1)) % buttons.length;
          event.preventDefault();
          buttons[next].focus();
        }
        return;
      }
      if (this.actions.contains(event.target) && event.target.tagName === 'BUTTON') {
        if (event.key === 'Enter' || event.key === ' ') event.preventDefault();
        if (event.key === 'x' && !event.altKey && !event.ctrlKey && !event.metaKey && !event.shiftKey) {
          event.preventDefault();
          if (!event.repeat) event.target.click();
        }
        return;
      }
      const field = this.active?.fields.values().next().value;
      if (field?.saveButton && event.key === 'x' && !event.altKey && !event.ctrlKey &&
          !event.metaKey && !event.shiftKey && (event.target === field.saveButton ||
            (event.target === field.input && field.input.tagName !== 'TEXTAREA'))) {
        event.preventDefault();
        if (!event.repeat) field.saveButton.click();
        return;
      }
      if (field?.move && event.target === field.input && !event.altKey && !event.metaKey && !event.shiftKey) {
        const key = event.ctrlKey ? 'Ctrl+' + event.key.toLowerCase() : event.key;
        const editing = field.input.tagName === 'TEXTAREA';
        const prev = ['ArrowUp', 'Ctrl+p'].includes(key) || (!editing && ['ArrowLeft', 'h', 'p'].includes(key));
        const next = ['ArrowDown', 'Ctrl+n'].includes(key) || (!editing && ['ArrowRight', 'l', 'n'].includes(key));
        if (prev || next) {
          event.preventDefault();
          field.move(prev ? -1 : 1);
          return;
        }
      }
      if (event.key !== 'Enter') return;
      const answer = this.active?.actions.find(action => action.kind === 'answer');
      if (answer && !event.shiftKey && event.target === field?.input) {
        event.preventDefault();
        if (!event.repeat) this.choose(answer);
      }
    });
    document.addEventListener('keydown', event => {
      if (event.defaultPrevented || event.isComposing || event.repeat || !event.altKey ||
          event.ctrlKey || event.shiftKey || event.metaKey || event.key.toLowerCase() !== 'a' ||
          !this.isReady() || !this.hasRequests) return;
      const forms = [...this.requests.values()];
      const next = (forms.indexOf(this.active) + 1) % forms.length;
      event.preventDefault();
      this.show(forms[next]);
    });
  }

  get hasRequests() { return this.requests.size > 0; }

  finishReplay() {
    // The host has finished announcing its pending requests.
    this.drafts.clear();
  }

  reset({ preserveDrafts = false, captureDrafts = false } = {}) {
    this.leave(this.panel.contains(this.document.activeElement));
    if (!preserveDrafts) this.drafts.clear();
    if (captureDrafts) {
      for (const form of this.requests.values()) {
        const entries = [...form.fields];
        if (form.pending || (!form.restoredDraft && !entries.some(([, field]) => field.read))) continue;
        const fields = entries.map(([id, field]) => [id, field.initial, field.selection, field.writeIn]);
        this.drafts.set(form.id, {
          signature: form.signature, fields, answerEdited: form.answerEdited,
          savedPreset: form.savedPreset
        });
      }
    }
    this.staging = null;
    this.requests.clear();
    this.updateList();
  }

  leave(focus = false) {
    if (this.active) {
      for (const field of this.active.fields.values()) {
        field.initial = field.read();
        if (field.capture) field.writeIn = field.capture();
        field.errorText = field.error.textContent;
        const text = field.textarea;
        if (text) field.selection = [text.selectionStart, text.selectionEnd, text.selectionDirection];
      }
      this.active.errorText = this.error.textContent;
      if (this.fields.contains(this.error))
        this.panel.insertBefore(this.error, this.actions.closest('.request-footer'));
    }
    this.active = null;
    this.panel.inert = true;
    this.panel.hidden = true;
    this.panel.removeAttribute('aria-labelledby');
    this.updateList();
    if (focus) this.focusPrompt();
  }

  updateList() {
    this.section.hidden = !this.isReady() || !this.hasRequests;
    for (const [id, button] of this.buttons) {
      if (this.requests.has(id)) continue;
      if (this.document.activeElement === button) this.focusPrompt();
      button.remove();
      this.buttons.delete(id);
    }
    if (this.section.hidden) return;
    for (const form of this.requests.values()) {
      // The completed, available form now owns its restored field values.
      this.drafts.delete(form.id);
      let button = this.buttons.get(form.id);
      if (!button) {
        button = this.document.createElement('button');
        button.id = `request-label-${form.id}`;
        button.type = 'button';
        button.textContent = `${form.kind} · ${form.source}`;
        button.setAttribute('aria-controls', 'request-form');
        button.addEventListener('click', () => this.show(form));
        this.buttons.set(form.id, button);
        this.list.append(button);
      }
      button.setAttribute('aria-expanded', String(form === this.active));
    }
  }

  receive(event) {
    if (!validId(event.id)) return;
    if (event.type === 'form_draft_check') {
      if (!validId(event.check) || !this.isReady()) return;
      const form = this.requests.get(event.id);
      let state = 'unavailable';
      if (form?.kind === 'Question' && !form.pending) {
        const field = form.fields.values().next().value;
        const text = form === this.active ? field?.textarea?.value : field?.writeIn?.text ?? field?.initial;
        state = form.savedPreset != null || (form.answerEdited && text) ? 'draft' : 'untouched';
      }
      this.send('form_draft', { id: event.id, check: event.check, state });
      return;
    }
    if (event.type === 'form_begin') {
      if (typeof event.source !== 'string' || !event.source) return;
      this.staging = { id: event.id, source: event.source, message: '', bytes: 0, fields: new Map(), actions: [] };
      return;
    }
    if (event.type === 'form_dismiss') {
      this.drafts.delete(event.id);
      this.requests.delete(event.id);
      if (this.active?.id === event.id)
        this.leave(this.panel.contains(this.document.activeElement));
      else this.updateList();
      if (this.staging?.id === event.id) this.staging = null;
      return;
    }
    if (event.type === 'form_error') {
      const form = this.requests.get(event.id);
      if (!form) return;
      const field = form.fields.get(event.field);
      form.pending = false;
      if (form === this.active) {
        this.wait(false);
        const focused = this.panel.contains(this.document.activeElement);
        if (field) this.fieldError(field, event.text || '', focused);
        else {
          this.error.textContent = event.text || '';
          if (focused && form.kind === 'Question') this.focusRequest(form);
          this.revealRequestError();
        }
      } else if (field) field.errorText = event.text || '';
      else form.errorText = event.text || '';
      return;
    }
    const form = this.staging;
    if (form?.id !== event.id) return;
    switch (event.type) {
      case 'form_text':
        if (typeof event.text !== 'string' || (form.bytes += encoder.encode(event.text).length) > 128 * 1024)
          this.staging = null;
        else form.message += event.text;
        break;
      case 'form_field':
        if (!validId(event.field) || !fieldTypes.has(event.kind) ||
            form.fields.has(event.field) || form.fields.size >= 12)
          this.staging = null;
        else form.fields.set(event.field, { ...event, options: [] });
        break;
      case 'form_option': {
        const field = form.fields.get(event.field);
        if (!field || !['text', 'select', 'multi'].includes(field.kind) ||
            !validId(event.option) || field.options.length >= 32 ||
            field.options.some(option => option.id === event.option))
          this.staging = null;
        else field.options.push({ id: event.option, label: event.label });
        break;
      }
      case 'form_action':
        if (!validId(event.choice) || !actionKinds.has(event.kind) ||
            form.actions.some(action => action.id === event.choice) || form.actions.length >= 9)
          this.staging = null;
        else form.actions.push({ id: event.choice, label: event.label, kind: event.kind });
        break;
      case 'form_end':
        this.staging = null;
        if (form.actions.length && !this.requests.has(form.id)) {
          form.kind = form.actions.some(action => action.kind === 'answer')
            ? 'Question' : form.fields.size ? 'Form' : 'Approval';
          if ([...form.fields.values()].some(field => field.kind === 'text' && field.options.length) &&
              (form.kind !== 'Question' || form.fields.size !== 1)) return;
          form.signature = formSignature(form);
          const draft = this.drafts.get(form.id);
          if (draft && draft.signature === form.signature) {
            for (const [id, initial, selection, writeIn] of draft.fields)
              Object.assign(form.fields.get(id), { initial, selection, writeIn });
            form.answerEdited = draft.answerEdited;
            form.savedPreset = draft.savedPreset;
            form.restoredDraft = true;
          } else this.drafts.delete(form.id);
          this.requests.set(form.id, form);
          this.updateList();
          return true;
        }
        break;
    }
  }

  show(form) {
    if (!this.isReady() || this.requests.get(form.id) !== form) return;
    if (this.active !== form) this.leave();
    else {
      if (!this.panel.contains(this.document.activeElement)) {
        this.focusRequest(form);
      }
      return;
    }
    this.active = form;
    this.panel.setAttribute('aria-labelledby', this.buttons.get(form.id).id);
    const answer = form.kind === 'Question';
    this.panel.classList.toggle('request-question', answer);
    this.message.replaceChildren();
    if (answer) {
      const markdown = new MarkdownStream(this.message);
      markdown.write(form.message);
      markdown.end();
    } else this.message.textContent = form.message;
    this.error.textContent = form.errorText || '';
    this.fields.replaceChildren();
    this.actions.replaceChildren();
    for (const field of form.fields.values()) this.renderField(field);
    for (const action of form.actions) {
      const button = this.document.createElement('button');
      button.type = 'button';
      button.textContent = action.label;
      const cancel = action.kind === 'cancel';
      button.title = cancel ? 'Alt+C to cancel or x when focused' : 'Press x when focused';
      button.setAttribute('aria-keyshortcuts', cancel ? 'x Alt+C' : 'x');
      button.className = action.kind === 'collect' || action.kind === 'answer' ? 'request-primary' : '';
      button.addEventListener('click', () => this.choose(action));
      action.button = button;
      this.actions.append(button);
    }
    this.wait(!!form.pending);
    this.panel.hidden = false;
    this.panel.inert = false;
    this.panel.scrollTop = 0;
    this.updateList();
    this.focusRequest(form);
    this.revealRequestError();
  }

  revealRequestError() {
    if (!this.error.textContent) return;
    const field = this.active.fields.values().next().value;
    const row = field?.input.closest('.answer-choice');
    if (row) row.closest('fieldset').insertBefore(this.error, row);
    this.reveal(row || this.error, this.error);
  }

  focusRequest(form) {
    const field = form.kind === 'Question' && !form.pending ? form.fields.values().next().value : null;
    if (field) this.focusField(field, { preventScroll: true });
    else this.message.focus({ preventScroll: true });
  }

  focusField(field, options) {
    const row = field.input.closest('.answer-choice');
    if (!row) {
      field.input.focus(options);
      return;
    }
    field.input.focus({ preventScroll: true });
    // Keep a rejection and its answer together. For a taller label reveal
    // the error and the start of the answer without moving the conversation.
    this.reveal(row, field.error.textContent ? field.error : row);
  }

  reveal(last, first = last) {
    const bounds = first.getBoundingClientRect();
    const panel = this.panel.getBoundingClientRect();
    const bottom = first === last ? bounds.bottom : Math.max(bounds.bottom, last.getBoundingClientRect().bottom);
    if (bounds.top < panel.top || bottom - bounds.top > panel.height)
      this.panel.scrollTop += bounds.top - panel.top;
    else if (bottom > panel.bottom)
      this.panel.scrollTop += bottom - panel.bottom;
  }

  renderAnswerChoices(field, element, error) {
    const form = this.active;
    const labels = field.options.map(option => option.label);
    const other = labels.length;
    const text = this.document.createElement('textarea');
    field.textarea = text;
    text.rows = 2;
    text.placeholder = 'Other…';
    text.setAttribute('aria-label', 'Other answer');
    text.setAttribute('aria-describedby', error.id);
    const initial = field.initial ? labels.indexOf(field.initial) : 0;
    let index = field.writeIn?.index ?? (initial < 0 ? other : initial);
    text.value = field.writeIn?.text ?? (initial < 0 ? field.initial : '');
    const save = this.document.createElement('button');
    save.type = 'button';
    save.className = 'preset-draft';
    save.setAttribute('aria-keyshortcuts', 'x');
    const choices = [...labels, null].map((label, i) => {
      const row = this.document.createElement(i === other ? 'div' : 'label');
      row.className = 'answer-choice';
      const radio = this.document.createElement('input');
      radio.type = 'radio';
      radio.name = 'answer-' + field.field;
      radio.setAttribute('aria-describedby', error.id);
      radio.addEventListener('click', () => select(i));
      row.append(radio);
      if (i === other) {
        radio.setAttribute('aria-label', 'Other answer');
        row.append(text);
      } else row.append(this.document.createTextNode(label));
      element.append(row);
      return { radio, row };
    });
    element.append(save);
    const changed = () => {
      this.error.textContent = '';
      this.fieldError(field, '');
    };
    const select = (i, focus = true) => {
      if (index !== i) changed();
      index = i;
      choices.forEach(({ radio }, at) => { radio.checked = at === i; });
      text.tabIndex = i === other ? 0 : -1;
      choices[other].radio.tabIndex = i === other ? -1 : 0;
      field.input = i === other ? text : choices[i].radio;
      updateSaved();
      if (focus) this.focusRequest(form);
    };
    const updateSaved = () => {
      choices.forEach(({ row, radio }, at) => {
        const saved = at === form.savedPreset;
        row.classList.toggle('answer-saved', saved);
        if (saved) radio.setAttribute('aria-description', 'Saved draft');
        else radio.removeAttribute('aria-description');
      });
      save.hidden = index === other;
      save.textContent = form.savedPreset === index ? 'Clear saved preset' : 'Save preset draft';
    };
    field.saveButton = save;
    save.addEventListener('click', () => {
      if (form !== this.active || form.pending || index === other) return;
      form.savedPreset = form.savedPreset === index ? undefined : index;
      updateSaved();
      this.focusRequest(form);
    });
    text.addEventListener('focus', () => { if (index !== other) select(other, false); });
    this.trackAnswerEdits(text, form, changed);
    field.move = step => select((index + step + choices.length) % choices.length);
    field.read = () => index === other ? text.value : labels[index];
    field.capture = () => ({ index, text: text.value });
    select(index, false);
  }

  trackAnswerEdits(input, form, changed) {
    let previous = input.value;
    input.addEventListener('input', () => {
      if (input.value !== previous) form.answerEdited = true;
      previous = input.value;
      changed();
    });
  }

  renderField(field) {
    const multi = field.kind === 'multi', select = field.kind === 'select' || field.kind === 'boolean';
    const presets = field.kind === 'text' && field.options.length && this.active.kind === 'Question';
    const element = this.document.createElement(multi || presets ? 'fieldset' : 'div');
    const label = this.document.createElement(multi || presets ? 'legend' : 'label');
    const error = this.document.createElement('p');
    const id = `request-field-${field.field}`;
    label.textContent = field.required === '1' ? `${field.label} (required)` : field.label;
    error.id = `${id}-error`;
    error.className = 'request-field-error';
    error.setAttribute('role', 'status');
    field.error = error;
    if (presets) {
      element.append(label);
      this.renderAnswerChoices(field, element, error);
    } else if (multi) {
      const initial = new Set((field.initial || '').split('\n'));
      element.append(label);
      const choices = field.options.map(option => {
        const row = this.document.createElement('label'), checkbox = this.document.createElement('input');
        checkbox.type = 'checkbox';
        checkbox.value = option.id;
        checkbox.checked = initial.has(option.id);
        checkbox.setAttribute('aria-describedby', error.id);
        checkbox.addEventListener('change', () => this.fieldError(field, ''));
        row.append(checkbox, this.document.createTextNode(option.label));
        element.append(row);
        return checkbox;
      });
      field.input = choices[0] || element;
      field.read = () => choices.filter(choice => choice.checked).map(choice => choice.value).join('\n');
    } else {
      const input = this.document.createElement(select ? 'select' : field.kind === 'text' ? 'textarea' : 'input');
      input.id = id;
      label.htmlFor = id;
      input.setAttribute('aria-describedby', error.id);
      if (field.required === '1') input.setAttribute('aria-required', 'true');
      if (select) {
        const options = field.kind === 'boolean' ? [{ id: 'true', label: 'True' }, { id: 'false', label: 'False' }] : field.options;
        for (const option of [{ id: '', label: 'Select…' }, ...options]) {
          const entry = this.document.createElement('option');
          entry.value = option.id;
          entry.textContent = option.label;
          input.append(entry);
        }
      } else if (field.kind !== 'text') input.inputMode = 'decimal';
      else {
        field.textarea = input;
        input.rows = this.active.kind === 'Question' ? 2 : 3;
      }
      input.value = field.initial || '';
      const changed = () => this.fieldError(field, '');
      if (this.active.kind === 'Question') this.trackAnswerEdits(input, this.active, changed);
      else input.addEventListener('input', changed);
      element.append(label, input);
      field.input = input;
      field.read = () => input.value;
    }
    if (field.selection && field.textarea) field.textarea.setSelectionRange(...field.selection);
    element.append(error);
    this.fields.append(element);
    if (field.errorText) this.fieldError(field, field.errorText);
  }

  fieldError(field, message, focus = false) {
    const row = message && field.input.closest('.answer-choice');
    if (row) row.closest('fieldset').insertBefore(field.error, row);
    field.error.textContent = message;
    field.input.setAttribute('aria-invalid', String(!!message));
    if (focus) this.focusField(field);
  }

  wait(pending) {
    this.active.pending = pending;
    const focused = this.document.activeElement;
    if (pending && (this.fields.contains(focused) || this.actions.contains(focused)))
      this.message.focus({ preventScroll: true });
    for (const action of this.active.actions) action.button.disabled = pending;
    this.fields.inert = pending;
  }

  choose(action) {
    const form = this.active;
    if (!form || form.pending || !form.actions.includes(action)) return;
    const payload = { id: form.id, choice: action.id };
    this.error.textContent = '';
    if (action.kind === 'collect' || action.kind === 'answer') {
      let firstError = null;
      for (const [key, field] of form.fields) {
        const value = field.read();
        let error = '';
        if (field.required === '1' && !value) error = 'A value is required.';
        else if (encoder.encode(value).length > 4096) error = 'The value is too long.';
        else if (value && field.kind === 'number' && !numberPattern.test(value)) error = 'Enter a number.';
        else if (value && field.kind === 'integer' && !integerPattern.test(value)) error = 'Enter a whole number.';
        this.fieldError(field, error);
        if (error) firstError ||= field;
        if (value) payload[`f_${key}`] = value;
      }
      if (firstError) { this.focusField(firstError); return; }
    }
    if (this.send('form_result', payload)) this.wait(true);
  }
}
