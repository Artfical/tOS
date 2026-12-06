// The App Store on the web: Get (in tFire, tOS's own browser, it opens the App Store of that system on the app's page; elsewhere it copies the command that
// installs the app: a web page cannot install anything), search that answers as you type, and, in browsers that can, the sidebar's selection pill that glides.
(function () {
  "use strict";
  var $ = function (s, r) { return (r || document).querySelector(s); };
  var inTFire = /tFire/.test(navigator.userAgent || "");
  var reduce = false, mobile = { matches: false };
  try { reduce = window.matchMedia("(prefers-reduced-motion: reduce)").matches; mobile = window.matchMedia("(max-width: 760px)"); } catch (e) {}

  // ── Glide ──
  var nav = $(".nav"), pill = $(".pill");
  function place(el) {
    if (!pill) return;
    if (!el) { pill.style.opacity = "0"; return; }
    pill.style.opacity = "1";
    pill.style.transform = mobile.matches
      ? "translateX(" + el.offsetLeft + "px) scaleX(" + el.offsetWidth + ")"
      : "translateY(" + el.offsetTop + "px)";
  }
  var current = nav && $("a[aria-current='page']", nav);
  if (nav && pill && pill.offsetWidth) {                           // (the pill is only there in browsers that draw it)
    var items = Array.prototype.slice.call(nav.querySelectorAll("a"));
    var prev = null;
    try { var pi = sessionStorage.getItem("as-nav"); if (pi !== null) prev = items[+pi] || null; } catch (e) {}
    if (prev && current && prev !== current) place(prev);         // it starts where the last page had it ...
    else place(current);
    void pill.offsetWidth;
    requestAnimationFrame(function () {                            // ... and glides to where this page has it
      pill.classList.add("ready");
      place(current);
    });
    try { if (current) sessionStorage.setItem("as-nav", String(items.indexOf(current))); } catch (e) {}
    if (mobile.addEventListener) mobile.addEventListener("change", function () { pill.classList.remove("ready"); place(current); requestAnimationFrame(function () { pill.classList.add("ready"); }); });
    if (current && mobile.matches && current.scrollIntoView) nav.scrollLeft = Math.max(0, current.offsetLeft - 24);
  }

  // ── Search ──
  var input = $("#q"), box = $(".search"), clear = $(".clear"), page = $("#page");
  var apps = null, saved = null, loading = false;
  function esc(t) { return String(t).replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;").replace(/"/g, "&quot;"); }
  function swap(fn) { if (document.startViewTransition && !reduce) document.startViewTransition(fn); else fn(); }
  function row(a) {
    var n = esc(a.name);
    return '<div class="row"><a class="row-icon" href="/' + n + '/" tabindex="-1" aria-hidden="true"><img src="/icons/' + esc(a.icon) + '.png" alt="" width="56" height="56"></a>' +
      '<div class="row-body"><a class="row-t" href="/' + n + '/"><b>' + esc(a.title) + '</b><span>' + esc(a.short) + '</span></a>' +
      '<a class="get" href="tos-store:' + n + '" role="button" data-cmd="sudo tpkg install ' + n + '" aria-label="Get ' + esc(a.title) + '"><span>Get</span></a></div></div>';
  }
  function matches(a, q) {
    var h = (a.title + " " + a.name + " " + a.short + " " + a.category + " " + (a.publisher || "")).toLowerCase();
    return q.split(/\s+/).every(function (t) { return !t || h.indexOf(t) >= 0; });
  }
  function show(q) {
    q = q.trim().toLowerCase();
    box.className = input.value.length ? "search has-text" : "search";
    if (!q) {
      if (saved !== null) { var html = saved; saved = null; swap(function () { page.innerHTML = html; place(current); }); }
      return;
    }
    if (!apps) {
      if (!loading) { loading = true; fetch("/apps.json").then(function (r) { return r.json(); }).then(function (j) { apps = j; show(input.value); }).catch(function () { loading = false; }); }
      return;
    }
    var list = apps.filter(function (a) { return matches(a, q); });
    var h = "<h1>Results for “" + esc(input.value.trim()) + "”</h1>";
    h += list.length
      ? '<div class="rows one">' + list.map(row).join("") + "</div>"
      : '<div class="empty"><img class="gl" src="/ui/search-g.svg" alt="" width="16" height="16"><b>No results</b><span>Check the spelling or try a different search.</span></div>';
    swap(function () {
      if (saved === null) saved = page.innerHTML;
      page.innerHTML = h;
      if (page.scrollTo) page.scrollTop = 0;
      place(null);                                               // while you search, no item of the sidebar is the one you are on
    });
  }
  if (input) {
    input.addEventListener("input", function () { show(input.value); });
    input.addEventListener("keydown", function (e) { if (e.key === "Escape") { input.value = ""; show(""); } });
    if (clear) clear.addEventListener("click", function () { input.value = ""; show(""); input.focus(); });
    document.addEventListener("keydown", function (e) {
      if (e.key === "/" && !/^(INPUT|TEXTAREA)$/.test(document.activeElement.tagName)) { e.preventDefault(); input.focus(); }
    });
  }

  // ── Get ──
  var toast = $(".toast"), tt = 0;
  function copy(text) {
    if (navigator.clipboard && navigator.clipboard.writeText) return navigator.clipboard.writeText(text);
    return new Promise(function (ok, no) {
      var ta = document.createElement("textarea");
      ta.value = text; ta.setAttribute("readonly", ""); ta.className = "sr";
      document.body.appendChild(ta); ta.select();
      try { document.execCommand("copy") ? ok() : no(); } catch (e) { no(e); }
      document.body.removeChild(ta);
    });
  }
  function say(parts, ms) {
    if (!toast) return;
    toast.textContent = "";
    parts.forEach(function (p) {
      if (typeof p === "string") toast.appendChild(document.createTextNode(p));
      else { var c = document.createElement("code"); c.textContent = p.code; toast.appendChild(c); }
    });
    toast.className = "toast on";
    clearTimeout(tt);
    tt = setTimeout(function () { toast.className = "toast"; }, ms);
  }
  function label(b, text) {                                      // the label crossfades: out, the words change, in
    var s = b.firstChild;
    if (!s) return;
    b.className = b.className.replace(" swap", "") + " swap";
    setTimeout(function () { s.textContent = text; b.className = b.className.replace(" swap", ""); }, 130);
  }
  document.addEventListener("click", function (e) {
    var t = e.target, b = null;
    for (var n = t; n && n !== document; n = n.parentNode) { if (n.className && /(^| )get( |$)/.test(n.className)) { b = n; break; } }
    if (b) {
      if (inTFire) return;                                       // the link opens the App Store of this system (tFire does it)
      e.preventDefault();
      var cmd = b.getAttribute("data-cmd");
      copy(cmd).then(function () {
        label(b, "Copied");
        setTimeout(function () { label(b, "Get"); }, 1800);
        say(["Copied ", { code: cmd }, ". Paste it in the Terminal in tOS, or use the App Store there."], 3600);
      }, function () { say(["Type this in the Terminal in tOS: ", { code: cmd }], 5000); });
      return;
    }
    // the featured card is one big link
    for (var h = t; h && h !== document; h = h.parentNode) {
      if (h.className && /(^| )hero( |$)/.test(h.className) && h.getAttribute("data-href")) {
        if (t.tagName === "A") return;
        window.location.href = h.getAttribute("data-href");
        return;
      }
    }
  });
})();
