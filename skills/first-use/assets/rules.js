// SPDX-License-Identifier: MIT
// 与 scripts/plan.py 一一对应的核对逻辑，供离线界面使用。改一边要改另一边，test_first_use.py 会比对两边输出。
const Rules = (() => {
  const FORMAT = "xiaotai-first-use-plan", PAGES_FORMAT = "xiaotai-first-use-pages", VERSION = 1;
  const PARTS = ["display", "touch", "camera", "audio", "buttons"], RING = 30, APP = "companion";
  const UI = ["profile", "layout", "voice_control", "display_content"];
  const pick = ui => Object.fromEntries(UI.map(key => [key, ui[key] ?? null]));
  const find = (items, key) => items.find(item => item.id === key) || null;
  const own = (object, key) => Object.prototype.hasOwnProperty.call(object, key);
  const get = (object, key) => (own(object, key) ? object[key] : undefined);
  const words = (c, section, key) => (find(c[section], key) || { name: key }).name;
  const has = (board, part) => board.capabilities.some(cap => cap === part || cap.startsWith(part + "-"));
  const fill = (message, args) => Object.entries(args).reduce((out, [key, value]) => out.split("{" + key + "}").join(value), message);

  function empty(c) {
    return {
      format: FORMAT, version: VERSION, name: "my-xiaotai", start: null, board: null, hardware: {}, features: {},
      interaction: pick({}), applications: [APP], home: APP, ring_timeout_s: RING,
      plugins: [], pages: { scheme: null, changes: {} }, source: { commit: c.source.commit, fingerprint: c.source.fingerprint },
    };
  }

  function fromProduct(c, data, name) {
    const plan = empty(c), ui = data.interaction;
    plan.name = name;
    for (const id of data.required_features) plan.features[id] = "required";
    for (const id of data.optional_features) plan.features[id] = "optional";
    plan.interaction = pick(ui);
    plan.applications = [...data.applications];
    plan.home = data.home;
    plan.ring_timeout_s = (data.arbitration || {}).ring_timeout_s ?? RING;
    plan.plugins = [...(data.plugins || [])];
    return plan;
  }

  function start(c, key, board = null) {
    const product = find(c.products, key), scene = find(c.starts, key);
    let plan;
    if (product) plan = fromProduct(c, product.data, "my-" + key);
    else if (scene) {
      plan = empty(c);
      plan.name = "my-" + key;
      plan.features = { ...scene.features };
      plan.hardware = Object.fromEntries(scene.hardware.map(part => [part, true]));
      Object.assign(plan.interaction, scene.interaction || {});
    } else throw new Error(`没有起点「${key}」`);
    plan.start = key;
    plan.board = board;
    return plan;
  }

  const isObject = value => typeof value === "object" && value !== null && !Array.isArray(value);
  const isText = value => value === undefined || value === null || typeof value === "string";
  const isBool = value => typeof value === "boolean";
  const isNames = value => Array.isArray(value) && value.every(item => typeof item === "string") && new Set(value).size === value.length;

  function load(c, raw, current = null) {
    const errors = c.copy.errors;
    const need = (ok, field) => { if (!ok) throw new Error(fill(errors.field, { field })); };
    const or = (value, fallback) => (value === undefined ? fallback : value);
    if (!isObject(raw)) throw new Error(errors.format);
    if (!own(raw, "format") && own(raw, "schema_version") && own(raw, "interaction")) {
      need(raw.schema_version === c.rules.schema, "schema_version");
      need(typeof raw.id === "string", "id");
      for (const field of ["applications", "required_features", "optional_features"]) need(isNames(raw[field]), field);
      need(isNames(or(raw.plugins, [])), "plugins");
      need(typeof raw.home === "string", "home");
      const ui = raw.interaction;
      need(isObject(ui) && typeof ui.profile === "string" && typeof ui.layout === "string" && (or(ui.voice_control, null) === null || isBool(ui.voice_control)) && isText(ui.display_content), "interaction");
      const rules = or(raw.arbitration, {});
      need(isObject(rules) && Number.isInteger(or(rules.ring_timeout_s, RING)), "arbitration");
      need(!raw.required_features.some(id => raw.optional_features.includes(id)), "optional_features");
      const plan = fromProduct(c, raw, raw.id);
      if (current) { plan.board = current.board; plan.hardware = { ...current.hardware }; }
      return plan;
    }
    if (raw.format !== FORMAT && raw.format !== PAGES_FORMAT) throw new Error(errors.format);
    if (raw.version !== VERSION) throw new Error(fill(errors.version, { version: JSON.stringify(raw.version ?? null) }));
    if (raw.format === PAGES_FORMAT) {
      need(isText(raw.scheme), "scheme");
      need(Array.isArray(raw.pages) && raw.pages.every(p => isObject(p) && typeof p.key === "string" && isBool(p.want)), "pages");
      const plan = current ? structuredClone(current) : empty(c);
      plan.pages = { scheme: raw.scheme ?? null, changes: { ...plan.pages.changes, ...Object.fromEntries(raw.pages.map(p => [p.key, p.want])) } };
      return plan;
    }
    const plan = empty(c);
    for (const field of ["start", "board"]) { need(isText(raw[field]), field); plan[field] = raw[field] ?? null; }
    need(typeof or(raw.name, "") === "string", "name");
    const hardware = or(raw.hardware, {}), features = or(raw.features, {}), ui = or(raw.interaction, {});
    need(isObject(hardware) && Object.values(hardware).every(isBool), "hardware");
    need(isObject(features) && Object.values(features).every(v => v === "required" || v === "optional"), "features");
    need(isObject(ui) && isText(ui.profile) && isText(ui.layout) && (or(ui.voice_control, null) === null || isBool(ui.voice_control)) && isText(ui.display_content), "interaction");
    need(isNames(or(raw.applications, [APP])), "applications");
    need(typeof or(raw.home, APP) === "string", "home");
    need(Number.isInteger(or(raw.ring_timeout_s, RING)), "ring_timeout_s");
    need(isNames(or(raw.plugins, [])), "plugins");
    const pages = or(raw.pages, {}), source = or(raw.source, {});
    need(isObject(pages) && isText(pages.scheme) && isObject(or(pages.changes, {})) && Object.values(or(pages.changes, {})).every(isBool), "pages");
    need(isObject(source) && isText(source.commit) && isText(source.fingerprint), "source");
    return {
      ...plan, name: or(raw.name, ""), hardware: { ...hardware }, features: { ...features },
      interaction: pick(ui),
      applications: [...or(raw.applications, [APP])], home: or(raw.home, APP), ring_timeout_s: or(raw.ring_timeout_s, RING),
      plugins: [...or(raw.plugins, [])], pages: { scheme: pages.scheme ?? null, changes: { ...or(pages.changes, {}) } },
      source: { commit: source.commit ?? null, fingerprint: source.fingerprint ?? null },
    };
  }

  const variantOf = board => board.variants.find(v => v.default) || board.variants[0];

  function interaction(c, plan, board) {
    const asked = plan.interaction, off = PARTS.filter(part => get(plan.hardware, part) === false);
    let auto;
    if (board && board.path === "fixed") auto = { profile: variantOf(board).profile, layout: variantOf(board).layout, voice_control: true };
    else {
      const tries = [["touch-full", "large", ["touch", "display"]], ["display-key", "large", ["display"]], ["headless-key", "none", []]]
        .filter(([profile, , parts]) => (asked.profile === null || asked.profile === profile) && !parts.some(part => off.includes(part)));
      const first = tries[0] || [asked.profile || "headless-key", "large"];
      auto = { profile: first[0], layout: first[1] === "large" ? "compact" : first[1], voice_control: true };
      const real = (asked.voice_control === null ? [true, false] : [asked.voice_control]).flatMap(voice_control => tries.map(([profile, layout]) =>
        get((board || {}).resolve || {}, uiKey({ profile, layout, voice_control, display_content: asked.display_content })))).find(Array.isArray);
      if (real) auto = { profile: real[0], layout: real[1], voice_control: Boolean(real[2]) };
    }
    return Object.fromEntries(UI.map(key => [key, asked[key] ?? auto[key] ?? null]));
  }

  const uiKey = ui => `${ui.profile}|${ui.layout}|${Number(ui.voice_control)}|${ui.display_content || ""}`;

  function resolved(c, plan, board) {
    if (!board || !board.resolve) return null;
    const ui = interaction(c, plan, board);
    return get(board.resolve, uiKey(ui)) ?? null;
  }

  function product(c, plan) {
    const order = c.features.map(f => f.id), rank = id => (order.includes(id) ? order.indexOf(id) : order.length);
    const chosen = Object.keys(plan.features).sort((a, b) => rank(a) - rank(b));
    return {
      schema_version: c.rules.schema, id: plan.name, applications: [...plan.applications], home: plan.home,
      required_features: chosen.filter(id => plan.features[id] === "required"),
      optional_features: chosen.filter(id => plan.features[id] === "optional"),
      interaction: Object.fromEntries(Object.entries(interaction(c, plan, find(c.boards, plan.board))).filter(([, value]) => value !== null)),
      arbitration: { policy: c.policies[0], ring_timeout_s: plan.ring_timeout_s }, plugins: [...plan.plugins],
    };
  }

  function registered(c, plan, board) {
    if (!board || !board.registered) return null;
    const entry = c.products.find(p => p.source === board.registered.product);
    if (!entry) return null;
    const content = data => JSON.stringify([[...data.applications].sort(), data.home, [...data.required_features].sort(), [...data.optional_features].sort(),
      ...Object.values(pick(data.interaction)), (data.arbitration || {}).ring_timeout_s ?? null, [...(data.plugins || [])].sort()]);
    return content(entry.data) === content(product(c, plan)) ? entry : null;
  }

  function activeSchemes(c, plan) {
    const board = find(c.boards, plan.board);
    if (!board || board.path === "broken" || board.path === "config") return [];
    if (board.path === "tailored" && !registered(c, plan, board)) {
      const real = resolved(c, plan, board);
      return Array.isArray(real) && real[0] !== "headless-key" ? ["standalone"] : [];
    }
    return board.schemes;
  }

  function targetScheme(c, plan) {
    if (plan.pages.scheme) return plan.pages.scheme;
    const board = find(c.boards, plan.board);
    if (board && board.schemes.length) return board.schemes[0];
    if (board && activeSchemes(c, plan).length) return activeSchemes(c, plan)[0];
    return c.schemes.find(s => s.selectable).id;
  }

  function pageRows(c, plan, scheme = null) {
    const id = scheme || targetScheme(c, plan), entry = find(c.schemes, id), board = find(c.boards, plan.board);
    const now = activeSchemes(c, plan).includes(id), switches = board ? board.switches : [];
    return (entry ? entry.pages : []).map(page => {
      const built = !page.when.length || page.when.some(name => switches.includes(name));
      const fallback = page.kind === "switch" ? built : !page.features.length || page.features.some(id => own(plan.features, id));
      const want = get(plan.pages.changes, page.key) ?? fallback;
      const state = want ? (!now ? "later" : built ? "on" : "switch") : now && built ? "stays" : "off";
      return { key: page.key, want, state, changed: own(plan.pages.changes, page.key) };
    });
  }

  function pagesFile(c, plan) {
    const scheme = targetScheme(c, plan), entry = find(c.schemes, scheme);
    const pages = Object.fromEntries((entry ? entry.pages : []).map(p => [p.key, p]));
    return {
      format: PAGES_FORMAT, version: VERSION, name: plan.name, board: plan.board, scheme, active: activeSchemes(c, plan).includes(scheme),
      pages: pageRows(c, plan).map(r => ({ key: r.key, name: pages[r.key].name, want: r.want, state: r.state, source: pages[r.key].source })),
    };
  }

  function featureFact(c, plan, feature, board) {
    const fact = get(board.features, feature);
    if (fact && fact.headless) {
      const ui = interaction(c, plan, board);
      if (ui.profile === "headless-key" || ui.display_content === "none") return { ...fact, ...fact.headless };
    }
    return fact;
  }

  function featureState(c, plan, feature, board) {
    if (!board) return "none";
    const fact = featureFact(c, plan, feature, board);
    if (!fact || fact.missing.length) return "missing";
    if (board.path === "fixed") return fact.denied ? "denied" : fact.listed ? "listed" : "unlisted";
    if (board.path === "tailored" && !registered(c, plan, board)) return "offline";
    return { host: "console", config: "config" }[board.path] || "built";
  }

  function lacks(c, plan, board, also = null) {
    const missing = PARTS.filter(part => get(plan.hardware, part) && !has(board, part));
    for (const feature of c.features) {
      if (get(plan.features, feature.id) === "required" || feature.id === also) {
        missing.push(...featureFact(c, plan, feature.id, board).missing.filter(part => !missing.includes(part)));
      }
    }
    return missing;
  }

  function alternatives(c, plan, also = null, ready = false) {
    const here = find(c.boards, plan.board);
    let order = ready ? ["fixed", "tailored", "recorded"] : ["tailored", "recorded", "fixed", "config", "host"];
    if (!ready && here && order.includes(here.path)) order = [here.path, ...order.filter(p => p !== here.path)];
    const needed = Object.keys(plan.features).filter(id => plan.features[id] === "required" || id === also);
    const rank = b => (ready && here && here.twins.includes(b.id) ? -1000 : 0) + (ready && own(plan.features, "video_call") && b.video.way !== "both" ? 100 : 0) + order.indexOf(b.path);  // 要视频通话时，双向的排前面
    return c.boards.filter(b => b.id !== plan.board && order.includes(b.path) && !lacks(c, plan, b, also).length && (b.download || !ready)
      && !((ready || b.path === "fixed") && needed.some(id => !(get(b.features, id) || {}).listed)))
      .sort((a, b) => rank(a) - rank(b)).filter((b, n, all) => all.findIndex(x => x.lead === b.lead) === n).slice(0, 3);
  }

  // 标识写错一两个字时，找最接近的一项；差得多就不猜。
  function nearest(items, value) {
    const distance = (a, b) => {
      const row = Array.from({ length: b.length + 1 }, (_, i) => i);
      for (let i = 1; i <= a.length; i++) {
        let last = row[0]; row[0] = i;
        for (let j = 1; j <= b.length; j++) [last, row[j]] = [row[j], Math.min(row[j] + 1, row[j - 1] + 1, last + (a[i - 1] !== b[j - 1] ? 1 : 0))];
      }
      return row[b.length];
    };
    let best = null;
    for (const item of items) {
      const far = distance(value, item.id);
      if (!best || far < best.far || (far === best.far && item.id < best.item.id)) best = { far, item };
    }
    return best && best.far <= Math.floor(value.length / 4) ? best.item : null;
  }

  // 同一块板有两种用法时，说用法，不让人以为是两块板。
  const useOf = (c, board) => board.twins.length ? c.copy.uses[board.path === "fixed" ? "fixed" : "other"] : c.copy.paths[board.path].name;
  const boardLabel = (c, board) => `${board.model}（${useOf(c, board)}）`;

  const readyLabel = (c, board, plan) => fill(c.copy.released, { model: board.model, version: board.download.split("+")[0],
    video: own(plan.features, "video_call") ? get(c.copy.video_ways, board.video.way) || "" : "" });

  function evaluate(c, plan) {
    const text = c.copy, found = [];
    const fix = (kind, op, name = "") => ({ text: fill(text.fixes[kind], { name }), op });
    const add = (code, level, step, subject = "", fixes = null, args = {}) =>
      found.push({ code, level, step, subject, text: fill(text.issues[code], args), fixes: fixes || [] });
    const partName = part => get(text.capabilities, part) || part;
    const move = (b, ready = false) => board && board.twins.includes(b.id) ? fix("twin", { set: "board", value: b.id }, useOf(c, b))
      : fix(ready ? "ready" : "board", { set: "board", value: b.id }, ready ? readyLabel(c, b, plan) : boardLabel(c, b));
    const swap = (also = null) => alternatives(c, plan, also).map(b => move(b));
    const uiName = (profile, layout) => `「${words(c, "profiles", profile)}」${words(c, "layouts", layout)}`;
    const board = find(c.boards, plan.board), fixed = Boolean(board) && board.path === "fixed";

    if (plan.board && !board) {
      const near = nearest(c.boards, plan.board);
      add("UNKNOWN", "error", "hardware", plan.board, [...(near ? [fix("use", { set: "board", value: near.id }, boardLabel(c, near))] : []),
        ...swap().filter(f => !near || f.op.value !== near.id)], { kind: "板子", id: plan.board });
    }
    for (const part of Object.keys(plan.hardware)) {
      if (!PARTS.includes(part)) add("UNKNOWN", "error", "hardware", part, [fix("drop_unknown", { part, to: null })], { kind: "硬件", id: part });
    }
    for (const feature of Object.keys(plan.features)) {
      if (find(c.features, feature)) continue;
      const near = nearest(c.features, feature);
      add("UNKNOWN", "error", "features", feature, [...(near ? [fix("use", { feature, to: null, use: near.id }, near.name)] : []),
        fix("drop_unknown", { feature, to: null })], { kind: "功能", id: feature });
    }
    for (const plugin of plan.plugins) {
      if (!find(c.plugins, plugin)) add("UNKNOWN", "error", "features", plugin, [fix("drop_unknown", { plugin, to: false })], { kind: "插件", id: plugin });
    }
    let unknownUi = false;
    for (const [field, section, kind] of [["profile", "profiles", "操作方式"], ["layout", "layouts", "布局"], ["display_content", "contents", "屏幕显示"]]) {
      const value = plan.interaction[field];
      if (value !== null && !find(c[section], value)) {
        unknownUi = true;
        add("UNKNOWN", "error", "features", value, [fix("drop_unknown", { ui: { [field]: null } })], { kind, id: value });
      }
    }
    if (plan.pages.scheme && !find(c.schemes, plan.pages.scheme)) {
      add("UNKNOWN_PAGE", "warn", "pages", plan.pages.scheme, [fix("drop_unknown", { set: "scheme", value: null })], { id: plan.pages.scheme });
    }
    const pages = Object.fromEntries(c.schemes.flatMap(s => s.pages.map(p => [p.key, p])));
    for (const key of Object.keys(plan.pages.changes)) {
      if (!own(pages, key)) add("UNKNOWN_PAGE", "warn", "pages", key, [fix("drop_unknown", { page: key, to: null })], { id: key });
    }

    if (!plan.board) {
      let choices = [];
      if (Object.keys(plan.features).length || Object.keys(plan.hardware).length) {
        const first = alternatives(c, plan, null, true), rest = alternatives(c, plan).filter(b => !first.some(x => x.lead === b.lead)).slice(0, 2);
        choices = [...first.map(b => [b, readyLabel(c, b, plan)]), ...rest.map(b => [b, boardLabel(c, b)])].map(([b, name]) => fix("pick", { set: "board", value: b.id }, name));
      }
      add("NO_BOARD", "error", "hardware", "", choices);
      const headless = plan.interaction.profile === "headless-key" || get(plan.hardware, "display") === false;
      if (headless && c.boards.every(b => b.path === "host" || has(b, "display"))) add("ALL_SCREENS", "warn", "hardware", "display");
    }
    if (board && board.path === "broken") add("BOARD_BROKEN", "error", "hardware", board.id, swap(), { detail: board.problem });
    for (const part of PARTS) {
      const use = get(plan.hardware, part);
      if (use && board && !has(board, part)) {
        add("HW_LACK", "error", "hardware", part, [...swap(), fix("skip_part", { part, to: null }, partName(part))], { part: partName(part) });
      }
      if (use === false) {
        for (const feature of c.features) {
          const fact = board ? featureFact(c, plan, feature.id, board) : feature;
          if (own(plan.features, feature.id) && fact.needs.includes(part)) {
            add("HW_OFF", "error", "features", feature.id, [fix("use_part", { part, to: true }, partName(part)),
              fix("drop_feature", { feature: feature.id, to: null }, feature.name)], { part: partName(part), feature: feature.name });
          }
        }
      }
    }

    if (!Object.keys(plan.features).length && !fixed) add("NO_FEATURE", "warn", "features");
    for (const feature of c.features) {
      const level = get(plan.features, feature.id);
      if (!level || !board || board.path === "broken") continue;
      const state = featureState(c, plan, feature.id, board), name = feature.name;
      const drop = fix("drop_feature", { feature: feature.id, to: null }, name);
      if (state === "missing") {
        const need = featureFact(c, plan, feature.id, board).missing.map(partName).join("、");
        if (level === "required") {
          add("FEATURE_HW", "error", "features", feature.id, [...swap(feature.id), fix("optional", { feature: feature.id, to: "optional" }), drop], { feature: name, need });
        } else add("FEATURE_SKIP", "warn", "features", feature.id, [drop], { feature: name, need });
      } else if (state === "denied") {
        add("FEATURE_DENIED", level === "required" ? "error" : "warn", "features", feature.id, [...swap(feature.id), drop], { feature: name });
      } else if (state === "unlisted") add("FEATURE_UNLISTED", "warn", "features", feature.id, [...swap(feature.id), drop], { feature: name });
      else if (!fixed && feature.id === "video_call" && board.features.video_call.needs.includes("display")) {
        add("VIDEO_RECVONLY", "info", "features", feature.id);
      }
    }

    const ui = interaction(c, plan, board), real = resolved(c, plan, board), content = ui.display_content;
    const retune = () => {
      const fixes = [], off = ["display", "touch", "buttons"].filter(part => get(plan.hardware, part) === false);
      for (const change of [{ profile: null, layout: null }, { display_content: null }, pick({})]) {
        const keys = Object.keys(change);
        if (keys.every(key => plan.interaction[key] === null) || (keys.length === UI.length && fixes.length)) continue;
        const after = resolved(c, { ...plan, interaction: { ...plan.interaction, ...change } }, board);
        if (Array.isArray(after) && !find(c.profiles, after[0]).needs.some(part => off.includes(part))) {
          fixes.push("profile" in change ? fix("ui", { ui: change }, uiName(after[0], after[1])) : fix("ui_content", { ui: change }));
        }
      }
      return fixes;
    };
    if (fixed) {
      const variant = variantOf(board);
      if (ui.profile !== variant.profile || ui.layout !== variant.layout) {
        add("UI_FIXED", "warn", "features", "interaction", [fix("ui", { ui: { profile: null, layout: null } }, uiName(variant.profile, variant.layout))],
          { asked: uiName(ui.profile, ui.layout), real: uiName(variant.profile, variant.layout) });
      }
    } else if (typeof real === "string" && !unknownUi) {
      add("UI_ERROR", "error", "features", "interaction", retune(), { detail: real });
    } else if (Array.isArray(real) && (real[0] !== ui.profile || real[1] !== ui.layout)) {
      add("UI_ADJUST", "warn", "features", "interaction", [fix("ui", { ui: { profile: real[0], layout: real[1] } }, uiName(real[0], real[1]))],
        { asked: uiName(ui.profile, ui.layout), real: uiName(real[0], real[1]) });
    }
    const shown = Array.isArray(real) ? real[0] : ui.profile;
    if (!fixed && !unknownUi) {
      const needs = find(c.profiles, shown).needs;
      for (const part of ["display", "touch", "buttons"]) {
        if (get(plan.hardware, part) === false && needs.includes(part)) {
          add("HW_UI", "error", "features", "interaction", [...(board ? retune() : [fix("ui", { ui: { profile: null, layout: null } }, "合适的操作方式")]),
            fix("use_part", { part, to: true }, partName(part))], { part: partName(part), profile: words(c, "profiles", shown) });
        }
      }
      const layout = Array.isArray(real) ? real[1] : ui.layout;
      if ((shown === "headless-key") !== (layout === "none")) {
        const want = shown === "headless-key" ? "none" : "compact";
        add("LAYOUT_PAIR", "warn", "features", "interaction", [fix("ui", { ui: { layout: want } }, words(c, "layouts", want))],
          { profile: words(c, "profiles", shown), layout: words(c, "layouts", want) });
      }
      if (own(plan.features, "room") && board && !needs.includes("touch") && c.facts.some(f => f.id === "no_local_room" && f.holds)) add("ROOM_JOIN", "info", "features", "room");
    }
    if (content && board && find(c.contents, content) && (fixed || board.unread.includes("content"))) {
      add(fixed ? "CONTENT_FIXED" : "CONTENT_ONLY", fixed ? "warn" : "info", "features", "content", [fix("ui_content", { ui: { display_content: null } })],
        { content: words(c, "contents", content) });
    }
    if (board && !fixed && !["broken", "recorded"].includes(board.path)) {
      const touched = { profile: plan.interaction.profile, layout: plan.interaction.layout, home: plan.home !== APP, ring: plan.ring_timeout_s !== RING };
      const names = Object.keys(touched).filter(key => touched[key] && board.unread.includes(key)).map(key => text.settings[key]).join("、");
      if (names) add("UNREAD", "info", "features", "interaction", null, { names });
    }
    for (const plugin of c.plugins) {
      if (!plan.plugins.includes(plugin.id) || !board) continue;
      const drop = [fix("drop_plugin", { plugin: plugin.id, to: false }, plugin.name)];
      if (fixed) add("PLUGIN_FIXED", "warn", "features", plugin.id, drop, { plugin: plugin.name });
      else if (!board.plugins[plugin.id]) {
        add("PLUGIN_SKIP", "warn", "features", plugin.id, drop, { plugin: plugin.name, tier: plugin.tier, need: plugin.needs.map(partName).join("、") });
      } else if (board.unread.includes("plugins")) add("PLUGIN_ONLY", "info", "features", plugin.id, drop, { plugin: plugin.name });
    }

    const rows = pageRows(c, plan);
    for (const row of rows) {
      const page = pages[row.key];
      if (row.want && page.features.length && !page.features.some(id => own(plan.features, id))) {
        const names = page.features.map(id => words(c, "features", id));
        add("PAGE_FEATURE", "warn", "pages", row.key, [...page.features.map((id, i) => fix("add_feature", { feature: id, to: "optional" }, names[i])),
          fix("drop_page", { page: row.key, to: false })], { page: page.name, feature: names.map(name => `「${name}」`).join("或") });
      }
    }
    const older = Boolean(board && board.download) && !fixed;
    if (board) {
      for (const [state, code] of [["later", "PAGE_LATER"], ["switch", "PAGE_SWITCH"], ["stays", "PAGE_STAYS"]]) {
        const names = rows.filter(row => row.state === state).map(row => pages[row.key].name);
        const more = names.length > 4 ? fill(text.and_more, { count: String(names.length) }) : "";
        if (names.length) add(code, "info", "pages", "", null, { names: names.slice(0, 4).join("、") + more, older: older ? text.older_pages : "" });
      }
    }

    const name = plan.name, rules = c.rules, hardware = new RegExp(rules.hardware_words, rules.hardware_flags), hardwareWord = name.match(hardware);
    const rename = value => [fix("name", { set: "name", value }, value)];
    if (!name) add("NAME_EMPTY", "error", "confirm", "name", rename("my-xiaotai"));
    else if (hardwareWord) add("NAME_HARDWARE", "error", "confirm", "name", rename("my-xiaotai"), { word: hardwareWord[0] });
    else if (!new RegExp(rules.id).test(name)) add("NAME_FORMAT", "error", "confirm", "name", rename("my-xiaotai"));
    else if (find(c.products, name)) add("NAME_TAKEN", "error", "confirm", "name", rename("my-" + name), { id: name });
    const apps = plan.applications, good = apps.filter(a => new RegExp(rules.name).test(a) && !hardware.test(a));
    if (!good.includes(plan.home)) {
      add("HOME", "error", "confirm", "home", [fix("home", { set: "home", value: APP, apps: good.includes(APP) ? good : [APP, ...good] }, words(c, "products", APP))], { home: plan.home });
    } else if (good.length !== apps.length) add("HOME", "error", "confirm", "home", [fix("apps", { set: "applications", value: good })], { home: plan.home });
    if (plan.ring_timeout_s <= 0) add("RING", "error", "confirm", "ring", [fix("ring", { set: "ring", value: RING })]);

    if (board && board.path !== "broken") {
      const same = registered(c, plan, board);
      const unlisted = c.features.map(f => f.id).filter(id => get(plan.features, id) === "required" && !(get(board.features, id) || {}).listed);
      const ready = alternatives(c, plan, null, true).map(b => move(b, true));
      const spare = c.features.map(f => f.id).filter(id => !own(plan.features, id) && (fixed || older) && (get(board.features, id) || {}).listed);
      const extra = spare.length ? fill(text.ready_gap.extra, { names: spare.map(id => `「${words(c, "features", id)}」`).join("、") }) : "";
      if (fixed) add("FIXED_BOARD", "warn", "confirm", board.id, c.boards.filter(b => board.twins.includes(b.id) && b.path !== "fixed").map(b => move(b)), { extra });
      else if (board.path === "host") add("HOST_BOARD", "info", "confirm", board.id);
      else if (board.path === "recorded") {
        const names = ["profile", "layout", "home", "ring"].filter(key => board.unread.includes(key)).map(key => text.settings[key]).join("、");
        add("RECORDED", "warn", "confirm", board.id, older ? [] : ready, { unread: names ? fill(text.unread_note, { names }) : "" });
      }
      if (same && board.path === "tailored") add("REGISTERED", "info", "confirm", board.id, null, { product: same.name });
      else if (board.path === "tailored") {
        const screen = Array.isArray(real) && real[0] !== "headless-key";
        add("STANDALONE", "warn", "confirm", board.id, older ? [] : ready, { screen: text.standalone_screen[screen ? "yes" : "no"],
          full: board.registered ? fill(text.standalone_more.full, { product: words(c, "products", board.registered.product.split("/").at(-2)) }) : "",
          rtc: board.transport && board.registered ? text.standalone_more.rtc : "" });
      }
      if (board.setup === false) add("NO_SETUP", "warn", "confirm", board.id);
      if (older || (board.path !== "fixed" && board.twins.some(id => find(c.boards, id).download))) add("FROM_2X", "warn", "confirm", board.id);
      if (board.transport === false) add("NO_TRANSPORT", "warn", "confirm", board.id);
      else if (board.transport && (board.path === "recorded" || same)) add("TIRTC_OFF", "warn", "confirm", board.id);
      if (own(plan.features, "video_call") && (fixed || older) && board.features.video_call.listed && !board.video.way) add("VIDEO_UNKNOWN", "info", "features", "video_call");
      if (own(plan.features, "video_call") && (fixed || older) && board.video.way === "up") {
        add("VIDEO_ONEWAY", "warn", "features", "video_call", alternatives(c, plan, null, true).filter(b => b.video.way === "both")
          .map(b => move(b, true)));
      }
      if (Array.isArray(real) && board.over_budget && Object.keys(board.over_budget).length) {
        const chosen = Object.keys(plan.features).filter(id => own(board.features, id) && !featureFact(c, plan, id, board).missing.length).sort();
        const plugins = plan.plugins.filter(id => board.plugins[id]).sort();
        const detail = get(board.over_budget, [chosen.join(","), plugins.join(","), real[0], String(real[2])].join("|"));
        if (detail) add("BUDGET", "error", "confirm", board.id, swap(), { detail });
      }
      if (older) {
        const denied = c.features.map(f => f.id).filter(id => own(plan.features, id) && (get(board.features, id) || {}).denied);
        const gap = [["denied", denied], ["unlisted", unlisted.filter(id => !denied.includes(id))]].filter(([, ids]) => ids.length)
          .map(([kind, ids]) => fill(text.ready_gap[kind], { names: ids.map(id => `「${words(c, "features", id)}」`).join("、") })).join("");
        add("READY", denied.some(id => unlisted.includes(id)) ? "warn" : "info", "confirm", board.id, unlisted.length ? ready : [], { version: board.download, abilities: board.abilities, gap: gap + extra });
      }
      if (board.record) add(older ? "EVIDENCE_OLD" : "EVIDENCE", "info", "confirm", board.id, null, { record: board.record });
    }
    if (plan.source.fingerprint && plan.source.fingerprint !== c.source.fingerprint) add("STALE", "info", "confirm");
    return found;
  }

  // 执行一条改法，只动这一处；空字符串也算写了，所以看有没有这个键
  function apply(plan, op) {
    if (op.set === "scheme") plan.pages.scheme = op.value;
    else if (op.set === "home") { plan.home = op.value; plan.applications = [...(op.apps || plan.applications)]; }
    else if (op.set === "ring") plan.ring_timeout_s = op.value;
    else if (own(op, "set")) plan[op.set] = op.value;
    else if (own(op, "ui")) Object.assign(plan.interaction, op.ui);
    else if (own(op, "plugin")) plan.plugins = [...plan.plugins.filter(id => id !== op.plugin), ...(op.to ? [op.plugin] : [])];
    else {
      const [table, key] = own(op, "feature") ? [plan.features, op.feature] : own(op, "part") ? [plan.hardware, op.part] : [plan.pages.changes, op.page];
      if (own(op, "use") && !own(table, op.use)) table[op.use] = table[key];
      if (op.to === null) delete table[key]; else table[key] = op.to;
    }
    return plan;
  }

  const hostRun = c => fill(c.copy.issues.HOST_RUN, { product: words(c, "products", APP) });

  function outcome(c, plan, issues) {
    const board = find(c.boards, plan.board), path = board ? board.path : "none", same = registered(c, plan, board);
    const ok = !issues.some(i => i.level === "error");
    return { path, ok, export: ok && ["tailored", "recorded", "config", "host"].includes(path), registered: same ? same.id : null };
  }

  return { FORMAT, PAGES_FORMAT, PARTS, APP, find, own, has, words, empty, start, load, interaction, resolved, product, registered, activeSchemes,
    targetScheme, pageRows, pagesFile, featureFact, featureState, lacks, alternatives, useOf, boardLabel, evaluate, apply, hostRun, outcome };
})();
if (typeof module !== "undefined") module.exports = Rules;
