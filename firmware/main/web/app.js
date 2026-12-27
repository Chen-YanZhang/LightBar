/* LightBar device console v4.2 (web/app.js).
 * Unified 5-tab console (overview / update / wifi / help / advanced),
 * Option C follow + Option F stacked brightness bar with dynamic dual-layer
 * surround glow, slim 2700K-5000K slider, and NVS-backed per-preset brightness
 * memory via /api/preset. All existing hardware APIs are preserved. */
(function () {
  'use strict';
  var $ = function (id) { return document.getElementById(id); };

  function fetchT(url, opts, ms) {
    opts = opts || {};
    if (!window.AbortController) return fetch(url, opts);
    var ctl = new AbortController();
    var id = setTimeout(function () { ctl.abort(); }, ms || 12000);
    opts.signal = ctl.signal;
    return fetch(url, opts).then(
      function (r) { clearTimeout(id); return r; },
      function (e) { clearTimeout(id); throw e; }
    );
  }

  /* ---------------------------------------------------------------- tabs */
  var VALID_TABS = { overview: 1, update: 1, wifi: 1, help: 1, advanced: 1 };
  var currentTab = 'overview';
  function showTab(name) {
    if (!VALID_TABS[name]) name = 'overview';
    currentTab = name;
    Array.prototype.forEach.call(document.querySelectorAll('.tab'), function (t) {
      t.className = 'tab' + (t.getAttribute('data-tab') === name ? ' active' : '');
    });
    Array.prototype.forEach.call(document.querySelectorAll('.tab-page'), function (p) {
      p.hidden = p.id !== 'page-' + name;
    });
    if (name === 'advanced') { loadDiag(); loadLog(); }
    if (name === 'wifi') { scan(); pollProv(); }
    if (location.hash !== '#' + name) {
      try { history.replaceState(null, '', '#' + name); } catch (e) {}
    }
  }
  Array.prototype.forEach.call(document.querySelectorAll('.tab'), function (t) {
    t.addEventListener('click', function () {
      showTab(t.getAttribute('data-tab'));
      if (window.scrollY > 0) window.scrollTo(0, 0);
    });
  });
  $('brand-link').addEventListener('click', function (e) {
    e.preventDefault();
    showTab('overview');
    window.scrollTo(0, 0);
  });
  var topbar = $('topbar');
  if (topbar) {
    var syncStuck = function () { topbar.classList.toggle('stuck', window.scrollY > 8); };
    window.addEventListener('scroll', syncStuck, { passive: true });
    syncStuck();
  }

  /* -------------------------------------------------------- visual helpers */
  var PRESET_NAMES = ['sun', 'read', 'focus', 'night'];
  var PRESET_MIREDS = [0, 250, 200, 370]; /* 0=auto, 4000K, 5000K, 2700K */
  function lerp(a, b, t) { return a + (b - a) * t; }
  function kelvinPair(k) {
    var t = Math.max(0, Math.min(1, (k - 2700) / 2300));
    var r1, g1, b1, r2, g2, b2, u;
    if (t < 0.5) {
      u = t * 2;
      r1 = lerp(255, 255, u); g1 = lerp(148, 205, u); b1 = lerp(56, 142, u);
      r2 = lerp(255, 255, u); g2 = lerp(208, 242, u); b2 = lerp(132, 218, u);
    } else {
      u = (t - 0.5) * 2;
      r1 = lerp(255, 148, u); g1 = lerp(205, 208, u); b1 = lerp(142, 255, u);
      r2 = lerp(255, 222, u); g2 = lerp(242, 240, u); b2 = lerp(218, 255, u);
    }
    var r1i = Math.round(r1), g1i = Math.round(g1), b1i = Math.round(b1);
    return {
      c1: 'rgb(' + r1i + ',' + g1i + ',' + b1i + ')',
      c2: 'rgb(' + Math.round(r2) + ',' + Math.round(g2) + ',' + Math.round(b2) + ')',
      rgb1: r1i + ',' + g1i + ',' + b1i
    };
  }
  function lumGlowShadow(effPct, rgb, scale) {
    var f = Math.max(0, Math.min(1, effPct / 100));
    if (f <= 0.005) return 'none';
    var sc = scale || 0.88;
    var r1 = ((3 + 11 * f) * sc).toFixed(1);
    var r2 = ((8 + 34 * f) * sc).toFixed(1);
    var s2 = (4 * f * sc).toFixed(1);
    var a1 = (0.48 * f).toFixed(3);
    var a2 = (0.44 * f).toFixed(3);
    return '0 0 ' + r1 + 'px rgba(' + rgb + ',' + a1 + '), 0 0 ' + r2 + 'px ' + s2 + 'px rgba(' + rgb + ',' + a2 + ')';
  }
  function miredsToK(m) { return Math.round(1000000 / m / 10) * 10; }
  function kToMireds(k) { return Math.max(200, Math.min(370, Math.round(1000000 / k))); }
  function levelPctNum(l) { return Math.round(Math.max(0, Math.min(254, l)) / 254 * 100); }
  function fmtUptime(s) {
    var d = Math.floor(s / 86400), h = Math.floor((s % 86400) / 3600), m = Math.floor((s % 3600) / 60);
    if (d) return d + ' 天 ' + h + ' 小时';
    if (h) return h + ' 小时 ' + m + ' 分';
    return m + ' 分';
  }

  /* Live UI light state + on-demand 60 fps critically damped springs */
  var status = null;
  var ui = { on: true, level: 198, mireds: 300, autoOn: false, presetActive: 255, levelCap: 254 };
  var draggingLum = false, draggingCt = false, lastUserInput = 0, capsApplied = false;
  var lumDownX = 0, lumMoved = false, ctDownX = 0, ctMoved = false;

  function Spring(val, k, c) { this.x = val; this.v = 0; this.t = val; this.k = k; this.c = c; }
  Spring.prototype.snap = function (val) { this.x = val; this.t = val; this.v = 0; };
  Spring.prototype.step = function (dt) {
    var a = this.k * (this.t - this.x) - this.c * this.v;
    this.v += a * dt;
    this.x += this.v * dt;
    if (Math.abs(this.t - this.x) < 0.05 && Math.abs(this.v) < 0.05) {
      this.x = this.t;
      this.v = 0;
    }
  };
  Spring.prototype.settled = function () { return this.x === this.t && this.v === 0; };

  var sEff = new Spring(78, 280, 28);
  var sMi  = new Spring(300, 260, 27);
  var sPwr = new Spring(1, 240, 26);
  var rafId = 0, animLastT = 0;

  function paintLightFrame(effPct, mireds, pwr) {
    effPct = Math.max(0, Math.min(100, effPct));
    mireds = Math.max(200, Math.min(370, mireds));
    pwr = Math.max(0, Math.min(1, pwr));
    var k = miredsToK(mireds);
    var kp = kelvinPair(k);
    var bar = $('lum-bar'), lit = $('lum-lit'), rd = $('lum-rd');
    var mobile = window.innerWidth <= 640;
    var rad = mobile ? 16 : 17;
    var rightClip = Math.max(0, 100 - effPct).toFixed(2);
    lit.style.background = 'linear-gradient(90deg,' + kp.c1 + ',' + kp.c2 + ')';
    lit.style.clipPath = 'inset(0 ' + rightClip + '% 0 0 round ' + rad + 'px)';
    lit.style.opacity = (0.10 + pwr * 0.90).toFixed(3);
    bar.style.boxShadow = lumGlowShadow(effPct, kp.rgb1, mobile ? 0.78 : 0.88);
    $('lum-pct').textContent = String(Math.round(effPct));

    var gap = mobile ? 12 : 14;
    var w = bar.clientWidth || 320;
    var flipPct = Math.min(34, Math.max(15, ((rd.offsetWidth || 68) + gap * 1.6) / w * 100));
    var inside = effPct >= flipPct;
    rd.style.left = effPct.toFixed(2) + '%';
    rd.classList.toggle('is-in', inside);
    rd.style.transform = inside
      ? 'translate(calc(-100% - ' + gap + 'px), -50%)'
      : 'translate(' + gap + 'px, -50%)';

    /* CCT track runs 2700K (left, 370 mireds) -> 5000K (right, 200 mireds) */
    var ctPct = Math.max(0, Math.min(100, (370 - mireds) / 170 * 100));
    $('cct-knob').style.left = ctPct.toFixed(2) + '%';
    $('cct-tip').textContent = k + 'K';
  }

  function animTick(now) {
    var dt = animLastT ? Math.min(0.04, (now - animLastT) / 1000) : 0.016;
    animLastT = now;
    sEff.step(dt);
    sMi.step(dt);
    sPwr.step(dt);
    paintLightFrame(sEff.x, sMi.x, sPwr.x);
    if (sEff.settled() && sMi.settled() && sPwr.settled()) {
      rafId = 0;
      animLastT = 0;
    } else {
      rafId = requestAnimationFrame(animTick);
    }
  }

  function ensureAnim() {
    if (!rafId) {
      animLastT = 0;
      rafId = requestAnimationFrame(animTick);
    }
  }

  function syncLightControls(snap) {
    var targetEff = ui.on ? (ui.level / 254 * 100) : 0;
    var targetPwr = ui.on ? 1 : 0;
    var targetK = miredsToK(ui.mireds);
    $('lum-bar').setAttribute('aria-valuenow', String(ui.on ? ui.level : 0));
    $('lum-bar').setAttribute('aria-valuemax', String(ui.levelCap || 254));
    $('level').value = String(ui.level);
    $('cct-bar').setAttribute('aria-valuenow', String(targetK));
    $('mireds').value = String(ui.mireds);
    $('on-sw').checked = !!ui.on;
    Array.prototype.forEach.call(document.querySelectorAll('.preset'), function (btn) {
      var idx = +btn.getAttribute('data-idx');
      btn.classList.toggle('on', idx === ui.presetActive);
    });

    sEff.t = targetEff;
    sMi.t = ui.mireds;
    sPwr.t = targetPwr;
    if (snap) {
      if (rafId) { cancelAnimationFrame(rafId); rafId = 0; animLastT = 0; }
      sEff.snap(targetEff);
      sMi.snap(ui.mireds);
      sPwr.snap(targetPwr);
      paintLightFrame(sEff.x, sMi.x, sPwr.x);
    } else {
      ensureAnim();
    }
  }
  window.addEventListener('resize', function () { syncLightControls(true); }, { passive: true });

  /* -------------------------------------------------------------- status */
  var STATE_TEXT = {
    ARM_OK: '运行中', DISARMED: '已停止输出', BLOCKED_CRCERR: '启动故障锁定',
    NOCHIPS: '驱动未响应', BOOT: '启动中',
    FAULT_LOCKOUT: '连续故障,请拔电重启'
  };

  function renderStatus(j, first) {
    status = j;
    $('version').textContent = 'v' + j.version;
    $('upd-ver').textContent = j.version + (j.build ? ' · ' + j.build : '');
    $('upd-slot').textContent = j.slot ? (j.slot + ' @ ' + j.slot_addr) : '—';
    ui.levelCap = j.level_cap || 254;
    $('level').max = String(ui.levelCap);

    var text = STATE_TEXT[j.state] || j.state;
    if (j.overtemp) text += ' · 板温过高';
    if (!j.temp_valid && j.state !== 'BOOT') text += ' · 测不到板温';
    if (j.driver === 'stuck') text += ' · 一路驱动故障';
    var abnormal = (j.state !== 'ARM_OK' || !!j.overtemp || j.driver === 'stuck' || !j.temp_valid);
    $('mode').textContent = text;
    $('mode').hidden = !abnormal;
    $('mode-sep').hidden = !abnormal;
    $('dot').hidden = !abnormal;

    var cls = 'idle';
    if (j.state === 'ARM_OK' && j.driver !== 'stuck') cls = j.temp_valid ? 'ok' : 'warn';
    else if (j.state === 'DISARMED' || j.state === 'NOCHIPS' || j.state === 'FAULT_LOCKOUT' || j.driver === 'stuck') cls = 'bad';
    else if (j.state === 'BLOCKED_CRCERR') cls = 'warn';
    $('dot').className = 'status-dot ' + cls;
    $('h-dot').className = 'h-dot ' + cls;

    var used = (j.host && j.host !== 'unknown') ? j.host : (j.ip || '');
    $('host-txt').textContent = j.ip ? used : (j.ap_active ? '配置模式' : '未联网');
    var apiIp = j.ip || (j.ap_active ? '192.168.4.1' : location.hostname);
    $('api-base').textContent = 'http://' + apiIp + '/';

    $('temp').textContent = j.temp_valid ? j.temp.toFixed(1) + ' °C' : '不可用';
    var ts = $('temp-state');
    if (j.overtemp) { ts.textContent = '超温'; ts.className = 'tile-st bad'; }
    else if (j.temp_valid) { ts.textContent = '正常'; ts.className = 'tile-st'; }
    else { ts.textContent = '降级'; ts.className = 'tile-st warn'; }

    var chipsEl = $('chips');
    chipsEl.hidden = (j.chips_ack === 2);
    chipsEl.textContent = j.chips_ack === 1 ? '1/2 在线' : (j.chips_ack === 0 ? '无响应' : '');
    var gb = $('gate-badge');
    if (!j.gate) { gb.textContent = '门禁关'; gb.className = 'tile-st bad'; }
    else if (j.state === 'ARM_OK' && !j.overtemp) { gb.textContent = '已就绪'; gb.className = 'tile-st'; }
    else { gb.textContent = '降级'; gb.className = 'tile-st warn'; }
    $('commissioned').textContent = j.commissioned ? '已配网' : '待配网';
    $('lan-name').textContent = j.url ? (j.hostname + '.local') : '—';

    var capEl = $('cap-warn');
    if (j.level_cap && j.level_cap < 254) {
      capEl.hidden = false;
      capEl.textContent = '亮度已被限制在 ' + levelPctNum(j.level_cap) + '%（在「高级」页设置的全局上限）。';
    } else {
      capEl.hidden = true;
    }

    /* Per-string health dots + warning banner */
    if (j.strings) {
      var KIND = function (k) { return (k & 4) ? '对地短路' : (k & 2) ? '短路' : '开路'; };
      var faulty = [];
      ['warm', 'cold'].forEach(function (ch) {
        var s = j.strings[ch], el = $(ch === 'warm' ? 'str-warm' : 'str-cold'), dots = '';
        var chip = (j.chips && j.chips[ch === 'warm' ? 0 : 1]) || null;
        var chipStuck = chip && chip.stuck, chipOff = chip && !chip.want;
        for (var i = 0; i < 4; i++) {
          var usedStr = i < j.strings.n, bad = usedStr && ((s.fault >> i) & 1);
          var dCls = !usedStr ? 'na' : (bad || chipStuck ? 'bad' : (chipOff ? 'na' : ''));
          if (usedStr) dots += '<i class="' + dCls + '"></i>';
          if (bad) faulty.push((ch === 'warm' ? '2700K OUT' : '5000K OUT') + (i + 1) + ' ' + KIND(s.kind));
        }
        el.innerHTML = dots;
      });
      var sw = $('string-warn');
      if (faulty.length) {
        sw.hidden = false;
        $('string-warn-text').textContent = faulty.join('、') + '，该串已被驱动关闭。' +
          (j.reprobe ? '接好后点「重新检测灯串」恢复。' : '接好后请断电重插 USB-C 恢复（本板 EN 硬接）。');
        $('reprobe').hidden = !j.reprobe;
      } else {
        sw.hidden = true;
      }
    }

    var warn = $('driver-warn');
    if (j.driver === 'stuck') {
      var which = [];
      if (j.chips) { if (j.chips[0].stuck) which.push('2700K'); if (j.chips[1].stuck) which.push('5000K'); }
      warn.hidden = false;
      warn.textContent = which.join(' / ') + ' 驱动卡在故障恢复循环中，请断开 USB-C 电源再重插。';
    } else if (j.driver === 'latched') {
      warn.hidden = false;
      warn.textContent = '驱动已进入故障锁存（ALL_LED_FAULT），请断开电源再重插清除。';
    } else if (j.driver === 'recovering') {
      warn.hidden = false;
      warn.textContent = '驱动正在故障恢复中（FAULT_RECOVERY），请稍候几秒。';
    } else {
      warn.hidden = true;
    }

    var bw = $('boot-warn');
    if (typeof j.uptime === 'number' && j.uptime < 180) {
      bw.hidden = false;
      bw.textContent = '设备 ' + Math.round(j.uptime) + ' 秒前重启。' +
        (j.commissioned ? 'Matter 控制器正在重连（约 30 秒 – 3 分钟），期间请直接用本页控制。' : '');
    } else {
      bw.hidden = true;
    }

    /* Sync light & preset controls unless user is interacting */
    if (first || (!draggingLum && !draggingCt && Date.now() - lastUserInput > 3500)) {
      ui.on = !!j.light.on;
      ui.level = j.light.level;
      ui.autoOn = !!(j.auto && j.auto.on);
      ui.mireds = (ui.autoOn && j.auto.mireds) ? j.auto.mireds : j.light.mireds;
      if (j.presets && typeof j.presets.active === 'number') {
        ui.presetActive = j.presets.active;
      } else {
        ui.presetActive = ui.autoOn ? 0 : 255;
      }
      syncLightControls(!!first);
    } else {
      ui.autoOn = !!(j.auto && j.auto.on);
    }

    if (typeof j.current_code === 'number' && Date.now() - lastUserInput > 4000) {
      renderCur(j.current_code >> 4);
      $('cur-state').textContent = '已保存';
    }
    if (j.rev && !capsApplied) { capsApplied = true; applyRev(j); }
    if (j.hw) renderHw(j.hw);
    if (j.diag) ddRender(j.diag);
    if (typeof j.led_brightness === 'number' && !ledTouched) {
      $('led-bri').value = j.led_brightness;
      $('led-bri-val').textContent = Math.round(j.led_brightness / 255 * 100) + '%';
    }
    if (typeof j.led_quiet === 'number' && !quietTouched) {
      $('led-quiet').checked = !j.led_quiet;
      $('led-quiet-note').textContent = j.led_quiet ? '正常运行时熄灭，仅事件点亮' : '正常运行时白色常亮';
    }
    $('device-note').textContent = j.ota_busy ? '正在写入固件' : (j.overtemp ? '板温过高，暂禁更新' : '可以更新');
    syncButtons();
  }

  function pollStatus(first) {
    fetch('api/status', { cache: 'no-store' }).then(function (r) { return r.json(); })
      .then(function (j) { renderStatus(j, first); }).catch(function () {});
  }

  /* ------------------------------------------------- light control & drag */
  var lightTimer = null;
  function showLightNote(msg) {
    var el = $('light-note');
    el.textContent = msg || '';
    el.hidden = !msg;
  }
  function pushLight(on, level, mireds, withCt) {
    lastUserInput = Date.now();
    if (lightTimer) clearTimeout(lightTimer);
    lightTimer = setTimeout(function () {
      var body = 'on=' + (on ? 1 : 0) + '&level=' + level + (withCt ? '&mireds=' + mireds : '');
      fetch('api/light', { method: 'POST', headers: { 'Content-Type': 'application/x-www-form-urlencoded' }, body: body })
        .then(function (r) { return r.json(); })
        .then(function (j) {
          if (j.applied) showLightNote('');
          else showLightNote('目标已保存，但当前未输出（' + (j.reason || 'gate closed') + '）。');
          if (j.auto === 0) ui.autoOn = false;
        }).catch(function () { showLightNote('下发失败，请检查网络连接。'); });
    }, 120);
  }

  $('on-sw').addEventListener('change', function () {
    ui.on = this.checked;
    syncLightControls(false);
    pushLight(ui.on, ui.level, ui.mireds, !ui.autoOn);
  });

  /* Direct pointer tap (smooth spring) & drag (1:1 instant) for satin brightness bar */
  var lumBar = $('lum-bar');
  function setLumFromClientX(clientX, snap) {
    var r = lumBar.getBoundingClientRect();
    var pct = Math.max(0, Math.min(1, (clientX - r.left) / r.width));
    var cap = ui.levelCap || 254;
    ui.on = true;
    ui.level = Math.max(1, Math.min(cap, Math.round(pct * cap)));
    syncLightControls(!!snap);
    pushLight(true, ui.level, ui.mireds, false);
  }
  lumBar.addEventListener('pointerdown', function (e) {
    if ($('light-card').classList.contains('diag-locked')) return;
    draggingLum = true;
    lumDownX = e.clientX;
    lumMoved = false;
    lastUserInput = Date.now();
    if (lumBar.setPointerCapture) lumBar.setPointerCapture(e.pointerId);
    setLumFromClientX(e.clientX, false);
  });
  lumBar.addEventListener('pointermove', function (e) {
    if (!draggingLum) return;
    if (!lumMoved && Math.abs(e.clientX - lumDownX) > 4) lumMoved = true;
    if (lumMoved) setLumFromClientX(e.clientX, true);
  });
  ['pointerup', 'pointercancel'].forEach(function (ev) {
    lumBar.addEventListener(ev, function () { draggingLum = false; lumMoved = false; lastUserInput = Date.now(); });
  });
  lumBar.addEventListener('keydown', function (e) {
    if (e.key === 'ArrowRight' || e.key === 'ArrowUp') { ui.on = true; ui.level = Math.min(ui.levelCap || 254, ui.level + 6); syncLightControls(false); pushLight(true, ui.level, ui.mireds, false); e.preventDefault(); }
    else if (e.key === 'ArrowLeft' || e.key === 'ArrowDown') { ui.on = true; ui.level = Math.max(1, ui.level - 6); syncLightControls(false); pushLight(true, ui.level, ui.mireds, false); e.preventDefault(); }
  });

  /* Direct pointer tap (smooth spring) & drag (1:1 instant) for Kelvin slider */
  var cctBar = $('cct-bar');
  function setCctFromClientX(clientX, snap) {
    var r = cctBar.getBoundingClientRect();
    var pct = Math.max(0, Math.min(1, (clientX - r.left) / r.width));
    var k = Math.round((2700 + pct * 2300) / 10) * 10;
    ui.on = true;
    ui.mireds = kToMireds(k);
    ui.autoOn = false;
    ui.presetActive = 255;
    syncLightControls(!!snap);
    pushLight(true, ui.level, ui.mireds, true);
  }
  cctBar.addEventListener('pointerdown', function (e) {
    if ($('light-card').classList.contains('diag-locked')) return;
    draggingCt = true;
    ctDownX = e.clientX;
    ctMoved = false;
    lastUserInput = Date.now();
    $('cct-tip').classList.add('show');
    if (cctBar.setPointerCapture) cctBar.setPointerCapture(e.pointerId);
    setCctFromClientX(e.clientX, false);
  });
  cctBar.addEventListener('pointermove', function (e) {
    if (!draggingCt) return;
    if (!ctMoved && Math.abs(e.clientX - ctDownX) > 4) ctMoved = true;
    if (ctMoved) setCctFromClientX(e.clientX, true);
  });
  ['pointerup', 'pointercancel'].forEach(function (ev) {
    cctBar.addEventListener(ev, function () {
      draggingCt = false;
      ctMoved = false;
      lastUserInput = Date.now();
      setTimeout(function () { if (!draggingCt) $('cct-tip').classList.remove('show'); }, 300);
    });
  });

  /* 4 Presets backed by NVS brightness memory (POST /api/preset); tap active card again to cancel */
  Array.prototype.forEach.call(document.querySelectorAll('.preset'), function (btn) {
    btn.addEventListener('click', function () {
      if ($('light-card').classList.contains('diag-locked')) return;
      var id = btn.getAttribute('data-preset');
      var idx = +btn.getAttribute('data-idx');
      var alreadyActive = (idx === ui.presetActive) || (idx === 0 && ui.autoOn);
      lastUserInput = Date.now();
      if (alreadyActive) {
        ui.presetActive = 255;
        if (idx === 0) ui.autoOn = false;
        syncLightControls(false);
        fetch('api/preset', {
          method: 'POST',
          headers: { 'Content-Type': 'application/x-www-form-urlencoded' },
          body: 'id=none'
        }).then(function (r) { return r.json(); }).then(function (j) {
          ui.on = !!j.on;
          ui.level = j.level;
          ui.mireds = j.mireds;
          ui.autoOn = !!j.auto;
          ui.presetActive = j.active;
          syncLightControls(false);
          showLightNote(j.applied ? '' : ('当前未输出（' + (j.reason || 'gate closed') + '）。'));
          pollStatus(false);
        }).catch(function () { showLightNote('取消预设失败。'); });
        return;
      }
      ui.presetActive = idx;
      ui.on = true;
      if (idx > 0 && PRESET_MIREDS[idx]) { ui.autoOn = false; ui.mireds = PRESET_MIREDS[idx]; }
      else { ui.autoOn = true; }
      syncLightControls(false);
      fetch('api/preset', {
        method: 'POST',
        headers: { 'Content-Type': 'application/x-www-form-urlencoded' },
        body: 'id=' + encodeURIComponent(id)
      }).then(function (r) { return r.json(); }).then(function (j) {
        ui.on = !!j.on;
        ui.level = j.level;
        ui.mireds = j.mireds;
        ui.autoOn = !!j.auto;
        ui.presetActive = j.active;
        syncLightControls(false);
        showLightNote(j.applied ? '' : ('当前未输出（' + (j.reason || 'gate closed') + '）。'));
        pollStatus(false);
      }).catch(function () { showLightNote('切换预设失败。'); });
    });
  });

  /* ----------------------------------------------------------------- OTA */
  var elFile = $('file'), elUpload = $('upload'), elCancel = $('cancel');
  var elPct = $('percent'), elBar = $('progress'), elStatus = $('status'), elDetails = $('details');
  var baseVersion = null, phase = 'idle', xhr = null, rebootedAt = 0;

  function setStep(i) {
    ['step-upload', 'step-verify', 'step-write', 'step-reboot'].forEach(function (id, k) {
      var el = $(id); if (el) el.className = (k === i) ? 'active' : '';
    });
  }
  function paint(pct, text, failed) {
    elBar.value = pct; elPct.textContent = pct + '%';
    elStatus.textContent = text; elStatus.className = 'detail' + (failed ? ' error' : '');
    elBar.className = failed ? 'failed' : '';
  }
  function syncButtons() {
    var busy = status && status.ota_busy, blocked = status && status.overtemp;
    var hasFile = elFile.files && elFile.files.length > 0;
    elUpload.disabled = !(hasFile && !busy && !blocked && (phase === 'idle' || phase === 'failed' || phase === 'done'));
    elCancel.disabled = (phase !== 'upload');
  }
  function fail(t, d) { $('ota-prog-wrap').hidden = false; phase = 'failed'; paint(100, t, true); elDetails.textContent = d; syncButtons(); }

  function upload() {
    var f = elFile.files && elFile.files[0];
    if (!f) return;
    $('ota-prog-wrap').hidden = false;
    baseVersion = status ? status.version : null;
    phase = 'upload'; setStep(0);
    paint(0, '准备上传 ' + (f.size / 1024 / 1024).toFixed(2) + ' MB…', false);
    elDetails.textContent = '上传过程中请不要断电。';
    xhr = new XMLHttpRequest();
    xhr.open('POST', 'update', true);
    xhr.setRequestHeader('Content-Type', 'application/octet-stream');
    xhr.upload.onprogress = function (e) {
      if (!e.lengthComputable) return;
      var pct = Math.min(78, Math.round((e.loaded / e.total) * 78));
      setStep(pct < 26 ? 0 : (pct < 52 ? 1 : 2));
      paint(pct, '正在上传… ' + Math.round((e.loaded / e.total) * 100) + '%', false);
    };
    xhr.onload = function () {
      if (xhr.status === 200 || xhr.status === 202) {
        phase = 'reboot'; rebootedAt = Date.now(); setStep(3);
        paint(92, '上传完成，设备正在校验并切换分区…', false);
        elDetails.textContent = '校验通过后自动重启；若启动失败将自动回滚到 ' + baseVersion + '。';
        syncButtons();
      } else {
        fail('设备拒绝更新（HTTP ' + xhr.status + '）。', xhr.responseText || '可能板温过高或已有更新在进行。');
      }
    };
    xhr.onerror = function () { fail('上传中断。', '连接被重置，分区未激活，可重试。'); };
    xhr.onabort = function () { $('ota-prog-wrap').hidden = true; phase = 'idle'; setStep(-1); elPct.textContent = '—'; syncButtons(); };
    xhr.send(f);
  }
  elFile.addEventListener('change', function () {
    var f = elFile.files && elFile.files[0];
    $('file-label').textContent = f ? (f.name + ' · ' + (f.size / 1024 / 1024).toFixed(2) + ' MB') : '上传后自动校验并写入备用分区';
    if (phase === 'failed' || phase === 'done') { $('ota-prog-wrap').hidden = true; phase = 'idle'; setStep(-1); elPct.textContent = '—'; }
    syncButtons();
  });
  elUpload.addEventListener('click', upload);
  elCancel.addEventListener('click', function () { if (xhr) xhr.abort(); });

  /* --------------------------------------------------------------- Wi-Fi */
  var elNets = $('nets'), elPass = $('pass'), elJoin = $('join');
  var selected = null, scanTimer = null;

  function bars(rssi) {
    var n = rssi > -55 ? 4 : rssi > -67 ? 3 : rssi > -78 ? 2 : 1, s = '';
    for (var i = 0; i < 4; i++) s += '<i class="' + (i < n ? 'on' : '') + '"></i>';
    return '<span class="bars">' + s + '</span>';
  }
  function renderNets(j) {
    if (j.scanning) { elNets.innerHTML = '<div class="net-placeholder">正在扫描附近网络…</div>'; $('scan-state').textContent = '正在扫描'; return; }
    if (!j.nets || !j.nets.length) {
      elNets.innerHTML = '<div class="net-placeholder">未扫描到网络，请确认开启 2.4 GHz 或点「重新扫描」。</div>';
      $('scan-state').textContent = '未找到网络';
      elJoin.disabled = (selected === null);
      return;
    }
    $('scan-state').textContent = '找到 ' + j.nets.length + ' 个网络';
    var html = '';
    for (var i = 0; i < j.nets.length; i++) {
      var n = j.nets[i];
      var esc = n.ssid.replace(/[&<>"]/g, function (c) { return { '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' }[c]; });
      html += '<button class="net' + (selected === n.ssid ? ' sel' : '') + '" type="button" data-ssid="' + esc + '">' +
        '<span class="net-name">' + esc + (n.secure ? '<em class="lock">🔒</em>' : '') + '</span>' + bars(n.rssi) + '</button>';
    }
    elNets.innerHTML = html;
    Array.prototype.forEach.call(elNets.querySelectorAll('.net'), function (b) {
      b.addEventListener('click', function () {
        selected = b.getAttribute('data-ssid');
        Array.prototype.forEach.call(elNets.querySelectorAll('.net'), function (x) { x.className = 'net'; });
        b.className = 'net sel';
        elJoin.disabled = false;
        $('join-note').textContent = '已选择 “' + selected + '”';
      });
    });
  }
  function pollScan() {
    fetch('api/scan', { cache: 'no-store' }).then(function (r) { return r.json(); }).then(function (j) {
      renderNets(j);
      if (j.scanning) scanTimer = setTimeout(pollScan, 1200);
    }).catch(function () { $('scan-state').textContent = '读取失败'; });
  }
  function scan() {
    if (scanTimer) clearTimeout(scanTimer);
    selected = null; elJoin.disabled = true;
    fetch('api/scan?start=1', { cache: 'no-store' }).catch(function () {});
    pollScan();
  }

  var pairQrKey = '';
  function mmss(s) { var m = Math.floor(s / 60), r = s % 60; return m + ':' + (r < 10 ? '0' : '') + r; }
  function pollPairing() {
    fetch('api/pairing', { cache: 'no-store' }).then(function (r) { return r.json(); }).then(function (j) {
      $('manual-code').textContent = j.manual || '—';
      var key = (j.ours && j.open ? 'temp-' + j.qr : 'setup');
      if (key !== pairQrKey) { pairQrKey = key; $('pair-qr').src = 'api/qr?k=' + encodeURIComponent(key); }
      if (!j.open) {
        $('pair-state').textContent = j.commissioned ? 'On-Network' : '首次配网';
        $('pair-note').textContent = '';
        $('pair-open').hidden = false; $('pair-close').hidden = true;
        $('code-note').textContent = j.commissioned ? '支持 Apple Home / Home Assistant 多生态共享配对。' : '扫码或输入手动码即可添加。';
      } else if (j.ours) {
        $('pair-state').textContent = '配对窗开启 ' + mmss(j.remaining || 0);
        $('pair-note').textContent = '临时码，过期作废。';
        $('pair-open').hidden = true; $('pair-close').hidden = false;
        $('code-note').textContent = '请在新生态 App 中扫描二维码或输入当前临时码。';
      } else {
        $('pair-state').textContent = '其他生态开窗中';
        $('pair-note').textContent = '请使用对方界面显示的配对码。';
        $('pair-open').hidden = true; $('pair-close').hidden = true;
      }
    }).catch(function () {});
  }
  $('pair-open').addEventListener('click', function () {
    var b = this; b.disabled = true; $('pair-note').textContent = '正在打开…';
    fetch('api/pairing', { method: 'POST', headers: { 'Content-Type': 'application/x-www-form-urlencoded' }, body: 'action=open&secs=600' })
      .then(function (r) { return r.json(); })
      .then(function (j) {
        b.disabled = false;
        if (j.ok) { pairQrKey = ''; pollPairing(); }
        else if (j.err === 'busy') $('pair-note').textContent = '已由其他生态打开配对窗。';
        else $('pair-note').textContent = '打开失败。';
      }).catch(function () { b.disabled = false; $('pair-note').textContent = '请求失败。'; });
  });
  $('pair-close').addEventListener('click', function () {
    fetch('api/pairing', { method: 'POST', headers: { 'Content-Type': 'application/x-www-form-urlencoded' }, body: 'action=close' })
      .then(function () { pairQrKey = ''; pollPairing(); }).catch(function () {});
  });

  function pollProv() {
    fetch('api/prov', { cache: 'no-store' }).then(function (r) { return r.json(); }).then(function (j) {
      $('ap-ssid').textContent = j.ap_active ? j.ap_ssid : (j.ip || '已联网');
      $('ap-state').textContent = j.ap_active ? '热点开启' : (j.ip ? '已联网' : '空闲');
      $('ap-hint').textContent = j.ap_active ? '开放热点，无需密码' : (j.ip ? ('IP ' + j.ip) : '');
      if (j.url) $('lan-url').textContent = '固定访问地址：' + j.url;
      pollPairing();
      var st = j.state;
      if (st === 'connecting') { $('prov-text').textContent = '正在加入网络，约需 10 秒…'; $('prov-bar').value = 55; }
      else if (st === 'connected') { $('prov-text').textContent = '已联网：' + (j.ip || '—'); $('prov-bar').value = 100; }
      else if (st === 'failed') { $('prov-text').textContent = '连接失败，请核对密码和 2.4 GHz。'; $('prov-bar').value = 100; $('prov-bar').className = 'failed'; elJoin.disabled = (selected === null); }
      else if (st === 'ap') { $('prov-text').textContent = '请选择 Wi-Fi 并输入密码。'; $('prov-bar').value = 15; }
      else { $('prov-text').textContent = j.ip ? ('已联网：' + j.ip) : '等待操作。'; $('prov-bar').value = j.ip ? 100 : 0; }
    }).catch(function () {});
  }
  function submitJoin(ssid) {
    if (!ssid) return;
    elJoin.disabled = true; $('join-manual').disabled = true; $('join-note').textContent = '正在发送给设备…';
    fetchT('api/prov', {
      method: 'POST', headers: { 'Content-Type': 'application/x-www-form-urlencoded' },
      body: 'ssid=' + encodeURIComponent(ssid) + '&pass=' + encodeURIComponent(elPass.value)
    }, 15000).then(function (r) {
      if (!r.ok) throw new Error('HTTP ' + r.status);
      $('join-note').textContent = '已提交，等待设备连接…'; pollProv();
    }).catch(function (e) {
      $('join-note').textContent = '设备无响应（' + e.name + '）。';
      elJoin.disabled = false; $('join-manual').disabled = false;
    });
  }
  elJoin.addEventListener('click', function () { submitJoin(selected); });
  $('join-manual').addEventListener('click', function () {
    var v = $('ssid-manual').value.trim();
    if (!v) { $('join-note').textContent = '先输入 Wi-Fi 名称。'; return; }
    selected = v; submitJoin(v);
  });
  $('rescan').addEventListener('click', scan);

  /* ---------------------------------------------------------- advanced/diag */
  var REGNAME = {
    '00': 'BRT 亮度', '02': 'LED 电流', '0E': 'SUP 故障', '10': 'BOOST 故障', '12': 'LED 故障',
    '14': 'FSM 状态', '16': 'PWM 输入', '18': 'PWM 输出', '1A': 'DAC 实际码', '1C': '自适应 boost', '1E': '自动检测'
  };
  var stacksOpen = false;
  function loadDiag() {
    fetch('api/diag', { cache: 'no-store' }).then(function (r) { return r.json(); }).then(function (j) {
      var nvsVal = (j.nvs && j.nvs.ok) ? (j.nvs.used + ' / ' + j.nvs.total) : '—';
      $('diag-top3').innerHTML =
        '<div class="kv-box"><small>NVS 用量</small><b>' + nvsVal + '</b></div>' +
        '<div class="kv-box"><small>启动次数</small><b>' + j.boots + ' 次</b></div>' +
        '<div class="kv-box"><small>可用内存</small><b>' + Math.round(j.heap / 1024) + ' KB</b></div>';

      var kv = '';
      function row(k, v) { kv += '<div><dt>' + k + '</dt><dd>' + v + '</dd></div>'; }
      row('固件版本', j.version + ' · ' + j.build);
      row('运行分区', j.running + ' @ ' + j.running_addr);
      row('备用分区', j.next + ' @ ' + j.next_addr);
      row('运行时间', fmtUptime(j.uptime));
      row('最小内存 / 最大连续块', Math.round(j.heap_min / 1024) + ' KB / ' + Math.round(j.heap_block / 1024) + ' KB');
      row('板载温度', j.temp_valid ? j.temp.toFixed(2) + ' °C' : '不可用');
      row('状态机', j.state + (j.overtemp ? ' · 超温锁存' : ''));
      row('故障计数', j.crit_events + ' 次');
      row('输出目标', (j.light.on ? '开' : '关') + ' · ' + levelPctNum(j.light.level) + '% · ' + miredsToK(j.light.mireds) + 'K');
      row('电流码', '0x' + j.current_code.toString(16).toUpperCase());
      row('Wi-Fi', j.ip ? (j.ip + ' · ' + j.rssi + ' dBm') : '未联网');
      $('diag-kv').innerHTML = kv;

      if (j.stacks) {
        var defs = [['lmon', '安全监控'], ['solar', '日光跟随'], ['httpd', '网页服务'], ['matter', '协议栈'], ['lcli', '串口终端']];
        var sumTot = 0, sumFree = 0, worstMinPct = 100, worstMinB = 1e9, rows = '';
        for (var i = 0; i < defs.length; i++) {
          var sk = defs[i][0], sn = defs[i][1], st = j.stacks[sk];
          if (!st || !st.total) continue;
          var hasVal = st.free > 0 || st.min > 0;
          if (hasVal) {
            sumTot += st.total; sumFree += st.free;
            var mp = Math.round(st.min * 100 / st.total);
            if (mp < worstMinPct) worstMinPct = mp;
            if (st.min < worstMinB) worstMinB = st.min;
          }
          var fpTxt = hasVal ? (st.free + ' B (' + Math.round(st.free * 100 / st.total) + '%)') : '—';
          var mpTxt = hasVal ? (st.min + ' B (' + Math.round(st.min * 100 / st.total) + '%)') : '—';
          var cls = hasVal ? (st.min < 512 ? 'st-bad' : (st.min < 1024 ? 'st-warn' : '')) : '';
          rows += '<tr><td>' + sk + '<span class="st-sub">' + sn + '</span></td><td>' + st.total + ' B</td><td>' + fpTxt + '</td><td class="' + cls + '">' + mpTxt + '</td></tr>';
        }
        var pctFree = sumTot ? Math.round(sumFree * 100 / sumTot) : 0;
        var sumCls = worstMinB < 512 ? 'st-bad' : (worstMinB < 1024 ? 'st-warn' : '');
        $('stacks-card-body').innerHTML = '<details class="card-fold" id="stacks-fold"><summary><span>任务栈</span><span class="fold-val ' + sumCls + '">余量 ' +
          (sumTot ? (pctFree + '%（最低 ' + worstMinPct + '%）') : '—') + '<span class="chev">▾</span></span></summary>' +
          '<table class="stack-tbl"><thead><tr><th>任务</th><th>总量</th><th>余量</th><th>最低余量</th></tr></thead><tbody>' + rows + '</tbody></table></details>';
        var sf = $('stacks-fold');
        if (sf) { sf.open = stacksOpen; sf.addEventListener('toggle', function () { stacksOpen = sf.open; }); }
      }

      var tb = '', order = ['00', '02', '0E', '10', '12', '14', '16', '18', '1A', '1C', '1E'];
      for (var rIdx = 0; rIdx < order.length; rIdx++) {
        var r = order[rIdx];
        tb += '<tr><td>' + r + 'h</td><td>' + ((j.regs.warm && j.regs.warm[r]) || '—') + '</td><td>' + ((j.regs.cold && j.regs.cold[r]) || '—') + '</td><td>' + (REGNAME[r] || '') + '</td></tr>';
      }
      $('regs').querySelector('tbody').innerHTML = tb;

      var hb = '';
      if (j.hist && j.hist.length) {
        for (var k = 0; k < j.hist.length; k++) {
          var h = j.hist[k];
          hb += '<tr><td>' + (k + 1) + '</td><td>' + h.reason + '</td><td>' + h.warm + '</td><td>' + h.cold + '</td></tr>';
        }
        $('hist-count').textContent = j.hist.length + ' 条';
      } else { hb = '<tr><td colspan="4">暂无记录</td></tr>'; $('hist-count').textContent = '0 条'; }
      $('hist').querySelector('tbody').innerHTML = hb;
      $('diag-time').textContent = new Date().toLocaleTimeString();
      $('diag-json').textContent = JSON.stringify(j, null, 1);
      if (j.tune) renderTune(j.tune);
    }).catch(function () { $('diag-time').textContent = '读取失败'; });
  }
  $('diag-refresh').addEventListener('click', loadDiag);

  function fmtT(ms) { var s = ms / 1000; return (s >= 60 ? Math.floor(s / 60) + 'm' : '') + (s % 60).toFixed(s >= 60 ? 0 : 1) + 's'; }
  function loadLog() {
    fetch('api/log', { cache: 'no-store' }).then(function (r) { return r.json(); }).then(function (j) {
      var tb = '';
      for (var i = 0; i < j.events.length; i++) {
        var e = j.events[i];
        tb += '<tr><td>' + fmtT(e.t) + '</td><td>' + e.tag + '</td><td>' + e.msg.replace(/</g, '&lt;') + '</td></tr>';
      }
      $('evlog').querySelector('tbody').innerHTML = tb || '<tr><td colspan="3">暂无事件</td></tr>';
    }).catch(function () {});
  }
  $('log-refresh').addEventListener('click', loadLog);

  /* ------------------------------------------------------------- tuning */
  var tuneBusy = false;
  function renderTune(t) {
    if (!t) return;
    tuneBusy = true;
    $('tune-slope').value = String(t.slope);
    $('tune-ssr').value = String(t.ss_range);
    $('tune-ssm').value = String(t.ss_mod);
    $('tune-ssp').checked = !!t.ss_pseudo;
    $('tune-dither').value = String(t.dither);
    $('tune-uc1').textContent = 'UC1 ' + t.uc1;
    $('tune-state').textContent = '已保存';
    tuneBusy = false;
  }
  function pushTune(field, value) {
    if (tuneBusy) return;
    $('tune-state').textContent = '下发中…';
    fetch('api/tune', { method: 'POST', headers: { 'Content-Type': 'application/x-www-form-urlencoded' }, body: field + '=' + value })
      .then(function (r) { return r.json(); })
      .then(function (j) { renderTune(j); var tn = $('tune-note'); tn.textContent = j.ok ? '已写入两颗驱动并保存。' : '写入失败。'; tn.hidden = false; })
      .catch(function () { $('tune-state').textContent = '失败'; });
  }
  function renderCur(code) {
    var sel = $('cur-sel'), has = false;
    for (var i = 0; i < sel.options.length; i++) if (+sel.options[i].value === code) has = true;
    if (!has) { var o = document.createElement('option'); o.value = code; o.textContent = (160.08 * code * 16 / 4095).toFixed(0) + ' mA（自定义）'; sel.appendChild(o); }
    sel.value = String(code);
  }
  $('cur-sel').addEventListener('change', function () {
    $('cur-state').textContent = '下发中…';
    fetch('api/cur', { method: 'POST', headers: { 'Content-Type': 'application/x-www-form-urlencoded' }, body: 'level=' + this.value })
      .then(function (r) { return r.json(); }).then(function (j) { renderCur(j.level); $('cur-state').textContent = '已保存'; })
      .catch(function () { $('cur-state').textContent = '失败'; });
  });
  $('tune-slope').addEventListener('change', function () { pushTune('slope', this.value); });
  $('tune-ssr').addEventListener('change', function () { pushTune('ss_range', this.value); });
  $('tune-ssm').addEventListener('change', function () { pushTune('ss_mod', this.value); });
  $('tune-ssp').addEventListener('change', function () { pushTune('ss_pseudo', this.checked ? 1 : 0); });
  $('tune-dither').addEventListener('change', function () { pushTune('dither', this.value); });

  var MODE_NAME = ['相移 PWM', 'Hybrid', '恒流', '直接 PWM', '相移 PWM', 'Hybrid', '恒流', '直接 PWM'];
  function applyRev(j) {
    var isNew = j.rev !== 'PCB3_3', ssOn = !isNew;
    ['tune-ssr', 'tune-ssm', 'tune-ssp'].forEach(function (id) {
      var el = $(id); el.disabled = !ssOn;
      var row = el.closest('.row'); if (row) row.className = 'row' + (ssOn ? '' : ' off');
    });
    $('ss-cap-note').textContent = ssOn ? '芯片内置，生效中' : '由主控接管';
    $('sync-freq').disabled = !isNew;
    $('sync-freq').closest('.row').className = 'row' + (isNew ? '' : ' off');
    $('sync-cap-note').textContent = isNew ? '主控提供' : ('当前板 ' + j.rev + ' 由电阻固定');
  }
  function renderHw(h) {
    if (!h) return;
    var line = function (n, c) {
      return n + ':' + (MODE_NAME[c.mode] || c.mode) + ' · ' + c.strings + ' 串 · boost ' + c.boost_khz + ' kHz · PWM ' + c.pwm_hz + ' Hz';
    };
    $('sync-hint').textContent = '芯片自检（1Eh）：' + line('2700K', h.warm) + '；' + line('5000K', h.cold) + '。';
  }

  /* --------------------------------------------------- diagnostic drive */
  var ddTimer = null, ddTouched = 0;
  function ddPaintBar(ch, pct) {
    $(ch === 'warm' ? 'dd-warm-val' : 'dd-cold-val').textContent = pct + '%';
    $(ch === 'warm' ? 'dd-warm-fill' : 'dd-cold-fill').style.width = pct + '%';
    $(ch === 'warm' ? 'dd-warm' : 'dd-cold').value = String(pct);
  }
  function ddRender(d) {
    if (!d) return;
    $('dd-on').checked = !!d.on;
    $('dd-lock-pill').hidden = !d.on;
    ['dd-warm', 'dd-cold', 'dd-both100', 'dd-off'].forEach(function (id) { $(id).disabled = !d.on; });
    $('dd-warm-bar').classList.toggle('disabled', !d.on);
    $('dd-cold-bar').classList.toggle('disabled', !d.on);
    if (Date.now() - ddTouched > 3000) {
      ddPaintBar('warm', d.warm);
      ddPaintBar('cold', d.cold);
    }
    $('dd-note').textContent = '';
    $('light-card').classList.toggle('diag-locked', !!d.on);
    $('on-sw').disabled = !!d.on;
    $('on-note').textContent = d.on ? '诊断模式锁定中' : '';
  }
  function ddPush(body) {
    ddTouched = Date.now();
    if (ddTimer) clearTimeout(ddTimer);
    ddTimer = setTimeout(function () {
      fetch('api/diagdrive', { method: 'POST', headers: { 'Content-Type': 'application/x-www-form-urlencoded' }, body: body })
        .then(function (r) { return r.json(); })
        .then(function (d) { ddTouched = 0; ddRender(d); if (!d.gate) $('dd-note').textContent = '安全门禁关闭，未输出。'; })
        .catch(function () { $('dd-note').textContent = '请求失败'; });
    }, 120);
  }
  function bindDiagBar(barId, ch) {
    var el = $(barId), active = false;
    function upd(cx) {
      var r = el.getBoundingClientRect();
      var p = Math.round(Math.max(0, Math.min(1, (cx - r.left) / r.width)) * 100);
      ddPaintBar(ch, p);
      ddPush(ch + '=' + p);
    }
    el.addEventListener('pointerdown', function (e) {
      if (el.classList.contains('disabled')) return;
      active = true; if (el.setPointerCapture) el.setPointerCapture(e.pointerId); upd(e.clientX);
    });
    el.addEventListener('pointermove', function (e) { if (active) upd(e.clientX); });
    ['pointerup', 'pointercancel'].forEach(function (ev) { el.addEventListener(ev, function () { active = false; }); });
  }
  bindDiagBar('dd-warm-bar', 'warm');
  bindDiagBar('dd-cold-bar', 'cold');
  $('dd-on').addEventListener('change', function () { ddPush('on=' + (this.checked ? 1 : 0)); });
  $('dd-both100').addEventListener('click', function () { ddPaintBar('warm', 100); ddPaintBar('cold', 100); ddPush('warm=100&cold=100'); });
  $('dd-off').addEventListener('click', function () { ddPaintBar('warm', 0); ddPaintBar('cold', 0); ddPush('warm=0&cold=0'); });

  /* --------------------------------------------------- theme (Porcelain / OLED) */
  function themeSetting() { try { return localStorage.getItem('lb-theme') || 'auto'; } catch (e) { return 'auto'; } }
  function themeResolve() {
    var s = themeSetting();
    return s === 'auto' ? (matchMedia('(prefers-color-scheme: dark)').matches ? 'dark' : 'light') : s;
  }
  function themeApply() {
    var t = themeResolve();
    document.documentElement.setAttribute('data-theme', t);
    var m = document.querySelector('meta[name=color-scheme]');
    if (m) m.setAttribute('content', t);
  }
  function themeSave(v) { try { if (v === 'auto') localStorage.removeItem('lb-theme'); else localStorage.setItem('lb-theme', v); } catch (e) {} themeApply(); }
  $('theme-tog').addEventListener('click', function () { themeSave(themeResolve() === 'dark' ? 'light' : 'dark'); });
  $('theme-tog').addEventListener('dblclick', function () { themeSave('auto'); });
  var mq = matchMedia('(prefers-color-scheme: dark)');
  if (mq.addEventListener) mq.addEventListener('change', function () { if (themeSetting() === 'auto') themeApply(); });
  themeApply();

  /* --------------------------------------------------- status LED & actions */
  var ledTimer = null, ledTouched = false, quietTouched = false;
  $('led-quiet').addEventListener('change', function () {
    quietTouched = true;
    var self = this, solid = this.checked ? 1 : 0;
    fetch('api/led', { method: 'POST', headers: { 'Content-Type': 'application/x-www-form-urlencoded' }, body: 'quiet=' + (solid ? 0 : 1) })
      .then(function (r) { return r.json(); })
      .then(function (j) {
        quietTouched = false;
        $('led-quiet').checked = !j.quiet;
        $('led-quiet-note').textContent = (j.quiet ? '正常运行时熄灭，仅事件点亮' : '正常运行时白色常亮') + '（已保存）';
      }).catch(function () { quietTouched = false; self.checked = !solid; });
  });
  $('led-bri').addEventListener('input', function () {
    ledTouched = true;
    $('led-bri-val').textContent = Math.round(this.value / 255 * 100) + '%';
    var v = this.value;
    if (ledTimer) clearTimeout(ledTimer);
    ledTimer = setTimeout(function () {
      fetch('api/led', { method: 'POST', headers: { 'Content-Type': 'application/x-www-form-urlencoded' }, body: 'brightness=' + v })
        .then(function (r) { return r.json(); })
        .then(function (j) { var ln = $('led-note'); ln.textContent = '已保存：状态灯亮度 ' + Math.round(j.brightness / 255 * 100) + '%。'; ln.hidden = false; ledTouched = false; })
        .catch(function () { var ln = $('led-note'); ln.textContent = '保存失败。'; ln.hidden = false; });
    }, 250);
  });

  $('reprobe').addEventListener('click', function () {
    var b = this; b.disabled = true; $('reprobe-note').textContent = '…';
    fetch('api/strings/reprobe', { method: 'POST' }).then(function (r) { return r.json(); }).then(function (j) {
      $('reprobe-note').textContent = j.ok ? '已重启驱动，重新检测中。' : ('无法执行：' + j.reason);
      b.disabled = false; pollStatus(false);
    }).catch(function () { $('reprobe-note').textContent = '请求失败'; b.disabled = false; });
  });

  $('factory').addEventListener('click', function () {
    if (!window.confirm('确定恢复出厂设置？\n将清除 Matter 配对、Wi-Fi、预设记忆与驱动参数，重启后进入配网热点。')) return;
    var btn = this; btn.disabled = true; $('factory-note').textContent = '正在发送…';
    fetchT('api/factory_reset', { method: 'POST', headers: { 'Content-Type': 'application/x-www-form-urlencoded' }, body: 'confirm=yes' }, 8000)
      .then(function (r) {
        if (!r.ok) throw new Error('HTTP ' + r.status);
        $('factory-note').textContent = '正在重置并重启；约 15 秒后连接 LightBar-ES-xxxx 打开 http://192.168.4.1/。';
      }).catch(function (e) { $('factory-note').textContent = '失败：' + e.message; btn.disabled = false; });
  });

  /* ---------------------------------------------------------------- boot */
  var startTab = (location.hash || '#overview').slice(1);
  showTab(VALID_TABS[startTab] ? startTab : 'overview');
  syncLightControls(true);
  pollStatus(true);
  setInterval(function () {
    pollStatus(false);
    if (phase === 'reboot') {
      if (status && baseVersion && status.version !== baseVersion) {
        phase = 'done'; paint(100, '更新完成，设备已运行新版本。', false); setStep(-1);
        elDetails.textContent = '版本 ' + baseVersion + ' → ' + status.version; syncButtons();
      } else if (rebootedAt && Date.now() - rebootedAt > 25000) {
        fail('设备回来了，但版本仍是 ' + (baseVersion || '旧版本') + '。', '镜像未采用或自检失败已回滚，可重试。');
      }
    }
    if (currentTab === 'wifi') pollProv();
  }, 2000);
})();
