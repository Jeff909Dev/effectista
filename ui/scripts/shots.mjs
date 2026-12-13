/**
 * Screenshot harness: drives the built app (ui/dist) on the mock engine the way a user
 * would, in headless Chromium at the plugin's sizes (976x448 by default, 912x424 at the minimum) and
 * deviceScaleFactor 2, writes PNGs to ui/shots/ and an audit of each state to ui/shots/report.json.
 * Exits 1 on console errors, a failed interaction check or a broken design rule. It never shows a
 * window: Chromium runs headless, and the page never leaves this process.
 */
import { mkdir, mkdtemp, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import { chromium } from "playwright";
import playwrightCore from "playwright-core/lib/coreBundle";
import { preview } from "vite";
import { auditPage } from "./audit.mjs";
import { bridgeChecks } from "./checks/bridge.mjs";
import { controlsChecks } from "./checks/controls.mjs";
import { namesCheck, titleCheck } from "./checks/names.mjs";
import { shellChecks } from "./checks/shell.mjs";
import { spectrogramChecks } from "./checks/spectrogram.mjs";

const uiRoot = fileURLToPath(new URL("..", import.meta.url));
const outDir = fileURLToPath(new URL("../shots/", import.meta.url));

const server = await preview({ root: uiRoot, logLevel: "error", preview: { port: 4327, strictPort: false, open: false } });
const baseUrl = server.resolvedUrls?.local[0];
if (!baseUrl) throw new Error("vite preview did not report a URL");

await rm(outDir, { recursive: true, force: true });
await mkdir(outDir, { recursive: true });

const VIEWPORT = { width: 976, height: 448 };
const MIN_VIEWPORT = { width: 912, height: 424 };

const consoleErrors = [];
// Headless Chromium hides every scrollbar unless told not to, and draws the bars macOS asks for. A
// wrapper adds `-AppleShowScrollBars Always`, which Playwright refuses as an argument, so every shot
// draws the classic bar whatever the Mac says.
const headlessShell = playwrightCore.registry.registry.findExecutable("chromium-headless-shell").executablePath();
const wrapperDir = await mkdtemp(join(tmpdir(), "dicefx-shots-"));
const classicBars = join(wrapperDir, "chromium");
await writeFile(classicBars, `#!/bin/sh\nexec ${JSON.stringify(headlessShell)} "$@" -AppleShowScrollBars Always\n`, { mode: 0o755 });
const browser = await chromium.launch({ executablePath: classicBars, ignoreDefaultArgs: ["--hide-scrollbars"] });
const openPage = async (viewport = VIEWPORT, options = {}) => {
  const p = await browser.newPage({ viewport, deviceScaleFactor: 2, ...options });
  p.on("console", (msg) => msg.type() === "error" && consoleErrors.push(msg.text()));
  p.on("pageerror", (err) => consoleErrors.push(String(err)));
  return p;
};

const report = { url: baseUrl, shots: [], checks: [], consoleErrors };
const check = (name, ok, detail = "") => {
  report.checks.push({ name, ok, detail });
  console.log(`${ok ? "ok  " : "FAIL"} ${name}${detail ? ` (${detail})` : ""}`);
};

/** Fonts in, finite animations done, a tooltip on its way shown, two frames painted. */
const settle = async (page) => {
  await page.evaluate(() => document.fonts.ready);
  await page.waitForFunction(() => document.querySelector("[data-tooltip]")?.getAttribute("data-tooltip") !== "pending", null, { timeout: 5000 });
  await page.evaluate(() => Promise.all(document.getAnimations().filter((a) => a.effect?.getTiming().iterations !== Infinity).map((a) => a.finished.catch(() => {}))));
  await page.evaluate(() => new Promise((r) => requestAnimationFrame(() => requestAnimationFrame(r))));
};

/** Rest: no hover, no tooltip, no focus ring. The header's top left corner has no title. */
const rest = async (page) => {
  await page.mouse.move(1, 1);
  await page.evaluate(() => document.activeElement instanceof HTMLElement && document.activeElement.blur());
};

/** Opens the app at `query` and waits for the engine's first state. */
const open = async (page, query = "") => {
  await page.goto(`${baseUrl}${query}`);
  await page.waitForSelector("main[data-mode]");
  await settle(page);
};

const shotNumbers = new Map();
/** A numbered PNG of the page as it is, and its audit; `expectAmber` pins the amber budget at rest. */
const shoot = async (page, name, { atRest = true, expectAmber } = {}) => {
  const number = name.match(/^(\d+)-/)?.[1];
  if (number !== undefined) {
    check(`${name}: no other shot is number ${number}`, !shotNumbers.has(number), shotNumbers.get(number) ?? "");
    shotNumbers.set(number, name);
  }
  if (atRest) await rest(page);
  await settle(page);
  const audit = await page.evaluate(auditPage);
  await page.screenshot({ path: `${outDir}${name}.png` });
  const { width, height } = page.viewportSize();
  report.shots.push({ name, viewport: `${width}x${height}`, atRest, ...audit });
  const amber = audit.amberNodes.map((n) => n.node).join(", ");
  console.log(`shot ${name}: amber ${audit.amberNodes.length} [${amber}], canvases ${audit.canvases.exact}/${audit.canvases.total} exact, off-grid ${audit.offGridCount}, min contrast ${audit.contrast.min}`);
  if (expectAmber !== undefined) check(`${name}: ${expectAmber} amber nodes at rest`, audit.amberNodes.length === expectAmber, amber);
  check(`${name}: every canvas maps 1:1 to device pixels`, audit.canvases.exact === audit.canvases.total, JSON.stringify(audit.canvases.misses));
  check(`${name}: controls on the 4 px grid`, audit.offGridCount === 0, audit.offGrid.join("; "));
  check(`${name}: no text under 3:1`, audit.contrast.below3.length === 0, JSON.stringify(audit.contrast.below3.slice(0, 5)));
  check(`${name}: no text under 10 px`, audit.tooSmall.length === 0, audit.tooSmall.join("; "));
  check(`${name}: nothing is clipped`, audit.clipped.length === 0, audit.clipped.join("; "));
  check(`${name}: no native scrollbar`, audit.scrollbars.length === 0, audit.scrollbars.join("; "));
  await namesCheck(page, name, check);
};

const page = await openPage();

// 01. A fresh instance: SINGLE, INIT, stopped. Amber at rest: the logo alone.
await open(page);
await shoot(page, "01-single-fresh", { expectAmber: 1 });
await titleCheck(page, check);

// 02. STEP FX mode.
await page.getByRole("radio", { name: "STEP FX" }).click();
await page.waitForSelector('main[data-mode="step"]');
await shoot(page, "02-step-mode", { expectAmber: 1 });

// 03. The preset menu open, then 04 with LO-FI loaded.
await open(page);
await page.getByRole("button", { name: "Preset" }).click();
await page.waitForSelector("[role=listbox]");
await shoot(page, "03-preset-menu", { atRest: false });
await page.getByRole("option", { name: "LO-FI" }).click();
await page.waitForFunction(() => document.querySelector("header")?.textContent?.includes("LO-FI"));
await shoot(page, "04-preset-lofi", { expectAmber: 1 });

// 05. BYPASS on: MIX and OUTPUT dim and say why.
await page.getByRole("button", { name: /^Bypass/ }).click();
await page.waitForFunction(() => document.querySelector('header button[aria-pressed="true"]') !== null);
await shoot(page, "05-bypass", { expectAmber: 1 });

// 06. Playing on the internal clock: the position moves, the LED lights, the meters show the demo.
await open(page);
await page.getByRole("button", { name: "Play" }).click();
await page.waitForTimeout(1200);
await shoot(page, "06-playing");

// 07. STEP FX playing a dealt grid.
await open(page, "?mode=step&dice=7&play=1");
await page.waitForTimeout(800);
await shoot(page, "07-step-playing");

// 08. The plugin's minimum size.
const small = await openPage(MIN_VIEWPORT);
await open(small);
await shoot(small, "08-minimum-size", { expectAmber: 1 });
await small.close();

// 09. A tooltip: BYPASS says what it does.
await open(page);
await page.getByRole("button", { name: /^Bypass/ }).hover();
await page.waitForFunction(() => document.querySelector("[data-tooltip]")?.getAttribute("data-tooltip") === "shown", null, { timeout: 5000 });
await shoot(page, "09-tooltip-bypass", { atRest: false });

await page.close();

// 10 to 38: the modes and the spectrogram. The picture holds 6 s, so a shot that turns something
// does it 3 s in, and the picture shows before and after side by side. Each shot has its own page
// and they run together; the mock's clock is each page's own.

/** Opens `query`, lets the picture fill `before` ms, does `act`, waits `after` ms. */
const scene = async ({ query = "", viewport = VIEWPORT, before = 0, act, after = 0 }) => {
  const p = await openPage(viewport);
  await open(p, query);
  if (before) await p.waitForTimeout(before);
  if (act) await act(p);
  await p.evaluate(() => document.activeElement instanceof HTMLElement && document.activeElement.blur());
  if (after) await p.waitForTimeout(after);
  return p;
};
/** Presses `key` `times` times on the control of host parameter `id`, as a user with the keyboard. */
const keys = (id, key, times = 1) => async (p) => {
  await p.locator(`[data-param="${id}"]`).focus();
  for (let i = 0; i < times; i++) await p.keyboard.press(key);
};
const both = (...acts) => async (p) => {
  for (const a of acts) await a(p);
};
/** Drags along a row of the grid from one step to another. */
const paintRun = (kind, from, to) => async (p) => {
  const cell = (s) => p.locator(`[data-step-cell="${kind}"][data-step="${s}"]`);
  const a = await cell(from).boundingBox();
  const b = await cell(to).boundingBox();
  await p.mouse.move(a.x + a.width / 2, a.y + a.height / 2);
  await p.mouse.down();
  await p.mouse.move(b.x + b.width / 2, b.y + b.height / 2, { steps: 6 });
  await p.mouse.up();
};
const TURN = { before: 3000, after: 3000 };

const buildDemo = "?mode=build&banks=demo";
// Auto starts the clock. Shoot within bar 6 (about 1.94 s at 124 BPM).
const runningBuild = {
  query: `${buildDemo}&build=auto&bar=6`,
  after: 900,
  act: async (p) => {
    await p.locator(".build-head").waitFor();
    const plot = await p.locator("[data-spectrogram]").boundingBox();
    const map = await p.getByRole("group", { name: "Build map" }).boundingBox();
    const head = await p.locator(".build-head").boundingBox();
    // The picture sweeps under its own write head (spectrogram.tsx), so this head marks the map only.
    check(`${p.viewportSize().width} build: the map's playhead sits on the map, inside the picture's columns`,
      head && plot && map && head.y === map.y && head.y + head.height === map.y + map.height && head.x > plot.x && head.x < plot.x + plot.width);
  },
};
const scenes = {
  // SINGLE at its default: the chain at rest, the loop passing as it is.
  "10-single-playing": { query: "?play=1", after: 6200 },
  // A factory preset from the menu, 3 s in: LO-FI's resonant low-pass, crush and dark drive.
  "11-single-preset-lofi": {
    query: "?play=1",
    ...TURN,
    act: async (p) => {
      await p.getByRole("button", { name: "Preset" }).click();
      await p.getByRole("option", { name: "LO-FI" }).click();
    },
  },
  // Each effect alone, its knob turned 3 s in.
  "12-single-pitch": { query: "?play=1", ...TURN, act: keys("pitch.amount", "ArrowUp", 7) },
  "13-single-drive": { query: "?play=1", ...TURN, act: keys("drive.amount", "End") },
  "14-single-crush": { query: "?play=1", ...TURN, act: both(keys("crush.amount", "Shift+ArrowUp", 8), keys("crush.a", "Shift+ArrowUp", 3)) },
  "15-single-filter": { query: "?play=1", ...TURN, act: both(keys("filter.amount", "Shift+ArrowLeft", 3), keys("filter.a", "Shift+ArrowUp", 5)) },
  "16-single-punch": { query: "?play=1", ...TURN, act: both(keys("punch.amount", "End"), keys("punch.b", "Shift+ArrowDown", 6)) },
  "17-single-pan": { query: "?play=1", ...TURN, act: keys("pan.b", "End") },
  // WIDTH from 1 to 2, 3 s in: the stereo tint spreads over the hats and the pad.
  "31-single-width-2": { query: "?play=1", ...TURN, act: keys("pan.a", "End") },
  "18-single-verb": { query: "?play=1", ...TURN, act: both(keys("verb.amount", "Shift+ArrowUp", 6), keys("verb.a", "End")) },
  // DELAY all the way up at its dotted 8th, FEEDBACK to 60 %, 3 s in: the hits repeat in time, darker each pass.
  "32-single-delay": { query: "?play=1", ...TURN, act: both(keys("delay.amount", "End"), keys("delay.b", "Shift+ArrowUp", 2)) },
  // FILTER off: its unit dims and keeps every knob; the picture plays without it.
  "19-single-filter-off": { query: "?play=1&set=filter.amount:-0.6,filter.a:0.5,filter.on:0", after: 3000 },
  // STEP FX: empty and stopped, then a dealt grid, then playing it.
  "20-step-empty": { query: "?mode=step", after: 900 },
  "21-step-diced": { query: "?mode=step&dice=11", after: 900 },
  "22-step-playing": { query: "?mode=step&dice=11&play=1", after: 4500 },
  // Painting while it plays: a gate run and a tape stop land on their columns.
  "23-step-painting": { query: "?mode=step&play=1", before: 600, act: both(paintRun("gate", 4, 7), paintRun("tape", 12, 15), paintRun("echo", 8, 8)), after: 4200 },
  "24-step-32-steps": { query: "?mode=step&dice=3&play=1", act: async (p) => p.getByRole("radio", { name: "32 steps" }).click(), after: 4500 },
  // BYPASS 3 s into LO-FI: the ghost stops where the effect does.
  "26-bypass": { query: "?play=1&preset=LO-FI", ...TURN, act: async (p) => p.getByRole("button", { name: /^Bypass/ }).click() },
  // The minimum size in SINGLE and STEP FX.
  "27-min-size-single": { query: "?play=1&preset=WARM GLUE", viewport: MIN_VIEWPORT, after: 6200 },
  "28-min-size-step": { query: "?mode=step&dice=11&play=1", viewport: MIN_VIEWPORT, after: 4500 },
  "29-min-size-step-32-steps": { query: "?mode=step&dice=5&play=1", viewport: MIN_VIEWPORT, act: async (p) => p.getByRole("radio", { name: "32 steps" }).click(), after: 4500 },
  "33-build-ups": { query: buildDemo, expectAmber: 2 },
  "34-build-ups-playing": {
    query: `${buildDemo}&play=1&set=build.amount:0.64,sampler.color:-0.3`,
    act: async (p) => {
      await p.getByRole("radio", { name: "ROLL SOUND 909 RIDE" }).click();
      await p.getByRole("button", { name: "HOLD LEVER 1" }).click();
      await p.locator('[data-param="build.lever1.on"]').click();
    },
    after: 6200,
    expectAmber: 3,
  },
  "35-min-size-build-ups": { query: `${buildDemo}&set=sampler.bank:10,build.roll.bank:10,build.roll.pad:2`, viewport: MIN_VIEWPORT, expectAmber: 2 },
  "36-build-ups-dropped": { query: `${buildDemo}&set=build.hit.bank:6,build.hit.pad:2,build.amount:0.64,build.drop:1,build.drop:0`, expectAmber: 2 },
  "37-build-ups-running": runningBuild,
  "38-min-size-build-ups-running": { ...runningBuild, viewport: MIN_VIEWPORT },
};
// Each scene is shot the moment it ends, so its 6 s of picture are the ones it set up.
await Promise.all(
  Object.entries(scenes).map(async ([name, s]) => {
    const p = await scene(s);
    await shoot(p, name, { expectAmber: name.startsWith("20-") || name.startsWith("21-") ? 1 : s.expectAmber });
    await p.close();
  }),
);

// 25. The preset menu open, INIT first.
const menu = await scene({ query: "?play=1&preset=FILTER RIDE", after: 2500 });
await menu.getByRole("button", { name: "Preset" }).click();
await menu.waitForSelector("[role=listbox]");
await shoot(menu, "25-preset-menu", { atRest: false });
await menu.close();

// 30. A modifier's tooltip: what FILTER's RESO does, with its value.
const tip = await scene({ query: "?play=1&set=filter.amount:-0.4,filter.a:0.6", after: 2000 });
await tip.locator('[data-param="filter.a"]').hover();
await tip.waitForFunction(() => document.querySelector("[data-tooltip]")?.getAttribute("data-tooltip") === "shown", null, { timeout: 5000 });
await shoot(tip, "30-tooltip-reso", { atRest: false });
await tip.close();

await shellChecks({ openPage, baseUrl, check, settle, VIEWPORT, MIN_VIEWPORT });
await bridgeChecks({ openPage, baseUrl, check, settle });
await controlsChecks({ openPage, baseUrl, check, settle, VIEWPORT, MIN_VIEWPORT });
report.frameTimes = await spectrogramChecks({ openPage, baseUrl, check, settle });

check("no console errors", consoleErrors.length === 0, consoleErrors.slice(0, 5).join(" | "));

await writeFile(`${outDir}report.json`, JSON.stringify(report, null, 2));
await browser.close();
await rm(wrapperDir, { recursive: true, force: true });
await server.close();

const failed = report.checks.filter((c) => !c.ok);
console.log(`\n${report.checks.length - failed.length}/${report.checks.length} checks passed, ${report.shots.length} shots in ${outDir}`);
process.exit(failed.length ? 1 : 0);
