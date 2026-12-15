// PocketLink website: picks the visitor's device, fills in the latest version and sizes.
// Everything works without this script; it only makes the page smarter.
(() => {
  const PLATFORMS = ["windows", "android", "brick", "iphone"];
  const tabs = [...document.querySelectorAll('[role="tab"]')];

  function select(platform, { focus = false } = {}) {
    if (!PLATFORMS.includes(platform)) return;
    for (const t of tabs) {
      const on = t.dataset.platform === platform;
      t.setAttribute("aria-selected", String(on));
      t.tabIndex = on ? 0 : -1;
      document.getElementById(t.getAttribute("aria-controls")).hidden = !on;
      if (on && focus) t.focus();
    }
  }

  tabs.forEach((t, i) => {
    t.addEventListener("click", () => {
      select(t.dataset.platform);
      history.replaceState(null, "", "#" + t.dataset.platform);
    });
    // Arrow keys move between tabs, as screen reader users expect.
    t.addEventListener("keydown", (e) => {
      const step = { ArrowRight: 1, ArrowDown: 1, ArrowLeft: -1, ArrowUp: -1 }[e.key];
      let next = null;
      if (step) next = tabs[(i + step + tabs.length) % tabs.length];
      if (e.key === "Home") next = tabs[0];
      if (e.key === "End") next = tabs[tabs.length - 1];
      if (!next) return;
      e.preventDefault();
      select(next.dataset.platform, { focus: true });
    });
  });

  // ----- Which device is this? -----
  const ua = navigator.userAgent;
  const isIOS = /iPhone|iPod/.test(ua) || (/iPad|Macintosh/.test(ua) && navigator.maxTouchPoints > 1);
  const isAndroid = /Android/i.test(ua);
  const isWindows = /Windows/i.test(ua);
  const mine = isAndroid ? "android" : isIOS ? "iphone" : isWindows ? "windows" : null;
  const mobile = isAndroid || isIOS;

  if (mine) {
    document.querySelector(`[data-platform="${mine}"] .tile-mine`).hidden = false;
  }

  const fromHash = location.hash.slice(1);
  select(PLATFORMS.includes(fromHash) ? fromHash : mine || "windows");
  if (PLATFORMS.includes(fromHash)) document.getElementById("get").scrollIntoView();

  // Hero button says exactly what it will do.
  const cta = document.getElementById("hero-cta");
  const ctaText = { windows: "Get PocketLink for Windows", android: "Get PocketLink for Android", iphone: "Get PocketLink for iPhone" };
  if (mine && ctaText[mine]) {
    cta.textContent = ctaText[mine];
    cta.href = "#" + mine;
  }
  cta.addEventListener("click", (e) => {
    const p = cta.getAttribute("href").slice(1);
    if (PLATFORMS.includes(p)) { e.preventDefault(); select(p); history.replaceState(null, "", "#" + p); document.getElementById("get").scrollIntoView(); }
  });

  // Windows on Arm: Chrome and Edge can tell us the processor type.
  const archHint = document.getElementById("arch-hint");
  if (isWindows && navigator.userAgentData && navigator.userAgentData.getHighEntropyValues) {
    navigator.userAgentData.getHighEntropyValues(["architecture"]).then((v) => {
      if (v.architecture === "arm") {
        archHint.textContent = "This PC has an Arm processor, so pick Download for Windows on Arm.";
        const [x64, arm] = document.querySelectorAll('#panel-windows .dl-row .btn');
        x64.classList.add("btn-quiet");
        arm.classList.remove("btn-quiet");
        arm.parentNode.insertBefore(arm, x64);
      } else if (v.architecture === "x86") {
        archHint.textContent = "This PC needs the standard version: Download for Windows.";
      } else return;
      archHint.hidden = false;
    }).catch(() => {});
  }

  // On a computer, offer to send the Android link to the phone.
  const siteUrl = location.origin + "/#android";
  for (const el of document.querySelectorAll('[data-only="desktop"]')) el.hidden = mobile;
  for (const el of document.querySelectorAll(".site-url")) el.textContent = siteUrl.replace(/^https?:\/\//, "");
  for (const b of document.querySelectorAll("[data-copy]")) {
    b.addEventListener("click", async () => {
      try { await navigator.clipboard.writeText(siteUrl); b.textContent = "Link copied"; }
      catch { b.textContent = "Copy didn't work, select the link above"; }
      setTimeout(() => { b.textContent = "Copy link"; }, 2500);
    });
  }

  // ----- iPhone: SideStore source, guide language -----
  const sourceUrl = "https://pocketlink.stamatasdim.workers.dev/updates/sidestore.json";
  for (const el of document.querySelectorAll('[data-only="ios"]')) el.hidden = !isIOS;
  for (const b of document.querySelectorAll("[data-copy-source]")) {
    const label = b.textContent;
    b.addEventListener("click", async () => {
      try { await navigator.clipboard.writeText(sourceUrl); b.textContent = "Source link copied"; }
      catch { b.textContent = "Copy didn't work, select the link below"; }
      setTimeout(() => { b.textContent = label; }, 2500);
    });
  }
  const langButtons = [...document.querySelectorAll("[data-lang]")];
  function showGuide(lang) {
    for (const g of document.querySelectorAll("[data-guide]")) g.hidden = g.dataset.guide !== lang;
    for (const b of langButtons) {
      const on = b.dataset.lang === lang;
      b.setAttribute("aria-pressed", String(on));
      b.classList.toggle("btn-quiet", !on);
    }
  }
  langButtons.forEach((b) => b.addEventListener("click", () => showGuide(b.dataset.lang)));
  const greek = (navigator.languages || [navigator.language]).some((l) => /^el\b/i.test(l || ""));
  showGuide(greek ? "el" : "en");

  // ----- Latest version and download sizes -----
  const mb = (n) => (n / 1048576).toFixed(n < 10 * 1048576 ? 1 : 0) + " MB";
  const setMeta = (key, text) => { for (const el of document.querySelectorAll(`[data-meta="${key}"]`)) el.textContent = text; };

  fetch("/updates/manifest.json", { cache: "no-cache" })
    .then((r) => (r.ok ? r.json() : Promise.reject(r.status)))
    .then(async (m) => {
      const v = "Version " + m.version;
      const hv = document.getElementById("hero-version");
      hv.textContent = v + ". Free.";
      hv.hidden = false;
      document.getElementById("foot-version").textContent = m.version;
      const f = m.files || {};
      if (f["windows-x64"] && f["windows-arm64"])
        setMeta("windows", `${v}. ${mb(f["windows-x64"].size)} standard, ${mb(f["windows-arm64"].size)} Arm.`);
      if (f.android) setMeta("android", `${v}. ${mb(f.android.size)}.`);
      if (f.ios) setMeta("ios", `${v}. ${mb(f.ios.size)}.`);
      // The Brick's first-install zip isn't in the update list; ask for its size.
      setMeta("trimui-brick", v);
      try {
        const h = await fetch("/download/trimui-brick", { method: "HEAD" });
        const len = Number(h.headers.get("content-length"));
        if (h.ok && len) setMeta("trimui-brick", `${v}. ${mb(len)}.`);
      } catch {}
    })
    .catch(() => {
      setMeta("windows", "");
    });
})();
