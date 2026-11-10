// Multi Engine documentation: search, current page in the menu, code highlighting, copy buttons.
(function () {
  "use strict";
  var base = window.ME_BASE || "";

  // ---------------------------------------------------------------- menu: mark and reveal the current page
  var here = decodeURIComponent(location.pathname);
  document.querySelectorAll("nav.side a").forEach(function (a) {
    var target = a.getAttribute("href").replace(/^(\.\.\/)+/, "");
    if (target.indexOf("#") < 0 && here.endsWith("/" + target)) {
      a.classList.add("current");
      var d = a.closest("details");
      if (d) d.open = true;
      setTimeout(function () { a.scrollIntoView({ block: "center" }); }, 0);
    }
  });

  // ---------------------------------------------------------------- C# highlighting of code blocks
  var keywords = new Set(("abstract as async await base bool break byte case catch char checked class const continue decimal default delegate do double else enum event explicit extern false finally fixed float for foreach goto if implicit in int interface internal is lock long namespace new null object operator out override params partial private protected public readonly record ref required return sbyte scoped sealed short sizeof stackalloc static string struct switch this throw true try typeof uint ulong unchecked unmanaged unsafe ushort using var virtual void volatile when where while with yield get set init value nameof global").split(" "));
  function esc(s) { return s.replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;"); }
  function highlight(code) {
    var out = "", i = 0, n = code.length;
    while (i < n) {
      var c = code[i], rest = code.slice(i), m;
      if ((m = /^\/\/[^\n]*/.exec(rest)) || (m = /^\/\*[\s\S]*?\*\//.exec(rest))) { out += '<span class="c">' + esc(m[0]) + "</span>"; i += m[0].length; continue; }
      if ((m = /^\$?@?"(?:[^"\\\n]|\\.|"")*"?/.exec(rest)) || (m = /^'(?:[^'\\\n]|\\.)*'/.exec(rest))) { out += '<span class="s">' + esc(m[0]) + "</span>"; i += m[0].length; continue; }
      if ((m = /^\d[\d_]*(\.\d+)?([eE][+-]?\d+)?[fFdDmMuUlL]*/.exec(rest)) || (m = /^0x[0-9a-fA-F_]+[uUlL]*/.exec(rest))) { out += '<span class="n">' + m[0] + "</span>"; i += m[0].length; continue; }
      if ((m = /^\[[A-Z]\w*/.exec(rest))) { out += "[" + '<span class="t">' + m[0].slice(1) + "</span>"; i += m[0].length; continue; }
      if ((m = /^[A-Za-z_]\w*/.exec(rest))) {
        var w = m[0];
        if (keywords.has(w)) out += '<span class="k">' + w + "</span>";
        else if (/^[A-Z]/.test(w)) out += '<span class="t">' + w + "</span>";
        else out += w;
        i += w.length; continue;
      }
      out += esc(c); i++;
    }
    return out;
  }
  document.querySelectorAll("pre > code.cs, pre > code.csharp, pre > code.cpp, pre > code.slang").forEach(function (el) { el.innerHTML = highlight(el.textContent); });
  document.querySelectorAll("pre").forEach(function (pre) {
    if (pre.classList.contains("decl")) return;
    var b = document.createElement("button");
    b.className = "copy"; b.textContent = document.documentElement.lang === "pl" ? "Kopiuj" : "Copy";
    b.onclick = function () {
      navigator.clipboard.writeText(pre.querySelector("code").textContent).then(function () {
        b.textContent = "✓"; setTimeout(function () { b.textContent = document.documentElement.lang === "pl" ? "Kopiuj" : "Copy"; }, 1200);
      });
    };
    pre.appendChild(b);
  });

  // ---------------------------------------------------------------- table of contents: highlight the section in view
  var tocLinks = Array.prototype.slice.call(document.querySelectorAll("aside.toc a"));
  if (tocLinks.length) {
    var targets = tocLinks.map(function (a) { return document.getElementById(a.getAttribute("href").slice(1)); });
    var onScroll = function () {
      var current = 0;
      targets.forEach(function (t, k) { if (t && t.getBoundingClientRect().top < 120) current = k; });
      tocLinks.forEach(function (a, k) { a.classList.toggle("on", k === current); });
    };
    window.addEventListener("scroll", onScroll, { passive: true });
    onScroll();
  }

  // ---------------------------------------------------------------- search
  var input = document.getElementById("search"), box = document.getElementById("results");
  if (!input) return;
  var selected = -1, shown = [];
  function score(entry, words) {
    var name = entry[0].toLowerCase(), all = (entry[0] + " " + entry[1] + " " + entry[3]).toLowerCase(), s = 0;
    for (var k = 0; k < words.length; k++) {
      var w = words[k];
      if (all.indexOf(w) < 0) return -1;
      var last = name.split(/[.\s]/).pop();
      if (last === w || name === w) s += 100;
      else if (last.indexOf(w) === 0) s += 60;
      else if (name.indexOf(w) === 0) s += 40;
      else if (name.indexOf(w) >= 0) s += 20;
      else s += 2;
    }
    return s - name.length * 0.05;
  }
  function render() {
    var q = input.value.trim().toLowerCase();
    if (!q) { box.hidden = true; return; }
    var words = q.split(/\s+/), list = [];
    (window.ME_SEARCH || []).forEach(function (e) { var s = score(e, words); if (s >= 0) list.push([s, e]); });
    list.sort(function (a, b) { return b[0] - a[0]; });
    shown = list.slice(0, 40).map(function (x) { return x[1]; });
    selected = shown.length ? 0 : -1;
    box.innerHTML = shown.length ? shown.map(function (e, k) {
      return '<a href="' + base + e[2] + '"' + (k === 0 ? ' class="sel"' : "") + ">" + esc(e[0]) + '<span class="rk">' + esc(e[1]) + "</span>" +
        (e[3] ? '<span class="rs">' + esc(e[3]) + "</span>" : "") + "</a>";
    }).join("") : '<div class="none">' + (document.documentElement.lang === "pl" ? "Nic nie znaleziono" : "Nothing found") + "</div>";
    box.hidden = false;
  }
  function move(d) {
    var links = box.querySelectorAll("a");
    if (!links.length) return;
    if (selected >= 0) links[selected].classList.remove("sel");
    selected = (selected + d + links.length) % links.length;
    links[selected].classList.add("sel");
    links[selected].scrollIntoView({ block: "nearest" });
  }
  input.addEventListener("input", render);
  input.addEventListener("focus", render);
  input.addEventListener("keydown", function (e) {
    if (e.key === "ArrowDown") { move(1); e.preventDefault(); }
    else if (e.key === "ArrowUp") { move(-1); e.preventDefault(); }
    else if (e.key === "Enter" && selected >= 0) { location.href = base + shown[selected][2]; box.hidden = true; }
    else if (e.key === "Escape") { input.value = ""; box.hidden = true; input.blur(); }
  });
  document.addEventListener("click", function (e) { if (!e.target.closest(".search")) box.hidden = true; });
  document.addEventListener("keydown", function (e) {
    if ((e.key === "k" && (e.ctrlKey || e.metaKey)) || (e.key === "/" && document.activeElement !== input && !/INPUT|TEXTAREA/.test(document.activeElement.tagName))) {
      e.preventDefault(); input.focus(); input.select();
    }
  });
  // ?q=... opens the search (the editor uses it for names without a page)
  var q = new URLSearchParams(location.search).get("q");
  if (q) { input.value = q; render(); input.focus(); }
})();
