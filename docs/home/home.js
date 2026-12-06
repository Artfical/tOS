// The release (the link and the size of the ISO), the copy button, and the marker that glides under the top bar's links.
(function () {
  var dl = document.getElementById("dl"), bar = document.getElementById("dl-bar"), info = document.getElementById("dlinfo");
  fetch("https://api.github.com/repos/Artfical/tOS/releases/latest").then(function (r) { return r.json(); }).then(function (d) {
    var a = (d.assets || []).filter(function (x) { return /\.iso$/.test(x.name); })[0];
    if (!a) return;
    dl.href = bar.href = a.browser_download_url;
    dl.textContent = "Download the ISO (" + (a.size / 1048576).toFixed(0) + " MB)";
    info.textContent = a.name + ", released " + (d.published_at || "").slice(0, 10);
  }).catch(function () {});

  document.querySelectorAll(".copy").forEach(function (btn) {
    btn.addEventListener("click", function () {
      var code = document.getElementById(btn.getAttribute("data-copy")).querySelector("code").textContent;
      var done = function () { btn.textContent = "Copied"; setTimeout(function () { btn.textContent = "Copy"; }, 1500); };
      if (navigator.clipboard && navigator.clipboard.writeText) navigator.clipboard.writeText(code).then(done, function () {});
    });
  });

  // Glide: one pill that follows the pointer (or the keyboard focus) along the links and goes away when it leaves
  var links = document.querySelector(".links"), glide = document.querySelector(".links-glide");
  if (links && glide) {
    var placed = false;
    var place = function (a) {
      if (!a) { glide.style.opacity = 0; placed = false; glide.classList.remove("glide-ready"); return; }
      glide.style.transform = "translateX(" + a.offsetLeft + "px) scaleX(" + a.offsetWidth + ")";
      glide.style.opacity = 1;
      if (!placed) { placed = true; requestAnimationFrame(function () { requestAnimationFrame(function () { glide.classList.add("glide-ready"); }); }); }
    };
    links.addEventListener("mouseover", function (e) { var a = e.target.closest("a"); if (a) place(a); });
    links.addEventListener("mouseleave", function () { place(null); });
    links.addEventListener("focusin", function (e) { var a = e.target.closest("a"); if (a) place(a); });
    links.addEventListener("focusout", function () { place(null); });
  }
})();
