// The sidebar, the tabs and "On this page" of every /tos/* page. A page only has the empty <nav> and <div> placeholders; this fills them
// from the tree below and from the page's own headings, so no page keeps a list of its own that could drift from the others.
// Each of the three has one marker that glides (only transform and opacity move): the pill in the sidebar follows the pointer and goes
// back to the page you are on; the underline of the tabs and the bar of the contents slide to the current one.

var DOCS_NAV_TREE = /*NAV_TREE*/[];

// The tabs are the coarse way to jump to the start of an area (the sidebar is the primary one).
var DOCS_TAB_TREE = /*TAB_TREE*/[];

function _docsReady(el){
  // the first placement has no animation: the marker is where it belongs before anyone sees it
  requestAnimationFrame(function(){ requestAnimationFrame(function(){ el.classList.add("glide-ready"); }); });
}

function renderDocsTabBar(currentArea){
  var mount = document.getElementById("tabBar");
  if (!mount) return;
  var html = "";
  DOCS_TAB_TREE.forEach(function(tab){
    var active = tab.sections.indexOf(currentArea) !== -1;
    html += '<a href="' + tab.href + '"' + (active ? ' class="active" aria-current="page"' : "") + ">" + tab.label + "</a>";
  });
  html += '<span class="tab-glide" aria-hidden="true"></span>';
  mount.innerHTML = html;
  var glide = mount.querySelector(".tab-glide");
  function place(a){
    if (!a) { glide.style.opacity = 0; return; }
    glide.style.opacity = 1;
    glide.style.transform = "translateX(" + a.offsetLeft + "px) scaleX(" + a.offsetWidth + ")";
  }
  var active = mount.querySelector("a.active");
  place(active);
  _docsReady(glide);
  mount.addEventListener("mouseover", function(e){ var a = e.target.closest("a"); if (a) place(a); });
  mount.addEventListener("mouseleave", function(){ place(active); });
  mount.addEventListener("focusin", function(e){ var a = e.target.closest("a"); if (a) place(a); });
  mount.addEventListener("focusout", function(){ place(active); });
  if (active && active.scrollIntoView) { var bar = mount.parentNode; bar.scrollLeft = Math.max(0, active.offsetLeft - 24); }
}

function _docsChevronSvg(){
  return '<svg width="10" height="10" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2.5" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><polyline points="9 6 15 12 9 18"/></svg>';
}

function _docsIsCurrentOrSubpage(href, current){
  // A topic page (/tos/<parent>--<topic>) has no row of its own: its parent's row is the one that is highlighted.
  if (href === current) return true;
  var parentSlug = href === "/tos" ? "index" : href.replace("/tos/", "");
  return current.indexOf("/tos/" + parentSlug + "--") === 0;
}

function renderDocsSidebar(){
  var mount = document.getElementById("sideNav");
  if (!mount) return;
  var current = window.location.pathname.replace(/\/$/, "") || "/tos";
  var html = '<div class="side-inner"><span class="side-glide" aria-hidden="true"></span>';

  DOCS_NAV_TREE.forEach(function(node){
    html += '<div class="grp-section-label">' + node.section + "</div>";
    node.items.forEach(function(it){
      if (it.children && it.children.length) {
        var childActive = it.children.some(function(c){ return c.href === current; });
        var isCurrent = it.href === current;
        var open = childActive || isCurrent;
        html += '<div class="grp' + (open ? " open" : "") + '">';
        html += '<div class="grp-row' + (isCurrent ? " current" : "") + '">';
        html += '<a class="grp-link' + (isCurrent ? " active" : "") + '" href="' + it.href + '"' + (isCurrent ? ' aria-current="page"' : "") + ">" + it.label + "</a>";
        html += '<button class="grp-toggle" type="button" aria-expanded="' + (open ? "true" : "false") + '" aria-label="' + it.label + ' pages">' + _docsChevronSvg() + "</button>";
        html += "</div>";
        html += '<div class="grp-children">';
        it.children.forEach(function(c){
          var on = c.href === current;
          html += '<a href="' + c.href + '"' + (on ? ' class="active" aria-current="page"' : "") + ">" + c.label + "</a>";
        });
        html += "</div></div>";
      } else {
        var on2 = _docsIsCurrentOrSubpage(it.href, current);
        html += '<a href="' + it.href + '" title="' + it.label + '"' + (on2 ? ' class="active" aria-current="page"' : "") + ">" + it.label + "</a>";
      }
    });
  });
  html += "</div>";
  mount.innerHTML = html;

  var inner = mount.querySelector(".side-inner");
  var glide = mount.querySelector(".side-glide");
  function rowOf(el){ return el && (el.closest(".grp-row") || el.closest("a")); }
  function place(row){
    if (!row || row.offsetParent === null) { glide.style.opacity = 0; return; }
    glide.style.opacity = 1;
    glide.style.transform = "translateY(" + (row.getBoundingClientRect().top - inner.getBoundingClientRect().top) + "px)";
  }
  function activeRow(){ return rowOf(inner.querySelector("a.active")); }
  place(activeRow());
  _docsReady(glide);
  inner.addEventListener("mouseover", function(e){ var r = rowOf(e.target); if (r) place(r); });
  inner.addEventListener("mouseleave", function(){ place(activeRow()); });
  inner.addEventListener("focusin", function(e){ var r = rowOf(e.target); if (r) place(r); });
  inner.addEventListener("focusout", function(){ place(activeRow()); });

  inner.querySelectorAll(".grp-toggle").forEach(function(btn){
    btn.addEventListener("click", function(){
      var grp = btn.closest(".grp");
      grp.classList.toggle("open");
      btn.setAttribute("aria-expanded", grp.classList.contains("open") ? "true" : "false");
      glide.classList.remove("glide-ready");                  // the rows moved: the pill jumps to its place, it does not travel
      place(activeRow());
      _docsReady(glide);
    });
  });
  var act = inner.querySelector("a.active");
  if (act && window.innerWidth > 820) {
    var r = act.getBoundingClientRect(), n = mount.getBoundingClientRect();
    if (r.top < n.top || r.bottom > n.bottom) mount.scrollTop += r.top - n.top - n.height / 2;
  }
}

