// Headless check of index.html's script with a small stand-in for the DOM.
// usage: node page_test.js index.html PROFILE.json   (prints what it checked)
"use strict";
const fs = require("fs");
const [page, profileFile] = process.argv.slice(2);
const html = fs.readFileSync(page, "utf8");
const profile = profileFile ? fs.readFileSync(profileFile, "utf8") : "null";
let script = html.match(/<script>([\s\S]*)<\/script>/)[1];
script = script.replace("/*PROFILE*/null", profile);

class El {
  constructor(id, tag = "div") {
    this.id = id; this.tagName = tag; this.hidden = false; this.style = {
      setProperty(k, v) { this[k] = v; } };
    this.dataset = {}; this.children = []; this.listeners = {};
    this.attrs = {}; this.textContent = ""; this.title = "";
    const cls = new Set();
    this.classList = { add: c => cls.add(c), remove: c => cls.delete(c),
      toggle: (c, on) => (on ?? !cls.has(c)) ? cls.add(c) : cls.delete(c),
      contains: c => cls.has(c) };
  }
  addEventListener(t, f) { (this.listeners[t] ||= []).push(f); }
  fire(t, e = {}) { for (const f of this.listeners[t] || []) f(Object.assign(
    { pointerId: 1, button: 0, preventDefault() {}, stopPropagation() {} }, e)); }
  setAttribute(k, v) { this.attrs[k] = v; }
  appendChild(c) { this.children.push(c); c.parent = this; return c; }
  insertBefore(c) { return this.appendChild(c); }
  setPointerCapture() {} focus() {} blur() {} play() { return Promise.resolve(); }
  contains() { return false; }
  getBoundingClientRect() { return { left: 0, top: 0, width: 1000, height: 800 }; }
  querySelector() { return all.filter(e => e.tagName === "button")[0]; }
}
const ids = ["screen", "typing", "keys", "hint", "start", "go", "status", "bar",
  "light", "keyboard", "tilt", "mic", "webcam", "full", "stage", "device",
  "speaker", "lens", "homeButton"];
const all = [];
const byId = {};
for (const id of ids) { byId[id] = new El(id, ["keyboard", "tilt", "mic",
  "webcam", "full", "go"].includes(id) ? "button" : "div"); all.push(byId[id]); }
const sent = [];
global.document = {
  title: "", getElementById: id => byId[id],
  createElement: tag => { const e = new El(null, tag); all.push(e); return e; },
  querySelectorAll: sel => sel === "[data-key]" ?
    all.filter(e => e.dataset.key) : [],
  documentElement: {}, activeElement: null,
};
global.location = { hash: "#k" };
global.matchMedia = () => ({ matches: false });
Object.defineProperty(global, "navigator", { value: { userAgent: "node", maxTouchPoints: 0 }, configurable: true });
global.screen = {};
global.addEventListener = () => {};
global.setInterval = () => 0;
Object.defineProperty(global, "performance", { value: { now: () => clock }, configurable: true });
let clock = 0, timers = [];
global.setTimeout = (f, ms) => { timers.push([clock + ms, f]); return timers.length; };
global.clearTimeout = () => {};
global.fetch = () => Promise.reject(new Error("no network here"));
global.window = global;

eval(script + "\nchannel = { readyState: 'open', send: m => sent.push(JSON.parse(m)) };" +
     "\nglobalThis.__P = PROFILE;");

const P = globalThis.__P;
const buttons = all.filter(e => e.tagName === "button" && e.dataset.key);
console.log("title:", document.title);
console.log("buttons:", buttons.map(b => `${b.textContent}=${b.dataset.key}` +
  (b.dataset.hold ? `(hold ${b.dataset.hold})` : "")).join(" "));
console.log("hidden:", ["keyboard", "webcam", "light", "tilt", "device"]
  .filter(i => byId[i].hidden).join(" ") || "none");
// press and release every button quickly; held keys must be released
for (const b of buttons) {
  b.fire("pointerdown"); clock += 50; b.fire("pointerup");
  timers.sort((a, b) => a[0] - b[0]);
  while (timers.length && timers[0][0] <= clock + 1000) {
    const [t, f] = timers.shift(); clock = t; f();
  }
}
console.log("sent:", JSON.stringify(sent));
const down = new Map();
for (const m of sent) if (m.key) down.set(m.key[0], m.key[1]);
console.log("all released:", [...down.values()].every(v => !v));
if (P.pointer === "mouse") {
  sent.length = 0;
  const scr = byId.screen;
  scr.videoWidth = 1200; scr.videoHeight = 1920;
  scr.fire("pointermove", { clientX: 100, clientY: 100 });
  scr.fire("pointerdown", { clientX: 100, clientY: 100 });
  scr.fire("pointermove", { clientX: 150, clientY: 120 });
  scr.fire("pointerup", { clientX: 150, clientY: 120 });
  scr.fire("pointerdown", { clientX: 150, clientY: 120, button: 2 });
  scr.fire("pointerup", { clientX: 150, clientY: 120, button: 2 });
  console.log("mouse:", JSON.stringify(sent));
}
if (P.skin !== "none") {
  /* The start overlay and the hint must stay clickable above the screen */
  const z = id => Math.max(...[...html.matchAll(
    new RegExp("#" + id + "\\s*\\{[^}]*z-index:\\s*(\\d+)", "g"))]
    .map(m => +m[1]), -1);
  const screenZ = +(byId.screen.style.zIndex || 0);
  if (!(z("start") > screenZ && z("hint") > screenZ))
    throw new Error(`#start (${z("start")}) or #hint (${z("hint")}) is ` +
                    `not above the screen (${screenZ})`);
  console.log("stacking: start", z("start"), "hint", z("hint"),
              "over screen", screenZ);
  const d = byId.device.style, s = byId.screen.style;
  console.log("skin:", P.skin, "device", d.width, d.height, "screen", s.left,
    s.top, s.width, s.height, "light at", byId.light.style.left,
    byId.light.style.top, "in device:", byId.light.parent === byId.device);
}
