/* x90 documentation - single-page renderer for docs/data/docs.js (window.X90_DOCS).
   No dependencies: Markdown, syntax highlighting, search, byte decoding and the opcode map are all here. */
(function () {
  'use strict';

  var D = window.X90_DOCS;
  var $ = function (s, r) { return (r || document).querySelector(s); };
  var $$ = function (s, r) { return Array.prototype.slice.call((r || document).querySelectorAll(s)); };
  var content = $('#content'), nav = $('#nav'), toc = $('#toc');

  if (!D) {
    content.innerHTML = '<h1>Documentation data missing</h1><p>data/docs.js did not load. Run <code>python docs/build.py</code>.</p>';
    return;
  }

  var HOOKS = D.hooks.entries, OPS = D.opcodes.entries, PAGES = D.pages, CONDS = D.opcodes.conditions || [];
  var REPO = 'https://github.com/Unblonded/x90';

  // ------------------------------------------------------------------ helpers
  function esc(s) {
    return String(s == null ? '' : s).replace(/[&<>"']/g, function (c) {
      return { '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c];
    });
  }
  function slug(s) {
    s = String(s).toLowerCase().replace(/<t>/g, '-t').replace(/c\+\+/g, 'cpp');
    s = s.replace(/[^a-z0-9]+/g, '-').replace(/^-+|-+$/g, '');
    return s || 'x';
  }
  var ROUTE = { hooks: 'hooks', opcodes: 'opcodes', pages: 'page' };
  function href(kind, id, sec) { return '#/' + ROUTE[kind] + '/' + id + (sec ? '/' + sec : ''); }
  function resolve(name) {
    var k = String(name).toLowerCase();
    return D.links[k] || D.links[slug(name)] || null;
  }
  var byId = { hooks: {}, opcodes: {}, pages: {} };
  HOOKS.forEach(function (e) { byId.hooks[e.id] = e; });
  OPS.forEach(function (e) { byId.opcodes[e.id] = e; });
  PAGES.forEach(function (e) { byId.pages[e.id] = e; });
  function titleOf(kind, id) {
    var e = byId[kind][id];
    return e ? (e.title || e.mnemonic) : id;
  }
  function isMono(kind, e) { return kind === 'opcodes' && !e.topic; }
  function words(s) { return String(s || '').split(/\s+/).filter(Boolean); }

  var COPY_SVG = '<svg viewBox="0 0 24 24" aria-hidden="true"><rect x="9" y="9" width="11" height="11" rx="2"/><path d="M5 15V5a2 2 0 0 1 2-2h10"/></svg>';
  var CHEV = '<svg class="chev" viewBox="0 0 24 24" aria-hidden="true"><path d="m9 6 6 6-6 6"/></svg>';

  function copyText(text, el) {
    function done() {
      if (!el) return;
      el.classList.add('done');
      setTimeout(function () { el.classList.remove('done'); }, 1100);
    }
    if (navigator.clipboard && window.isSecureContext) {
      navigator.clipboard.writeText(text).then(done, fallback);
    } else fallback();
    function fallback() {
      var t = document.createElement('textarea');
      t.value = text; t.style.position = 'fixed'; t.style.opacity = '0';
      document.body.appendChild(t); t.select();
      try { document.execCommand('copy'); done(); } catch (e) {}
      document.body.removeChild(t);
    }
  }

  // ------------------------------------------------------------------ highlighting
  var CPP_KW = set('alignas alignof auto break case catch class const constexpr consteval const_cast continue default delete do else enum explicit export extern false for friend goto if inline mutable namespace new noexcept nullptr operator private protected public reinterpret_cast return sizeof static static_assert static_cast struct switch template this thread_local throw true try typedef typeid typename union using virtual volatile while');
  var CPP_TYPES = set('void bool char wchar_t char8_t char16_t char32_t short int long float double signed unsigned size_t ptrdiff_t intptr_t uintptr_t int8_t int16_t int32_t int64_t uint8_t uint16_t uint32_t uint64_t BYTE WORD DWORD QWORD HMODULE HANDLE LPVOID std string vector atomic Context Ref Xmm');
  var CPP_API = set('HOOK ctx Mem Read Write Ptr Module Aob Rel32 Print Watch Fn Original OnRun OnEnable OnDisable Keep Skip Return Arg Checkbox SliderInt SliderFloat InputInt InputFloat Combo ColorEdit Button Text Header Separator KeyDown KeyPressed Running Sleep memhook xmm rflags rax rbx rcx rdx rsi rdi rbp rsp r8 r9 r10 r11 r12 r13 r14 r15 rip eax ebx ecx edx esi edi ebp esp al bl cl dl ax bx cx dx');
  function set(s) { var o = Object.create(null); words(s).forEach(function (w) { o[w] = 1; }); return o; }

  var CPP_RE = /(\/\/[^\n]*|\/\*[\s\S]*?\*\/)|("(?:[^"\\\n]|\\.)*"|'(?:[^'\\\n]|\\.)*')|(^[ \t]*#[^\n]*)|\b(0[xX][0-9a-fA-F']+[uUlL]*|\d[\d']*(?:\.\d+)?(?:[eE][+-]?\d+)?[fFuUlL]*)\b|([A-Za-z_]\w*)(?=(\s*\()?)/gm;
  function hlCpp(code) {
    var out = '', last = 0, m;
    CPP_RE.lastIndex = 0;
    while ((m = CPP_RE.exec(code))) {
      out += esc(code.slice(last, m.index));
      var t = m[0], cls = '';
      if (m[1]) cls = 't-com';
      else if (m[2]) cls = 't-str';
      else if (m[3]) {
        // #include "x": colour the string part separately
        out += t.replace(/^(\s*#\s*\w+)([\s\S]*)$/, function (_, a, b) {
          return '<span class="t-pp">' + esc(a) + '</span>' + (b ? '<span class="t-str">' + esc(b) + '</span>' : '');
        });
        last = CPP_RE.lastIndex; continue;
      }
      else if (m[4]) cls = 't-num';
      else if (m[5]) {
        if (CPP_KW[t]) cls = 't-kw';
        else if (CPP_TYPES[t]) cls = 't-type';
        else if (CPP_API[t]) cls = 't-api';
        else if (m[6]) cls = 't-fn';
      }
      out += cls ? '<span class="' + cls + '">' + esc(t) + '</span>' : esc(t);
      last = CPP_RE.lastIndex;
      if (t === '') CPP_RE.lastIndex++;
    }
    return out + esc(code.slice(last));
  }

  // Every mnemonic the reference knows, so asm highlighting can tell "and" the instruction from "and" the word.
  var MN = Object.create(null);
  (function () {
    function add(w) { w = String(w).toLowerCase().trim(); if (/^[a-z][a-z0-9]*$/.test(w)) MN[w] = 1; }
    OPS.forEach(function (e) {
      if (e.topic) return;
      e.mnemonic.split(/[\/,()\s]+/).forEach(add);
      words(e.aliases).forEach(add);
      (e.zydis || []).forEach(add);
      (e.forms || []).forEach(function (f) { add(String(f.asm).split(' ')[0]); });
    });
    CONDS.forEach(function (c) {
      [c.name].concat(words(c.aliases)).forEach(function (n) { add('j' + n); add('set' + n); add('cmov' + n); });
    });
    words('rep repe repz repne repnz lock movabs nop ret call jmp int3').forEach(add);
  })();
  var REG_RE = /^(r[a-d]x|r[sd]i|r[sb]p|r(?:8|9|1[0-5])[dwb]?|e[a-d]x|e[sd]i|e[sb]p|[a-d][xlh]|[sd]il?|[sb]pl?|[xyz]mm\d{1,2}|rip|eip|rflags|eflags|[cdefgs]s|cr\d|dr\d|st\d?|mm\d)$/;
  var ASM_RE = /(\n)|(;|->|=>|\|)|("[^"\n]*")|(\/\/[^\n]*)|(\/[0-7r]\b|\+r[bwdo]?\b|\+i\b|\b(?:ib|iw|id|io|cb|cw|cd|cp|rel8|rel32|imm8|imm16|imm32|imm64|m8|m16|m32|m64|m128|r\/m(?:8|16|32|64)|moffs64)\b)|\b([0-9A-F]{2})\b|\b(0x[0-9a-fA-F]+|\d+)\b|\b(byte|word|dword|qword|xmmword|ymmword|tbyte|ptr)\b|\b([a-z][a-z0-9]*)\b/g;
  function hlAsm(code) {
    var out = '', last = 0, m, start = true;
    ASM_RE.lastIndex = 0;
    while ((m = ASM_RE.exec(code))) {
      out += esc(code.slice(last, m.index));
      var t = m[0], cls = '';
      if (m[1] || m[2]) { start = true; }
      else if (m[3]) cls = 't-str';
      else if (m[4]) cls = 't-com';
      else if (m[5]) cls = 't-pp';
      else if (m[6] || m[7]) cls = 't-num';
      else if (m[8]) { cls = 't-sz'; start = false; }
      else if (m[9]) {
        if (REG_RE.test(t)) cls = 't-reg';
        else if (start && MN[t]) cls = 't-mn';
        start = false;
      }
      out += cls ? '<span class="' + cls + '">' + esc(t) + '</span>' : esc(t);
      last = ASM_RE.lastIndex;
    }
    return out + esc(code.slice(last));
  }

  var LANGS = { cpp: 'C++', 'c++': 'C++', c: 'C', cxx: 'C++', h: 'C++', asm: 'asm', nasm: 'asm', x86: 'asm' };
  function codeblock(code, lang, ctx) {
    lang = (lang || '').toLowerCase();
    var kind = LANGS[lang] ? (LANGS[lang] === 'asm' ? 'asm' : 'cpp') : (lang === 'text' || lang === '' ? (ctx && ctx.text) || 'plain' : 'plain');
    var body = kind === 'cpp' ? hlCpp(code) : kind === 'asm' ? hlAsm(code) : esc(code);
    var label = kind === 'cpp' ? 'C++' : kind === 'asm' ? 'x86-64' : (lang && lang !== 'text' ? lang : '');
    return '<div class="codeblock">' + (label ? '<span class="lang">' + esc(label) + '</span>' : '') +
      '<button class="copy" aria-label="Copy code" title="Copy">' + COPY_SVG + '</button>' +
      '<pre><code>' + body + '</code></pre></div>';
  }

  // ------------------------------------------------------------------ Markdown
  function xref(target, label) {
    var r = resolve(target);
    var lab = label ? inline(label, true) : esc(target);
    if (!r) return '<span class="xref missing" title="Unknown entry">' + lab + '</span>';
    return '<a class="xref" href="' + href(r.kind, r.id) + '">' + lab + '</a>';
  }
  function safeUrl(u) {
    return /^(https?:|#|\.{0,2}\/|[\w-]+\.(html|json|md)$)/i.test(u) ? u : '#';
  }
  function inline(s, noRefs) {
    var keep = [];
    function hold(h) { return '\u0001' + (keep.push(h) - 1) + '\u0002'; }
    if (!noRefs) s = s.replace(/\[\[([^\]|]+)(?:\|([^\]]+))?\]\]/g, function (m, t, l) { return hold(xref(t, l)); });
    s = s.replace(/(`+)([\s\S]*?[^`])\1(?!`)/g, function (m, f, c) { return hold('<code>' + esc(c.trim()) + '</code>'); });
    s = esc(s);
    s = s.replace(/\[([^\]]+)\]\(([^)\s]+)\)/g, function (m, t, u) {
      u = u.replace(/&amp;/g, '&');
      var ext = /^https?:/i.test(u);
      return '<a href="' + esc(safeUrl(u)) + '"' + (ext ? ' target="_blank" rel="noopener"' : '') + '>' + t + '</a>';
    });
    s = s.replace(/\*\*([^*]+?)\*\*/g, '<strong>$1</strong>');
    s = s.replace(/(^|[^\w*])\*(?!\s)([^*\n]+?)\*(?!\w)/g, '$1<em>$2</em>');
    s = s.replace(/&lt;kbd&gt;([\s\S]*?)&lt;\/kbd&gt;/g, '<kbd>$1</kbd>');
    s = s.replace(/&lt;br\s*\/?&gt;/g, '<br>');
    return s.replace(/\u0001(\d+)\u0002/g, function (m, i) { return keep[+i]; });
  }

  var LIST_RE = /^(\s*)([-*+]|\d+[.)])\s+(.*)$/;
  function indentOf(l) { return l.match(/^\s*/)[0].replace(/\t/g, '    ').length; }
  function isTableSep(l) { return /^\s*\|?\s*:?-{2,}:?\s*(\|\s*:?-{2,}:?\s*)*\|?\s*$/.test(l || ''); }
  function isBlockStart(l, next) {
    return /^\s*```/.test(l) || /^#{1,6}\s/.test(l) || LIST_RE.test(l) || /^\s*>/.test(l) ||
      /^\s*(-{3,}|\*{3,})\s*$/.test(l) || (/^\s*\|/.test(l) && isTableSep(next));
  }
  function cells(l) {
    return l.trim().replace(/^\|/, '').replace(/\|\s*$/, '').split(/(?<!\\)\|/).map(function (c) { return c.trim().replace(/\\\|/g, '|'); });
  }

  // ctx: { ids: {} used heading ids, heads: [] collected headings, text: default language for ```text }
  function md(src, ctx) {
    ctx = ctx || { ids: {}, heads: [] };
    var lines = String(src || '').replace(/\r/g, '').split('\n'), i = 0, n = lines.length, out = [];
    while (i < n) {
      var l = lines[i];
      if (!l.trim()) { i++; continue; }
      var f = l.match(/^\s*```\s*([\w+-]*)/);
      if (f) {
        var ind = indentOf(l), code = [];
        i++;
        while (i < n && !/^\s*```\s*$/.test(lines[i])) { code.push(lines[i].slice(Math.min(ind, indentOf(lines[i])))); i++; }
        i++;
        out.push(codeblock(code.join('\n'), f[1], ctx));
        continue;
      }
      var h = l.match(/^(#{1,6})\s+(.*?)\s*#*$/);
      if (h) {
        out.push(heading(Math.max(2, Math.min(4, h[1].length)), h[2], ctx));
        i++; continue;
      }
      if (/^\s*(-{3,}|\*{3,})\s*$/.test(l)) { out.push('<hr>'); i++; continue; }
      if (/^\s*\|/.test(l) && isTableSep(lines[i + 1])) {
        var head = cells(l), aligns = cells(lines[i + 1]).map(function (c) {
          return /^:-+:$/.test(c) ? 'center' : /-:$/.test(c) ? 'right' : '';
        });
        i += 2;
        var rows = [];
        while (i < n && /^\s*\|/.test(lines[i])) { rows.push(cells(lines[i])); i++; }
        var t = '<div class="md-table"><table class="md"><thead><tr>' + head.map(function (c, k) {
          return '<th' + (aligns[k] ? ' style="text-align:' + aligns[k] + '"' : '') + '>' + inline(c) + '</th>';
        }).join('') + '</tr></thead><tbody>' + rows.map(function (r) {
          return '<tr>' + head.map(function (_, k) {
            return '<td' + (aligns[k] ? ' style="text-align:' + aligns[k] + '"' : '') + '>' + inline(r[k] || '') + '</td>';
          }).join('') + '</tr>';
        }).join('') + '</tbody></table></div>';
        out.push(t);
        continue;
      }
      if (/^\s*>/.test(l)) {
        var q = [];
        while (i < n && /^\s*>/.test(lines[i])) { q.push(lines[i].replace(/^\s*>\s?/, '')); i++; }
        var kind = '', first = q[0] || '';
        var mm = first.match(/^\*\*(Note|Tip|Warning|Important)[:.]?\*\*:?\s*/i);
        if (mm) { kind = /tip/i.test(mm[1]) ? 'tip' : 'note'; q[0] = first.slice(mm[0].length); }
        out.push('<div class="callout ' + kind + '">' + (mm ? '<div class="ct">' + esc(mm[1]) + '</div>' : '') + md(q.join('\n'), sub(ctx)) + '</div>');
        continue;
      }
      if (LIST_RE.test(l)) {
        var r = list(lines, i, ctx);
        out.push(r[0]); i = r[1];
        continue;
      }
      var p = [l.trim()];
      i++;
      while (i < n && lines[i].trim() && !isBlockStart(lines[i], lines[i + 1])) { p.push(lines[i].trim()); i++; }
      out.push('<p>' + inline(p.join('\n')).replace(/\n/g, ' ') + '</p>');
    }
    return out.join('\n');
  }
  function sub(ctx) { return { ids: ctx.ids, heads: [], text: ctx.text }; }
  function list(lines, i, ctx) {
    var n = lines.length, first = lines[i].match(LIST_RE);
    var base = indentOf(lines[i]), ordered = /\d/.test(first[2]), start = ordered ? parseInt(first[2], 10) : 1;
    var items = [], cur = null, cind = 0;
    while (i < n) {
      var l = lines[i], m = l.match(LIST_RE), ind = indentOf(l);
      if (m && ind <= base + 1 && ind >= base) {
        cur = [m[3]]; items.push(cur); cind = ind + m[2].length + 1; i++; continue;
      }
      if (!l.trim()) {
        var j = i + 1;
        while (j < n && !lines[j].trim()) j++;
        if (j < n && (indentOf(lines[j]) > base || (LIST_RE.test(lines[j]) && indentOf(lines[j]) === base &&
            /\d/.test(lines[j].match(LIST_RE)[2]) === ordered))) { cur.push(''); i++; continue; }
        break;
      }
      if (ind > base) { cur.push(l.replace(/\t/g, '    ').slice(Math.min(ind, cind))); i++; continue; }
      if (!isBlockStart(l, lines[i + 1])) { cur.push(l.trim()); i++; continue; }
      break;
    }
    var tag = ordered ? 'ol' : 'ul';
    var html = '<' + tag + (ordered && start !== 1 ? ' start="' + start + '"' : '') + '>' + items.map(function (it) {
      var h = md(it.join('\n'), sub(ctx));
      if (it.indexOf('') < 0) h = h.replace(/^<p>([\s\S]*?)<\/p>/, '$1');
      return '<li>' + h + '</li>';
    }).join('') + '</' + tag + '>';
    return [html, i];
  }
  function heading(level, text, ctx) {
    var id = slug(text.replace(/`/g, '')), k = 2;
    while (ctx.ids[id]) id = slug(text) + '-' + (k++);
    ctx.ids[id] = 1;
    ctx.heads.push({ level: level, id: id, text: text.replace(/`/g, '').replace(/\[\[([^\]|]+)(?:\|([^\]]+))?\]\]/g, function (m, a, b) { return b || a; }) });
    var a = state.base ? '<a class="anchor" href="' + state.base + '/' + id + '" aria-label="Link to this section">#</a>' : '';
    return '<h' + level + ' id="' + id + '">' + inline(text) + a + '</h' + level + '>';
  }

  // ------------------------------------------------------------------ x86 byte decoding
  var REG64 = ['rax', 'rcx', 'rdx', 'rbx', 'rsp', 'rbp', 'rsi', 'rdi', 'r8', 'r9', 'r10', 'r11', 'r12', 'r13', 'r14', 'r15'];
  var REG32 = ['eax', 'ecx', 'edx', 'ebx', 'esp', 'ebp', 'esi', 'edi', 'r8d', 'r9d', 'r10d', 'r11d', 'r12d', 'r13d', 'r14d', 'r15d'];
  var ROLE = { p: 'prefix', r: 'rex', v: 'vex', o: 'op', m: 'modrm', s: 'sib', d: 'disp', i: 'imm' };
  var ROLE_NAME = { prefix: 'Prefix', rex: 'REX', vex: 'VEX', op: 'Opcode', modrm: 'ModRM', sib: 'SIB', disp: 'Displacement', imm: 'Immediate' };
  var PREFIX = {
    '66': 'Operand-size override: 16-bit operands, or selects the 66 form of an SSE instruction (packed double / integer).',
    '67': 'Address-size override: 32-bit addressing.',
    'F0': 'LOCK: makes the read-modify-write atomic.',
    'F2': 'REPNE, or selects the F2 form of an SSE instruction (scalar double, ...sd).',
    'F3': 'REP / REPE, or selects the F3 form of an SSE instruction (scalar single, ...ss).',
    '2E': 'CS segment override (ignored in 64-bit; also a "branch not taken" hint).',
    '3E': 'DS segment override (ignored in 64-bit; also a "branch taken" hint and the CET notrack prefix).',
    '26': 'ES segment override (ignored in 64-bit).',
    '36': 'SS segment override (ignored in 64-bit).',
    '64': 'FS segment override: fs:[...] (thread data on Linux).',
    '65': 'GS segment override: gs:[...] (the TEB on Windows x64).'
  };
  function bits(v, n) { var s = v.toString(2); while (s.length < n) s = '0' + s; return s; }
  function hexs(v) { return (v < 0 ? '-0x' + (-v).toString(16).toUpperCase() : '0x' + v.toString(16).toUpperCase()); }
  function le(bytes, signed) {
    var v = 0n;
    for (var k = bytes.length - 1; k >= 0; k--) v = (v << 8n) | BigInt(parseInt(bytes[k], 16));
    if (signed) { var w = BigInt(bytes.length * 8); if (v >> (w - 1n)) v -= 1n << w; }
    return v;
  }
  function bigHex(v) { return v < 0n ? '-0x' + (-v).toString(16).toUpperCase() : '0x' + v.toString(16).toUpperCase(); }

  // Split "48 8B 05 ..." by its layout ("romdddd") into labelled groups with an explanation each.
  function breakdown(bytesStr, layout) {
    var b = words(bytesStr).map(function (x) { return x.toUpperCase(); });
    if (!layout || layout.length !== b.length) return null;
    var rows = [], rex = { w: 0, r: 0, x: 0, b: 0 }, mod = -1, rm = -1, k = 0;
    while (k < b.length) {
      var c = layout[k], j = k + 1;
      if (c === 'o' || c === 'd' || c === 'i' || c === 'v') while (j < b.length && layout[j] === c) j++;
      var g = b.slice(k, j), v = parseInt(g[0], 16), role = ROLE[c] || 'op', text = '';
      if (c === 'p') text = PREFIX[g[0]] || 'Prefix.';
      else if (c === 'r') {
        rex = { w: (v >> 3) & 1, r: (v >> 2) & 1, x: (v >> 1) & 1, b: v & 1 };
        text = '0100 W R X B = 0100 ' + bits(v & 15, 4) + ': W=' + rex.w + (rex.w ? ' (64-bit operand)' : '') +
          ', R=' + rex.r + (rex.r ? ' (ModRM.reg + 8)' : '') + ', X=' + rex.x + (rex.x ? ' (SIB.index + 8)' : '') +
          ', B=' + rex.b + (rex.b ? ' (ModRM.rm / SIB.base + 8)' : '') + '.';
      } else if (c === 'v') {
        var pp = ['none', '66', 'F3', 'F2'];
        if (g[0] === 'C5' && g[1]) {
          var x1 = parseInt(g[1], 16);
          rex.r = (~x1 >> 7) & 1;
          text = '2-byte VEX. R=' + rex.r + ', vvvv=' + (~(x1 >> 3) & 15) + ' (extra source register), L=' + ((x1 >> 2) & 1) +
            ' (' + ((x1 >> 2) & 1 ? '256-bit ymm' : '128-bit xmm') + '), implied prefix ' + pp[x1 & 3] + ', map 0F.';
        } else if (g[0] === 'C4' && g[2]) {
          var y1 = parseInt(g[1], 16), y2 = parseInt(g[2], 16);
          rex.r = (~y1 >> 7) & 1; rex.x = (~y1 >> 6) & 1; rex.b = (~y1 >> 5) & 1; rex.w = (y2 >> 7) & 1;
          text = '3-byte VEX. R X B = ' + rex.r + ' ' + rex.x + ' ' + rex.b + ' (stored inverted), map ' +
            (['?', '0F', '0F 38', '0F 3A'][y1 & 31] || '?') + ', W=' + rex.w + ', vvvv=' + (~(y2 >> 3) & 15) +
            ', L=' + ((y2 >> 2) & 1) + ', implied prefix ' + pp[y2 & 3] + '.';
        } else text = 'VEX / EVEX prefix: replaces REX, 66/F2/F3 and the 0F escape in one go.';
      } else if (c === 'o') {
        if (g[0] === '0F' && (g[1] === '38' || g[1] === '3A')) text = 'Three-byte opcode (0F ' + g[1] + ' map), opcode ' + g[2] + '.';
        else if (g[0] === '0F') text = 'Two-byte opcode: the 0F escape, then ' + (g[1] || '') + '.';
        else text = 'Opcode.';
        var last = parseInt(g[g.length - 1], 16);
        if (g.length === 1 && v >= 0x50 && v <= 0x5F) text += ' The low 3 bits pick the register (' + REG64[(v & 7) + 8 * rex.b] + ').';
        if (g.length === 1 && v >= 0xB8 && v <= 0xBF) text += ' The low 3 bits pick the register (' + REG64[(v & 7) + 8 * rex.b] + ').';
        if (g.length === 1 && v >= 0x90 && v <= 0x97 && v !== 0x90) text += ' xchg with ' + REG64[(v & 7) + 8 * rex.b] + '.';
        void last;
      } else if (c === 'm') {
        mod = v >> 6; var reg = (v >> 3) & 7; rm = v & 7;
        var regN = reg + 8 * rex.r, rmN = rm + 8 * rex.b;
        var where;
        if (mod === 3) where = 'register direct: rm = register ' + rmN + ' (' + REG64[rmN] + ' / ' + REG32[rmN] + ' / xmm' + rmN + ')';
        else if (rm === 4) where = 'memory, a SIB byte follows' + (mod === 1 ? ', then disp8' : mod === 2 ? ', then disp32' : '');
        else if (mod === 0 && rm === 5) where = 'RIP-relative: [rip + disp32]';
        else where = 'memory [' + REG64[rmN] + (mod === 1 ? ' + disp8' : mod === 2 ? ' + disp32' : '') + ']';
        text = 'mod=' + bits(mod, 2) + ' reg=' + bits(reg, 3) + ' rm=' + bits(rm, 3) + '. reg = register ' + regN + ' (' + REG64[regN] + ' / ' + REG32[regN] + ' / xmm' + regN +
          ', depending on the instruction) or, for /digit opcodes, the extension /' + reg + '; ' + where + '.';
      } else if (c === 's') {
        var ss = v >> 6, idx = ((v >> 3) & 7) + 8 * rex.x, base = (v & 7) + 8 * rex.b;
        var noBase = (v & 7) === 5 && mod === 0;
        text = 'scale=' + bits(ss, 2) + ' index=' + bits((v >> 3) & 7, 3) + ' base=' + bits(v & 7, 3) + ': [' +
          (noBase ? '' : REG64[base]) + (idx === 4 ? '' : (noBase ? '' : ' + ') + REG64[idx] + (ss ? '*' + (1 << ss) : '')) +
          (noBase ? ' + disp32' : '') + ']' + (idx === 4 ? ' (index 100 = none)' : '') + '.';
      } else if (c === 'd') {
        text = (g.length === 1 ? 'disp8' : 'disp' + g.length * 8) + ' = ' + bigHex(le(g, true)) + ' (little-endian, sign-extended).';
      } else if (c === 'i') {
        var u = le(g, false), sgn = le(g, true);
        text = 'imm' + g.length * 8 + ' = ' + bigHex(u) + (sgn !== u ? ' (signed ' + sgn.toString() + ')' : ' (' + u.toString() + ')') +
          (g.length > 1 ? ', stored little-endian' : '') + '.';
      }
      rows.push({ bytes: g, role: role, text: text });
      k = j;
    }
    return rows;
  }
  function chips(bytesStr, layout, small) {
    var b = words(bytesStr), ok = layout && layout.length === b.length;
    return b.map(function (x, k) {
      var r = ok ? ROLE[layout[k]] : '';
      return '<span class="byte' + (small ? ' sm' : '') + (r ? ' ' + r : '') + '"' + (r ? ' title="' + ROLE_NAME[r] + '"' : '') + '>' + esc(x) + '</span>';
    }).join(small ? '' : '');
  }
  function legend(layout) {
    var seen = {}, out = [];
    String(layout || '').split('').forEach(function (c) {
      var r = ROLE[c];
      if (r && !seen[r]) { seen[r] = 1; out.push('<span class="' + r + '">' + ROLE_NAME[r] + '</span>'); }
    });
    return out.length ? '<div class="byte-legend">' + out.join('') + '</div>' : '';
  }

  // ------------------------------------------------------------------ flags
  var FLAG_INFO = {
    CF: 'Carry: unsigned overflow / borrow', PF: 'Parity: low byte has an even number of 1 bits', AF: 'Adjust: carry out of bit 3 (BCD)',
    ZF: 'Zero: result was 0', SF: 'Sign: top bit of the result', OF: 'Overflow: signed result did not fit', DF: 'Direction: string ops go down',
    IF: 'Interrupts enabled', TF: 'Trap (single step)', AC: 'Alignment check', ID: 'CPUID available'
  };
  function flagCells(fx) {
    if (!fx) return '';
    var t = words(fx.tested), m = words(fx.modified), z0 = words(fx.set0), z1 = words(fx.set1), u = words(fx.undefined);
    var all = ['CF', 'PF', 'AF', 'ZF', 'SF', 'OF'];
    t.concat(m, z0, z1, u).forEach(function (f) { if (all.indexOf(f) < 0) all.push(f); });
    if (!t.length && !m.length && !z0.length && !z1.length && !u.length) return '';
    return '<div class="flags-grid">' + all.map(function (f) {
      var cls = 'none', s = 'unchanged';
      if (z0.indexOf(f) >= 0) { cls = 'z0'; s = 'cleared (0)'; }
      else if (z1.indexOf(f) >= 0) { cls = 'z1'; s = 'set (1)'; }
      else if (u.indexOf(f) >= 0) { cls = 'u'; s = 'undefined'; }
      else if (m.indexOf(f) >= 0) { cls = 'm'; s = t.indexOf(f) >= 0 ? 'read + written' : 'written'; }
      else if (t.indexOf(f) >= 0) { cls = 't'; s = 'read'; }
      return '<div class="flag-cell ' + cls + '" title="' + esc(FLAG_INFO[f] || f) + '"><div class="n">' + f + '</div><div class="s">' + s + '</div></div>';
    }).join('') + '</div>';
  }
  function formFlags(f) {
    var parts = [];
    if (f.tested) parts.push('reads ' + f.tested);
    if (f.modified) parts.push('writes ' + f.modified);
    if (f.set0) parts.push('clears ' + f.set0);
    if (f.set1) parts.push('sets ' + f.set1);
    if (f.undefined) parts.push('undef ' + f.undefined);
    return parts.join('; ');
  }

  // ------------------------------------------------------------------ state, navigation
  var state = { kind: '', id: '', base: '' };
  var ORDER = { hooks: HOOKS, opcodes: OPS, pages: PAGES };

  function buildNav() {
    var h = '';
    h += '<div class="nav-sec"><div class="nav-title">Guides</div>' + PAGES.map(function (p) {
      return '<a class="nav-link" data-k="pages" data-id="' + p.id + '" href="' + href('pages', p.id) + '">' + esc(p.title) + '</a>';
    }).join('') + '</div>';
    [['hooks', 'C++ Hooks', D.hooks.categories, HOOKS], ['opcodes', 'Opcodes', D.opcodes.categories, OPS]].forEach(function (s) {
      h += '<div class="nav-sec"><div class="nav-title"><a href="#/' + s[0] + '">' + s[1] + '</a></div>';
      s[2].forEach(function (c) {
        var items = s[3].filter(function (e) { return e.category === c.name; });
        if (!items.length) return;
        h += '<div class="nav-cat" data-cat="' + esc(s[0] + ':' + c.name) + '"><button type="button" aria-expanded="false">' + CHEV +
          '<span>' + esc(c.name) + '</span><span class="count">' + items.length + '</span></button><ul>' + items.map(function (e) {
          var mono = isMono(s[0], e);
          return '<li><a' + (mono ? ' class="mono"' : '') + ' data-k="' + s[0] + '" data-id="' + e.id + '" href="' + href(s[0], e.id) + '">' +
            esc(e.title || e.mnemonic) + '</a></li>';
        }).join('') + '</ul></div>';
      });
      h += '</div>';
    });
    nav.innerHTML = h;
    nav.addEventListener('click', function (ev) {
      var b = ev.target.closest('.nav-cat > button');
      if (b) {
        var c = b.parentNode;
        c.classList.toggle('open');
        b.setAttribute('aria-expanded', c.classList.contains('open'));
        return;
      }
      if (ev.target.closest('a')) document.body.classList.remove('nav-open');
    });
  }
  function markNav() {
    $$('a.on', nav).forEach(function (a) { a.classList.remove('on'); });
    var a = state.id && $('a[data-k="' + state.kind + '"][data-id="' + CSS.escape(state.id) + '"]', nav);
    if (a) {
      a.classList.add('on');
      var cat = a.closest('.nav-cat');
      if (cat && !cat.classList.contains('open')) { cat.classList.add('open'); $('button', cat).setAttribute('aria-expanded', 'true'); }
      var r = a.getBoundingClientRect(), sr = nav.parentNode.getBoundingClientRect();
      if (r.top < sr.top + 40 || r.bottom > sr.bottom - 20) a.scrollIntoView({ block: 'center' });
    }
    $$('.top-links a').forEach(function (l) {
      var sec = l.dataset.sec;
      l.classList.toggle('on', sec === state.kind || (sec === 'conditions' && state.kind === 'pages' && state.id === 'condition-codes'));
    });
  }
  $('#sideFilter').addEventListener('input', function () {
    var q = this.value.trim().toLowerCase();
    $$('.nav-cat, .nav-sec > .nav-link', nav).forEach(function (el) {
      if (el.classList.contains('nav-link')) { el.hidden = q && el.textContent.toLowerCase().indexOf(q) < 0; return; }
      var any = false;
      $$('li', el).forEach(function (li) {
        var hit = !q || li.textContent.toLowerCase().indexOf(q) >= 0;
        li.hidden = !hit; any = any || hit;
      });
      el.hidden = !any;
      el.classList.toggle('open', !!q && any || (!q && el.dataset.wasOpen === '1'));
      if (!q) delete el.dataset.wasOpen;
    });
  });

  // ------------------------------------------------------------------ page parts
  function crumbs(parts) {
    return '<nav class="crumbs" aria-label="Breadcrumb">' + parts.map(function (p, k) {
      return (k ? '<span aria-hidden="true">/</span>' : '') + (p[1] ? '<a href="' + p[1] + '">' + esc(p[0]) + '</a>' : '<span>' + esc(p[0]) + '</span>');
    }).join('') + '</nav>';
  }
  function seeAlso(list) {
    if (!list || !list.length) return '';
    var K = { hooks: 'C++', opcodes: 'Op', pages: 'Guide' };
    return '<h2 id="see-also">See also</h2><div class="see">' + list.map(function (s) {
      var mono = s.kind === 'opcodes' && byId.opcodes[s.id] && !byId.opcodes[s.id].topic;
      return '<a href="' + href(s.kind, s.id) + '"><span class="k">' + K[s.kind] + '</span>' + (mono ? '<code>' + esc(titleOf(s.kind, s.id)) + '</code>' : esc(titleOf(s.kind, s.id))) + '</a>';
    }).join('') + '</div>';
  }
  function pager(kind, id) {
    var list = ORDER[kind], k = list.findIndex(function (e) { return e.id === id; });
    if (k < 0) return '';
    var p = list[k - 1], n = list[k + 1], h = '<nav class="pager" aria-label="Previous and next">';
    if (p) h += '<a class="prev" href="' + href(kind, p.id) + '"><small>Previous</small>' + esc(p.title || p.mnemonic) + '</a>';
    if (n) h += '<a class="next" href="' + href(kind, n.id) + '"><small>Next</small>' + esc(n.title || n.mnemonic) + '</a>';
    return h + '</nav>';
  }
  function foot() {
    var m = D.manifest || {};
    return '<footer class="foot"><span>Docs v' + esc(m.version) + '</span><span>Built ' + esc(m.built) + '</span>' +
      '<span>' + esc((m.counts || {}).forms) + ' encoded forms, decoded with Zydis</span>' +
      '<a href="' + REPO + '" target="_blank" rel="noopener">x90 on GitHub</a><a href="data/manifest.json">Raw data</a></footer>';
  }
  function sectionsHtml(sections, ctx) {
    return (sections || []).map(function (s) {
      return heading(2, s.title, ctx) + md(s.body, ctx);
    }).join('\n');
  }

  // ------------------------------------------------------------------ views
  function viewHome() {
    var m = D.manifest || {}, c = m.counts || {};
    var ov = byId.pages.overview;
    var ctx = { ids: {}, heads: [], text: 'asm' };
    var h = '<div class="hero"><h1>x90 documentation</h1><p class="lede">The C++ hook API in depth, and an x86-64 opcode reference with every encoded form, its bytes, and its flag effects.</p></div>';
    h += '<div class="stats">' + [[c.hooks, 'C++ hook topics'], [c.opcodes, 'opcode entries'], [c.forms, 'encoded forms'], [c.pages, 'guides']].map(function (s) {
      return '<div class="stat"><b>' + esc(s[0]) + '</b><span>' + s[1] + '</span></div>';
    }).join('') + '</div>';
    h += '<h2 id="c-hooks">C++ Hooks</h2><div class="cards">' + D.hooks.categories.map(function (cat) {
      var items = HOOKS.filter(function (e) { return e.category === cat.name; });
      if (!items.length) return '';
      return '<a class="card" href="' + href('hooks', items[0].id) + '"><h3>' + esc(cat.name) + '</h3><p>' + esc(cat.blurb || '') + '</p><div class="meta">' + items.length + ' topics</div></a>';
    }).join('') + '</div>';
    h += '<h2 id="opcodes">Opcodes</h2><div class="cards">' + D.opcodes.categories.map(function (cat) {
      var items = OPS.filter(function (e) { return e.category === cat.name; });
      if (!items.length) return '';
      return '<a class="card" href="#/cat/opcodes/' + slug(cat.name) + '"><h3>' + esc(cat.name) + '</h3><p>' +
        esc(cat.blurb || items.slice(0, 8).map(function (e) { return e.mnemonic; }).join(', ')) + '</p><div class="meta">' + items.length + (cat.topics ? ' topics' : ' entries') + '</div></a>';
    }).join('') + '</div>';
    h += '<h2 id="guides">Guides</h2><ul class="entry-list">' + PAGES.map(function (p) {
      return '<li><a href="' + href('pages', p.id) + '"><span class="t">' + esc(p.title) + '</span><span class="s">' + esc(p.summary) + '</span></a></li>';
    }).join('') + '</ul>';
    if (ov) h += '<h2 id="about">About this documentation</h2>' + md(ov.body, ctx);
    return h + foot();
  }

  function entryList(kind, items) {
    return '<ul class="entry-list">' + items.map(function (e) {
      var mono = isMono(kind, e);
      return '<li><a href="' + href(kind, e.id) + '"><span class="t' + (mono ? ' mono' : '') + '">' + esc(e.title || e.mnemonic) +
        '</span><span class="s">' + esc(e.summary) + '</span></a></li>';
    }).join('') + '</ul>';
  }
  function viewIndex(kind, onlyCat) {
    var cats = kind === 'hooks' ? D.hooks.categories : D.opcodes.categories, items = ORDER[kind];
    var title = kind === 'hooks' ? 'C++ Hooks' : 'Opcodes';
    var h = crumbs([['Docs', '#/'], [title, onlyCat ? '#/' + kind : '']]);
    if (onlyCat) {
      var cat = cats.filter(function (c) { return slug(c.name) === onlyCat; })[0];
      if (!cat) return notFound();
      h += '<h1>' + esc(cat.name) + '</h1>' + (cat.blurb ? '<p class="lede">' + esc(cat.blurb) + '</p>' : '');
      return h + entryList(kind, items.filter(function (e) { return e.category === cat.name; })) + foot();
    }
    if (kind === 'hooks') {
      h += '<h1>C++ Hooks</h1><p class="lede">Write C++ that runs inside the game at any instruction: read and change registers, skip or return, call game functions, and build an in-game GUI. Everything in <code>memhook.h</code>, with the rules x90 enforces and every message it can print.</p>';
    } else {
      h += '<h1>Opcodes</h1><p class="lede">x86-64 instructions as they appear in game code: what each one does, every encoded form (decoded with Zydis), the flags it reads and writes, and how to patch it.</p>';
      h += opmap();
    }
    cats.forEach(function (c) {
      var list = items.filter(function (e) { return e.category === c.name; });
      if (!list.length) return;
      h += '<h2 id="' + slug(c.name) + '">' + esc(c.name) + '</h2>' + (c.blurb ? '<p>' + esc(c.blurb) + '</p>' : '') + entryList(kind, list);
    });
    return h + foot();
  }

  // One- and two-byte opcode maps built from every decoded form.
  var MAPS = null;
  function buildMaps() {
    var m1 = {}, m2 = {};
    OPS.forEach(function (e) {
      (e.forms || []).forEach(function (f) {
        var b = words(f.bytes), L = f.layout || '';
        if (L.length !== b.length || L.indexOf('v') >= 0) return;
        var k = L.indexOf('o');
        if (k < 0) return;
        var op = b[k].toUpperCase(), map = m1, key = op;
        if (op === '0F') {
          if (!b[k + 1]) return;
          key = b[k + 1].toUpperCase(); map = m2;
          if (key === '38' || key === '3A') return;
        }
        put(map, key, String(f.asm).split(' ')[0], e.id);
      });
      // "B8+r": the low 3 bits of the opcode pick the register, so the instruction owns 8 cells.
      String(e.encodings || '').replace(/(?:\b(0F)\s+)?\b([0-9A-F]{2})\+r[bwdo]?/g, function (m, esc0F, op) {
        var base = parseInt(op, 16) & 0xF8, mn = e.mnemonic.split(/\s*\/\s*/)[0];
        if (!esc0F && (base === 0x40 || base === 0x48)) return;   // 32-bit inc/dec only: REX in 64-bit mode
        for (var r = 0; r < 8; r++) put(esc0F ? m2 : m1, (base + r).toString(16).toUpperCase().padStart(2, '0'), mn, e.id);
      });
    });
    function put(map, key, mn, id) {
      var cell = map[key] || (map[key] = { list: [], seen: {} });
      if (!cell.seen[mn]) { cell.seen[mn] = 1; cell.list.push({ mn: mn, id: id }); }
    }
    MAPS = { one: m1, two: m2 };
  }
  function opmap() {
    if (!MAPS) buildMaps();
    return '<h2 id="opcode-map">Opcode map</h2><p>Every primary opcode byte that appears in the forms below. Click a cell to open the instruction; hover for all mnemonics that share it (mandatory prefixes and the ModRM <code>/digit</code> pick between them).</p>' +
      '<div class="opmap-tabs" role="tablist"><button class="on" data-map="one" role="tab" aria-selected="true">One-byte</button><button data-map="two" role="tab" aria-selected="false">Two-byte (0F xx)</button></div>' +
      '<div class="opmap-wrap" id="opmapWrap">' + opmapGrid('one') + '</div>';
  }
  var PREFIX_CELLS = { '26': 'ES', '2E': 'CS', '36': 'SS', '3E': 'DS', '64': 'FS', '65': 'GS', '66': 'opsize', '67': 'addrsize', 'F0': 'lock', 'F2': 'repne', 'F3': 'rep', '0F': 'escape', 'C4': 'VEX3', 'C5': 'VEX2' };
  function opmapGrid(which) {
    var map = MAPS[which], hx = '0123456789ABCDEF', h = '<div class="opmap"><span class="h"></span>';
    for (var c = 0; c < 16; c++) h += '<span class="h">' + hx[c] + '</span>';
    for (var r = 0; r < 16; r++) {
      h += '<span class="h">' + hx[r] + '</span>';
      for (c = 0; c < 16; c++) {
        var key = hx[r] + hx[c], cell = map[key];
        if (cell) {
          var names = cell.list.map(function (x) { return x.mn; });
          h += '<a class="c" href="' + href('opcodes', cell.list[0].id) + '" title="' + esc((which === 'two' ? '0F ' : '') + key + ': ' + names.join(', ')) + '">' +
            '<span class="b">' + key + (names.length > 1 ? ' +' + (names.length - 1) : '') + '</span>' + esc(names[0]) + '</a>';
        } else if (which === 'one' && (PREFIX_CELLS[key] || (r === 4))) {
          h += '<span class="c pre" title="' + key + ': ' + (r === 4 ? 'REX prefix in 64-bit mode' : 'prefix / escape') + '"><span class="b">' + key + '</span>' + (r === 4 ? 'REX' : PREFIX_CELLS[key]) + '</span>';
        } else {
          h += '<span class="c empty"><span class="b">' + key + '</span></span>';
        }
      }
    }
    return h + '</div>';
  }

  function viewHook(e) {
    state.base = href('hooks', e.id);
    var ctx = { ids: {}, heads: [], text: 'plain' };
    var h = crumbs([['Docs', '#/'], ['C++ Hooks', '#/hooks'], [e.category, '']]);
    h += '<div class="entry-head"><h1>' + inline(e.title) + '</h1>' + (e.summary ? '<p class="lede">' + inline(e.summary) + '</p>' : '') + '</div>';
    if (e.syntax) h += heading(2, 'Syntax', ctx) + codeblock(e.syntax, 'cpp');
    if (e.details) h += md(e.details, ctx);
    if (e.example) h += heading(2, 'Example', ctx) + codeblock(e.example, 'cpp');
    if (e.notes) h += '<div class="callout note"><div class="ct">Notes</div>' + md(e.notes, ctx) + '</div>';
    h += sectionsHtml(e.sections, ctx);
    h += seeAlso(e.see) + pager('hooks', e.id) + foot();
    return [h, ctx.heads];
  }

  function viewOpcode(e) {
    state.base = href('opcodes', e.id);
    var ctx = { ids: { 'see-also': 1 }, heads: [], text: 'asm' };
    var h = crumbs([['Docs', '#/'], ['Opcodes', '#/opcodes'], [e.category, '#/cat/opcodes/' + slug(e.category)]]);
    if (e.topic) {
      h += '<div class="entry-head"><h1>' + inline(e.mnemonic) + '</h1>' + (e.summary ? '<p class="lede">' + inline(e.summary) + '</p>' : '') + '</div>';
      if (e.example) h += codeblock(e.example + (e.exampleBytes ? '\n' + e.exampleBytes : ''), 'asm');
      if (e.details) h += md(e.details, ctx);
      if (e.pseudo) h += codeblock(e.pseudo, 'text', ctx);
      if (e.tip) h += '<div class="callout tip"><div class="ct">Tip</div>' + md(e.tip, ctx) + '</div>';
      h += sectionsHtml(e.sections, ctx) + seeAlso(e.see) + pager('opcodes', e.id) + foot();
      return [h, ctx.heads];
    }
    var forms = e.forms || [];
    var aka = words(e.aliases).concat((e.zydis || []).filter(function (z) { return z !== e.mnemonic && e.mnemonic.split(/\s*\/\s*/).indexOf(z) < 0; }));
    var exts = {};
    forms.forEach(function (f) { if (f.ext) exts[f.ext] = 1; });
    h += '<div class="entry-head"><h1 class="mono">' + esc(e.mnemonic) + '</h1>';
    if (aka.length) h += '<div class="aliases">also: ' + aka.slice(0, 24).map(esc).join(', ') + (aka.length > 24 ? ', ...' : '') + '</div>';
    if (e.summary) h += '<p class="lede">' + inline(e.summary) + '</p>';
    h += '<div class="badges"><span class="badge">' + esc(e.category) + '</span>' + Object.keys(exts).map(function (x) {
      return '<span class="badge' + (x === 'BASE' ? '' : ' accent') + '">' + esc(x === 'BASE' ? 'base ISA' : x) + '</span>';
    }).join('') + '<span class="badge">' + forms.length + ' form' + (forms.length === 1 ? '' : 's') + '</span>' +
      (e.flags ? '<span class="badge warn">flags: ' + esc(e.flags) + '</span>' : '') + '</div></div>';

    h += '<div class="facts">';
    if (e.example) {
      h += '<div class="fact wide"><h5>Example</h5><div class="val">' + hlAsm(e.example) + '</div>';
      if (e.exampleBytes) {
        h += '<div class="bytes">' + chips(e.exampleBytes, e.exampleLayout) +
          '<button class="copy inline-copy" data-copy="' + esc(e.exampleBytes) + '" title="Copy bytes (AOB)" aria-label="Copy bytes">' + COPY_SVG + '</button></div>' + legend(e.exampleLayout);
      }
      h += '</div>';
    }
    if (e.encodings) {
      h += '<div class="fact"><h5>Encodings</h5><div class="val">' + e.encodings.split(/\s{2,}/).map(function (x) { return hlAsm(x); }).join('<br>') + '</div></div>';
    }
    h += '<div class="fact"><h5>Flags</h5><div class="val">' + (e.flags ? esc(e.flags) : 'none changed') + '</div></div>';
    h += '</div>';

    var rows = e.exampleBytes ? breakdown(e.exampleBytes, e.exampleLayout) : null;
    if (rows && rows.length) {
      h += heading(2, 'Byte breakdown', ctx) + '<p>How <code>' + esc(e.exampleBytes) + '</code> decodes, byte by byte.</p>' +
        '<div class="table-wrap"><table class="data breakdown"><thead><tr><th>Bytes</th><th>Field</th><th>Meaning</th></tr></thead><tbody>' +
        rows.map(function (r) {
          return '<tr><td class="mono">' + chips(r.bytes.join(' '), r.bytes.map(function () { return Object.keys(ROLE).filter(function (k) { return ROLE[k] === r.role; })[0]; }).join(''), true) +
            '</td><td>' + ROLE_NAME[r.role] + '</td><td>' + esc(r.text) + '</td></tr>';
        }).join('') + '</tbody></table></div>';
    }

    if (e.details || e.pseudo) {
      h += heading(2, 'What it does', ctx);
      if (e.details) h += md(e.details, ctx);
      if (e.pseudo) h += codeblock(e.pseudo, 'cpp');
    }
    if (e.tip) h += '<div class="callout tip"><div class="ct">Modding tip</div>' + md(e.tip, ctx) + '</div>';
    h += sectionsHtml(e.sections, ctx);

    var fl = flagCells(e.flagEffects);
    if (fl) h += heading(2, 'Flag effects', ctx) + fl;

    if (forms.length) {
      var diff = forms.some(function (f) { return formFlags(f) !== formFlags(forms[0]); });
      h += heading(2, 'Encoded forms', ctx) +
        '<div class="forms-tools"><input type="search" id="formFilter" placeholder="Filter forms (r64, imm8, 48 8B, xmm...)" aria-label="Filter forms">' +
        '<span class="hint" id="formCount">' + forms.length + ' forms</span><span class="hint">Click bytes to copy</span></div>' +
        '<div class="table-wrap"><table class="data forms" id="formsTable"><thead><tr>' +
        '<th data-k="operands" aria-sort="none">Operands</th><th data-k="asm">Example</th><th data-k="bytes">Bytes</th><th data-k="length" data-num="1">Len</th><th data-k="ext">Ext</th>' +
        (diff ? '<th data-k="fl">Flags</th>' : '') + '</tr></thead><tbody>' +
        forms.map(function (f, k) {
          return '<tr data-i="' + k + '"><td class="mono">' + esc(f.operands) + '</td><td class="mono">' + hlAsm(f.asm) + '</td>' +
            '<td class="mono copy-cell" data-copy="' + esc(f.bytes) + '" title="Copy bytes">' + chips(f.bytes, f.layout, true) + '</td>' +
            '<td class="num">' + f.length + '</td><td>' + esc(f.ext || f.isa || '') + '</td>' +
            (diff ? '<td><span class="fl">' + esc(formFlags(f)) + '</span></td>' : '') + '</tr>';
        }).join('') + '</tbody></table></div>';
    }
    h += seeAlso(e.see) + pager('opcodes', e.id) + foot();
    return [h, ctx.heads];
  }
  function wireForms(e) {
    var table = $('#formsTable');
    if (!table) return;
    var tbody = $('tbody', table), rows = $$('tr', tbody), forms = e.forms;
    var filter = $('#formFilter'), count = $('#formCount');
    filter.addEventListener('input', function () {
      var q = this.value.trim().toLowerCase(), n = 0;
      rows.forEach(function (tr) {
        var f = forms[+tr.dataset.i];
        var hay = (f.operands + ' ' + f.asm + ' ' + f.bytes + ' ' + f.ext + ' ' + f.isa).toLowerCase();
        var hit = !q || q.split(/\s*,\s*|\s{2,}/).every(function (t) { return hay.indexOf(t) >= 0; });
        tr.hidden = !hit; if (hit) n++;
      });
      count.textContent = n + ' of ' + forms.length + ' forms';
    });
    $$('th', table).forEach(function (th) {
      th.addEventListener('click', function () {
        var k = th.dataset.k, dir = th.getAttribute('aria-sort') === 'ascending' ? -1 : 1;
        $$('th', table).forEach(function (o) { o.setAttribute('aria-sort', 'none'); });
        th.setAttribute('aria-sort', dir > 0 ? 'ascending' : 'descending');
        rows.sort(function (a, b) {
          var fa = forms[+a.dataset.i], fb = forms[+b.dataset.i];
          var va = k === 'fl' ? formFlags(fa) : fa[k], vb = k === 'fl' ? formFlags(fb) : fb[k];
          if (th.dataset.num) return (va - vb) * dir;
          return String(va).localeCompare(String(vb), undefined, { numeric: true }) * dir;
        });
        rows.forEach(function (r) { tbody.appendChild(r); });
      });
    });
  }

  function viewPage(p) {
    state.base = href('pages', p.id);
    var ctx = { ids: {}, heads: [], text: 'asm' };
    var h = crumbs([['Docs', '#/'], [p.section || 'Guides', '']]);
    h += '<div class="entry-head"><h1>' + inline(p.title) + '</h1>' + (p.summary ? '<p class="lede">' + inline(p.summary) + '</p>' : '') + '</div>';
    if (p.id === 'condition-codes' && CONDS.length) h += heading(2, 'Try it', ctx) + ccTester();
    h += md(p.body, ctx);
    if (p.id === 'condition-codes' && CONDS.length) h += heading(2, 'All 16 condition codes', ctx) + ccTable();
    h += pager('pages', p.id) + foot();
    return [h, ctx.heads];
  }

  // ------------------------------------------------------------------ condition-code tester
  var CC_FLAGS = ['CF', 'ZF', 'SF', 'OF', 'PF'];
  function ccTable() {
    return '<div class="table-wrap"><table class="data"><thead><tr><th>cc</th><th>Name</th><th>Also</th><th>Meaning</th><th>Condition</th><th>Kind</th><th>jcc short / near</th></tr></thead><tbody>' +
      CONDS.map(function (c) {
        var short = (0x70 + c.cc).toString(16).toUpperCase(), near = '0F ' + (0x80 + c.cc).toString(16).toUpperCase();
        return '<tr><td class="num">' + c.cc + '</td><td class="mono">' + esc(c.name) + '</td><td class="mono">' + esc(c.aliases) + '</td><td>' + esc(c.meaning) +
          '</td><td class="mono">' + esc(c.test) + '</td><td>' + esc(c.kind) + '</td><td class="mono">' + short + ' / ' + near + '</td></tr>';
      }).join('') + '</tbody></table></div>';
  }
  function ccTester() {
    return '<div class="cc-tester" id="ccTester">' +
      '<div class="cc-try">After <code>cmp</code> <input id="ccA" value="5" aria-label="First operand"> , <input id="ccB" value="7" aria-label="Second operand">' +
      '<select id="ccW" aria-label="Operand size"><option value="8">8-bit</option><option value="16">16-bit</option><option value="32" selected>32-bit</option><option value="64">64-bit</option></select>' +
      '<span id="ccRes"></span></div>' +
      '<div class="cc-flags">' + CC_FLAGS.map(function (f) {
        return '<button class="cc-flag" data-f="' + f + '" aria-pressed="false" title="' + esc(FLAG_INFO[f]) + '">' + f + '</button>';
      }).join('') + '</div><div class="cc-list" id="ccList"></div>' +
      '<p class="hint" style="margin:10px 0 0;font-size:13px;color:var(--ink-3)">Type two numbers (decimal, or hex with 0x) to see the flags <code>cmp a, b</code> leaves, or toggle the flags yourself. Green conditions would jump.</p></div>';
  }
  function ccEval(test, f) {
    return test.split(/\s+or\s+/).some(function (part) {
      return part.split(/\s+and\s+/).every(function (atom) {
        var m = atom.trim().match(/^(\w+)\s*(!=|=)\s*(\w+)$/);
        if (!m) return false;
        var a = /^\d$/.test(m[1]) ? +m[1] : f[m[1]], b = /^\d$/.test(m[3]) ? +m[3] : f[m[3]];
        return m[2] === '=' ? a === b : a !== b;
      });
    });
  }
  function wireCC() {
    var box = $('#ccTester');
    if (!box) return;
    var f = { CF: 0, ZF: 0, SF: 0, OF: 0, PF: 0 };
    function draw() {
      $$('.cc-flag', box).forEach(function (b) { b.setAttribute('aria-pressed', f[b.dataset.f] ? 'true' : 'false'); });
      $('#ccList').innerHTML = CONDS.map(function (c) {
        var yes = ccEval(c.test, f);
        return '<div class="cc-item' + (yes ? ' yes' : '') + '" title="' + esc(c.meaning + ': ' + c.test) + '"><b>j' + esc(c.name) + '</b>' +
          (c.aliases ? ' <span>' + words(c.aliases).map(function (a) { return 'j' + a; }).join(' ') + '</span>' : '') + '</div>';
      }).join('');
    }
    function parse(s) {
      s = String(s).trim().toLowerCase();
      try {
        if (/^-?0x[0-9a-f]+$/.test(s)) return s[0] === '-' ? -BigInt(s.slice(1)) : BigInt(s);
        if (/^-?\d+$/.test(s)) return BigInt(s);
      } catch (e) {}
      return null;
    }
    function fromCmp() {
      var a = parse($('#ccA').value), b = parse($('#ccB').value), w = BigInt($('#ccW').value), res = $('#ccRes');
      if (a === null || b === null) { res.textContent = 'enter numbers'; return; }
      var mask = (1n << w) - 1n, top = 1n << (w - 1n);
      var ua = a & mask, ub = b & mask, r = (ua - ub) & mask;
      var sa = !!(ua & top), sb = !!(ub & top), sr = !!(r & top);
      f.CF = ua < ub ? 1 : 0;
      f.ZF = r === 0n ? 1 : 0;
      f.SF = sr ? 1 : 0;
      f.OF = (sa !== sb && sr !== sa) ? 1 : 0;
      var low = Number(r & 0xFFn), ones = 0;
      while (low) { ones += low & 1; low >>= 1; }
      f.PF = ones % 2 === 0 ? 1 : 0;
      var signed = function (v) { return (v & top) ? v - (1n << w) : v; };
      res.innerHTML = 'result <code>' + bigHex(r) + '</code> (signed ' + signed(r).toString() + '); unsigned ' + ua + ' vs ' + ub + ', signed ' + signed(ua) + ' vs ' + signed(ub);
      draw();
    }
    box.addEventListener('click', function (ev) {
      var b = ev.target.closest('.cc-flag');
      if (!b) return;
      f[b.dataset.f] ^= 1;
      $('#ccRes').textContent = 'flags set by hand';
      draw();
    });
    ['#ccA', '#ccB', '#ccW'].forEach(function (s) { $(s).addEventListener('input', fromCmp); });
    fromCmp();
  }

  function notFound() {
    return '<h1>Not found</h1><p>No page at <code>' + esc(location.hash) + '</code>. Try <a href="#/">the start page</a> or search (Ctrl K).</p>' + foot();
  }

  // ------------------------------------------------------------------ table of contents
  var tocHeads = [];
  function buildToc(heads) {
    tocHeads = (heads || []).filter(function (x) { return x.level <= 3; });
    if (tocHeads.length < 2) { toc.innerHTML = ''; return; }
    toc.innerHTML = '<h4>On this page</h4>' + tocHeads.map(function (x) {
      return '<a href="' + state.base + '/' + x.id + '" data-id="' + x.id + '"' + (x.level === 3 ? ' class="sub"' : '') + '>' + esc(x.text) + '</a>';
    }).join('');
    spy();
  }
  function spy() {
    if (!tocHeads.length) return;
    var cur = tocHeads[0].id, lim = 90;
    for (var k = 0; k < tocHeads.length; k++) {
      var el = document.getElementById(tocHeads[k].id);
      if (el && el.getBoundingClientRect().top < lim) cur = tocHeads[k].id;
    }
    $$('a', toc).forEach(function (a) { a.classList.toggle('on', a.dataset.id === cur); });
  }
  var spyT = 0;
  window.addEventListener('scroll', function () {
    if (spyT) return;
    spyT = requestAnimationFrame(function () { spyT = 0; spy(); });
  }, { passive: true });

  // ------------------------------------------------------------------ router
  var lastBase = null;
  function route() {
    var parts = location.hash.replace(/^#\/?/, '').split('/').map(function (s) { try { return decodeURIComponent(s); } catch (e) { return s; } });
    var a = parts[0] || '', b = parts[1] || '', sec = parts[2] || '';
    var baseKey = a + '/' + b;
    if (baseKey === lastBase && sec) { scrollTo(sec); return; }
    lastBase = baseKey;
    state = { kind: '', id: '', base: '' };
    var out = null, after = null;
    if (!a) { out = [viewHome(), []]; }
    else if ((a === 'hooks' || a === 'opcodes') && !b) { state.kind = a; out = [viewIndex(a), []]; }
    else if (a === 'cat' && (b === 'hooks' || b === 'opcodes')) { state.kind = b; out = [viewIndex(b, sec), []]; sec = ''; }
    else if (a === 'hooks' && byId.hooks[b]) { state.kind = 'hooks'; state.id = b; out = viewHook(byId.hooks[b]); }
    else if (a === 'opcodes' && byId.opcodes[b]) {
      state.kind = 'opcodes'; state.id = b; out = viewOpcode(byId.opcodes[b]);
      after = function () { wireForms(byId.opcodes[b]); };
    }
    else if (a === 'page' && byId.pages[b]) { state.kind = 'pages'; state.id = b; out = viewPage(byId.pages[b]); after = wireCC; }
    else {
      // Old-style or friendly links: #/add, #/Keep<T>
      var r = a && resolve(parts.slice(0).join('/'));
      if (r) { location.replace(href(r.kind, r.id)); return; }
      out = [notFound(), []];
    }
    var savedBase = state.base;
    content.innerHTML = out[0];
    state.base = savedBase;
    if (after) after();
    if (a === 'opcodes' && !b) wireOpmap();
    buildToc(out[1]);
    markNav();
    var t = $('h1', content);
    document.title = (t ? t.textContent.replace(/#$/, '') + ' - ' : '') + 'x90 documentation';
    if (sec) scrollTo(sec); else window.scrollTo(0, 0);
  }
  function scrollTo(id) {
    var el = document.getElementById(id);
    if (el) { el.scrollIntoView({ block: 'start' }); spy(); }
  }
  function wireOpmap() {
    var wrap = $('#opmapWrap');
    if (!wrap) return;
    $$('.opmap-tabs button').forEach(function (b) {
      b.addEventListener('click', function () {
        $$('.opmap-tabs button').forEach(function (o) { o.classList.toggle('on', o === b); o.setAttribute('aria-selected', o === b); });
        wrap.innerHTML = opmapGrid(b.dataset.map);
      });
    });
  }

  // ------------------------------------------------------------------ search
  var INDEX = null;
  function plain(s) { return String(s || '').replace(/```[\s\S]*?```/g, ' ').replace(/\[\[([^\]|]+)(?:\|([^\]]+))?\]\]/g, function (m, a, b) { return b || a; }).replace(/[`*#>|]/g, ' ').replace(/\s+/g, ' '); }
  function buildIndex() {
    INDEX = [];
    function add(o) {
      o.lt = o.title.toLowerCase(); o.la = (o.alias || '').toLowerCase(); o.ls = (o.sum || '').toLowerCase();
      o.lb = (o.body || '').toLowerCase(); o.lx = (o.bytes || '').toLowerCase();
      INDEX.push(o);
    }
    HOOKS.forEach(function (e) {
      add({ kind: 'hooks', id: e.id, title: e.title, alias: e.keywords, sum: e.summary, mono: false,
        body: plain([e.syntax, e.details, e.example, e.notes].join(' ')) });
      (e.sections || []).forEach(function (s) {
        add({ kind: 'hooks', id: e.id, sec: slug(s.title), title: s.title, parent: e.title, sum: plain(s.body).slice(0, 140), body: plain(s.body), sub: true });
      });
    });
    OPS.forEach(function (e) {
      var forms = e.forms || [];
      add({ kind: 'opcodes', id: e.id, title: e.mnemonic, mono: !e.topic,
        alias: [e.aliases, (e.zydis || []).join(' '), e.flags, e.keywords || ''].join(' '), sum: e.summary,
        body: plain([e.details, e.tip, e.example, e.encodings, e.pseudo].join(' ') + ' ' + forms.map(function (f) { return f.asm; }).join(' ')),
        bytes: [e.exampleBytes, e.encodings].concat(forms.map(function (f) { return f.bytes; })).join(' | ') });
      (e.sections || []).forEach(function (s) {
        add({ kind: 'opcodes', id: e.id, sec: slug(s.title), title: s.title, parent: e.mnemonic, sum: plain(s.body).slice(0, 140), body: plain(s.body), sub: true });
      });
    });
    PAGES.forEach(function (p) {
      add({ kind: 'pages', id: p.id, title: p.title, sum: p.summary, body: plain(p.body) });
      String(p.body || '').replace(/^#{2,3}\s+(.+)$/gm, function (m, t) {
        add({ kind: 'pages', id: p.id, sec: slug(t.replace(/`/g, '')), title: t.replace(/`/g, ''), parent: p.title, sum: '', body: '', sub: true });
      });
    });
  }
  function score(o, q, terms, hexq) {
    var s = 0;
    if (o.lt === q) s = 1000;
    else if (o.lt.indexOf(q) === 0) s = 500;
    else if ((' ' + o.la + ' ').indexOf(' ' + q + ' ') >= 0) s = 450;
    else if (o.lt.indexOf(q) >= 0) s = 300;
    else if (hexq && (o.lx.indexOf(q) === 0 || o.lx.indexOf('| ' + q) >= 0)) s = 280;
    else if (hexq && o.lx.indexOf(q) >= 0) s = 200;
    else if (o.la.indexOf(q) >= 0) s = 150;
    else if (o.ls.indexOf(q) >= 0) s = 120;
    else if (o.lb.indexOf(q) >= 0) s = 60;
    else {
      for (var k = 0; k < terms.length; k++) {
        var t = terms[k], ts = 0;
        if (o.lt.indexOf(t) >= 0) ts = 40; else if (o.la.indexOf(t) >= 0) ts = 25; else if (o.ls.indexOf(t) >= 0) ts = 12;
        else if (o.lb.indexOf(t) >= 0 || o.lx.indexOf(t) >= 0) ts = 4;
        if (!ts) return 0;
        s += ts;
      }
    }
    if (o.sub) s *= 0.75;
    if (o.kind === 'opcodes' && o.mono && s >= 300) s += 20;
    return s;
  }
  function mark(text, terms) {
    var h = esc(text);
    terms.forEach(function (t) {
      if (t.length < 2) return;
      var re = new RegExp('(' + esc(t).replace(/[.*+?^${}()|[\]\\]/g, '\\$&') + ')', 'ig');
      h = h.replace(re, '<mark>$1</mark>');
    });
    return h;
  }
  function snippet(o, terms) {
    if (o.sum && terms.some(function (t) { return o.ls.indexOf(t) >= 0; })) return o.sum;
    var k = -1;
    for (var i = 0; i < terms.length && k < 0; i++) k = o.lb.indexOf(terms[i]);
    if (k < 0) return o.sum || '';
    var a = Math.max(0, k - 50);
    return (a ? '...' : '') + o.body.slice(a, a + 140).trim() + '...';
  }

  var overlay = $('#searchOverlay'), sInput = $('#searchInput'), sRes = $('#searchResults'), scope = 'all', sel = 0, results = [];
  function openSearch(q) {
    if (!INDEX) buildIndex();
    overlay.hidden = false;
    document.body.style.overflow = 'hidden';
    if (q != null) sInput.value = q;
    sInput.focus(); sInput.select();
    runSearch();
  }
  function closeSearch() { overlay.hidden = true; document.body.style.overflow = ''; }
  function runSearch() {
    var q = sInput.value.trim().toLowerCase().replace(/\s+/g, ' ');
    sel = 0;
    if (!q) {
      results = [];
      sRes.innerHTML = '<li class="empty">Search ' + INDEX.length + ' topics, sections and opcodes. Bytes work too: <code>0F 84</code>, <code>E8</code>.</li>';
      return;
    }
    var terms = q.split(' '), hexq = /^([0-9a-f]{2})( [0-9a-f]{2})*$/.test(q);
    results = INDEX.filter(function (o) { return scope === 'all' || o.kind === scope; })
      .map(function (o) { return { o: o, s: score(o, q, terms, hexq) }; })
      .filter(function (r) { return r.s > 0; })
      .sort(function (a, b) { return b.s - a.s || a.o.title.length - b.o.title.length; })
      .slice(0, 50);
    if (!results.length) { sRes.innerHTML = '<li class="empty">Nothing matches <b>' + esc(q) + '</b>.</li>'; return; }
    var KN = { hooks: 'C++ Hooks', opcodes: 'Opcode', pages: 'Guide' };
    sRes.innerHTML = results.map(function (r, k) {
      var o = r.o;
      return '<li' + (k === 0 ? ' class="on"' : '') + ' role="option"><a href="' + href(o.kind, o.id, o.sec) + '"><div class="r-top"><span class="r-title' + (o.mono ? ' mono' : '') + '">' +
        mark(o.title, terms) + '</span><span class="r-kind">' + (o.parent ? esc(o.parent) + ' &middot; ' : '') + KN[o.kind] + '</span></div>' +
        '<div class="r-sum">' + mark(snippet(o, terms), terms) + '</div></a></li>';
    }).join('');
  }
  function moveSel(d) {
    var items = $$('li', sRes).filter(function (li) { return !li.classList.contains('empty'); });
    if (!items.length) return;
    sel = (sel + d + items.length) % items.length;
    items.forEach(function (li, k) { li.classList.toggle('on', k === sel); });
    items[sel].scrollIntoView({ block: 'nearest' });
  }
  sInput.addEventListener('input', runSearch);
  sInput.addEventListener('keydown', function (ev) {
    if (ev.key === 'ArrowDown') { ev.preventDefault(); moveSel(1); }
    else if (ev.key === 'ArrowUp') { ev.preventDefault(); moveSel(-1); }
    else if (ev.key === 'Enter') {
      var a = $('li.on a', sRes);
      if (a) { location.hash = a.getAttribute('href'); closeSearch(); }
    }
  });
  sRes.addEventListener('click', function (ev) { if (ev.target.closest('a')) closeSearch(); });
  overlay.addEventListener('mousedown', function (ev) { if (ev.target === overlay) closeSearch(); });
  $('#searchScopes').addEventListener('click', function (ev) {
    var b = ev.target.closest('button');
    if (!b) return;
    scope = b.dataset.scope;
    $$('#searchScopes button').forEach(function (o) { o.classList.toggle('on', o === b); o.setAttribute('aria-checked', o === b); });
    runSearch(); sInput.focus();
  });
  $('#searchBtn').addEventListener('click', function () { openSearch(); });

  // ------------------------------------------------------------------ global wiring
  document.addEventListener('keydown', function (ev) {
    if ((ev.ctrlKey || ev.metaKey) && ev.key.toLowerCase() === 'k') { ev.preventDefault(); overlay.hidden ? openSearch() : closeSearch(); return; }
    if (ev.key === 'Escape' && !overlay.hidden) { closeSearch(); return; }
    if (ev.key === '/' && overlay.hidden && !/input|textarea|select/i.test((document.activeElement || {}).tagName || '')) { ev.preventDefault(); openSearch(); }
  });
  document.addEventListener('click', function (ev) {
    var c = ev.target.closest('.copy');
    if (c) {
      var text = c.dataset.copy != null ? c.dataset.copy : ($('pre', c.closest('.codeblock')) || {}).textContent;
      if (text != null) copyText(text, c);
      return;
    }
    var cell = ev.target.closest('.copy-cell');
    if (cell) { copyText(cell.dataset.copy, cell); }
  });
  $('#themeBtn').addEventListener('click', function () {
    var t = document.documentElement.dataset.theme === 'light' ? 'dark' : 'light';
    document.documentElement.dataset.theme = t;
    try { localStorage.setItem('x90-theme', t); } catch (e) {}
  });
  $('#menuBtn').addEventListener('click', function () {
    var open = document.body.classList.toggle('nav-open');
    this.setAttribute('aria-expanded', open);
  });

  buildNav();
  window.addEventListener('hashchange', route);
  route();
})();