function _docsSlugify(text, used){
  var base = text.toLowerCase().replace(/[^a-z0-9]+/g, "-").replace(/^-+|-+$/g, "") || "section";
  var slug = base, n = 2;
  while (used[slug]) { slug = base + "-" + n; n++; }
  used[slug] = true;
  return slug;
}

function renderDocsToc(){
  var tocMount = document.getElementById("tocNav");
  var content = document.querySelector("main.content");
  if (!tocMount || !content) return;

  // every h2 and h3 is an entry, an h3 under the h2 before it
  var headings = Array.from(content.querySelectorAll("h2, h3")).filter(function(h){
    return !h.closest(".diagram, pre, .callout");
  });
  if (headings.length < 2) { tocMount.style.display = "none"; return; }

  var used = {};
  headings.forEach(function(h){
    if (!h.id) h.id = _docsSlugify(h.textContent, used);
    else used[h.id] = true;
  });

  var html = '<div class="toc-h">On this page</div><div class="toc-inner"><span class="toc-glide" aria-hidden="true"></span>';
  headings.forEach(function(h){
    html += '<a href="#' + h.id + '"' + (h.tagName === "H3" ? ' class="sub"' : "") + ">" + h.textContent + "</a>";
  });
  html += "</div>";
  tocMount.innerHTML = html;

  var inner = tocMount.querySelector(".toc-inner");
  var glide = tocMount.querySelector(".toc-glide");
  var links = Array.from(inner.querySelectorAll("a"));
  var shown = null;
  function setActive(id){
    if (id === shown) return;
    shown = id;
    var cur = null;
    links.forEach(function(a){ var on = a.getAttribute("href") === "#" + id; a.classList.toggle("active", on); if (on) cur = a; });
    if (!cur) { glide.style.opacity = 0; return; }
    glide.style.opacity = 1;
    glide.style.transform = "translateY(" + cur.offsetTop + "px) scaleY(" + cur.offsetHeight + ")";
  }

  // The last heading whose top has gone past a fixed line is the current one (short sections can enter and leave an IntersectionObserver between two ticks).
  var ticking = false;
  function onScroll(){
    if (ticking) return;
    ticking = true;
    requestAnimationFrame(function(){
      ticking = false;
      var line = 120, current = headings[0];
      for (var i = 0; i < headings.length; i++){
        if (headings[i].getBoundingClientRect().top - line <= 0) current = headings[i]; else break;
      }
      setActive(current.id);
    });
  }
  window.addEventListener("scroll", onScroll, { passive: true });
  onScroll();
  _docsReady(glide);
}

function renderDocsCopyButton(){
  var h1 = document.querySelector("main.content h1.page-title");
  if (!h1) return;
  var row = document.createElement("div");
  row.className = "page-title-row";
  h1.parentNode.insertBefore(row, h1);
  row.appendChild(h1);

  var btn = document.createElement("button");
  btn.type = "button";
  btn.className = "copy-page-btn";
  var originalHTML = '<svg width="13" height="13" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><rect x="9" y="9" width="13" height="13" rx="2"/><path d="M5 15H4a2 2 0 0 1-2-2V4a2 2 0 0 1 2-2h9a2 2 0 0 1 2 2v1"/></svg><span>Copy page</span>';
  btn.innerHTML = originalHTML;
  row.appendChild(btn);

  btn.addEventListener("click", function(){
    var article = document.querySelector("main.content");
    var text = article ? article.innerText.trim() : document.title;
    var done = function(){
      btn.innerHTML = '<svg width="13" height="13" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><polyline points="20 6 9 17 4 12"/></svg><span>Copied</span>';
      setTimeout(function(){ btn.innerHTML = originalHTML; }, 1500);
    };
    if (navigator.clipboard && navigator.clipboard.writeText) {
      navigator.clipboard.writeText(text).then(done, function(){
        var ta = document.createElement("textarea");
        ta.value = text; ta.style.position = "fixed"; ta.style.opacity = "0";
        document.body.appendChild(ta); ta.select();
        try { document.execCommand("copy"); done(); } catch (e) {}
        document.body.removeChild(ta);
      });
    }
  });
}

document.addEventListener("DOMContentLoaded", function(){
  var mb = document.getElementById("menuBtn");
  function setNav(open){
    document.body.classList.toggle("nav-open", open);
    if (mb) mb.setAttribute("aria-expanded", open ? "true" : "false");
  }
  if (mb) {
    mb.addEventListener("click", function(){ setNav(!document.body.classList.contains("nav-open")); });
    document.addEventListener("click", function(e){
      if (document.body.classList.contains("nav-open") && !e.target.closest("nav.side") && !e.target.closest("#menuBtn")) setNav(false);
    });
    document.addEventListener("keydown", function(e){
      if (e.key === "Escape" && document.body.classList.contains("nav-open")) { setNav(false); mb.focus(); }
    });
  }
  renderDocsSidebar();
  renderDocsToc();
  renderDocsCopyButton();
  var sec = document.querySelector("main.content .doc-section");
  renderDocsTabBar(sec ? (sec.getAttribute("data-area") || "") : "");
});
