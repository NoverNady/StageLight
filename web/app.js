/* ============================================================================
 * StageLight — Shadow Theater 3-Curtain Controller Web App
 * Features:
 *   - 100% offline Arabic RTL interface
 *   - Automatic Mock Mode when opened on file:// or localhost/127.0.0.1
 *   - Real-time ESP32 REST API integration with clock interpolation
 * ============================================================================ */

(() => {
  'use strict';

  // Exact 24-key table matching shared/protocol.h (indices 0..23)
  const KEYS = [
    { idx: 0,  name: 'سطوع +',      sub: 'BRIGHT+', type: 'bright', hex: null,      darkText: false },
    { idx: 1,  name: 'سطوع -',      sub: 'BRIGHT-', type: 'bright', hex: null,      darkText: false },
    { idx: 2,  name: 'إطفاء',       sub: 'OFF',     type: 'off',    hex: '#1c2030', darkText: false },
    { idx: 3,  name: 'تشغيل',       sub: 'ON',      type: 'on',     hex: '#22c55e', darkText: true  },
    { idx: 4,  name: 'أحمر',        sub: 'R',       type: 'color',  hex: '#ef4444', darkText: false },
    { idx: 5,  name: 'أخضر',        sub: 'G',       type: 'color',  hex: '#22c55e', darkText: true  },
    { idx: 6,  name: 'أزرق',        sub: 'B',       type: 'color',  hex: '#2563eb', darkText: false },
    { idx: 7,  name: 'أبيض',        sub: 'W',       type: 'color',  hex: '#e6ebf2', darkText: true  },
    { idx: 8,  name: 'أحمر برتقالي', sub: '',       type: 'color',  hex: '#f94f2c', darkText: false },
    { idx: 9,  name: 'أخضر فاتح',   sub: '',        type: 'color',  hex: '#4ade80', darkText: true  },
    { idx: 10, name: 'أزرق داكن',   sub: '',        type: 'color',  hex: '#1d4ed8', darkText: false },
    { idx: 11, name: 'وميض',        sub: 'FLASH',   type: 'mode',   hex: '#f43f5e', darkText: false, modeClass: 'mode-flash'  },
    { idx: 12, name: 'برتقالي',     sub: '',        type: 'color',  hex: '#f97316', darkText: true  },
    { idx: 13, name: 'سماوي',       sub: '',        type: 'color',  hex: '#22d3ee', darkText: true  },
    { idx: 14, name: 'بنفسجي',      sub: '',        type: 'color',  hex: '#7c3aed', darkText: false },
    { idx: 15, name: 'ستروب',       sub: 'STROBE',  type: 'mode',   hex: '#e2e8f0', darkText: true,  modeClass: 'mode-strobe' },
    { idx: 16, name: 'برتقالي فاتح', sub: '',       type: 'color',  hex: '#fb923c', darkText: true  },
    { idx: 17, name: 'فيروزي',      sub: '',        type: 'color',  hex: '#14b8a6', darkText: true  },
    { idx: 18, name: 'أرجواني',     sub: '',        type: 'color',  hex: '#a855f7', darkText: false },
    { idx: 19, name: 'تلاشي',       sub: 'FADE',    type: 'mode',   hex: '#818cf8', darkText: false, modeClass: 'mode-fade'   },
    { idx: 20, name: 'أصفر',        sub: '',        type: 'color',  hex: '#facc15', darkText: true  },
    { idx: 21, name: 'أزرق مخضر',   sub: '',        type: 'color',  hex: '#0e7490', darkText: false },
    { idx: 22, name: 'وردي',        sub: '',        type: 'color',  hex: '#ec4899', darkText: false },
    { idx: 23, name: 'ناعم',        sub: 'SMOOTH',  type: 'mode',   hex: '#38bdf8', darkText: true,  modeClass: 'mode-smooth' }
  ];

  const SLOT_META = [
    { idx: 0, key: 'right',  name: 'اليمين', fullName: 'الستارة اليمنى' },
    { idx: 1, key: 'center', name: 'الوسط',  fullName: 'الستارة الوسطى' },
    { idx: 2, key: 'left',   name: 'الشمال', fullName: 'الستارة اليسرى' }
  ];

  const BOARD_NAMES = {
    1: 'Master #1 (ESP32)',
    2: 'Slave #2 (NodeMCU)',
    3: 'Slave #3 (NodeMCU)'
  };

  const BOARD_SHORT = { 1: 'ماستر #1', 2: 'سليف #2', 3: 'سليف #3' };
  const LIVE_COLOR_KEYS = [4, 5, 6, 7, 8, 9, 10, 12, 13, 14, 16, 17, 18, 20, 21, 22];
  const LIVE_TOP_KEYS   = [3, 2, 1, 0];
  const LIVE_MODE_KEYS  = [11, 15, 19, 23];

  const MAX_CUES = 100;
  const KEY_CUSTOM_CYCLE = 250;
  const MIN_CYCLE_MS = 220;
  const MAX_CYCLE_MS = 10000;
  const MOCK_STORAGE_KEY = 'stagelight_mock_v1';

  // 15-color circular Hue Wheel matching shared/protocol.h
  const HUE_WHEEL = [4, 8, 12, 16, 20, 9, 5, 17, 13, 21, 6, 10, 14, 18, 22];
  const CYCLE_PALETTE_KEYS = [...HUE_WHEEL, 7]; // 15 wheel colors + White
  const TRANSITION_META = [
    { id: 0, short: '',           name: 'فوري' },
    { id: 1, short: 'ناعم',       name: 'تدرج ألوان ناعم' },
    { id: 2, short: 'تعتيم ناعم', name: 'تعتيم وتغيير ناعم' }
  ];

  // Diagnostic test show (matches shows/test_show.json)
  const TEST_SHOW_CUES = [
    { timeMs: 0,     mask: 7, keyIdx: 3,  transition: 0, label: 'تشغيل الكل - بداية الاختبار' },
    { timeMs: 2000,  mask: 7, keyIdx: 4,  transition: 0, label: 'فوري - أحمر للكل' },
    { timeMs: 5000,  mask: 7, keyIdx: 20, transition: 1, label: 'تدرج ناعم - أحمر إلى أصفر' },
    { timeMs: 9000,  mask: 7, keyIdx: 6,  transition: 2, label: 'تعتيم وتغيير ناعم - أصفر إلى أزرق' },
    { timeMs: 14000, mask: 1, keyIdx: 4,  transition: 0, label: 'تزامن مختلف - يمين أحمر' },
    { timeMs: 14000, mask: 2, keyIdx: 7,  transition: 0, label: 'تزامن مختلف - وسط أبيض' },
    { timeMs: 14000, mask: 4, keyIdx: 6,  transition: 0, label: 'تزامن مختلف - شمال أزرق' },
    { timeMs: 18000, mask: 7, keyIdx: 13, transition: 1, label: 'تدرج ناعم للكل - سماوي' },
    { timeMs: 22000, mask: 7, keyIdx: 2,  transition: 2, label: 'تلاشي وإطفاء ناعم - نهاية الاختبار' }
  ];

  const IS_MOCK_MODE = (
    window.location.protocol === 'file:' ||
    window.location.hostname === 'localhost' ||
    window.location.hostname === '127.0.0.1' ||
    window.location.hostname === '' ||
    new URLSearchParams(window.location.search).get('mock') === '1'
  );

  // ==========================================================================
  // Helpers
  // ==========================================================================
  function formatTimeMs(ms) {
    const totalSec = Math.max(0, Math.floor((ms || 0) / 1000));
    const m = Math.floor(totalSec / 60);
    const s = totalSec % 60;
    return `${String(m).padStart(2, '0')}:${String(s).padStart(2, '0')}`;
  }

  function maskToNames(mask) {
    if ((mask & 0x07) === 0x07) return 'الكل';
    if ((mask & 0x07) === 0) return 'لا شيء';
    const names = [];
    for (const slot of SLOT_META) {
      if (mask & (1 << slot.idx)) names.push(slot.name);
    }
    return names.join(' + ');
  }

  function sortCuesStable(list) {
    return list
      .map((c, idx) => ({ ...c, _ord: idx }))
      .sort((a, b) => (a.timeMs - b.timeMs) || (a._ord - b._ord))
      .map(({ _ord, ...rest }) => rest);
  }

  function isColorKey(k) {
    return KEYS[k] && KEYS[k].type === 'color';
  }

  function isModeKey(k) {
    return KEYS[k] && KEYS[k].type === 'mode';
  }

  // ==========================================================================
  // Mock ESP32 Backend (Active on file:// and localhost)
  // ==========================================================================
  class MockEsp32Backend {
    constructor() {
      this.playback = 'IDLE';
      this.startWallMs = 0;
      this.pausedElapsedMs = 0;
      this.nextCueIdx = 0;
      this.autoOnBeforeColor = true;
      this.wakeDelayMs = 140;
      this.dimSteps = 4;
      this.stepDelayMs = 220;
      this.preDimBeforeOff = true;
      this.mapping = { right: 1, center: 2, left: 3 };
      this.boards = [
        { id: 1, online: true, family: 'FF', reportedFamily: 'FF', familySynced: true, ip: '192.168.4.1', lastSeenMs: 0,   version: '1.4.5', otaState: 'IDLE', otaDetail: '' },
        { id: 2, online: true, family: 'FF', reportedFamily: 'FF', familySynced: true, ip: '192.168.4.2', lastSeenMs: 320, version: '1.4.5', otaState: 'IDLE', otaDetail: '' },
        { id: 3, online: true, family: 'F7', reportedFamily: 'F7', familySynced: true, ip: '192.168.4.3', lastSeenMs: 510, version: '1.4.5', otaState: 'IDLE', otaDetail: '' }
      ];
      this.otaConfig = {
        staSsid: 'TheaterWiFi',
        staPass: 'demo-pass',
        manifestUrl: 'https://raw.githubusercontent.com/NoverNady/StageLight/main/ota/manifest.json'
      };
      this.stagedSlave = { available: false, size: 0 };
      this.otaManifest = {
        checked: false,
        version: '',
        notes: '',
        masterVersion: '',
        masterUrl: '',
        slaveVersion: '',
        slaveUrl: ''
      };
      this.otaJob = { active: false, mode: 'IDLE', phase: 'IDLE', progress: 0, message: '', error: '' };
      this.otaTimers = [];
      this.curtains = [
        { slot: 'right',  power: false, colorKey: 7, modeKey: -1, lastKey: 2, dimLevel: 4 },
        { slot: 'center', power: false, colorKey: 7, modeKey: -1, lastKey: 2, dimLevel: 4 },
        { slot: 'left',   power: false, colorKey: 7, modeKey: -1, lastKey: 2, dimLevel: 4 }
      ];
      this.transitions = [
        { steps: [], index: 0, nextAt: 0, active: false },
        { steps: [], index: 0, nextAt: 0, active: false },
        { steps: [], index: 0, nextAt: 0, active: false }
      ];
      this.cycles = [
        { colors: [], index: 0, intervalMs: 500, nextAt: 0, active: false },
        { colors: [], index: 0, intervalMs: 500, nextAt: 0, active: false },
        { colors: [], index: 0, intervalMs: 500, nextAt: 0, active: false }
      ];
      this.cues = this.defaultDemoCues();
      this.loadLocal();
    }

    defaultDemoCues() {
      return [
        { timeMs: 0,     mask: 7, keyIdx: 3,  label: 'افتتاحية العرض — تشغيل الإضاءة' },
        { timeMs: 2000,  mask: 2, keyIdx: 6,  label: 'مشهد الليل على الستارة الوسطى' },
        { timeMs: 6000,  mask: 5, keyIdx: 14, label: 'ظلال بنفسجية على الجانبين' },
        { timeMs: 12000, mask: 7, keyIdx: 12, label: 'شروق الشمس — برتقالي دافئ' },
        { timeMs: 18000, mask: 2, keyIdx: 20, label: 'لحظة الذروة — أصفر ساطع' },
        { timeMs: 25000, mask: 7, keyIdx: 19, label: 'انتقال تلاشي ناعم' },
        { timeMs: 32000, mask: 7, keyIdx: 2,  label: 'إطفاء الختام (Blackout)' }
      ];
    }

    loadLocal() {
      try {
        const raw = localStorage.getItem(MOCK_STORAGE_KEY);
        if (!raw) return;
        const parsed = JSON.parse(raw);
        if (Array.isArray(parsed.cues)) this.cues = sortCuesStable(parsed.cues);
        if (parsed.mapping) this.mapping = parsed.mapping;
        if (typeof parsed.autoOnBeforeColor === 'boolean') {
          this.autoOnBeforeColor = parsed.autoOnBeforeColor;
        }
        if (parsed.families) {
          for (const b of this.boards) {
            if (parsed.families[String(b.id)]) {
              b.family = parsed.families[String(b.id)];
              b.reportedFamily = b.family;
              b.familySynced = true;
            }
          }
        }
      } catch (_) { /* ignore storage errors */ }
    }

    saveLocal() {
      try {
        const families = {};
        for (const b of this.boards) families[String(b.id)] = b.family;
        localStorage.setItem(MOCK_STORAGE_KEY, JSON.stringify({
          cues: this.cues,
          mapping: this.mapping,
          families,
          autoOnBeforeColor: this.autoOnBeforeColor
        }));
      } catch (_) { /* ignore storage errors */ }
    }

    getElapsedMs() {
      if (this.playback === 'RUNNING') return Math.max(0, Date.now() - this.startWallMs);
      if (this.playback === 'PAUSED') return this.pausedElapsedMs;
      return 0;
    }

    cancelAllTransitions() {
      this.transitions.forEach((tr) => { tr.active = false; tr.steps = []; tr.index = 0; });
      this.cycles.forEach((cy) => { cy.active = false; cy.colors = []; cy.index = 0; });
    }

    startMockCycle(mask, cue, explicitOnMask) {
      const cols = (cue.cycleColors || []).filter((k) => isColorKey(k)).slice(0, 8);
      if (cols.length < 2) return;
      const interval = Math.max(MIN_CYCLE_MS, Math.min(MAX_CYCLE_MS, Number(cue.cycleIntervalMs) || 500));
      let wakeMask = 0;
      for (let s = 0; s < 3; s++) {
        if ((mask & (1 << s)) === 0) continue;
        this.transitions[s].active = false;
        this.cycles[s].active = false;
        if (!this.curtains[s].power && this.autoOnBeforeColor && ((explicitOnMask & (1 << s)) === 0)) {
          wakeMask |= (1 << s);
        }
      }
      if (wakeMask) this.applySlotRaw(wakeMask, 3);
      const firstAt = (wakeMask || (mask & explicitOnMask)) ? (Date.now() + this.wakeDelayMs) : Date.now();
      for (let s = 0; s < 3; s++) {
        if ((mask & (1 << s)) === 0) continue;
        this.cycles[s] = { colors: [...cols], index: 0, intervalMs: interval, nextAt: firstAt, active: true };
      }
    }

    tickCycles() {
      const now = Date.now();
      for (let s = 0; s < 3; s++) {
        const cy = this.cycles[s];
        if (cy.active && cy.colors.length >= 2 && now >= cy.nextAt) {
          const col = cy.colors[cy.index];
          cy.index = (cy.index + 1) % cy.colors.length;
          cy.nextAt = now + cy.intervalMs;
          this.applySlotRaw(1 << s, col);
        }
      }
    }

    planSlotTransition(slot, targetKey, transMode, modeSpeedSteps = 0) {
      this.cycles[slot].active = false;
      const st = this.curtains[slot];
      const tr = this.transitions[slot];
      const steps = [];
      const wasOn = st.power;
      const curColor = st.colorKey;
      const dimN = this.dimSteps;
      const stepMs = this.stepDelayMs;
      const wakeMs = this.wakeDelayMs;

      if (targetKey === 2) {
        if (wasOn && (transMode === 1 || transMode === 2 || this.preDimBeforeOff)) {
          for (let i = 0; i < dimN; i++) steps.push({ key: 1, wait: stepMs });
        }
        steps.push({ key: 2, wait: 0 });
      } else if (targetKey === 3 || targetKey === 0 || targetKey === 1) {
        steps.push({ key: targetKey, wait: 0 });
      } else if (isModeKey(targetKey)) {
        if (!wasOn && this.autoOnBeforeColor) steps.push({ key: 3, wait: wakeMs });
        const clamped = Math.max(-4, Math.min(4, Number(modeSpeedSteps) || 0));
        const pulses = Math.abs(clamped);
        const speedGap = Math.max(180, stepMs);
        steps.push({ key: targetKey, wait: pulses > 0 ? speedGap : 0 });
        if (pulses > 0) {
          const pKey = clamped > 0 ? 0 : 1;
          for (let i = 0; i < pulses; i++) steps.push({ key: pKey, wait: i + 1 < pulses ? speedGap : 0 });
        }
      } else if (transMode === 2 && isColorKey(targetKey)) {
        if (wasOn) {
          for (let i = 0; i < dimN; i++) steps.push({ key: 1, wait: stepMs });
          const sIdx = HUE_WHEEL.indexOf(curColor);
          const eIdx = HUE_WHEEL.indexOf(targetKey);
          if (sIdx >= 0 && eIdx >= 0 && sIdx !== eIdx) {
            const cw = (eIdx - sIdx + 15) % 15;
            const ccw = (sIdx - eIdx + 15) % 15;
            const dist = Math.min(cw, ccw);
            const dir = cw <= ccw ? 1 : -1;
            if (dist >= 2) {
              const mid = HUE_WHEEL[(sIdx + dir * Math.floor(dist / 2) + 15) % 15];
              steps.push({ key: mid, wait: stepMs });
            }
          }
          steps.push({ key: targetKey, wait: stepMs });
          for (let i = 0; i < dimN; i++) steps.push({ key: 0, wait: i + 1 < dimN ? stepMs : 0 });
        } else {
          if (this.autoOnBeforeColor) steps.push({ key: 3, wait: wakeMs });
          steps.push({ key: targetKey, wait: stepMs });
          for (let i = 0; i < dimN; i++) steps.push({ key: 0, wait: i + 1 < dimN ? stepMs : 0 });
        }
      } else if (transMode === 1 && (isColorKey(targetKey) || isModeKey(targetKey))) {
        const sIdx = wasOn ? HUE_WHEEL.indexOf(curColor) : -1;
        const eIdx = HUE_WHEEL.indexOf(targetKey);
        if (sIdx >= 0 && eIdx >= 0 && sIdx !== eIdx) {
          const cw = (eIdx - sIdx + 15) % 15;
          const ccw = (sIdx - eIdx + 15) % 15;
          const dist = Math.min(cw, ccw);
          const dir = cw <= ccw ? 1 : -1;
          if (dist - 1 <= 4) {
            for (let k = 1; k < dist; k++) {
              steps.push({ key: HUE_WHEEL[(sIdx + dir * k + 15) % 15], wait: stepMs });
            }
          } else {
            let prev = 0;
            for (let j = 1; j <= 4; j++) {
              let off = Math.floor((j * dist + 2) / 5);
              if (off <= prev) off = prev + 1;
              if (off >= dist) break;
              prev = off;
              steps.push({ key: HUE_WHEEL[(sIdx + dir * off + 15) % 15], wait: stepMs });
            }
          }
          steps.push({ key: targetKey, wait: 0 });
        } else {
          if (!wasOn && this.autoOnBeforeColor) steps.push({ key: 3, wait: wakeMs });
          steps.push({ key: targetKey, wait: 0 });
        }
      } else {
        if (!wasOn && this.autoOnBeforeColor && (isColorKey(targetKey) || isModeKey(targetKey))) {
          steps.push({ key: 3, wait: wakeMs });
        }
        steps.push({ key: targetKey, wait: 0 });
      }

      tr.steps = steps;
      tr.index = 0;
      tr.nextAt = Date.now();
      tr.active = steps.length > 0;
    }

    tickTransitions() {
      const now = Date.now();
      for (let s = 0; s < 3; s++) {
        const tr = this.transitions[s];
        while (tr.active && tr.index < tr.steps.length && now >= tr.nextAt) {
          const step = tr.steps[tr.index++];
          this.applySlotRaw(1 << s, step.key);
          if (tr.index >= tr.steps.length) {
            tr.active = false;
          } else {
            tr.nextAt = now + step.wait;
          }
        }
      }
    }

    tick() {
      if (this.playback === 'RUNNING') {
        const elapsed = this.getElapsedMs();
        while (this.nextCueIdx < this.cues.length && this.cues[this.nextCueIdx].timeMs <= elapsed) {
          const batchTime = this.cues[this.nextCueIdx].timeMs;
          const batch = [];
          while (this.nextCueIdx < this.cues.length && this.cues[this.nextCueIdx].timeMs === batchTime) {
            batch.push(this.cues[this.nextCueIdx]);
            this.nextCueIdx++;
          }
          let onMask = 0;
          for (const c of batch) {
            if (c.keyIdx === 3) onMask |= (c.mask & 0x07);
          }
          if (onMask) {
            for (let s = 0; s < 3; s++) {
              if (onMask & (1 << s)) {
                this.transitions[s].active = false;
                this.cycles[s].active = false;
              }
            }
            this.applySlotRaw(onMask, 3);
          }
          for (const c of batch) {
            if (c.keyIdx === 3) continue;
            if (c.keyIdx === KEY_CUSTOM_CYCLE) {
              this.startMockCycle(c.mask & 0x07, c, onMask);
              continue;
            }
            for (let s = 0; s < 3; s++) {
              if ((c.mask & (1 << s)) === 0) continue;
              this.planSlotTransition(s, c.keyIdx, Number(c.transition) || 0, Number(c.modeSpeedSteps) || 0);
              if (onMask & (1 << s)) {
                this.transitions[s].nextAt = Date.now() + this.wakeDelayMs;
              }
            }
          }
        }
      }
      this.tickTransitions();
      this.tickCycles();
    }

    applySlotRaw(mask, keyIdx) {
      for (let s = 0; s < 3; s++) {
        if ((mask & (1 << s)) === 0) continue;
        const st = this.curtains[s];
        st.lastKey = keyIdx;
        if (keyIdx === 2) {
          st.power = false;
          st.modeKey = -1;
        } else if (keyIdx === 3) {
          st.power = true;
        } else if (keyIdx === 1) {
          if (st.modeKey < 0 && st.dimLevel > 0) st.dimLevel--;
        } else if (keyIdx === 0) {
          if (st.modeKey < 0 && st.dimLevel < this.dimSteps) st.dimLevel++;
        } else if (isColorKey(keyIdx)) {
          st.power = true;
          st.colorKey = keyIdx;
          st.modeKey = -1;
        } else if (isModeKey(keyIdx)) {
          st.power = true;
          st.modeKey = keyIdx;
        }
      }
    }

    applySlotCmd(mask, keyIdx, allowAutoOn = true) {
      for (let s = 0; s < 3; s++) {
        if (mask & (1 << s)) {
          this.transitions[s].active = false;
          this.cycles[s].active = false;
        }
      }
      if (allowAutoOn && this.autoOnBeforeColor && (isColorKey(keyIdx) || isModeKey(keyIdx))) {
        let offMask = 0;
        for (let s = 0; s < 3; s++) {
          if ((mask & (1 << s)) && !this.curtains[s].power) offMask |= (1 << s);
        }
        if (offMask) this.applySlotRaw(offMask, 3);
      }
      this.applySlotRaw(mask, keyIdx);
    }

    findFirstCueAtOrAfter(ms) {
      for (let i = 0; i < this.cues.length; i++) {
        if (this.cues[i].timeMs >= ms) return i;
      }
      return this.cues.length;
    }

    getState() {
      this.tick();
      const slotBoardIds = [this.mapping.right, this.mapping.center, this.mapping.left];
      const curtains = this.curtains.map((c, idx) => {
        const boardId = slotBoardIds[idx];
        const board = this.boards.find(b => b.id === boardId);
        return {
          ...c,
          boardId,
          online: board ? board.online : false
        };
      });
      return {
        playback: this.playback,
        elapsedMs: this.getElapsedMs(),
        nextCueIdx: this.nextCueIdx < this.cues.length ? this.nextCueIdx : -1,
        cueCount: this.cues.length,
        durationMs: this.cues.length ? this.cues[this.cues.length - 1].timeMs : 0,
        autoOnBeforeColor: this.autoOnBeforeColor,
        wakeDelayMs: this.wakeDelayMs,
        dimSteps: this.dimSteps,
        stepDelayMs: this.stepDelayMs,
        preDimBeforeOff: this.preDimBeforeOff,
        mapping: { ...this.mapping },
        boards: this.boards.map(b => ({ ...b })),
        curtains
      };
    }

    getCues() {
      return { maxCues: MAX_CUES, cues: this.cues.map(c => ({ ...c })) };
    }

    saveCues(list) {
      this.cues = sortCuesStable(list.slice(0, MAX_CUES));
      this.nextCueIdx = this.playback === 'IDLE' ? 0 : this.findFirstCueAtOrAfter(this.getElapsedMs());
      this.saveLocal();
      return { ok: true, savedCount: this.cues.length };
    }

    startShow(fromMs = 0) {
      this.cancelAllTransitions();
      this.pausedElapsedMs = fromMs;
      this.startWallMs = Date.now() - fromMs;
      this.playback = 'RUNNING';
      this.nextCueIdx = this.findFirstCueAtOrAfter(fromMs);
      this.tick();
      return { ok: true };
    }

    pauseShow() {
      if (this.playback === 'RUNNING') {
        this.cancelAllTransitions();
        this.pausedElapsedMs = this.getElapsedMs();
        this.playback = 'PAUSED';
      }
      return { ok: true };
    }

    resumeShow() {
      if (this.playback === 'PAUSED') {
        this.startWallMs = Date.now() - this.pausedElapsedMs;
        this.playback = 'RUNNING';
        this.tick();
      }
      return { ok: true };
    }

    stopShow(blackout = false) {
      this.cancelAllTransitions();
      this.playback = 'IDLE';
      this.pausedElapsedMs = 0;
      this.nextCueIdx = 0;
      if (blackout) this.applySlotCmd(7, 2, false);
      return { ok: true };
    }

    seekShow(timeMs, start = false) {
      this.cancelAllTransitions();
      this.pausedElapsedMs = Math.max(0, timeMs);
      this.nextCueIdx = this.findFirstCueAtOrAfter(this.pausedElapsedMs);
      if (start || this.playback === 'RUNNING') {
        this.startWallMs = Date.now() - this.pausedElapsedMs;
        this.playback = 'RUNNING';
        this.tick();
      } else {
        this.playback = 'PAUSED';
      }
      return { ok: true };
    }

    saveConfig(payload) {
      if (payload.mapping) this.mapping = { ...payload.mapping };
      if (payload.families) {
        for (const b of this.boards) {
          const f = payload.families[String(b.id)];
          if (f === 'FF' || f === 'F7') {
            b.family = f;
            b.reportedFamily = f;
            b.familySynced = true;
          }
        }
      }
      if (typeof payload.autoOnBeforeColor === 'boolean') this.autoOnBeforeColor = payload.autoOnBeforeColor;
      if (payload.wakeDelayMs) this.wakeDelayMs = Math.max(80, Math.min(350, Number(payload.wakeDelayMs)));
      if (payload.dimSteps) this.dimSteps = Math.max(2, Math.min(6, Number(payload.dimSteps)));
      if (payload.stepDelayMs) this.stepDelayMs = Math.max(160, Math.min(600, Number(payload.stepDelayMs)));
      if (typeof payload.preDimBeforeOff === 'boolean') this.preDimBeforeOff = payload.preDimBeforeOff;
      this.saveLocal();
      return { ok: true };
    }

    toggleMockOnline(boardId) {
      const b = this.boards.find(x => x.id === boardId);
      if (b) b.online = !b.online;
    }

    resetDemo() {
      this.cues = this.defaultDemoCues();
      this.stopShow(true);
      this.saveLocal();
    }

    // ---- Mock Dual-Mode OTA Simulation ----
    clearMockOtaTimers() {
      this.otaTimers.forEach((t) => clearTimeout(t));
      this.otaTimers = [];
    }

    scheduleMock(ms, fn) {
      this.otaTimers.push(setTimeout(fn, ms));
    }

    compareSemVer(a, b) {
      const pa = String(a || '0.0.0').replace(/^v/i, '').split('.').map(Number);
      const pb = String(b || '0.0.0').replace(/^v/i, '').split('.').map(Number);
      for (let i = 0; i < 3; i++) {
        if ((pa[i] || 0) !== (pb[i] || 0)) return (pa[i] || 0) - (pb[i] || 0);
      }
      return 0;
    }

    assertOtaAllowed() {
      if (this.playback === 'RUNNING') {
        throw new Error('أوقف العرض التلقائي أولاً قبل التحديث');
      }
      if (this.otaJob.active) {
        throw new Error('عملية تحديث أخرى قيد التنفيذ حالياً');
      }
    }

    getOtaStatus() {
      const mVer = this.boards[0].version;
      const mf = this.otaManifest;
      const masterUpd = mf.checked && this.compareSemVer(mf.masterVersion, mVer) > 0;
      const slaveUpd = mf.checked && this.boards.slice(1).some((b) => this.compareSemVer(mf.slaveVersion, b.version) > 0);
      return {
        masterVersion: mVer,
        showRunning: this.playback === 'RUNNING',
        boards: this.boards.map((b) => ({
          id: b.id,
          online: b.online,
          version: b.version,
          otaState: b.otaState,
          otaDetail: b.otaDetail
        })),
        config: {
          staSsid: this.otaConfig.staSsid,
          hasPass: Boolean(this.otaConfig.staPass),
          manifestUrl: this.otaConfig.manifestUrl
        },
        stagedSlave: { ...this.stagedSlave },
        manifest: {
          ...mf,
          masterUpdateAvailable: masterUpd,
          slaveUpdateAvailable: slaveUpd
        },
        job: { ...this.otaJob }
      };
    }

    saveOtaConfig(payload) {
      if (typeof payload.staSsid === 'string') this.otaConfig.staSsid = payload.staSsid.trim();
      if (payload.clearPass) this.otaConfig.staPass = '';
      else if (typeof payload.staPass === 'string' && payload.staPass.length > 0) this.otaConfig.staPass = payload.staPass;
      if (typeof payload.manifestUrl === 'string' && payload.manifestUrl.trim()) {
        this.otaConfig.manifestUrl = payload.manifestUrl.trim();
      }
      return {
        ok: true,
        staSsid: this.otaConfig.staSsid,
        hasPass: Boolean(this.otaConfig.staPass),
        manifestUrl: this.otaConfig.manifestUrl
      };
    }

    scanMockWifi() {
      this.assertOtaAllowed();
      return {
        ok: true,
        networks: [
          { ssid: 'TheaterWiFi_2.4G', rssi: -52, open: false },
          { ssid: 'MyPhoneHotspot',   rssi: -64, open: false },
          { ssid: 'GuestOpenNet',     rssi: -78, open: true  }
        ]
      };
    }

    startMockCloudCheck() {
      this.assertOtaAllowed();
      if (!this.otaConfig.staSsid) throw new Error('أدخل اسم شبكة الواي فاي للإنترنت أولاً');
      this.clearMockOtaTimers();
      this.otaJob = { active: true, mode: 'CLOUD_CHECK', phase: 'CHECKING', progress: 25, message: 'جارٍ الاتصال بشبكة التحديث وقراءة manifest.json...', error: '' };
      this.scheduleMock(700, () => {
        this.otaManifest = {
          checked: true,
          version: '1.4.4',
          notes: 'دعم اختيار الإصدارات السابقة والتراجع من الواجهة',
          masterVersion: '1.4.4',
          masterUrl: 'https://github.com/NoverNady/StageLight/releases/download/v1.4.4/master.bin',
          slaveVersion: '1.4.4',
          slaveUrl: 'https://github.com/NoverNady/StageLight/releases/download/v1.4.4/slave.bin',
          releases: [
            { version: '1.4.4', notes: 'دعم اختيار الإصدارات السابقة والتراجع من الواجهة' },
            { version: '1.4.3', notes: 'إصلاح حلقة اتصال السليفات وتداخل IR' },
            { version: '1.4.2', notes: 'تصميم جديد هادئ ومناسب للموبايل' },
            { version: '1.3.1', notes: 'واجهة مضغوطة وتدرجات ألوان ناعمة' },
            { version: '1.2.0', notes: 'مزامنة عائلات الريموت وعرض الاختبار' }
          ]
        };
        this.otaJob = { active: false, mode: 'CLOUD_CHECK', phase: 'DONE', progress: 100, message: 'تم فحص التحديثات والعودة لوضع AP على القناة 1', error: '' };
      });
      return { ok: true, started: true };
    }

    simulateSlaveOtaSequence(mask, targetVersion, onComplete) {
      const targets = this.boards.filter((b) => b.id >= 2 && (mask & (1 << (b.id - 1))) && b.online);
      targets.forEach((b) => { b.otaState = 'TRIGGERED'; b.otaDetail = 'بانتظار الاستجابة...'; });
      this.scheduleMock(400, () => {
        targets.forEach((b) => { b.otaState = 'DOWNLOADING'; b.otaDetail = '50%'; });
      });
      this.scheduleMock(900, () => {
        targets.forEach((b) => { b.otaState = 'FLASHING'; b.otaDetail = 'Verifying'; });
      });
      this.scheduleMock(1400, () => {
        targets.forEach((b) => { b.otaState = 'REBOOTING'; b.otaDetail = 'OK'; });
      });
      this.scheduleMock(2100, () => {
        targets.forEach((b) => {
          b.version = targetVersion;
          b.otaState = 'DONE';
          b.otaDetail = 'تم التحديث وإعادة الاتصال';
        });
        if (onComplete) onComplete();
      });
    }

    startMockCloudUpdate(target, slaveMask = 6, selectedVer = '') {
      this.assertOtaAllowed();
      if (!this.otaConfig.staSsid) throw new Error('أدخل اسم شبكة الواي فاي للإنترنت أولاً');
      this.clearMockOtaTimers();
      const targetVer = selectedVer || this.otaManifest.version || '1.4.4';

      if (target === 'master') {
        this.otaJob = { active: true, mode: 'CLOUD_MASTER', phase: 'UPDATING_MASTER', progress: 35, message: 'جارٍ تحميل master.bin من السحابة...', error: '' };
        this.boards[0].otaState = 'DOWNLOADING';
        this.boards[0].otaDetail = 'جارٍ التحميل...';
        this.scheduleMock(800, () => {
          this.otaJob.progress = 80;
          this.otaJob.message = 'جارٍ تثبيت master.bin في ذاكرة الفلاش...';
          this.boards[0].otaState = 'FLASHING';
          this.boards[0].otaDetail = 'جارٍ التثبيت...';
        });
        this.scheduleMock(1600, () => {
          this.boards[0].version = targetVer;
          this.boards[0].otaState = 'DONE';
          this.boards[0].otaDetail = 'تم التحديث بنجاح (محاكاة)';
          this.otaJob = { active: false, mode: 'CLOUD_MASTER', phase: 'DONE', progress: 100, message: 'تم تحديث الماستر بنجاح!', error: '' };
        });
        return { ok: true, started: true };
      }

      this.otaJob = { active: true, mode: target === 'all' ? 'CLOUD_ALL' : 'CLOUD_SLAVES', phase: 'DOWNLOADING_SLAVE', progress: 30, message: 'جارٍ تحميل slave.bin إلى ذاكرة LittleFS...', error: '' };
      this.scheduleMock(700, () => {
        this.stagedSlave = { available: true, size: 324608 };
        this.otaJob.phase = 'WAITING_SLAVES';
        this.otaJob.progress = 55;
        this.otaJob.message = 'العودة للقناة 1 — إرسال أمر التحديث للسليفات...';
        this.simulateSlaveOtaSequence(slaveMask, targetVer, () => {
          if (target === 'all') {
            this.otaJob.phase = 'UPDATING_MASTER';
            this.otaJob.progress = 80;
            this.otaJob.message = 'تم تحديث السليفات — جارٍ تحديث الماستر...';
            this.boards[0].otaState = 'FLASHING';
            this.boards[0].otaDetail = 'جارٍ التثبيت...';
            this.scheduleMock(1200, () => {
              this.boards[0].version = targetVer;
              this.boards[0].otaState = 'DONE';
              this.boards[0].otaDetail = 'تم التحديث بنجاح (محاكاة)';
              this.otaJob = { active: false, mode: 'CLOUD_ALL', phase: 'DONE', progress: 100, message: 'اكتمل تحديث السليفات والماستر بنجاح!', error: '' };
            });
          } else {
            this.otaJob = { active: false, mode: 'CLOUD_SLAVES', phase: 'DONE', progress: 100, message: 'تم تحديث جميع السليفات بنجاح!', error: '' };
          }
        });
      });
      return { ok: true, started: true };
    }

    triggerMockStagedSlaves(mask = 6) {
      this.assertOtaAllowed();
      if (!this.stagedSlave.available) throw new Error('لا يوجد ملف slave.bin محفوظ على الماستر');
      this.otaJob = { active: true, mode: 'LOCAL', phase: 'UPDATING_SLAVES', progress: 60, message: 'جارٍ إرسال الملف المحفوظ للسليفات...', error: '' };
      this.simulateSlaveOtaSequence(mask, '1.2.0-local', () => {
        this.otaJob = { active: false, mode: 'LOCAL', phase: 'DONE', progress: 100, message: 'تم تحديث السليفات محلياً بنجاح!', error: '' };
      });
      return { ok: true };
    }

    mockLocalUpload(isMaster, size, mask = 6) {
      this.assertOtaAllowed();
      if (isMaster) {
        this.boards[0].otaState = 'REBOOTING';
        this.boards[0].otaDetail = 'تم التثبيت — إعادة تشغيل (محاكاة)';
        this.scheduleMock(1000, () => {
          this.boards[0].version = '1.2.0-local';
          this.boards[0].otaState = 'DONE';
          this.boards[0].otaDetail = 'تم التحديث المحلي بنجاح';
        });
        return { ok: true, rebooting: true };
      }
      this.stagedSlave = { available: true, size };
      this.simulateSlaveOtaSequence(mask, '1.2.0-local', null);
      return { ok: true, size };
    }
  }

  // ==========================================================================
  // Unified API Client (ESP32 REST or Mock Mode)
  // ==========================================================================
  const mockBackend = IS_MOCK_MODE ? new MockEsp32Backend() : null;

  let httpQueue = Promise.resolve();
  let httpPendingCount = 0;

  const api = {
    async request(method, path, body) {
      if (IS_MOCK_MODE) {
        switch (`${method} ${path}`) {
          case 'GET /api/state':        return mockBackend.getState();
          case 'GET /api/cues':         return mockBackend.getCues();
          case 'POST /api/cues':        return mockBackend.saveCues(body.cues || []);
          case 'POST /api/cmd':         mockBackend.applySlotCmd(body.mask, body.keyIdx, true); return { ok: true };
          case 'POST /api/show/start':  return mockBackend.startShow(body?.fromMs || 0);
          case 'POST /api/show/pause':  return mockBackend.pauseShow();
          case 'POST /api/show/resume': return mockBackend.resumeShow();
          case 'POST /api/show/stop':   return mockBackend.stopShow(Boolean(body?.blackout));
          case 'POST /api/show/seek':   return mockBackend.seekShow(body.timeMs || 0, Boolean(body.start));
          case 'POST /api/config':           return mockBackend.saveConfig(body || {});
          case 'POST /api/identify':         return { ok: true };
          case 'GET /api/ota/status':        return mockBackend.getOtaStatus();
          case 'GET /api/ota/scan':          return mockBackend.scanMockWifi();
          case 'POST /api/ota/config':       return mockBackend.saveOtaConfig(body || {});
          case 'POST /api/ota/cloud/check':  return mockBackend.startMockCloudCheck();
          case 'POST /api/ota/cloud/update': return mockBackend.startMockCloudUpdate(body?.target, body?.slaveMask, body?.version || '');
          case 'POST /api/ota/slaves/trigger': return mockBackend.triggerMockStagedSlaves(body?.mask);
          default:                           return { ok: false, error: 'Unknown mock route' };
        }
      }

      // Serialize all HTTP requests to ESP32 so mobile browsers (Chrome/Brave)
      // never open parallel TCP sockets that trigger ESP32 WebServer's 5s wait.
      const runFetch = async () => {
        const opts = { method, headers: {}, cache: 'no-store' };
        if (body !== undefined) {
          opts.headers['Content-Type'] = 'application/json';
          opts.body = JSON.stringify(body);
        }
        const ctrl = typeof AbortController !== 'undefined' ? new AbortController() : null;
        const timeoutMs = path.includes('/ota/scan') ? 15000 : 4000;
        const timer = ctrl ? setTimeout(() => ctrl.abort(), timeoutMs) : null;
        if (ctrl) opts.signal = ctrl.signal;
        try {
          const res = await fetch(path, opts);
          const data = await res.json().catch(() => ({}));
          if (!res.ok) {
            throw new Error(data.error || `HTTP ${res.status}`);
          }
          return data;
        } finally {
          if (timer) clearTimeout(timer);
        }
      };

      httpPendingCount++;
      const p = httpQueue.then(runFetch, runFetch);
      httpQueue = p.catch(() => {});
      try {
        return await p;
      } finally {
        httpPendingCount = Math.max(0, httpPendingCount - 1);
      }
    },

    uploadFirmware(path, file, isMaster, slaveMask, onProgress) {
      if (IS_MOCK_MODE) {
        return new Promise((resolve, reject) => {
          let pct = 0;
          const timer = setInterval(() => {
            pct = Math.min(100, pct + 25);
            if (onProgress) onProgress(pct);
            if (pct >= 100) {
              clearInterval(timer);
              try {
                resolve(mockBackend.mockLocalUpload(isMaster, file.size, slaveMask));
              } catch (err) {
                reject(err);
              }
            }
          }, 180);
        });
      }

      return new Promise((resolve, reject) => {
        const xhr = new XMLHttpRequest();
        xhr.open('POST', path, true);
        xhr.upload.onprogress = (ev) => {
          if (ev.lengthComputable && onProgress) {
            onProgress(Math.round((ev.loaded / ev.total) * 100));
          }
        };
        xhr.onload = () => {
          let data = {};
          try { data = JSON.parse(xhr.responseText || '{}'); } catch (_) {}
          if (xhr.status >= 200 && xhr.status < 300) {
            resolve(data);
          } else {
            reject(new Error(data.error || `HTTP ${xhr.status}`));
          }
        };
        xhr.onerror = () => reject(new Error('انقطع الاتصال أثناء رفع الملف'));
        const fd = new FormData();
        fd.append('firmware', file, file.name);
        xhr.send(fd);
      });
    },

    getState:          () => api.request('GET', '/api/state'),
    getCues:           () => api.request('GET', '/api/cues'),
    saveCues:          (cues) => api.request('POST', '/api/cues', { cues }),
    sendCmd:           (mask, keyIdx) => api.request('POST', '/api/cmd', { mask, keyIdx }),
    startShow:         (fromMs = 0) => api.request('POST', '/api/show/start', { fromMs }),
    pauseShow:         () => api.request('POST', '/api/show/pause'),
    resumeShow:        () => api.request('POST', '/api/show/resume'),
    stopShow:          (blackout) => api.request('POST', '/api/show/stop', { blackout }),
    seekShow:          (timeMs, start) => api.request('POST', '/api/show/seek', { timeMs, start }),
    saveConfig:        (cfg) => api.request('POST', '/api/config', cfg),
    identify:          (boardId) => api.request('POST', '/api/identify', { boardId }),
    getOtaStatus:      () => api.request('GET', '/api/ota/status'),
    scanOtaWifi:       () => api.request('GET', '/api/ota/scan'),
    saveOtaConfig:     (cfg) => api.request('POST', '/api/ota/config', cfg),
    cloudCheck:        () => api.request('POST', '/api/ota/cloud/check'),
    cloudUpdate:       (target, slaveMask, version = '') => api.request('POST', '/api/ota/cloud/update', { target, slaveMask, version }),
    triggerStagedSlaves: (mask) => api.request('POST', '/api/ota/slaves/trigger', { mask })
  };

  // ==========================================================================
  // Application State
  // ==========================================================================
  const appState = {
    selectedMask: 7,         // Default: all 3 curtains selected
    connected: IS_MOCK_MODE,
    serverState: null,
    otaStatus: null,
    otaConfigLoaded: false,
    otaFormDirty: false,
    lastSyncPerfMs: 0,
    cues: [],
    cuesDirty: false,
    editingIndex: -1,
    pickerKeyIdx: 6,         // Default cue color: Blue
    cycleColors: [4, 6],     // Default custom cycle colors: Red, Blue
    configInitialized: false,
    confirmCallback: null,
    pollTimer: null
  };

  // ==========================================================================
  // DOM References
  // ==========================================================================
  const dom = {
    connBadge:        document.getElementById('connection-badge'),
    connText:         document.getElementById('connection-text'),
    stageSection:     document.getElementById('stage-section'),
    timelineStageMini:document.getElementById('timeline-stage-mini'),
    curtainCards:     Array.from(document.querySelectorAll('.curtain-card')),
    miniToggles:      Array.from(document.querySelectorAll('.mini-curtain-toggle[data-slot-toggle]')),
    btnToggleAll:     document.getElementById('btn-toggle-all'),
    btnQuickOn:       document.getElementById('btn-quick-on'),
    btnQuickOff:      document.getElementById('btn-quick-off'),
    btnBlackout:      document.getElementById('btn-blackout'),

    tablist:          document.querySelector('.tablist'),
    tabs:             Array.from(document.querySelectorAll('.tablist [role="tab"]')),
    panels:           Array.from(document.querySelectorAll('[role="tabpanel"]')),

    livePadTop:       document.getElementById('live-pad-top'),
    livePadColors:    document.getElementById('live-pad-colors'),
    livePadModes:     document.getElementById('live-pad-modes'),

    playbackPill:     document.getElementById('playback-state-pill'),
    showClock:        document.getElementById('show-clock'),
    btnShowStart:     document.getElementById('btn-show-start'),
    btnShowStartLbl:  document.getElementById('btn-show-start-label'),
    btnShowPause:     document.getElementById('btn-show-pause'),
    btnShowStop:      document.getElementById('btn-show-stop'),
    progressBar:      document.getElementById('show-progress-bar'),
    nextCueStatus:    document.getElementById('next-cue-status'),
    chkStopBlackout:  document.getElementById('chk-stop-blackout'),
    seekMin:          document.getElementById('seek-min'),
    seekSec:          document.getElementById('seek-sec'),
    btnSeekGo:        document.getElementById('btn-seek-go'),

    btnOpenCueSheet:  document.getElementById('btn-open-cue-sheet'),
    cueSheetDialog:   document.getElementById('cue-sheet-dialog'),
    btnSheetClose:    document.getElementById('btn-sheet-close'),
    btnSheetAll:      document.getElementById('btn-sheet-all'),
    cueFormTitle:     document.getElementById('cue-form-title'),
    cueForm:          document.getElementById('cue-form'),
    cueMin:           document.getElementById('cue-min'),
    cueSec:           document.getElementById('cue-sec'),
    cueLabel:         document.getElementById('cue-label'),
    cueModeSpeedWrap: document.getElementById('cue-mode-speed-wrap'),
    cueModeSpeed:     document.getElementById('cue-mode-speed'),
    pickerSwatch:     document.getElementById('picker-selected-swatch'),
    pickerName:       document.getElementById('picker-selected-name'),
    cueCatBtns:       Array.from(document.querySelectorAll('[data-cue-cat]')),
    cueCatPanes: {
      colors: document.getElementById('cue-cat-colors'),
      modes:  document.getElementById('cue-cat-modes'),
      cycle:  document.getElementById('cue-cat-cycle'),
      power:  document.getElementById('cue-cat-power')
    },
    cueColorGrid:     document.getElementById('cue-color-grid'),
    cueModeGrid:      document.getElementById('cue-mode-grid'),
    cuePowerGrid:     document.getElementById('cue-power-grid'),
    btnCycleClear:    document.getElementById('btn-cycle-clear'),
    cycleChips:       document.getElementById('cycle-selected-chips'),
    cyclePalette:     document.getElementById('cycle-color-palette'),
    cycleSlider:      document.getElementById('cycle-interval-slider'),
    cycleMsInput:     document.getElementById('cycle-interval-ms'),
    cycleSpeedLabel:  document.getElementById('cycle-speed-label'),
    btnCueSubmit:     document.getElementById('btn-cue-submit'),
    btnCueCancel:     document.getElementById('btn-cue-cancel'),

    otaModeBtns:      Array.from(document.querySelectorAll('[data-ota-mode]')),
    otaPaneCloud:     document.getElementById('ota-pane-cloud'),
    otaPaneLocal:     document.getElementById('ota-pane-local'),

    cueCountBadge:    document.getElementById('cue-count-badge'),
    unsavedBadge:     document.getElementById('unsaved-badge'),
    btnSaveCues:      document.getElementById('btn-save-cues'),
    timelineMoreMenu: document.getElementById('timeline-more-menu'),
    btnLoadTestShow:  document.getElementById('btn-load-test-show'),
    btnExportJson:    document.getElementById('btn-export-json'),
    btnImportJson:    document.getElementById('btn-import-json'),
    btnClearCues:     document.getElementById('btn-clear-cues'),
    importFileInput:  document.getElementById('import-file-input'),
    cueList:          document.getElementById('cue-list'),
    cueEmpty:         document.getElementById('cue-empty'),

    settingsForm:     document.getElementById('settings-form'),
    mapRight:         document.getElementById('map-right'),
    mapCenter:        document.getElementById('map-center'),
    mapLeft:          document.getElementById('map-left'),
    cfgAutoOn:        document.getElementById('cfg-auto-on'),
    cfgPreDim:        document.getElementById('cfg-pre-dim'),
    cfgDimSteps:      document.getElementById('cfg-dim-steps'),
    cfgStepDelay:     document.getElementById('cfg-step-delay'),
    cfgWakeDelay:     document.getElementById('cfg-wake-delay'),
    boardsConfigList: document.getElementById('boards-config-list'),

    mockPanel:        document.getElementById('mock-panel'),
    btnMockToggle2:   document.getElementById('btn-mock-toggle-2'),
    btnMockToggle3:   document.getElementById('btn-mock-toggle-3'),
    btnMockResetDemo: document.getElementById('btn-mock-reset-demo'),

    confirmDialog:    document.getElementById('confirm-dialog'),
    confirmTitle:     document.getElementById('confirm-title'),
    confirmDesc:      document.getElementById('confirm-desc'),
    confirmOk:        document.getElementById('confirm-ok'),
    confirmCancel:    document.getElementById('confirm-cancel'),
    toastRegion:      document.getElementById('toast-region'),

    // Dual-Mode OTA DOM refs
    otaUpdateDot:        document.getElementById('ota-update-dot'),
    otaShowGuard:        document.getElementById('ota-show-guard'),
    btnOtaRefresh:       document.getElementById('btn-ota-refresh'),
    otaBoardsGrid:       document.getElementById('ota-boards-grid'),
    otaJobBanner:        document.getElementById('ota-job-banner'),
    otaJobMessage:       document.getElementById('ota-job-message'),
    otaJobPct:           document.getElementById('ota-job-pct'),
    otaJobBar:           document.getElementById('ota-job-bar'),
    otaCloudConfigForm:  document.getElementById('ota-cloud-config-form'),
    otaStaSsid:          document.getElementById('ota-sta-ssid'),
    btnOtaScanWifi:      document.getElementById('btn-ota-scan-wifi'),
    otaScanResults:      document.getElementById('ota-scan-results'),
    otaStaPass:          document.getElementById('ota-sta-pass'),
    btnToggleOtaPass:    document.getElementById('btn-toggle-ota-pass'),
    otaClearPass:        document.getElementById('ota-clear-pass'),
    otaPassSavedBadge:   document.getElementById('ota-pass-saved-badge'),
    otaManifestUrl:      document.getElementById('ota-manifest-url'),
    otaSavedSummary:     document.getElementById('ota-saved-summary'),
    btnOtaSaveCfg:       document.getElementById('btn-ota-save-cfg'),
    btnOtaCloudCheck:    document.getElementById('btn-ota-cloud-check'),
    otaManifestBox:      document.getElementById('ota-manifest-box'),
    otaVersionSelect:    document.getElementById('ota-version-select'),
    manifestVersion:     document.getElementById('manifest-version'),
    manifestMasterFlag:  document.getElementById('manifest-master-flag'),
    manifestSlaveFlag:   document.getElementById('manifest-slave-flag'),
    manifestNotes:       document.getElementById('manifest-notes'),
    btnCloudUpdateAll:   document.getElementById('btn-cloud-update-all'),
    btnCloudUpdateSlaves:document.getElementById('btn-cloud-update-slaves'),
    btnCloudUpdateMaster:document.getElementById('btn-cloud-update-master'),
    localSlaveTarget:    document.getElementById('local-slave-target'),
    localSlaveFile:      document.getElementById('local-slave-file'),
    localSlaveProgWrap:  document.getElementById('local-slave-prog-wrap'),
    localSlaveProgBar:   document.getElementById('local-slave-prog-bar'),
    localSlaveProgText:  document.getElementById('local-slave-prog-text'),
    btnLocalSlaveUpload: document.getElementById('btn-local-slave-upload'),
    btnTriggerStaged:    document.getElementById('btn-trigger-staged-slaves'),
    stagedSlaveInfo:     document.getElementById('staged-slave-info'),
    localMasterFile:     document.getElementById('local-master-file'),
    localMasterProgWrap: document.getElementById('local-master-prog-wrap'),
    localMasterProgBar:  document.getElementById('local-master-prog-bar'),
    localMasterProgText: document.getElementById('local-master-prog-text'),
    btnLocalMasterUpload:document.getElementById('btn-local-master-upload')
  };

  // ==========================================================================
  // Toast Notifications
  // ==========================================================================
  function showToast(message, variant = 'info') {
    const el = document.createElement('div');
    el.className = `toast-item toast-${variant}`;
    el.textContent = message;
    dom.toastRegion.appendChild(el);
    setTimeout(() => {
      el.remove();
    }, 2800);
  }

  // ==========================================================================
  // Accessible Tab Switching (RTL-aware keyboard)
  // ==========================================================================
  function activateTab(targetTab, focusTab = false) {
    dom.tabs.forEach((tab, idx) => {
      const selected = tab === targetTab;
      tab.setAttribute('aria-selected', String(selected));
      tab.tabIndex = selected ? 0 : -1;

      const panel = dom.panels[idx];
      if (selected) {
        panel.removeAttribute('hidden');
      } else {
        panel.hidden = true;
      }
    });

    if (dom.stageSection) {
      dom.stageSection.hidden = targetTab.id !== 'tab-live';
    }

    if (focusTab) {
      targetTab.focus();
    }
  }

  function initTabs() {
    dom.tabs.forEach((tab) => {
      tab.addEventListener('click', () => activateTab(tab, false));
      tab.addEventListener('keydown', (e) => {
        const curIdx = dom.tabs.indexOf(tab);
        let nextIdx = curIdx;
        // RTL: ArrowLeft advances forward, ArrowRight moves backward
        if (e.key === 'ArrowLeft') nextIdx = (curIdx + 1) % dom.tabs.length;
        else if (e.key === 'ArrowRight') nextIdx = (curIdx - 1 + dom.tabs.length) % dom.tabs.length;
        else if (e.key === 'Home') nextIdx = 0;
        else if (e.key === 'End') nextIdx = dom.tabs.length - 1;
        else return;

        e.preventDefault();
        activateTab(dom.tabs[nextIdx], true);
      });
    });
  }

  // ==========================================================================
  // Selection State Sync (Stage Visual <-> Timeline Form)
  // ==========================================================================
  function updateSelectionUI() {
    const mask = appState.selectedMask;

    dom.curtainCards.forEach((card) => {
      const slot = Number(card.dataset.slot);
      const selected = Boolean(mask & (1 << slot));
      card.setAttribute('aria-pressed', String(selected));
    });

    dom.miniToggles.forEach((btn) => {
      const slot = Number(btn.dataset.slotToggle);
      const selected = Boolean(mask & (1 << slot));
      btn.setAttribute('aria-pressed', String(selected));
    });

    const allSelected = mask === 7;
    if (dom.btnToggleAll) {
      dom.btnToggleAll.classList.toggle('is-active', allSelected);
      dom.btnToggleAll.setAttribute('aria-pressed', String(allSelected));
      dom.btnToggleAll.textContent = allSelected ? 'إلغاء الكل' : 'تحديد الكل';
    }
    if (dom.btnSheetAll) {
      dom.btnSheetAll.setAttribute('aria-pressed', String(allSelected));
    }
  }

  function toggleSlot(slotIdx) {
    appState.selectedMask ^= (1 << slotIdx);
    updateSelectionUI();
  }

  // ==========================================================================
  // Render Stage & Board Status
  // ==========================================================================
  function renderConnectionBadge() {
    dom.connBadge.classList.remove('status-connecting', 'status-online', 'status-mock', 'status-offline');
    if (IS_MOCK_MODE) {
      dom.connBadge.classList.add('status-mock');
      dom.connText.textContent = 'محاكاة';
    } else if (appState.connected) {
      dom.connBadge.classList.add('status-online');
      dom.connText.textContent = 'متصل';
    } else {
      dom.connBadge.classList.add('status-offline');
      dom.connText.textContent = 'غير متصل';
    }
  }

  function renderStage(state) {
    if (!state || !Array.isArray(state.curtains)) return;

    state.curtains.forEach((curtain, idx) => {
      const card = dom.curtainCards[idx];
      let activeHex = '#263044';
      let stateText = 'مطفأ';

      if (curtain.power) {
        if (curtain.modeKey >= 0 && KEYS[curtain.modeKey]) {
          activeHex = KEYS[curtain.modeKey].hex || '#38bdf8';
          stateText = KEYS[curtain.modeKey].name;
        } else {
          const ck = KEYS[curtain.colorKey] || KEYS[7];
          activeHex = ck.hex || '#e6ebf2';
          stateText = ck.name;
        }
      }

      if (card) {
        const dotEl = card.querySelector('.online-dot');
        const boardTag = card.querySelector('.curtain-board-tag');
        const stateBadge = card.querySelector('.curtain-state-badge');

        if (dotEl) {
          dotEl.dataset.online = String(Boolean(curtain.online));
          dotEl.setAttribute('aria-label', curtain.online ? 'متصل' : 'غير متصل');
        }
        if (boardTag) boardTag.textContent = `#${curtain.boardId}`;

        card.classList.remove('is-on', 'mode-flash', 'mode-strobe', 'mode-fade', 'mode-smooth');

        if (!curtain.power) {
          card.style.setProperty('--curtain-color', '#263044');
          card.style.removeProperty('--curtain-dim-opacity');
        } else {
          card.classList.add('is-on');
          const maxSteps = Math.max(2, Number(state.dimSteps) || 4);
          const dimLvl = (curtain.dimLevel !== undefined) ? Number(curtain.dimLevel) : maxSteps;
          const opacity = (0.32 + (Math.max(0, Math.min(maxSteps, dimLvl)) / maxSteps) * 0.68).toFixed(2);
          card.style.setProperty('--curtain-dim-opacity', opacity);
          card.style.setProperty('--curtain-color', activeHex);
          if (curtain.modeKey >= 0 && KEYS[curtain.modeKey] && KEYS[curtain.modeKey].modeClass) {
            card.classList.add(KEYS[curtain.modeKey].modeClass);
          }
        }
        if (stateBadge) stateBadge.textContent = stateText;
      }

      // Update slim 1-line live curtain indicator inside Timeline player card
      if (dom.timelineStageMini) {
        const mini = dom.timelineStageMini.querySelector(`[data-mini-slot="${idx}"]`);
        if (mini) {
          const dot = mini.querySelector('.swatch-dot');
          const val = mini.querySelector('.mini-strip-val');
          if (dot) dot.style.background = curtain.power ? activeHex : '#263044';
          if (val) val.textContent = stateText;
        }
      }
    });
  }

  // ==========================================================================
  // Build 3-Section Live Pad & Segmented Sheet Cue Picker
  // ==========================================================================
  function makePadButton(k, extraClass = '') {
    const btn = document.createElement('button');
    btn.type = 'button';
    btn.className = `pad-key ${extraClass}`.trim();
    btn.dataset.keyIdx = String(k.idx);
    if (k.type === 'color') {
      btn.style.background = k.hex;
      btn.style.color = k.darkText ? '#0f172a' : '#ffffff';
    } else if (k.type === 'on') {
      btn.classList.add('pad-key-on');
    } else if (k.type === 'off') {
      btn.classList.add('pad-key-off');
    } else if (k.type === 'mode') {
      btn.classList.add('pad-key-mode');
    }
    btn.textContent = k.name;
    btn.addEventListener('click', () => handleLiveKeyPress(k.idx));
    return btn;
  }

  function buildLiveKeypad() {
    const topFrag = document.createDocumentFragment();
    LIVE_TOP_KEYS.forEach((idx) => topFrag.appendChild(makePadButton(KEYS[idx])));
    dom.livePadTop.replaceChildren(topFrag);

    const colFrag = document.createDocumentFragment();
    LIVE_COLOR_KEYS.forEach((idx) => colFrag.appendChild(makePadButton(KEYS[idx], 'pad-key-color')));
    dom.livePadColors.replaceChildren(colFrag);

    const modeFrag = document.createDocumentFragment();
    LIVE_MODE_KEYS.forEach((idx) => modeFrag.appendChild(makePadButton(KEYS[idx])));
    dom.livePadModes.replaceChildren(modeFrag);
  }

  function activateCueCategory(cat, autoSelectKey = false) {
    dom.cueCatBtns.forEach((btn) => {
      const active = btn.dataset.cueCat === cat;
      btn.classList.toggle('is-active', active);
      btn.setAttribute('aria-selected', String(active));
    });
    Object.entries(dom.cueCatPanes).forEach(([name, pane]) => {
      if (pane) pane.hidden = name !== cat;
    });

    if (autoSelectKey) {
      if (cat === 'cycle') {
        setPickerKey(KEY_CUSTOM_CYCLE, false);
      } else if (cat === 'modes' && !isModeKey(appState.pickerKeyIdx)) {
        setPickerKey(11, false);
      } else if (cat === 'colors' && !isColorKey(appState.pickerKeyIdx)) {
        setPickerKey(6, false);
      } else if (cat === 'power' && !LIVE_TOP_KEYS.includes(appState.pickerKeyIdx)) {
        setPickerKey(3, false);
      }
    }
  }

  function buildCueKeyPicker() {
    const makeSheetPickBtn = (k) => {
      const btn = document.createElement('button');
      btn.type = 'button';
      btn.role = 'radio';
      btn.className = 'picker-key';
      btn.dataset.pickKey = String(k.idx);
      btn.setAttribute('aria-checked', String(k.idx === appState.pickerKeyIdx));
      if (k.type === 'color') {
        btn.style.background = k.hex;
        btn.style.color = k.darkText ? '#0f172a' : '#ffffff';
      } else if (k.type === 'on') {
        btn.classList.add('pad-key-on');
      } else if (k.type === 'off') {
        btn.classList.add('pad-key-off');
      }
      btn.textContent = k.name;
      btn.addEventListener('click', () => setPickerKey(k.idx, false));
      return btn;
    };

    const colFrag = document.createDocumentFragment();
    LIVE_COLOR_KEYS.forEach((idx) => colFrag.appendChild(makeSheetPickBtn(KEYS[idx])));
    dom.cueColorGrid.replaceChildren(colFrag);

    const modeFrag = document.createDocumentFragment();
    LIVE_MODE_KEYS.forEach((idx) => modeFrag.appendChild(makeSheetPickBtn(KEYS[idx])));
    dom.cueModeGrid.replaceChildren(modeFrag);

    const pwrFrag = document.createDocumentFragment();
    LIVE_TOP_KEYS.forEach((idx) => pwrFrag.appendChild(makeSheetPickBtn(KEYS[idx])));
    dom.cuePowerGrid.replaceChildren(pwrFrag);

    // Build 16-color swatch palette for Custom Cycle builder
    const palFrag = document.createDocumentFragment();
    CYCLE_PALETTE_KEYS.forEach((kIdx) => {
      const k = KEYS[kIdx];
      const sw = document.createElement('button');
      sw.type = 'button';
      sw.className = 'cycle-swatch-btn';
      sw.style.background = k.hex;
      sw.title = k.name;
      sw.setAttribute('aria-label', `إضافة لون ${k.name}`);
      sw.dataset.cycleColor = String(kIdx);
      sw.addEventListener('click', () => {
        if (appState.cycleColors.length >= 8) {
          showToast('الحد الأقصى 8 ألوان في التبديل المخصص', 'error');
          return;
        }
        appState.cycleColors.push(kIdx);
        renderCycleChips();
      });
      palFrag.appendChild(sw);
    });
    dom.cyclePalette.replaceChildren(palFrag);
    renderCycleChips();
    setPickerKey(appState.pickerKeyIdx, true);
  }

  function renderCycleChips() {
    if (appState.cycleColors.length === 0) {
      dom.cycleChips.innerHTML = '<span class="muted-text">اختر لونين على الأقل من اللوحة بالأسفل...</span>';
      return;
    }
    const frag = document.createDocumentFragment();
    appState.cycleColors.forEach((kIdx, i) => {
      const k = KEYS[kIdx] || KEYS[7];
      const chip = document.createElement('button');
      chip.type = 'button';
      chip.className = 'cycle-chip';
      chip.setAttribute('aria-label', `حذف ${k.name} من التسلسل`);
      const dot = document.createElement('span');
      dot.className = 'swatch-dot';
      dot.style.background = k.hex;
      const txt = document.createElement('span');
      txt.textContent = `${i + 1}. ${k.name} ×`;
      chip.append(dot, txt);
      chip.addEventListener('click', () => {
        appState.cycleColors.splice(i, 1);
        renderCycleChips();
      });
      frag.appendChild(chip);
    });
    dom.cycleChips.replaceChildren(frag);
  }

  function syncCycleSpeedUI(msVal) {
    const clamped = Math.max(MIN_CYCLE_MS, Math.min(MAX_CYCLE_MS, parseInt(msVal, 10) || 500));
    dom.cycleMsInput.value = String(clamped);
    dom.cycleSlider.value = String(Math.min(5000, clamped));
    dom.cycleSpeedLabel.textContent = `كل ${(clamped / 1000).toFixed(2)} ث`;
  }

  function setPickerKey(keyIdx, syncTab = true) {
    appState.pickerKeyIdx = keyIdx;
    const isCustom = keyIdx === KEY_CUSTOM_CYCLE;
    const isBuiltInMode = !isCustom && isModeKey(keyIdx);

    if (isCustom) {
      dom.pickerSwatch.style.background = 'conic-gradient(#ef4444, #facc15, #22c55e, #2563eb, #ef4444)';
      dom.pickerName.textContent = 'تبديل ألوان مخصص';
    } else {
      const k = KEYS[keyIdx] || KEYS[6];
      dom.pickerSwatch.style.background = k.hex || '#64748b';
      dom.pickerName.textContent = k.name;
    }

    if (syncTab) {
      if (isCustom) activateCueCategory('cycle', false);
      else if (isBuiltInMode) activateCueCategory('modes', false);
      else if (isColorKey(keyIdx)) activateCueCategory('colors', false);
      else activateCueCategory('power', false);
    }

    document.querySelectorAll('.cue-sheet .picker-key').forEach((btn) => {
      btn.setAttribute('aria-checked', String(Number(btn.dataset.pickKey) === keyIdx));
    });
  }

  async function handleLiveKeyPress(keyIdx) {
    if (appState.selectedMask === 0) {
      showToast('اختر ستارة واحدة على الأقل أولاً', 'error');
      return;
    }
    try {
      await api.sendCmd(appState.selectedMask, keyIdx);
      await syncStateNow();
    } catch (err) {
      showToast(`فشل إرسال الأمر: ${err.message}`, 'error');
    }
  }

  // ==========================================================================
  // Playback Clock & Timeline Rendering
  // ==========================================================================
  function getInterpolatedElapsedMs() {
    const st = appState.serverState;
    if (!st) return 0;
    if (st.playback === 'RUNNING') {
      const delta = performance.now() - appState.lastSyncPerfMs;
      return st.elapsedMs + Math.max(0, delta);
    }
    return st.elapsedMs || 0;
  }

  function renderPlaybackFrame() {
    const st = appState.serverState;
    if (!st) return;

    const elapsed = getInterpolatedElapsedMs();
    dom.showClock.textContent = formatTimeMs(elapsed);

    // Status pill & buttons
    dom.playbackPill.classList.remove('state-idle', 'state-running', 'state-paused');
    if (st.playback === 'RUNNING') {
      dom.playbackPill.classList.add('state-running');
      dom.playbackPill.textContent = 'قيد التشغيل';
      dom.btnShowStart.disabled = true;
      dom.btnShowStartLbl.textContent = 'تشغيل';
      dom.btnShowPause.disabled = false;
      dom.btnShowStop.disabled = false;
    } else if (st.playback === 'PAUSED') {
      dom.playbackPill.classList.add('state-paused');
      dom.playbackPill.textContent = 'متوقف مؤقتاً';
      dom.btnShowStart.disabled = false;
      dom.btnShowStartLbl.textContent = 'استئناف';
      dom.btnShowPause.disabled = true;
      dom.btnShowStop.disabled = false;
    } else {
      dom.playbackPill.classList.add('state-idle');
      dom.playbackPill.textContent = 'جاهز';
      dom.btnShowStart.disabled = false;
      dom.btnShowStartLbl.textContent = 'تشغيل';
      dom.btnShowPause.disabled = true;
      dom.btnShowStop.disabled = true;
    }

    // Progress bar
    const duration = st.durationMs || (appState.cues.length ? appState.cues[appState.cues.length - 1].timeMs : 0);
    const pct = duration > 0 ? Math.min(100, (elapsed / duration) * 100) : 0;
    dom.progressBar.style.width = `${pct.toFixed(1)}%`;

    // Next cue countdown
    const nextIdx = st.nextCueIdx;
    if (nextIdx >= 0 && appState.cues[nextIdx]) {
      const nc = appState.cues[nextIdx];
      const actionTitle = nc.keyIdx === KEY_CUSTOM_CYCLE
        ? 'تبديل ألوان مخصص'
        : (KEYS[nc.keyIdx] || KEYS[7]).name;
      const remMs = Math.max(0, nc.timeMs - elapsed);
      const remStr = formatTimeMs(remMs + 900);
      if (st.playback === 'RUNNING') {
        dom.nextCueStatus.textContent = `الأمر القادم بعد ${remStr}: ${actionTitle} (${maskToNames(nc.mask)})`;
      } else {
        dom.nextCueStatus.textContent = `الأمر التالي عند ${formatTimeMs(nc.timeMs)}: ${actionTitle} (${maskToNames(nc.mask)})`;
      }
    } else if (appState.cues.length > 0 && st.playback === 'RUNNING') {
      dom.nextCueStatus.textContent = 'اكتملت جميع الأوامر المجدولة للعرض';
    } else {
      dom.nextCueStatus.textContent = appState.cues.length
        ? `جاهز للتشغيل (${appState.cues.length} أمر مجدول)`
        : 'أضف أوامر مجدولة للبدء';
    }
  }

  function renderCueList() {
    dom.cueCountBadge.textContent = `${appState.cues.length}/${MAX_CUES}`;
    dom.unsavedBadge.hidden = !appState.cuesDirty;
    dom.cueEmpty.hidden = appState.cues.length > 0;

    const st = appState.serverState;
    const isActiveShow = st && (st.playback === 'RUNNING' || st.playback === 'PAUSED');
    const nextIdx = st ? st.nextCueIdx : -1;

    const frag = document.createDocumentFragment();
    appState.cues.forEach((cue, idx) => {
      const isCustom = cue.keyIdx === KEY_CUSTOM_CYCLE;
      const k = isCustom ? { name: 'تبديل ألوان', hex: (KEYS[(cue.cycleColors || [])[0]] || KEYS[6]).hex } : (KEYS[cue.keyIdx] || KEYS[7]);
      const li = document.createElement('li');
      li.className = 'cue-item';
      if (isActiveShow) {
        if (idx === nextIdx) li.classList.add('is-next');
        else if (nextIdx === -1 || idx < nextIdx) li.classList.add('is-passed');
      }

      // Lead: Time pill + 3 mini curtain squares
      const lead = document.createElement('div');
      lead.className = 'cue-lead';
      const timeBadge = document.createElement('span');
      timeBadge.className = 'cue-time-badge';
      timeBadge.textContent = formatTimeMs(cue.timeMs);

      const miniStage = document.createElement('span');
      miniStage.className = 'mini-stage-icon';
      miniStage.setAttribute('aria-label', `الستائر: ${maskToNames(cue.mask)}`);
      [0, 1, 2].forEach((slotIdx) => {
        const bar = document.createElement('span');
        bar.className = slotIdx === 1 ? 'mini-screen mini-center' : 'mini-screen';
        if (cue.mask & (1 << slotIdx)) {
          bar.style.background = k.hex || '#e5a93c';
        }
        miniStage.appendChild(bar);
      });
      lead.append(timeBadge, miniStage);
      li.appendChild(lead);

      // Middle: Color dot(s) + action title + speed badge + truncated note
      const details = document.createElement('div');
      details.className = 'cue-details';

      const actionLine = document.createElement('div');
      actionLine.className = 'cue-action-line';

      if (isCustom && Array.isArray(cue.cycleColors)) {
        const dotsWrap = document.createElement('span');
        dotsWrap.className = 'cycle-dots-inline';
        cue.cycleColors.forEach((ck) => {
          const d = document.createElement('span');
          d.className = 'cycle-dot-mini';
          d.style.background = (KEYS[ck] || KEYS[7]).hex || '#e6ebf2';
          dotsWrap.appendChild(d);
        });
        actionLine.appendChild(dotsWrap);

        const actionText = document.createElement('span');
        actionText.textContent = 'تبديل مخصص';
        actionLine.appendChild(actionText);

        const spdBadge = document.createElement('span');
        spdBadge.className = 'cue-badge-sm';
        const secStr = ((Number(cue.cycleIntervalMs) || 500) / 1000).toFixed(2).replace(/\.?0+$/, '');
        spdBadge.textContent = `كل ${secStr}ث`;
        actionLine.appendChild(spdBadge);
      } else {
        const swatch = document.createElement('span');
        swatch.className = 'swatch-dot';
        swatch.style.background = k.hex || '#64748b';
        actionLine.appendChild(swatch);

        const actionText = document.createElement('span');
        actionText.textContent = k.name;
        actionLine.appendChild(actionText);

        const spd = Number(cue.modeSpeedSteps) || 0;
        if (isModeKey(cue.keyIdx) && spd !== 0) {
          const spdBadge = document.createElement('span');
          spdBadge.className = 'cue-badge-sm';
          spdBadge.textContent = `سرعة ${spd > 0 ? '+' + spd : spd}`;
          actionLine.appendChild(spdBadge);
        }
      }
      details.appendChild(actionLine);

      if (cue.label) {
        const note = document.createElement('div');
        note.className = 'cue-note';
        note.textContent = cue.label;
        details.appendChild(note);
      }
      li.appendChild(details);

      // Left: Compact icon-only action buttons
      const actions = document.createElement('div');
      actions.className = 'cue-row-actions';

      const makeIconBtn = (symbol, label, cls, handler) => {
        const b = document.createElement('button');
        b.type = 'button';
        b.className = `icon-btn ${cls}`.trim();
        b.textContent = symbol;
        b.title = label;
        b.setAttribute('aria-label', label);
        b.addEventListener('click', handler);
        return b;
      };

      actions.append(
        makeIconBtn('▶', `جرّب الأمر عند ${formatTimeMs(cue.timeMs)}`, '', () => testCue(cue)),
        makeIconBtn('⏭', `ابدأ العرض من ${formatTimeMs(cue.timeMs)}`, '', () => seekToCue(cue.timeMs)),
        makeIconBtn('✎', `تعديل الأمر عند ${formatTimeMs(cue.timeMs)}`, '', () => beginEditCue(idx)),
        makeIconBtn('🗑', `حذف الأمر عند ${formatTimeMs(cue.timeMs)}`, 'icon-btn-del', () => deleteCue(idx))
      );
      li.appendChild(actions);

      frag.appendChild(li);
    });

    dom.cueList.replaceChildren(frag);
  }

  // ==========================================================================
  // Cue Bottom Sheet & CRUD
  // ==========================================================================
  function openNewCueSheet() {
    resetCueForm();
    if (appState.selectedMask === 0) appState.selectedMask = 7;
    updateSelectionUI();
    setPickerKey(appState.pickerKeyIdx, true);
    dom.cueSheetDialog.showModal();
  }

  function closeCueSheet() {
    if (dom.cueSheetDialog.open) dom.cueSheetDialog.close();
  }

  function beginEditCue(idx) {
    const cue = appState.cues[idx];
    if (!cue) return;
    appState.editingIndex = idx;
    const totalSec = Math.floor(cue.timeMs / 1000);
    dom.cueMin.value = String(Math.floor(totalSec / 60));
    dom.cueSec.value = String(totalSec % 60);
    dom.cueLabel.value = cue.label || '';
    dom.cueModeSpeed.value = String(Number(cue.modeSpeedSteps) || 0);
    if (cue.keyIdx === KEY_CUSTOM_CYCLE) {
      appState.cycleColors = Array.isArray(cue.cycleColors) ? [...cue.cycleColors] : [4, 6];
      renderCycleChips();
      syncCycleSpeedUI(cue.cycleIntervalMs || 500);
    }
    appState.selectedMask = cue.mask;
    updateSelectionUI();
    setPickerKey(cue.keyIdx, true);

    dom.cueFormTitle.textContent = `تعديل الأمر (${formatTimeMs(cue.timeMs)})`;
    dom.btnCueSubmit.querySelector('span').textContent = 'حفظ التعديل';
    dom.cueSheetDialog.showModal();
  }

  function resetCueForm() {
    appState.editingIndex = -1;
    dom.cueFormTitle.textContent = 'أمر مجدول جديد';
    dom.btnCueSubmit.querySelector('span').textContent = 'حفظ الأمر';
    dom.cueLabel.value = '';
    dom.cueModeSpeed.value = '0';
  }

  function handleCueFormSubmit(e) {
    e.preventDefault();
    if (appState.selectedMask === 0) {
      showToast('اختر ستارة واحدة على الأقل للأمر', 'error');
      return;
    }

    const mins = Math.max(0, Math.min(99, parseInt(dom.cueMin.value, 10) || 0));
    const secs = Math.max(0, Math.min(59, parseInt(dom.cueSec.value, 10) || 0));
    const timeMs = (mins * 60 + secs) * 1000;
    const label = dom.cueLabel.value.trim().slice(0, 32);

    const newCue = {
      timeMs,
      mask: appState.selectedMask & 0x07,
      keyIdx: appState.pickerKeyIdx,
      transition: 0,
      label
    };

    if (appState.pickerKeyIdx === KEY_CUSTOM_CYCLE) {
      if (appState.cycleColors.length < 2) {
        showToast('اختر لونين على الأقل للتبديل المخصص', 'error');
        return;
      }
      newCue.transition = 0;
      newCue.cycleColors = appState.cycleColors.slice(0, 8);
      newCue.cycleIntervalMs = Math.max(MIN_CYCLE_MS, Math.min(MAX_CYCLE_MS, parseInt(dom.cycleMsInput.value, 10) || 500));
    } else if (isModeKey(appState.pickerKeyIdx)) {
      newCue.transition = 0;
      const spd = Math.max(-4, Math.min(4, parseInt(dom.cueModeSpeed.value, 10) || 0));
      if (spd !== 0) newCue.modeSpeedSteps = spd;
    }

    if (appState.editingIndex >= 0) {
      appState.cues[appState.editingIndex] = newCue;
      showToast('تم تحديث الأمر في الجدول', 'success');
    } else {
      if (appState.cues.length >= MAX_CUES) {
        showToast(`وصلت للحد الأقصى (${MAX_CUES} أمر)`, 'error');
        return;
      }
      appState.cues.push(newCue);
      showToast('تمت إضافة الأمر — اضغط «حفظ» لتثبيته على الجهاز', 'success');
    }

    appState.cues = sortCuesStable(appState.cues);
    appState.cuesDirty = true;
    resetCueForm();
    closeCueSheet();
    // Keep user's exact MM:SS timestamp (no automatic +5s increment)
    renderCueList();
  }

  function deleteCue(idx) {
    appState.cues.splice(idx, 1);
    if (appState.editingIndex === idx) resetCueForm();
    else if (appState.editingIndex > idx) appState.editingIndex--;
    appState.cuesDirty = true;
    renderCueList();
    showToast('تم حذف الأمر', 'info');
  }

  async function testCue(cue) {
    try {
      if (cue.keyIdx === KEY_CUSTOM_CYCLE) {
        const firstCol = (cue.cycleColors && cue.cycleColors[0]) || 7;
        await api.sendCmd(cue.mask, firstCol);
        await syncStateNow();
        showToast(`تجربة أول لون في التبديل (${(KEYS[firstCol] || KEYS[7]).name})`, 'info');
        return;
      }
      await api.sendCmd(cue.mask, cue.keyIdx);
      await syncStateNow();
      const k = KEYS[cue.keyIdx] || KEYS[7];
      showToast(`تجربة: ${k.name} (${maskToNames(cue.mask)})`, 'info');
    } catch (err) {
      showToast(`فشل التجربة: ${err.message}`, 'error');
    }
  }

  async function seekToCue(timeMs) {
    try {
      if (appState.cuesDirty) {
        await saveCuesToDevice(true);
      }
      await api.seekShow(timeMs, true);
      await syncStateNow();
      showToast(`بدء العرض من ${formatTimeMs(timeMs)}`, 'success');
    } catch (err) {
      showToast(`فشل الانتقال للوقت: ${err.message}`, 'error');
    }
  }

  async function saveCuesToDevice(silent = false) {
    try {
      const res = await api.saveCues(appState.cues);
      appState.cuesDirty = false;
      renderCueList();
      await syncStateNow();
      if (!silent) {
        showToast(`تم حفظ ${res.savedCount ?? appState.cues.length} أمر على ذاكرة الجهاز`, 'success');
      }
    } catch (err) {
      showToast(`فشل الحفظ: ${err.message}`, 'error');
    }
  }

  function exportCuesJson() {
    const payload = {
      app: 'StageLight',
      version: 1,
      exportedAt: new Date().toISOString(),
      cues: appState.cues
    };
    const blob = new Blob([JSON.stringify(payload, null, 2)], { type: 'application/json' });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    const stamp = new Date().toISOString().slice(0, 10).replace(/-/g, '');
    a.href = url;
    a.download = `stagelight-show-${stamp}.json`;
    document.body.appendChild(a);
    a.click();
    a.remove();
    URL.revokeObjectURL(url);
    showToast('تم تصدير ملف العرض JSON', 'success');
  }

  function importCuesJson(file) {
    if (!file) return;
    const reader = new FileReader();
    reader.onload = () => {
      try {
        const parsed = JSON.parse(String(reader.result));
        const rawList = Array.isArray(parsed) ? parsed : parsed.cues;
        if (!Array.isArray(rawList)) {
          throw new Error('صيغة الملف غير صحيحة');
        }
        const cleaned = rawList
          .slice(0, MAX_CUES)
          .map((item) => {
            const rawKey = Number(item.keyIdx);
            const isCustom = rawKey === KEY_CUSTOM_CYCLE;
            const out = {
              timeMs: Math.max(0, Number(item.timeMs) || 0),
              mask: (Number(item.mask) || 7) & 0x07,
              keyIdx: isCustom ? KEY_CUSTOM_CYCLE : Math.max(0, Math.min(23, rawKey || 0)),
              transition: Math.max(0, Math.min(2, Number(item.transition) || 0)),
              label: String(item.label || '').trim().slice(0, 32)
            };
            const spd = Math.max(-4, Math.min(4, Number(item.modeSpeedSteps) || 0));
            if (spd !== 0) out.modeSpeedSteps = spd;
            if (isCustom && Array.isArray(item.cycleColors)) {
              out.cycleColors = item.cycleColors.map(Number).filter((k) => isColorKey(k)).slice(0, 8);
              out.cycleIntervalMs = Math.max(MIN_CYCLE_MS, Math.min(MAX_CYCLE_MS, Number(item.cycleIntervalMs) || 500));
            }
            return out;
          })
          .filter((item) => item.mask !== 0 && (item.keyIdx !== KEY_CUSTOM_CYCLE || (item.cycleColors && item.cycleColors.length >= 2)));

        appState.cues = sortCuesStable(cleaned);
        appState.cuesDirty = true;
        resetCueForm();
        renderCueList();
        showToast(`تم استيراد ${appState.cues.length} أمر — اضغط «حفظ على الجهاز» لتثبيتها`, 'success');
      } catch (err) {
        showToast(`خطأ في استيراد الملف: ${err.message}`, 'error');
      }
    };
    reader.readAsText(file, 'utf-8');
  }

  function loadTestShow() {
    appState.cues = sortCuesStable(TEST_SHOW_CUES.map((c) => ({ ...c })));
    appState.cuesDirty = true;
    resetCueForm();
    renderCueList();
    showToast('تم تحميل عرض الاختبار (11 أمر) — اضغط «حفظ على الجهاز» أو «تشغيل»', 'success');
  }

  // ==========================================================================
  // Settings Panel (Mapping, IR Family, Identify)
  // ==========================================================================
  function updateFamilySyncBadge(el, board) {
    if (!el) return;
    el.classList.remove('is-synced', 'is-mismatch');
    const rep = board.reportedFamily || '';
    if (board.id === 1) {
      el.classList.add('is-synced');
      el.textContent = `0x${board.family} ✓`;
    } else if (!board.online) {
      el.textContent = 'غير متصل';
    } else if (!rep) {
      el.classList.add('is-mismatch');
      el.textContent = 'مزامنة...';
    } else if (board.familySynced || rep === board.family) {
      el.classList.add('is-synced');
      el.textContent = `0x${rep} ✓`;
    } else {
      el.classList.add('is-mismatch');
      el.textContent = `على 0x${rep}`;
    }
  }

  function renderSettings(state, forcePopulate = false) {
    if (!state) return;

    if (forcePopulate || !appState.configInitialized) {
      dom.mapRight.value = String(state.mapping.right);
      dom.mapCenter.value = String(state.mapping.center);
      dom.mapLeft.value = String(state.mapping.left);
      dom.cfgAutoOn.checked = Boolean(state.autoOnBeforeColor);
      if (state.preDimBeforeOff !== undefined) dom.cfgPreDim.checked = Boolean(state.preDimBeforeOff);
      if (state.dimSteps) dom.cfgDimSteps.value = String(state.dimSteps);
      if (state.stepDelayMs) dom.cfgStepDelay.value = String(state.stepDelayMs);
      if (state.wakeDelayMs) dom.cfgWakeDelay.value = String(state.wakeDelayMs);
      appState.configInitialized = true;
      buildBoardConfigCards(state.boards);
    } else {
      state.boards.forEach((b) => {
        const row = dom.boardsConfigList.querySelector(`[data-board-id="${b.id}"]`);
        if (!row) return;
        const dot = row.querySelector('.online-dot');
        const famSyncEl = row.querySelector('.family-sync-badge');
        if (dot) dot.dataset.online = String(Boolean(b.online));
        updateFamilySyncBadge(famSyncEl, b);
      });
    }
  }

  function buildBoardConfigCards(boards) {
    const frag = document.createDocumentFragment();
    boards.forEach((b) => {
      const row = document.createElement('div');
      row.className = 'board-row';
      row.dataset.boardId = String(b.id);

      const info = document.createElement('div');
      info.className = 'board-row-info';

      const dot = document.createElement('span');
      dot.className = 'online-dot';
      dot.dataset.online = String(Boolean(b.online));

      const strong = document.createElement('strong');
      strong.textContent = BOARD_SHORT[b.id] || `#${b.id}`;

      const famSync = document.createElement('span');
      famSync.className = 'family-sync-badge';
      updateFamilySyncBadge(famSync, b);

      info.append(dot, strong, famSync);

      const controls = document.createElement('div');
      controls.className = 'board-row-actions';

      const seg = document.createElement('div');
      seg.className = 'family-seg';
      seg.setAttribute('role', 'radiogroup');
      seg.setAttribute('aria-label', `عائلة الريموت للوحة ${b.id}`);

      ['FF', 'F7'].forEach((fam) => {
        const lbl = document.createElement('label');
        const inp = document.createElement('input');
        inp.type = 'radio';
        inp.name = `fam-${b.id}`;
        inp.value = fam;
        inp.checked = b.family === fam;
        lbl.append(inp, document.createTextNode(`0x${fam}`));
        seg.appendChild(lbl);
      });

      const idBtn = document.createElement('button');
      idBtn.type = 'button';
      idBtn.className = 'btn btn-secondary btn-xs';
      idBtn.textContent = 'وميض';
      idBtn.setAttribute('aria-label', `اختبار وميض ${BOARD_NAMES[b.id]}`);
      idBtn.addEventListener('click', () => triggerIdentifyBoard(b.id));

      controls.append(seg, idBtn);
      row.append(info, controls);
      frag.appendChild(row);
    });
    dom.boardsConfigList.replaceChildren(frag);
  }

  // Keep stage mapping selectors a valid permutation by auto-swapping on collision
  function initMappingAutoSwap() {
    const selects = [dom.mapRight, dom.mapCenter, dom.mapLeft];
    selects.forEach((sel) => {
      sel.addEventListener('focus', () => {
        sel.dataset.prev = sel.value;
      });
      sel.addEventListener('change', () => {
        const chosen = sel.value;
        const prev = sel.dataset.prev;
        for (const other of selects) {
          if (other !== sel && other.value === chosen) {
            other.value = prev;
            other.dataset.prev = prev;
          }
        }
        sel.dataset.prev = chosen;
      });
    });
  }

  async function handleSaveSettings(e) {
    e.preventDefault();
    const mapping = {
      right: Number(dom.mapRight.value),
      center: Number(dom.mapCenter.value),
      left: Number(dom.mapLeft.value)
    };
    const families = {};
    [1, 2, 3].forEach((id) => {
      const checked = dom.settingsForm.querySelector(`input[name="fam-${id}"]:checked`);
      families[String(id)] = checked ? checked.value : 'FF';
    });

    try {
      await api.saveConfig({
        mapping,
        families,
        autoOnBeforeColor: dom.cfgAutoOn.checked,
        preDimBeforeOff: dom.cfgPreDim.checked,
        dimSteps: Math.max(2, Math.min(6, parseInt(dom.cfgDimSteps.value, 10) || 4)),
        stepDelayMs: Math.max(160, Math.min(600, parseInt(dom.cfgStepDelay.value, 10) || 220)),
        wakeDelayMs: Math.max(80, Math.min(350, parseInt(dom.cfgWakeDelay.value, 10) || 140))
      });
      await syncStateNow(true);
      showToast('تم حفظ الإعدادات وتحديث اللوحات بنجاح', 'success');
    } catch (err) {
      showToast(`فشل حفظ الإعدادات: ${err.message}`, 'error');
    }
  }

  async function triggerIdentifyBoard(boardId) {
    try {
      await api.identify(boardId);
      showToast(`إرسال وميض اختبار إلى ${BOARD_NAMES[boardId]}`, 'info');
      // Visual pulse feedback on the mapped curtain in UI
      if (appState.serverState) {
        const slotIdx = appState.serverState.curtains.findIndex((c) => c.boardId === boardId);
        if (slotIdx >= 0 && dom.curtainCards[slotIdx]) {
          const card = dom.curtainCards[slotIdx];
          card.classList.remove('is-identifying');
          void card.offsetWidth;
          card.classList.add('is-identifying');
          setTimeout(() => card.classList.remove('is-identifying'), 1500);
        }
      }
    } catch (err) {
      showToast(`فشل الاختبار: ${err.message}`, 'error');
    }
  }

  // ==========================================================================
  // Dual-Mode OTA UI Rendering & Handlers
  // ==========================================================================
  const OTA_STATE_LABELS = {
    IDLE:        { text: 'جاهز',          cls: '' },
    TRIGGERED:   { text: 'بانتظار الاستجابة', cls: 'ota-state-active' },
    DOWNLOADING: { text: 'جارٍ التحميل',  cls: 'ota-state-active' },
    FLASHING:    { text: 'جارٍ التثبيت',  cls: 'ota-state-active' },
    REBOOTING:   { text: 'إعادة التشغيل', cls: 'ota-state-active' },
    DONE:        { text: 'تم التحديث',    cls: 'ota-state-done' },
    ERROR:       { text: 'خطأ',           cls: 'ota-state-error' }
  };

  function openConfirmDialog(title, desc, okLabel, onConfirm) {
    dom.confirmTitle.textContent = title;
    dom.confirmDesc.textContent = desc;
    dom.confirmOk.textContent = okLabel;
    appState.confirmCallback = onConfirm;
    dom.confirmDialog.showModal();
  }

  async function validateFirmwareFile(file) {
    if (!file) throw new Error('اختر ملف firmware بامتداد .bin أولاً');
    if (file.size < 1024) throw new Error('حجم الملف صغير جداً (أقل من 1KB)');
    const headerBuf = await file.slice(0, 1).arrayBuffer();
    const firstByte = new Uint8Array(headerBuf)[0];
    if (firstByte !== 0xE9) {
      throw new Error(`ملف غير صالح: البايت الأول هو 0x${firstByte.toString(16).toUpperCase()} بدلاً من 0xE9`);
    }
  }

  function renderOtaStatus(status, forcePopulateConfig = false) {
    if (!status) return;
    appState.otaStatus = status;

    const showRunning = Boolean(status.showRunning) || (appState.serverState && appState.serverState.playback === 'RUNNING');
    const jobActive = Boolean(status.job && status.job.active);
    dom.otaShowGuard.hidden = !showRunning;

    // Compact 3-column board status summary strip
    const frag = document.createDocumentFragment();
    (status.boards || []).forEach((b) => {
      const tile = document.createElement('div');
      tile.className = 'ota-strip-tile';

      const top = document.createElement('div');
      top.className = 'ota-strip-top';
      const title = document.createElement('span');
      title.textContent = `#${b.id}`;
      const dot = document.createElement('span');
      dot.className = 'online-dot';
      dot.dataset.online = String(Boolean(b.online));
      top.append(title, dot);

      const ver = document.createElement('div');
      ver.className = 'ota-strip-ver';
      ver.textContent = `v${b.version || '?'}`;

      const stInfo = OTA_STATE_LABELS[b.otaState] || { text: b.otaState || 'جاهز', cls: '' };
      const stEl = document.createElement('div');
      stEl.className = `ota-state-mini ${stInfo.cls.replace('ota-state-', 'is-')}`.trim();
      stEl.textContent = b.online ? stInfo.text : 'غير متصل';

      tile.append(top, ver, stEl);
      frag.appendChild(tile);
    });
    dom.otaBoardsGrid.replaceChildren(frag);

    // Live Job Banner
    const job = status.job || {};
    const showBanner = job.active || Boolean(job.message) || Boolean(job.error);
    dom.otaJobBanner.hidden = !showBanner;
    dom.otaJobBanner.classList.toggle('is-error', job.phase === 'ERROR');
    dom.otaJobBanner.classList.toggle('is-done', job.phase === 'DONE');
    if (showBanner) {
      dom.otaJobMessage.textContent = job.error || job.message || '';
      dom.otaJobPct.textContent = `${job.progress || 0}%`;
      dom.otaJobBar.style.width = `${Math.min(100, Math.max(0, job.progress || 0))}%`;
    }

    // Cloud config inputs: NEVER overwrite while user is typing or has unsaved edits!
    const editingCloudInputs = appState.otaFormDirty ||
      document.activeElement === dom.otaStaSsid ||
      document.activeElement === dom.otaStaPass ||
      document.activeElement === dom.otaManifestUrl;

    if (status.config && (forcePopulateConfig || (!appState.otaConfigLoaded && !editingCloudInputs))) {
      dom.otaStaSsid.value = status.config.staSsid || '';
      dom.otaManifestUrl.value = status.config.manifestUrl || '';
      appState.otaConfigLoaded = true;
      appState.otaFormDirty = false;
    }
    if (status.config) {
      dom.otaPassSavedBadge.hidden = !status.config.hasPass;
      dom.otaStaPass.placeholder = status.config.hasPass
        ? 'محفوظة — اتركه فارغاً للإبقاء عليها'
        : 'أدخل كلمة المرور';
      if (status.config.staSsid) {
        dom.otaSavedSummary.classList.add('has-wifi');
        dom.otaSavedSummary.textContent = `المحفوظ على الماستر: الشبكة «${status.config.staSsid}» • ${status.config.hasPass ? 'كلمة المرور محفوظة ✓' : 'بدون كلمة مرور (مفتوحة)'}`;
      } else {
        dom.otaSavedSummary.classList.remove('has-wifi');
        dom.otaSavedSummary.textContent = 'لم يتم حفظ شبكة إنترنت بعد — اكتب اسم الشبكة واضغط «حفظ إعدادات السحابة».';
      }
    }

    // Manifest result box + Version Picker (upgrade or downgrade)
    const mf = status.manifest || {};
    dom.otaManifestBox.hidden = !mf.checked;
    const anyUpdate = Boolean(mf.masterUpdateAvailable || mf.slaveUpdateAvailable);
    dom.otaUpdateDot.hidden = !anyUpdate;
    if (mf.checked) {
      const releases = (Array.isArray(mf.releases) && mf.releases.length > 0)
        ? mf.releases
        : [{ version: mf.version || '?', notes: mf.notes || '' }];
      const curMasterVer = status.masterVersion || '';
      const prevSelected = dom.otaVersionSelect.value;
      const sig = releases.map((r) => r.version).join('|') + '@' + curMasterVer;
      if (dom.otaVersionSelect.dataset.sig !== sig) {
        dom.otaVersionSelect.dataset.sig = sig;
        const optFrag = document.createDocumentFragment();
        releases.forEach((rel, idx) => {
          const opt = document.createElement('option');
          opt.value = rel.version;
          const tags = [];
          if (idx === 0) tags.push('الأحدث');
          if (curMasterVer && rel.version === curMasterVer) tags.push('الحالي');
          opt.textContent = tags.length ? `v${rel.version} (${tags.join(' • ')})` : `v${rel.version}`;
          optFrag.appendChild(opt);
        });
        dom.otaVersionSelect.replaceChildren(optFrag);
        if (prevSelected && releases.some((r) => r.version === prevSelected)) {
          dom.otaVersionSelect.value = prevSelected;
        }
      }
      updateSelectedReleaseMeta();
    }

    // Staged slave.bin status
    const staged = status.stagedSlave || {};
    dom.btnTriggerStaged.hidden = !staged.available;
    dom.stagedSlaveInfo.hidden = !staged.available;
    if (staged.available) {
      const kb = (staged.size / 1024).toFixed(1);
      dom.stagedSlaveInfo.textContent = `ملف slave.bin جاهز في ذاكرة الماستر (${kb} KB) — يمكنك إعادة إرساله للسليفات دون إعادة رفعه.`;
    }

    // Disable triggers when show is running or job is active
    const blockActions = showRunning || jobActive;
    dom.btnOtaScanWifi.disabled = blockActions;
    dom.btnOtaCloudCheck.disabled = blockActions;
    dom.btnCloudUpdateAll.disabled = blockActions;
    dom.btnCloudUpdateSlaves.disabled = blockActions;
    dom.btnCloudUpdateMaster.disabled = blockActions;
    dom.btnLocalSlaveUpload.disabled = blockActions;
    dom.btnLocalMasterUpload.disabled = blockActions;
    dom.btnTriggerStaged.disabled = blockActions;
  }

  async function syncOtaStatusNow(forceConfig = false) {
    try {
      const st = await api.getOtaStatus();
      renderOtaStatus(st, forceConfig);
    } catch (_) { /* ignore transient poll errors */ }
  }

  function buildOtaConfigPayload() {
    return {
      staSsid: dom.otaStaSsid.value.trim(),
      staPass: dom.otaStaPass.value,
      clearPass: dom.otaClearPass.checked,
      manifestUrl: dom.otaManifestUrl.value.trim()
    };
  }

  async function handleSaveOtaConfig(e) {
    if (e) e.preventDefault();
    const payload = buildOtaConfigPayload();
    if (!payload.staSsid) {
      showToast('اكتب اسم شبكة الواي فاي للإنترنت أولاً', 'error');
      dom.otaStaSsid.focus();
      return false;
    }
    const lowerManifest = payload.manifestUrl.toLowerCase();
    if (lowerManifest && !lowerManifest.startsWith('http://') && !lowerManifest.startsWith('https://')) {
      showToast('رابط manifest.json يجب أن يبدأ بـ http:// أو https://', 'error');
      dom.otaManifestUrl.focus();
      return false;
    }
    dom.btnOtaSaveCfg.disabled = true;
    try {
      const saved = await api.saveOtaConfig(payload);
      dom.otaStaPass.value = '';
      dom.otaClearPass.checked = false;
      appState.otaFormDirty = false;
      appState.otaConfigLoaded = true;
      if (saved && saved.staSsid !== undefined) {
        dom.otaStaSsid.value = saved.staSsid;
        if (saved.manifestUrl) dom.otaManifestUrl.value = saved.manifestUrl;
      }
      await syncOtaStatusNow(true);
      showToast(`تم حفظ شبكة «${payload.staSsid}» على الماستر بنجاح`, 'success');
      return true;
    } catch (err) {
      showToast(`فشل الحفظ: ${err.message}`, 'error');
      return false;
    } finally {
      dom.btnOtaSaveCfg.disabled = false;
    }
  }

  async function handleCloudCheck() {
    const savedOk = await handleSaveOtaConfig(null);
    if (!savedOk) return;
    try {
      await api.cloudCheck();
      showToast('بدأ الاتصال بالشبكة وفحص التحديثات (قد ينقطع الاتصال ثواني ثم يعود)...', 'info');
      await syncOtaStatusNow(false);
    } catch (err) {
      showToast(err.message, 'error');
    }
  }

  async function handleScanOtaWifi() {
    dom.btnOtaScanWifi.disabled = true;
    dom.btnOtaScanWifi.textContent = 'جارٍ البحث...';
    try {
      const data = await api.scanOtaWifi();
      const nets = data.networks || [];
      dom.otaScanResults.hidden = false;
      if (nets.length === 0) {
        dom.otaScanResults.textContent = 'لم يتم العثور على شبكات 2.4GHz قريبة.';
      } else {
        const frag = document.createDocumentFragment();
        nets.forEach((n) => {
          const btn = document.createElement('button');
          btn.type = 'button';
          btn.className = 'wifi-net-chip';
          btn.textContent = `${n.ssid} (${n.rssi} dBm${n.open ? ' • مفتوحة' : ''})`;
          btn.addEventListener('click', () => {
            dom.otaStaSsid.value = n.ssid;
            dom.otaClearPass.checked = Boolean(n.open);
            appState.otaFormDirty = true;
            dom.otaScanResults.hidden = true;
            if (!n.open) dom.otaStaPass.focus();
            showToast(`تم اختيار الشبكة: ${n.ssid}`, 'info');
          });
          frag.appendChild(btn);
        });
        dom.otaScanResults.replaceChildren(frag);
      }
    } catch (err) {
      showToast(`تعذر البحث عن الشبكات: ${err.message}`, 'error');
    } finally {
      dom.btnOtaScanWifi.disabled = false;
      dom.btnOtaScanWifi.textContent = 'بحث عن الشبكات';
    }
  }

  function updateSelectedReleaseMeta() {
    const status = appState.otaStatus;
    if (!status || !status.manifest || !status.manifest.checked) return;
    const mf = status.manifest;
    const releases = (Array.isArray(mf.releases) && mf.releases.length > 0)
      ? mf.releases
      : [{ version: mf.version || '?', notes: mf.notes || '' }];
    const chosenVer = dom.otaVersionSelect.value || releases[0].version;
    const rel = releases.find((r) => r.version === chosenVer) || releases[0];
    const curMaster = status.masterVersion || '';
    dom.manifestVersion.textContent = `v${rel.version}`;
    dom.manifestMasterFlag.textContent = curMaster === rel.version
      ? `الماستر: نفس الإصدار (v${curMaster})`
      : `الماستر: v${curMaster || '?'} → v${rel.version}`;
    dom.manifestSlaveFlag.textContent = `السليفات: تثبيت v${rel.version}`;
    dom.manifestNotes.textContent = rel.notes || mf.notes || 'لا توجد ملاحظات إصدار.';
  }

  function requestCloudUpdate(target) {
    const chosenVer = (dom.otaVersionSelect && dom.otaVersionSelect.value) || '';
    const verTxt = chosenVer ? ` (الإصدار v${chosenVer})` : '';
    const labels = {
      all:    `تثبيت${verTxt} على السليفات (2 و 3) أولاً ثم الماستر (1)`,
      slaves: `تحميل وتثبيت slave.bin${verTxt} على السليفات (2 و 3)`,
      master: `تحميل وتثبيت master.bin${verTxt} على الماستر (1) وإعادة تشغيله`
    };
    openConfirmDialog(
      `تأكيد التثبيت السحابي${verTxt}`,
      `سيتم ${labels[target]}. لا تفصل الكهرباء عن اللوحات أثناء التثبيت.`,
      'بدء التثبيت الآن',
      async () => {
        try {
          await api.cloudUpdate(target, 6, chosenVer);
          showToast(`بدأ التثبيت السحابي${verTxt} — تابع التقدم أعلاه`, 'info');
          await syncOtaStatusNow();
        } catch (err) {
          showToast(err.message, 'error');
        }
      }
    );
  }

  async function handleLocalSlaveUpload() {
    const file = dom.localSlaveFile.files[0];
    const mask = Number(dom.localSlaveTarget.value) || 6;
    try {
      await validateFirmwareFile(file);
      dom.localSlaveProgWrap.hidden = false;
      dom.localSlaveProgBar.style.width = '0%';
      dom.localSlaveProgText.textContent = 'جارٍ الرفع 0%...';
      await api.uploadFirmware(`/api/ota/local/slave?mask=${mask}&autoTrigger=1`, file, false, mask, (pct) => {
        dom.localSlaveProgBar.style.width = `${pct}%`;
        dom.localSlaveProgText.textContent = `جارٍ الرفع ${pct}%...`;
      });
      dom.localSlaveProgText.textContent = 'اكتمل الرفع — تم إرسال أمر التحديث للسليفات!';
      dom.localSlaveFile.value = '';
      showToast('تم حفظ slave.bin وإرسال التحديث للسليفات', 'success');
      await syncOtaStatusNow();
    } catch (err) {
      dom.localSlaveProgWrap.hidden = true;
      showToast(err.message, 'error');
    }
  }

  async function handleLocalMasterUpload() {
    const file = dom.localMasterFile.files[0];
    try {
      await validateFirmwareFile(file);
    } catch (err) {
      showToast(err.message, 'error');
      return;
    }

    openConfirmDialog(
      'تأكيد تحديث الماستر محلياً',
      `سيتم رفع الملف "${file.name}" وتثبيته على ESP32 Master ثم إعادة تشغيله تلقائياً.`,
      'رفع وتثبيت الآن',
      async () => {
        try {
          dom.localMasterProgWrap.hidden = false;
          dom.localMasterProgBar.style.width = '0%';
          dom.localMasterProgText.textContent = 'جارٍ الرفع 0%...';
          await api.uploadFirmware('/api/ota/local/master', file, true, 0, (pct) => {
            dom.localMasterProgBar.style.width = `${pct}%`;
            dom.localMasterProgText.textContent = `جارٍ الرفع ${pct}%...`;
          });
          dom.localMasterProgText.textContent = 'تم التثبيت! جارٍ إعادة تشغيل الماستر...';
          dom.localMasterFile.value = '';
          showToast('تم تحديث الماستر بنجاح — سيعيد التشغيل الآن', 'success');
          await syncOtaStatusNow();
        } catch (err) {
          dom.localMasterProgWrap.hidden = true;
          showToast(err.message, 'error');
        }
      }
    );
  }

  async function handleTriggerStagedSlaves() {
    const mask = Number(dom.localSlaveTarget.value) || 6;
    try {
      await api.triggerStagedSlaves(mask);
      showToast('تم إعادة إرسال أمر التحديث للسليفات', 'info');
      await syncOtaStatusNow();
    } catch (err) {
      showToast(err.message, 'error');
    }
  }

  // ==========================================================================
  // Sync Loop
  // ==========================================================================
  let lastRenderedNextCue = -2;
  let lastRenderedPlayback = '';

  async function syncStateNow(forceSettings = false) {
    try {
      const state = await api.getState();
      appState.connected = true;
      appState.serverState = state;
      appState.lastSyncPerfMs = performance.now();

      renderConnectionBadge();
      renderStage(state);
      renderPlaybackFrame();
      renderSettings(state, forceSettings);

      if (state.nextCueIdx !== lastRenderedNextCue || state.playback !== lastRenderedPlayback) {
        lastRenderedNextCue = state.nextCueIdx;
        lastRenderedPlayback = state.playback;
        renderCueList();
      }

      // Poll OTA status actively when OTA tab is visible or an OTA job is running
      const otaPanelOpen = !document.getElementById('panel-ota').hidden;
      const otaJobActive = Boolean(appState.otaStatus && appState.otaStatus.job && appState.otaStatus.job.active);
      if (otaPanelOpen || otaJobActive) {
        await syncOtaStatusNow(false);
      }
    } catch (_) {
      appState.connected = false;
      renderConnectionBadge();
    }
  }

  async function loadInitialCues() {
    try {
      const data = await api.getCues();
      appState.cues = sortCuesStable(data.cues || []);
      appState.cuesDirty = false;
      renderCueList();
    } catch (_) {
      showToast('تعذر تحميل جدول الأوامر من الجهاز', 'error');
    }
  }

  // ==========================================================================
  // Wire All Events & Boot
  // ==========================================================================
  function wireEvents() {
    // Connection badge tap -> show IP/mode info
    dom.connBadge.addEventListener('click', () => {
      showToast(IS_MOCK_MODE ? 'وضع المحاكاة المحلي (Mock Mode)' : 'متصل بالماستر: 192.168.4.1', 'info');
    });

    // Stage curtains & mini toggles
    dom.curtainCards.forEach((card) => {
      card.addEventListener('click', () => toggleSlot(Number(card.dataset.slot)));
    });
    dom.miniToggles.forEach((btn) => {
      btn.addEventListener('click', () => toggleSlot(Number(btn.dataset.slotToggle)));
    });

    dom.btnToggleAll.addEventListener('click', () => {
      appState.selectedMask = appState.selectedMask === 7 ? 0 : 7;
      updateSelectionUI();
    });
    dom.btnSheetAll.addEventListener('click', () => {
      appState.selectedMask = appState.selectedMask === 7 ? 0 : 7;
      updateSelectionUI();
    });
    dom.btnQuickOn.addEventListener('click', () => handleLiveKeyPress(3));
    dom.btnQuickOff.addEventListener('click', () => handleLiveKeyPress(2));
    dom.btnBlackout.addEventListener('click', async () => {
      try {
        await api.sendCmd(7, 2);
        await syncStateNow();
        showToast('تم إطفاء جميع الستائر (Blackout)', 'info');
      } catch (err) {
        showToast(`فشل إطفاء الكل: ${err.message}`, 'error');
      }
    });

    // Cue Bottom Sheet open/close + category tabs + backdrop fallback
    dom.btnOpenCueSheet.addEventListener('click', openNewCueSheet);
    dom.btnSheetClose.addEventListener('click', closeCueSheet);
    dom.cueSheetDialog.addEventListener('click', (e) => {
      if (e.target === dom.cueSheetDialog) closeCueSheet();
    });
    dom.cueCatBtns.forEach((btn) => {
      btn.addEventListener('click', () => activateCueCategory(btn.dataset.cueCat, true));
    });

    // OTA Cloud/Local segmented switch
    dom.otaModeBtns.forEach((btn) => {
      btn.addEventListener('click', () => {
        const mode = btn.dataset.otaMode;
        dom.otaModeBtns.forEach((b) => {
          const active = b.dataset.otaMode === mode;
          b.classList.toggle('is-active', active);
          b.setAttribute('aria-selected', String(active));
        });
        dom.otaPaneCloud.hidden = mode !== 'cloud';
        dom.otaPaneLocal.hidden = mode !== 'local';
      });
    });

    // Playback buttons
    dom.btnShowStart.addEventListener('click', async () => {
      try {
        if (appState.cuesDirty) {
          await saveCuesToDevice(true);
        }
        if (appState.serverState && appState.serverState.playback === 'PAUSED') {
          await api.resumeShow();
        } else {
          await api.startShow(0);
        }
        await syncStateNow();
      } catch (err) {
        showToast(`فشل التشغيل: ${err.message}`, 'error');
      }
    });

    dom.btnShowPause.addEventListener('click', async () => {
      try {
        await api.pauseShow();
        await syncStateNow();
      } catch (err) {
        showToast(`فشل الإيقاف المؤقت: ${err.message}`, 'error');
      }
    });

    dom.btnShowStop.addEventListener('click', async () => {
      try {
        await api.stopShow(dom.chkStopBlackout.checked);
        await syncStateNow();
      } catch (err) {
        showToast(`فشل الإيقاف: ${err.message}`, 'error');
      }
    });

    dom.btnSeekGo.addEventListener('click', () => {
      const m = Math.max(0, Math.min(99, parseInt(dom.seekMin.value, 10) || 0));
      const s = Math.max(0, Math.min(59, parseInt(dom.seekSec.value, 10) || 0));
      seekToCue((m * 60 + s) * 1000);
    });

    // Time nudge buttons
    document.querySelectorAll('.nudge-btn').forEach((btn) => {
      btn.addEventListener('click', () => {
        const delta = Number(btn.dataset.nudge) || 5;
        const m = parseInt(dom.cueMin.value, 10) || 0;
        const s = parseInt(dom.cueSec.value, 10) || 0;
        const total = Math.min(99 * 60 + 59, Math.max(0, m * 60 + s + delta));
        dom.cueMin.value = String(Math.floor(total / 60));
        dom.cueSec.value = String(total % 60);
      });
    });

    // Cue form & backup actions
    dom.btnCycleClear.addEventListener('click', () => {
      appState.cycleColors = [];
      renderCycleChips();
    });
    dom.cycleSlider.addEventListener('input', () => syncCycleSpeedUI(dom.cycleSlider.value));
    dom.cycleMsInput.addEventListener('change', () => syncCycleSpeedUI(dom.cycleMsInput.value));
    document.querySelectorAll('.cycle-preset-btn').forEach((btn) => {
      btn.addEventListener('click', () => syncCycleSpeedUI(btn.dataset.ms));
    });
    syncCycleSpeedUI(500);

    dom.cueForm.addEventListener('submit', handleCueFormSubmit);
    dom.btnCueCancel.addEventListener('click', () => {
      resetCueForm();
      closeCueSheet();
    });
    dom.btnSaveCues.addEventListener('click', () => saveCuesToDevice(false));
    dom.btnLoadTestShow.addEventListener('click', () => {
      if (dom.timelineMoreMenu) dom.timelineMoreMenu.open = false;
      loadTestShow();
    });
    dom.btnExportJson.addEventListener('click', () => {
      if (dom.timelineMoreMenu) dom.timelineMoreMenu.open = false;
      exportCuesJson();
    });
    dom.btnImportJson.addEventListener('click', () => {
      if (dom.timelineMoreMenu) dom.timelineMoreMenu.open = false;
      dom.importFileInput.click();
    });
    dom.importFileInput.addEventListener('change', (e) => {
      importCuesJson(e.target.files[0]);
      e.target.value = '';
    });

    // Native <dialog> confirmation (shared by Clear All & OTA actions)
    dom.btnClearCues.addEventListener('click', () => {
      if (dom.timelineMoreMenu) dom.timelineMoreMenu.open = false;
      if (appState.cues.length === 0) return;
      openConfirmDialog(
        'تأكيد المسح',
        'هل أنت متأكد من مسح جميع أوامر العرض المجدولة؟',
        'نعم، مسح الكل',
        () => {
          appState.cues = [];
          appState.cuesDirty = true;
          resetCueForm();
          renderCueList();
          showToast('تم مسح الجدول — اضغط «حفظ على الجهاز» لتأكيد المسح', 'info');
        }
      );
    });
    dom.confirmCancel.addEventListener('click', () => {
      appState.confirmCallback = null;
      dom.confirmDialog.close();
    });
    dom.confirmOk.addEventListener('click', () => {
      const cb = appState.confirmCallback;
      appState.confirmCallback = null;
      dom.confirmDialog.close();
      if (cb) cb();
    });

    // Settings
    initMappingAutoSwap();
    dom.settingsForm.addEventListener('submit', handleSaveSettings);

    // Dual-Mode OTA events
    dom.btnOtaRefresh.addEventListener('click', () => {
      appState.otaFormDirty = false;
      syncOtaStatusNow(true);
    });
    [dom.otaStaSsid, dom.otaStaPass, dom.otaManifestUrl].forEach((el) => {
      el.addEventListener('input', () => {
        appState.otaFormDirty = true;
      });
    });
    dom.btnToggleOtaPass.addEventListener('click', () => {
      const showing = dom.otaStaPass.type === 'text';
      dom.otaStaPass.type = showing ? 'password' : 'text';
      dom.btnToggleOtaPass.setAttribute('aria-pressed', String(!showing));
      dom.btnToggleOtaPass.textContent = showing ? 'إظهار' : 'إخفاء';
    });
    dom.btnOtaScanWifi.addEventListener('click', handleScanOtaWifi);
    dom.otaCloudConfigForm.addEventListener('submit', handleSaveOtaConfig);
    dom.btnOtaCloudCheck.addEventListener('click', handleCloudCheck);
    dom.otaVersionSelect.addEventListener('change', updateSelectedReleaseMeta);
    dom.btnCloudUpdateAll.addEventListener('click', () => requestCloudUpdate('all'));
    dom.btnCloudUpdateSlaves.addEventListener('click', () => requestCloudUpdate('slaves'));
    dom.btnCloudUpdateMaster.addEventListener('click', () => requestCloudUpdate('master'));
    dom.btnLocalSlaveUpload.addEventListener('click', handleLocalSlaveUpload);
    dom.btnLocalMasterUpload.addEventListener('click', handleLocalMasterUpload);
    dom.btnTriggerStaged.addEventListener('click', handleTriggerStagedSlaves);
    document.getElementById('tab-ota').addEventListener('click', () => syncOtaStatusNow(false));

    // Mock panel tools
    if (IS_MOCK_MODE) {
      dom.mockPanel.hidden = false;
      dom.btnMockToggle2.addEventListener('click', () => {
        mockBackend.toggleMockOnline(2);
        syncStateNow();
      });
      dom.btnMockToggle3.addEventListener('click', () => {
        mockBackend.toggleMockOnline(3);
        syncStateNow();
      });
      dom.btnMockResetDemo.addEventListener('click', async () => {
        mockBackend.resetDemo();
        await loadInitialCues();
        await syncStateNow();
        showToast('تمت استعادة العرض التجريبي', 'success');
      });
    }
  }

  function scheduleNextPoll() {
    const running = appState.serverState && appState.serverState.playback === 'RUNNING';
    const otaBusy = Boolean(appState.otaStatus && appState.otaStatus.job && appState.otaStatus.job.active);
    const delayMs = IS_MOCK_MODE ? 250 : ((running || otaBusy) ? 550 : 1200);
    appState.pollTimer = setTimeout(async () => {
      if (httpPendingCount === 0) {
        await syncStateNow(false);
      }
      scheduleNextPoll();
    }, delayMs);
  }

  async function init() {
    initTabs();
    buildLiveKeypad();
    buildCueKeyPicker();
    updateSelectionUI();
    wireEvents();
    renderConnectionBadge();

    await loadInitialCues();
    await syncStateNow(true);
    await syncOtaStatusNow(true);

    // Non-overlapping adaptive poll while smooth clock updates every 150ms
    scheduleNextPoll();
    setInterval(renderPlaybackFrame, 150);
  }

  init();
})();
