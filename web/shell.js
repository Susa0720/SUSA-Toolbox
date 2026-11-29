/* ============================================================
   Susa Toolbox — 外壳逻辑
   P1：页面栈（两层 [base, overlay?]）
   P2：工具清单来自 C++（tools\ + tool.json 校验）、长按拖动排序、order/颜色落盘
   ============================================================ */
(function () {
  'use strict';

  /* 浏览器里直接打开时（没有 QWebChannel）用的假数据 */
  var DEMO = [
    { id: 'demo-a', name: '工具A', desc: '占位工具，用来验证侧栏列表与卡片墙的同一份排序。', valid: true },
    { id: 'demo-b', name: '工具B', desc: '占位工具，用来验证工具页、返回落点与保活灯色。', valid: true }
  ];

  var TOOLS = [];          // 来自 shell.toolsJson()：{id,dir,name,desc,valid,error,color}
  var state = { base: 'home', overlay: null, toolId: null, first: true, returnTo: null, pendingTool: null, shownTool: null, entryTimer: 0, entryDeferred: false };
  var states = {};         // id -> 'ghost' | 'start' | 'run' | 'err'（P3 由真实进程推来）
  var closing = {};        // id -> true：已点关闭，等进程真正退出（退出链最长约 3s）
  var mem = {};            // id -> bytes（P4，C++ 每 2s 推一次，仅主页可见时）
  var UPDATE = null;       // P7：最近一次检查到的新版本 {tag,url,notes,assetUrl,assetSize,assetSha,ready,auto}
  var updOff = false;      // 本次会话里点 × 关掉了更新条
  var REPO_RELEASES = 'https://github.com/Susa0720/SUSA-Toolbox/releases';
  var warnOff = false;     // 本次开机已手动关掉内存提醒条
  var PENDING = [];        // 扫描发现、还没纳入顺序的工具（§7.1 通道①）
  var pendingOff = false;  // 本次运行已忽略新工具提醒（不落盘）
  var shell = null;
  var pages = Array.prototype.slice.call(document.querySelectorAll('.page'));
  var content = document.getElementById('content');
  var lockTimer = 0;
  var swapTimer = 0;
  var pendingTop = null;      // 正在入场的目标页；重复 render 不能把它的计时器一再推后
  var clickBlockedUntil = 0;

  /* ---------- 页面栈 ---------- */
  function pageEl(name) {
    return document.querySelector('.page[data-page="' + name + '"]');
  }

  function lock(ms) {
    content.classList.add('lock');
    clearTimeout(lockTimer);
    lockTimer = setTimeout(function () { content.classList.remove('lock'); }, ms);
  }

  // 先出后入，各占一半，合计 800ms（§6）
  var HALF = 400;

  function showPage(el) {
    if (!el) return;
    el.classList.add('on');
  }

  function hidePage(el) {
    if (!el) return;
    el.classList.remove('on');
  }

  // 400ms 后把目标页接回来（入场只此一处，别处不许再 add('on')）
  function armSwap(top) {
    swapTimer = setTimeout(function () {
      swapTimer = 0;
      pendingTop = null;
      var el = pageEl(top);
      if (el) el.classList.add('on');
      // 跨层进入时内容层同样是「挂上这一帧才写」：淡出那 400ms 里工具页上留的是旧内容，
      // 不提前把新标题/新占位写进去（虽然那时整页 opacity 0，但概念上不许抢先）。
      if (top === 'tool' && state.entryDeferred) {
        state.entryDeferred = false;
        paintToolPage();
      }
      // 工具页贴回台前的那一帧：通知 C++ 现在才能让工具视图露脸。
      // 两边各数一个 400ms 会因起点不同而错开（页头先到、内容后到），
      // 所以把「露脸」这个动作挂到这一帧上，页头与内容同帧起跑。
      if (top === 'tool' && window.shell && shell.shellSwapped) {
        shell.shellSwapped(state.pendingTool || state.toolId || '');
      }
      syncChrome();
    }, HALF);
  }

  // 内容层的淡入 / 淡出。用 Web Animations：不像内联 style + transition 那样残留样式。
  // fadeIn 前先把该元素上残留的动画（含 fadeOut 的 fill:forwards）全部 cancel，
  // 否则 forwards 会一直压着 opacity:0，淡入跑完又被打回 0。
  function fadeInShell(el) {
    if (!el || !el.animate) return;
    if (el.getAnimations) el.getAnimations().forEach(function (a) { a.cancel(); });
    el.animate([{ opacity: 0 }, { opacity: 1 }],
               { duration: HALF, easing: 'cubic-bezier(.2,.7,.3,1)' });
  }

  // 与整页摘挂同一节奏的前半段：先让旧内容淡出 400ms，再换内容淡入 400ms。
  // 返回动画句柄，交给调用方在换内容时 cancel。
  function fadeOutShell(el) {
    if (!el || !el.animate) return null;
    if (el.getAnimations) el.getAnimations().forEach(function (a) { a.cancel(); });
    return el.animate([{ opacity: 1 }, { opacity: 0 }],
                      { duration: HALF, easing: 'cubic-bezier(.2,.7,.3,1)', fill: 'forwards' });
  }

  // 落到某个工具页：标题、占位/故障内容、base 一次性落定，同帧写入，中间不许有定时器。
  // 正常工具走 onViewReady；坏工具与亮红灯的工具走这里（它们没有原生视图）。
  function enterToolPage(id) {
    state.pendingTool = null;
    state.base = 'tool';
    state.toolId = id;
    state.overlay = null;
    state.faultPic = 0;          // 故障页重新抽一张图
    state.holdLive = 0;          // 别再压占位：故障页要立刻见人
    // 同一个工具自己崩掉时 toolId 没变，按「换了工具」的判定会走成「直接换内容、没有过渡」。
    // 清掉记录，强制它也走 400 出 + 400 入。
    state.shownTool = null;
    render();
  }

  // 工具页的内容层：标题 + 占位/故障内容。只写 DOM，不碰动画。
  function paintToolPage() {
    var t = toolById(state.toolId);
    var name = t ? t.name : '工具';
    // 标题与内容在同一个函数里写，天然同帧；不许再有定时器插在两者之间
    // （以前靠 titleHold 延 400ms 躲「标题抢在内容前跳」，那个定时器从状态回报算起，
    //  与内容层的时钟起点不同，反而把两者拆开）。
    document.getElementById('toolTitle').textContent = name;
    var s = states[state.toolId] || 'ghost';
    var ph = document.getElementById('toolPh');
    var offline = (t && t.valid === false);        // 加载就坏
    var crashed = (s === 'err');                    // 跑起来又异常退出
    if (offline || crashed) {
      // 坏工具 / 闪退都走同一张故障页：标题、随机图、说明 + 故障信息原文
      if (!state.faultPic) state.faultPic = 1 + Math.floor(Math.random() * 3);
      ph.innerHTML = '<div class="ph-fault"><div class="ph-neon"><div class="ph-title" data-t="喜报！工具故障！">喜报！工具故障！</div></div>' +
        '<img class="ph-pic" src="fault/fault-0' + state.faultPic + '.png" alt="">' +
        '<div class="ph-sub">♡该找维修工具的工具维修工具了♡</div>' +
        '故障信息：<span class="ph-err"></span></div>';
      ph.querySelector('.ph-err').textContent =
        offline ? (t.error || '未知错误') : '异常退出，可能闪退';
    } else {
      // 启动中不写字：运行栏卡片的状态灯已经在说"启动中"，工具页里再说一遍是重复信息
      ph.textContent = (s === 'start' || s === 'stopping') ? '' : '工具没有在运行';
    }
    // 工具正常运转（run）时，这块占位/故障层整个撤掉，既不显示也不参与淡入淡出。
    // 留着它只是为了让「启动中垫底」和「故障页」有地方落脚。
    ph.style.display = (s === 'run') ? 'none' : '';
    return ph;
  }

  // 工具页落页的那一拍。三条通道的起跑点就三处，别处不许再发：
  //   ① 整页摘挂 —— render 的通用分支（armSwap 400ms 后加 .on）
  //   ② 页头 + 占位/故障 —— 这里
  //   ③ 原生视图 —— 由这里（页内换工具）或 armSwap（跨层）发出的回执决定
  // 与通道 ① 同一节奏：页已在台前时，旧内容先淡出 400ms，到点再换内容淡入 400ms；
  // 视图在回执那一帧才开始淡入，正好落在 400–800ms 这段。
  function playToolEntry() {
    // 页内换工具时 state.toolId 还是旧工具、新工具挂在 pendingTool 上：
    // 前半段要淡出的是旧内容，到点才落页换成新工具。
    var target = state.pendingTool || state.toolId;
    var changed = (state.shownTool !== target);
    var tpEl = pageEl('tool');
    var inFront = !!(tpEl && tpEl.classList.contains('on'));
    if (!changed) { paintToolPage(); return; }     // 同一个工具的状态刷新：只改内容，不动画
    state.shownTool = target;
    if (!inFront) {                                // 跨层进入：整页负责，内容层不单独动
      // 内容也不立刻写：留到 armSwap 把工具页挂回台前那一帧（旧页淡出期间仍显示旧内容）
      state.entryDeferred = true;
      return;
    }
    state.entryDeferred = false;
    var head = tpEl.querySelector('.page-head');
    var ph = document.getElementById('toolPh');
    // 目标工具正常运转时它没有这层内容，就不该让它参与这两段动画
    // （以前视图淡出的同时占位层还在淡入，两层半透明叠在一起就是用户看到的闪屏）
    var needPh = (states[target] || 'ghost') !== 'run';
    var out1 = fadeOutShell(head);
    var out2 = needPh ? fadeOutShell(ph) : null;
    if (state.entryTimer) clearTimeout(state.entryTimer);
    state.entryTimer = setTimeout(function () {
      state.entryTimer = 0;
      if (out1) out1.cancel();
      if (out2) out2.cancel();
      // 到点这一刻才算正式落页（等价于 onViewReady，只是由内容层的时钟触发）
      if (state.pendingTool) {
        state.pendingTool = null;
        state.base = 'tool';
        state.toolId = target;
        state.overlay = null;
        state.holdLive = 0;
      }
      var now = pageEl('tool');
      paintToolPage();
      fadeInShell(now ? now.querySelector('.page-head') : null);
      if ((states[target] || 'ghost') !== 'run') fadeInShell(document.getElementById('toolPh'));
      // 到点发回执：原生视图从这一帧起 show + 淡入（通道 ③ 落在 400–800ms）。
      if (window.shell && shell.shellSwapped) shell.shellSwapped(target || '');
    }, HALF);
  }

  function render() {
    // 首帧直接落定，别让启动时也走一遍 800ms（会先白一下）
    if (state.first) {
      state.first = false;
      var firstPage = pageEl(state.overlay || state.base);
      pages.forEach(function (el) { el.classList.remove('on'); });
      if (firstPage) firstPage.classList.add('on');
      syncChrome();
      return;
    }
    var keep = [];
    if (state.base) keep.push(state.base);
    if (state.overlay) keep.push(state.overlay);

    // 离开工具页：原生视图是透明的，底下那片 shell 工具页一旦恢复占位文字，
    // 就会隔着透明视图显形、再随页面淡出——看起来就是「闪一下文字」。
    // 所以出页这 500ms 里继续压住占位文字，等帘子把宿主盖住再放开。
    var wasTool = !!document.querySelector('.page[data-page="tool"].on');
    // 要看"这一帧之后工具页还在不在台前"，而不是"工具页还在不在栈里"：
    // 从工具页点「全部应用」时工具页仍是 base，但原生视图已经被收起，同样要走交叉淡出。
    var leavingTool = (wasTool && keep[keep.length - 1] !== 'tool');
    if (leavingTool) {
      state.holdLive = Date.now() + 500;
      state.shownTool = null;        // 离开工具页：下次进来重新落一次（重播淡入）
      state.entryDeferred = false;   // 跨层进入若没走到 armSwap，别把待写标记留到下一次
      setTimeout(syncChrome, 520);   // 到点把 live 还回去，免得下次进工具页也不显示占位文字
    }

    // 工具页里换工具：页是同一个元素，靠 pulse 强制它先出后入
    if (state.pulse) { state.pulse = false; pages.forEach(function (el) { el.classList.remove('on'); }); }

    var top = keep[keep.length - 1];

    // 已经稳稳停在目标页上：什么都不用做。
    // 少了这条，切换期间/之后任何一次状态回报触发的 render()（工具报 start→run、内存刷新、
    // syncChrome 回灌……）都会把整段「摘 400 + 挂 400」重播一遍——页头先淡出再淡入，
    // 用户看到的就是「工具名先出现、闪一下、才真正淡入」。
    // 判据只看目标页是否已带 .on 且没有切页计时器在跑（pendingTop 在 armSwap 到点后就被清空，
    // 单靠它挡不住切换完成后的重入）。
    var parked = pageEl(top);
    if (parked && !swapTimer && parked.classList.contains('on')) {
        pendingTop = null;
        syncChrome();
        return;
    }

    // 正在切往同一个目标：不要再重排一次。
    // 一次切换期间 syncChrome/状态回报会反复调 render()，每次都 clearTimeout 重开计时器，
    // 就会把入场无限推后——实测表现为"页永远不出现、内容区全空"。
    // 注意：这里**不能**先 clearTimeout 再早退，那样计时器被清掉、又不再重排，
    // 目标页就永远等不到 .on —— 现象是工具内容出来了、外壳的工具页却一直黑着
    // （顶部的返回按钮和工具名整条不见）。
    if (pendingTop === top && top) {
      if (!swapTimer) armSwap(top);      // 计时器被清过就补一次
      lock(HALF * 2);
      syncChrome();
      return;
    }

    clearTimeout(swapTimer);

    // 工具页：跨层切换跟外壳原来那套「先摘后挂」两段走，由 C++ 的 revealView 让工具视图
    // 在第二段（400ms 处）一起淡入，两边各 400ms 对齐。这里不特殊处理，走下面的通用流程。

    // 一、不管去哪儿，先把眼前这一层淡出（0 → 400ms）。
    // 不变量：任何时刻最多只有一层内容可见。两页同时可见就必然双重曝光或时长不齐，
    // 所以这里无差别摘掉所有页（含底页），过渡中途由 .stage 的面板色承接。
    pages.forEach(function (el) { el.classList.remove('on'); });

    // 二、400ms 后只把唯一的目标页接回来（400 → 800ms）。
    pendingTop = top;
    armSwap(top);

    lock(HALF * 2);
    syncChrome();
  }

  /* ---------- 清单 ---------- */
  function toolById(id) {
    return TOOLS.filter(function (x) { return x.id === id; })[0];
  }

  function lampOf(t) {
    if (t.valid === false) return 'err';
    return states[t.id] || 'ghost';
  }

  function setStates(json) {
    try {
      var o = JSON.parse(json || '{}');
      if (o && typeof o === 'object') {
        var prev = states;
        states = o;
        notifyFaults(prev, o);
      }
    } catch (e) { /* 保持原状态 */ }
    renderSidebar();
    renderGrid();
    syncChrome();
  }

  /* ---------- 工具故障提示：红灯笼或闪退都要"吱一声" ---------- */
  var faultBuf = [], faultTimer = 0, faultSeen = {};

  function toolName(id) {
    var t = toolById(id);
    return (t && (t.name || t.id)) || id;
  }

  function pushFault(name, reason) {
    faultBuf.push({ name: name, reason: reason });
    clearTimeout(faultTimer);
    faultTimer = setTimeout(flushFaults, 600);     // 600ms 内的合并成一条，避免刷屏
  }

  function flushFaults() {
    if (!faultBuf.length) return;
    var list = faultBuf;
    faultBuf = [];
    var msg;
    if (list.length === 1) {
      msg = '工具故障：' + list[0].name + '（' + list[0].reason + '）';
    } else {
      var names = list.map(function (f) { return f.name; });
      if (names.join('、').length > 36) names = names.slice(0, 5);
      msg = list.length + ' 个工具出现故障：' + names.join('、');
    }
    toast(msg);
  }

  // 闪退不弹提示：工具页那张故障页已经把「异常退出，可能闪退」写在正中间了，
  // 顶上再来一条 toast 是同一句话说两遍。这里只登记，供再次运行时清账用。
  function notifyFaults(prev, next) {
    Object.keys(next || {}).forEach(function (id) {
      if (next[id] !== 'err') return;
      if (prev && prev[id] === 'err') return;
      faultSeen[id] = true;
    });
  }

  // 工具本身加载不出来（tool.json 坏了、缺入口）也算红灯，报一次原因
  function notifyInvalidTools() {
    TOOLS.forEach(function (t) {
      if (t.valid !== false || faultSeen[t.id]) return;
      faultSeen[t.id] = true;
      pushFault(t.name || t.id, t.error || '无法加载');
    });
  }


  function loadStates() {
    if (!shell || typeof shell.toolStatesJson !== 'function') return;
    shell.toolStatesJson(function (json) { setStates(json); });
  }

  function setTools(json) {
    try {
      var arr = JSON.parse(json || '[]');
      if (Object.prototype.toString.call(arr) === '[object Array]') TOOLS = arr;
    } catch (e) { /* 保持原清单 */ }
    renderSidebar();
    renderGrid();
    syncChrome();
    notifyInvalidTools();
  }

  function loadTools() {
    if (!shell || typeof shell.toolsJson !== 'function') {
      TOOLS = DEMO;
      renderSidebar();
      renderGrid();
      loadStates();
      return;
    }
    shell.toolsJson(function (json) { setTools(json); loadStates(); });
  }

  /* 卡片/按钮底色：锚色塞进 --c，CSS 用 color-mix 按主题算亮度（P5） */
  // 底色明暗决定字色：亮底走深字、暗底走白字（阈值 0.25 相对亮度）
  function toneOf(hex) {
    var c = String(hex).replace('#', '');
    if (c.length === 3) c = c[0] + c[0] + c[1] + c[1] + c[2] + c[2];
    if (c.length < 6) return 'dark';
    function ch(i) {
      var v = parseInt(c.substr(i, 2), 16) / 255;
      return v <= 0.04045 ? v / 12.92 : Math.pow((v + 0.055) / 1.055, 2.4);
    }
    var L = 0.2126 * ch(0) + 0.7152 * ch(2) + 0.0722 * ch(4);
    return L > 0.25 ? 'light' : 'dark';
  }

  /* 浅底卡上的字色：把卡底色压到 20% 亮度当"墨色"——
     同色相，视觉上不会像纯黑那样贴在彩底上；对比度仍有 5.5–7:1。 */
  function inkOf(hex) {
    var c = String(hex).replace('#', '');
    if (c.length === 3) c = c[0] + c[0] + c[1] + c[1] + c[2] + c[2];
    if (c.length < 6) return '22,22,26';
    var r = Math.round(parseInt(c.substr(0, 2), 16) * 0.20);
    var g = Math.round(parseInt(c.substr(2, 2), 16) * 0.20);
    var b = Math.round(parseInt(c.substr(4, 2), 16) * 0.20);
    return r + ',' + g + ',' + b;
  }

  function applyColor(el, hex) {
    if (!hex) {
      el.classList.remove('has-c');
      el.style.removeProperty('--c');
      el.style.removeProperty('--ink');
      el.removeAttribute('data-tone');
      return;
    }
    el.classList.add('has-c');
    el.style.setProperty('--c', hex);
    el.style.setProperty('--ink', inkOf(hex));
    el.dataset.tone = toneOf(hex);
  }

  function paint(el, t) {
    // 坏工具保持原样（灰底红字），不上色
    if (t.color && t.valid !== false) applyColor(el, t.color);
  }

  function renderSidebar() {
    var list = document.getElementById('toolList');

    // 记下旧位置，重建后 FLIP 抹平位移：拖动排序落位时是"滑过去"而不是跳
    var prev = {};
    Array.prototype.forEach.call(list.querySelectorAll('.tool'), function (el) {
      prev[el.dataset.id] = el.getBoundingClientRect().top;
    });

    list.innerHTML = '';
    TOOLS.forEach(function (t) {
      var b = document.createElement('button');
      b.className = 'tool' + (t.valid === false ? ' invalid' : '');
      b.dataset.id = t.id;
      b.dataset.lamp = lampOf(t);
      b.innerHTML = '<span class="lamp"></span><img class="t-ico" alt=""><span class="t-name"></span>';
      b.querySelector('.t-ico').src = t.icon || 'tool-default.png';
      b.querySelector('.t-name').textContent = t.name || t.id || '未命名';
      paint(b, t);
      b.addEventListener('click', function () {
        if (Date.now() < clickBlockedUntil) return;   // 拖动落定后 200ms 内不当作点击
        openTool(t.id);                               // 损坏工具也进页，页里显示故障信息
      });
      list.appendChild(b);
    });

    var movedS = [];
    Array.prototype.forEach.call(list.querySelectorAll('.tool'), function (el) {
      var old = prev[el.dataset.id];
      if (old == null) return;
      var dy = old - el.getBoundingClientRect().top;
      if (!dy) return;
      el.style.transition = 'none';
      el.style.transform = 'translateY(' + dy + 'px)';
      movedS.push(el);
    });
    if (movedS.length) {
      requestAnimationFrame(function () {
        movedS.forEach(function (el) {
          el.style.transition = '';
          el.style.transform = '';
        });
      });
    }

    bindSort(list);
    syncChrome();
  }

  function renderGrid() {
    var grid = document.getElementById('appGrid');

    // FLIP：重建前记下每张卡的位置，重建后抹平位移。
    // 网格是二维的，dx/dy 都要算；不这么做的话删掉一张卡，后面所有卡会瞬移（看起来就是"闪"）。
    var prev = {};
    Array.prototype.forEach.call(grid.querySelectorAll('.card[data-id]'), function (el) {
      var r = el.getBoundingClientRect();
      prev[el.dataset.id] = { x: r.left, y: r.top };
    });

    grid.innerHTML = '';
    TOOLS.forEach(function (t) {
      var b = document.createElement('button');
      b.className = 'card' + (t.valid === false ? ' invalid' : '');
      b.dataset.id = t.id;
      b.dataset.lamp = lampOf(t);
      b.innerHTML = '<div class="c-bg"></div><div class="c-name"></div><div class="c-desc"></div><div class="c-dot"></div>';
      b.querySelector('.c-bg').style.backgroundImage = 'url("' + (t.icon || 'tool-default.png') + '")';
      b.querySelector('.c-name').textContent = t.name || t.id || '未命名';
      b.querySelector('.c-desc').textContent = (t.valid === false)
        ? '无法加载：' + (t.error || '未知原因')
        : (t.desc || '');
      paint(b, t);

      // ⋯：悬停/聚焦才显形。卡片本身是 button，这里只能用 div[role=button]
      var more = document.createElement('div');
      more.className = 'c-more';
      more.setAttribute('role', 'button');
      more.setAttribute('tabindex', '0');
      more.title = '更多';
      more.textContent = '⋯';
      more.addEventListener('click', function (e) {
        e.stopPropagation();
        e.preventDefault();
        openCardMenu(more, t);
      });
      b.appendChild(more);

      b.addEventListener('click', function () {
        openTool(t.id);                               // 损坏工具也进页，页里显示故障信息
      });
      grid.appendChild(b);
    });

    var imp = document.createElement('button');
    imp.className = 'card import';
    imp.innerHTML = '<div><div class="plus">＋</div><div class="hint">导入工具</div></div>';
    imp.addEventListener('click', function () { openImportMenu(imp); });
    grid.appendChild(imp);
    bindGridSort();

    // 老卡：反向位移再放开，滑到新格；新卡（旧表里没有）：淡入。
    // 必须先摆好位移、下一帧再放开——同一帧里改两次浏览器会合并，过渡不触发。
    var moved = [];
    Array.prototype.forEach.call(grid.querySelectorAll('.card[data-id]'), function (el) {
      var old = prev[el.dataset.id];
      if (!old) { el.classList.add('card-in'); return; }
      var box = el.getBoundingClientRect();
      var dx = old.x - box.left, dy = old.y - box.top;
      if (!dx && !dy) return;
      el.style.transition = 'none';
      el.style.transform = 'translate(' + dx + 'px,' + dy + 'px)';
      moved.push(el);
    });
    if (moved.length) {
      requestAnimationFrame(function () {
        moved.forEach(function (el) {
          el.style.transition = '';
          el.style.transform = '';
        });
      });
    }

    var empty = document.getElementById('gridEmpty');
    if (empty) empty.style.display = TOOLS.length ? 'none' : '';
  }

  var runTimer = 0;

  // 卡片建好之后只改文字/灯，不重建（重建会闪，也会吃掉 hover）
  function makeRunCard(id) {
    var t = toolById(id) || { name: id };
    var c = document.createElement('button');
    c.className = 'run-card rc-in';
    c.dataset.id = id;
    c.innerHTML = '<div class="r-bg"></div><div class="r-name"></div><div class="r-mem"></div>'
      + '<div class="r-dot"></div><div class="r-close" title="关闭">'
      + '<svg viewBox="0 0 24 24" width="10" height="10" fill="none" stroke="currentColor"'
      + ' stroke-width="2" stroke-linecap="round"><path d="M6 6l12 12M18 6L6 18"/></svg></div>';
    c.querySelector('.r-name').textContent = t.name;
    c.querySelector('.r-bg').style.backgroundImage =
      'url("' + (t.icon || 'tool-default.png') + '")';
    paint(c, t);
    c.addEventListener('click', function () { openTool(id); });
    c.querySelector('.r-close').addEventListener('click', function (e) {
      e.stopPropagation();
      if (closing[id]) return;
      // 退出链最长 3s，先给视觉反馈，别让人以为没点上
      closing[id] = true;
      var memEl = c.querySelector('.r-mem');
      if (memEl) memEl.textContent = '正在关闭…';
      c.classList.add('closing');
      if (shell && typeof shell.stopTool === 'function') shell.stopTool(id);
    });
    setTimeout(function () { c.classList.remove('rc-in'); }, 220);
    return c;
  }

  function paintRunCard(c, id) {
    var s = states[id];
    var isClosing = !!closing[id];
    c.querySelector('.r-mem').textContent =
      isClosing ? '正在关闭…' : (s === 'start' ? '启动中…' : fmtMem(mem[id]));
    c.classList.toggle('closing', isClosing);
    c.querySelector('.r-dot').dataset.s = s;
  }

  // 顺序变化用位移（FLIP）：先记住旧位置，改完 DOM 再反算位移抹平。
  // 必须在任何 DOM 改动之前 capture —— 退场卡一旦脱离文档流，浏览器已经把后面的卡挪好了。
  function captureRun(box) {
    var cards = Array.prototype.slice.call(box.querySelectorAll('.run-card'));
    return {
      cards: cards,
      lefts: cards.map(function (c) { return c.getBoundingClientRect().left; })
    };
  }

  function playRun(snap, mutate) {
    if (mutate) mutate();
    snap.cards.forEach(function (c, i) {
      if (!c.parentNode) return;                                    // 已经被移出
      if (c.classList.contains('rc-in') || c.classList.contains('rc-out')) return;
      var dx = snap.lefts[i] - c.getBoundingClientRect().left;
      if (!dx) return;
      c.style.transition = 'none';
      c.style.transform = 'translateX(' + dx + 'px)';
      void c.offsetWidth;
      c.style.transition = '';
      c.style.transform = '';
    });
  }

  function renderRunArea() {
    var area = document.querySelector('.run-area');
    var empty = area.querySelector('.run-empty');
    var box = document.getElementById('runCards');
    var ids = runningIds();

    // 先记下旧位置（任何改动之前），退场卡脱离布局时才不会让别的卡白跳
    var snap = captureRun(box);

    // 一、要走的卡当场脱离布局（冻结原位淡出），其余卡片立刻能补位
    var leaving = false;
    Array.prototype.forEach.call(box.querySelectorAll('.run-card'), function (c) {
      if (ids.indexOf(c.dataset.id) === -1 && !c.classList.contains('rc-out')) {
        var r = c.getBoundingClientRect(), br = box.getBoundingClientRect();
        c.style.left = (r.left - br.left) + 'px';
        c.style.top = (r.top - br.top) + 'px';
        c.style.width = r.width + 'px';
        c.classList.add('rc-out');
        leaving = true;
        setTimeout(function () { if (c.parentNode) c.parentNode.removeChild(c); }, 240);
      }
    });

    clearTimeout(runTimer);

    // 二、没有工具在跑：退场卡出完，再让空态文字淡入
    if (!ids.length) {
      empty.classList.remove('rc-in');
      runTimer = setTimeout(function () {
        if (runningIds().length) return;
        area.classList.remove('has-tools');
        empty.style.display = '';
        void empty.offsetWidth;
        empty.classList.add('rc-in');
      }, leaving ? 180 : 0);
      return;
    }

    area.classList.add('has-tools');
    empty.classList.remove('rc-in');
    empty.style.display = 'none';

    // 三、已有的卡立刻滑到新位置（FLIP），不等退场卡
    playRun(snap, function () {
      ids.forEach(function (id) {
        var c = box.querySelector('.run-card[data-id="' + id + '"]');
        if (c) box.appendChild(c);
      });
    });

    // 四、新卡等退场卡让开视野再入场，并做最终定序
    runTimer = setTimeout(function () {
      playRun(captureRun(box), function () {
        ids.forEach(function (id) {
          var c = box.querySelector('.run-card[data-id="' + id + '"]');
          if (!c) c = makeRunCard(id);
          box.appendChild(c);
        });
      });
      ids.forEach(function (id) {
        var c = box.querySelector('.run-card[data-id="' + id + '"]');
        if (c) paintRunCard(c, id);
      });
    }, leaving ? 180 : 0);
  }

  /* ---------- 内存与提醒条（P4） ---------- */
  function fmtMem(bytes) {
    if (!bytes) return '后台运行';
    var mb = bytes / 1048576;
    return (mb >= 100 ? Math.round(mb) : mb.toFixed(1)) + ' MB';
  }

  function runningIds() {
    return TOOLS.filter(function (t) {
      var s = states[t.id];
      // stopping 也算在跑：卡片留到进程真的退干净，别让它提前消失再"重开"一次
      return s === 'start' || s === 'run' || s === 'stopping';
    }).map(function (t) { return t.id; });
  }

  // 只改文字，不重建卡片（重建会闪、也会吃掉 hover 状态）
  function paintMemory() {
    Array.prototype.forEach.call(document.querySelectorAll('.run-card'), function (c) {
      if (c.classList.contains('closing')) return;
      var mem_el = c.querySelector('.r-mem');
      if (!mem_el) return;
      var s = states[c.dataset.id];
      mem_el.textContent = (s === 'start') ? '启动中…' : (s === 'stopping' ? '正在关闭…' : fmtMem(mem[c.dataset.id]));
    });
  }

  // 提醒条只有一条槽，按 §9.3 排队：
  // ①发现新版本（P7）②发现 N 个新工具（P5）③后台工具 >3 建议减量
  function renderWarn() {
    var uBar = document.getElementById('warnUpdate');
    var uTxt = document.getElementById('warnUpdTxt');
    var uAct = document.getElementById('warnUpdAct');
    if (uBar && uTxt) {
      // 忽略过的版本不再提醒（SET.ignoredVersion 落盘，重启也算数）
      var showU = !!UPDATE && UPDATE.tag !== (SET.ignoredVersion || '') && !updOff;
      uBar.classList.toggle('on', showU);
      if (uAct) {
        uAct.hidden = !showU || !!UPDATE && UPDATE.downloading && !UPDATE.ready;
        if (showU) {
          uAct.textContent = UPDATE.ready ? '立即重启' : (UPDATE.downloading ? '下载中' : '下载');
          uAct.disabled = !!UPDATE.downloading && !UPDATE.ready;
        }
      }
      if (showU) {
        if (UPDATE.ready) {
          uTxt.textContent = '新版本 ' + UPDATE.tag + ' 已就绪，重启即装上';
        } else if (UPDATE.downloading) {
          var pct = UPDATE.total > 0
            ? Math.round(UPDATE.got * 100 / UPDATE.total)
            : 0;
          uTxt.textContent = '正在下载新版本 ' + UPDATE.tag + ' … ' + pct + '%';
        } else {
          uTxt.textContent = '发现新版本 ' + UPDATE.tag;
        }
      }
    }

    var pBar = document.getElementById('warnPending');
    var pTxt = document.getElementById('warnPendTxt');
    var pAct = document.getElementById('warnAct');
    if (pBar && pTxt) {
      var showP = PENDING.length > 0 && !pendingOff;
      pBar.classList.toggle('on', showP);
      if (pAct) pAct.hidden = !showP;
      if (showP) pTxt.textContent = pendingText();
    }

    var mBar = document.getElementById('warnMem');
    var mTxt = document.getElementById('warnMemTxt');
    if (mBar && mTxt) {
      var ids = runningIds();
      var showM = ids.length > 3 && !warnOff;
      mBar.classList.toggle('on', showM);
      if (showM) {
        var total = 0;
        ids.forEach(function (id) { total += (mem[id] || 0); });
        mTxt.textContent = '⚠ 为避免内存占用过高，建议后台工具数量≤3（当前运行：'
          + ids.length + '　占用：约 ' + Math.round(total / 1048576) + ' MB）';
      }
    }
  }

  // ---- 设置页「检查最新版本」那一行 --------------------------------------
  // UPDATE 管「有新版本 / 下载中 / 已就绪」，LAST_CHECK 管「刚查过、没有新版」。
  // 两者都不依赖提醒条：用户把主页的下载提示关掉，这一行照样报状态。
  var LAST_CHECK = null;
  var chkBusy = false;      // 正在向 GitHub 查询

  function fmtMB(bytes) {
    if (!bytes) return '0.0';
    return (bytes / 1048576).toFixed(1);
  }

  function updPhase() {
    if (!UPDATE) {
      if (LAST_CHECK && LAST_CHECK.ok && !LAST_CHECK.hasUpdate) return 'latest';
      return 'idle';
    }
    if (UPDATE.downloading) return 'downloading';
    if (UPDATE.ready) return 'ready';
    if (UPDATE.error) return 'error';
    return 'found';
  }

  function renderUpdateRow() {
    var btn = document.getElementById('btnCheckUpdate');
    var box = document.getElementById('updState');
    var txt = document.getElementById('updStateTxt');
    var meta = document.getElementById('updStateMeta');
    if (!btn || !box || !txt) return;

    var busy = runningIds().length > 0;
    var ph = chkBusy ? 'checking' : updPhase();
    var tag = (UPDATE && UPDATE.tag) || (LAST_CHECK && LAST_CHECK.latest) || '';
    tag = String(tag).replace(/^v/i, '');
    var v = tag ? '<span class="u-ver">v' + tag + '</span>' : '';
    var body = '', more = '', cls = '', dis = false, label = '检查更新';

    if (ph === 'checking') {
      label = '检查中'; dis = true;
    } else if (ph === 'latest') {
      cls = 'plain';
      body = '已是最新 ' + v;
    } else if (ph === 'found') {
      label = '更新';
      body = '新版本 ' + v;
    } else if (ph === 'downloading') {
      label = '更新';
      dis = true;
      var tot = UPDATE.total || UPDATE.assetSize || 0;
      body = '下载中 <span class="u-num">' + fmtMB(UPDATE.got) + ' / '
           + (tot ? fmtMB(tot) + ' MB' : '—') + '</span>';
      if (UPDATE.spd > 0) {
        more = '<span class="u-num">' + (UPDATE.spd / 1048576).toFixed(1) + ' MB/s</span>';
      }
    } else if (ph === 'ready') {
      label = '重启安装';
      dis = busy;
      body = v + ' 下载完成，待安装';
      // 括号只在「自动安装开着、但工具有在跑」时出现
      if (busy && SET.autoInstall) more = '<span class="u-hint">（工具全关后自动装）</span>';
    } else if (ph === 'error') {
      label = '更新';
      cls = 'bad';
      body = '下载失败，点「更新」重试';
    }

    btn.textContent = label;
    btn.disabled = dis;
    if (!body) {
      box.hidden = true;
      return;
    }
    box.hidden = false;
    box.className = 'upd-state' + (cls ? ' ' + cls : '');
    txt.innerHTML = body;
    meta.innerHTML = more;
  }

  // 自动安装挂起：等最后一个工具停掉再装
  function maybeAutoInstall() {
    if (!UPDATE || !UPDATE.waiting) return;
    if (runningIds().length > 0) return;
    UPDATE.waiting = false;
    renderUpdateRow();
    if (shell && typeof shell.installUpdate === 'function') shell.installUpdate();
  }

  // 检查结果统一入库：有新版就摆上提醒条，没有就清掉
  function applyCheck(r) {
    if (!r || !r.ok) {
      LAST_CHECK = { ok: false, hasUpdate: false, latest: '' };
      renderUpdateRow();
      return;
    }
    if (r.hasUpdate) {
      var same = UPDATE && UPDATE.tag === r.latest;
      UPDATE = {
        tag: r.latest, url: r.url, notes: r.notes,
        assetName: r.assetName, assetUrl: r.assetUrl,
        assetSize: r.assetSize, assetSha: r.assetSha,
        ready: same ? !!UPDATE.ready : false,
        waiting: same ? !!UPDATE.waiting : false,
        error: false
      };
      updOff = false;
      LAST_CHECK = { ok: true, hasUpdate: true, latest: r.latest || '' };
    } else {
      UPDATE = null;
      LAST_CHECK = { ok: true, hasUpdate: false, latest: r.current || '' };
    }
    renderWarn();
    renderUpdateRow();
  }

  // 下载更新包：C++ 起系统 curl 下到 updates\<版本>\，进度按文件大小轮询回来
  function startDownload() {
    if (!shell || !UPDATE || UPDATE.downloading || UPDATE.ready) return;
    if (typeof shell.downloadUpdate !== 'function' || !UPDATE.assetUrl) return;
    UPDATE.downloading = true;
    UPDATE.error = false;
    UPDATE.waiting = false;
    UPDATE.got = 0;
    UPDATE.total = UPDATE.assetSize || 0;
    UPDATE.spd = 0;
    UPDATE._lastGot = 0;
    UPDATE._lastMs = 0;
    renderWarn();
    renderUpdateRow();
    shell.downloadUpdate(UPDATE.tag, UPDATE.assetUrl, UPDATE.assetSha || '');
  }

  function onUpdateEvent(json) {
    var e = {};
    try { e = JSON.parse(json) || {}; } catch (x) { return; }
    if (e.phase === 'progress') {
      if (!UPDATE) return;
      UPDATE.downloading = true;
      var now = Date.now();
      if (UPDATE._lastMs && e.got > UPDATE._lastGot) {
        var bps = (e.got - UPDATE._lastGot) * 1000 / Math.max(1, now - UPDATE._lastMs);
        UPDATE.spd = UPDATE.spd ? (UPDATE.spd * 2 + bps) / 3 : bps;   // 三次滑动平均，别让数字乱跳
      }
      UPDATE.got = e.got || 0;
      UPDATE.total = e.total || UPDATE.assetSize || 0;
      UPDATE._lastGot = UPDATE.got;
      UPDATE._lastMs = now;
      renderWarn();
      renderUpdateRow();
    } else if (e.phase === 'ready') {
      if (!UPDATE) return;
      UPDATE.downloading = false;
      UPDATE.ready = true;
      UPDATE.error = false;
      UPDATE.path = e.path || '';
      renderWarn();
      toast('新版本 ' + UPDATE.tag + ' 下载完成，待安装');
      if (SET.autoInstall && typeof shell.installUpdate === 'function') {
        if (runningIds().length === 0) shell.installUpdate();
        else UPDATE.waiting = true;      // 工具还在跑，等它们停
      }
      renderUpdateRow();
    } else if (e.phase === 'error') {
      // 失败了就把状态退回"可下载"，别让用户卡在"立即重启"上
      if (UPDATE) {
        UPDATE.downloading = false;
        UPDATE.ready = false;
        UPDATE.error = true;
        UPDATE.waiting = false;
        UPDATE.got = 0;
        UPDATE.spd = 0;
        UPDATE._lastMs = 0;
        renderWarn();
        renderUpdateRow();
      }
      toast(e.error || '下载失败');
    } else if (e.phase === 'busy') {
      if (UPDATE) { UPDATE.downloading = true; renderWarn(); renderUpdateRow(); }
    } else if (e.phase === 'installing') {
      toast('正在安装 ' + (e.tag || '') + '，马上重启…');
    }
  }

  // 启动时静默查一次（checkOnStart）；失败不打扰，用户可在设置页手动点
  function autoCheckUpdate() {
    if (!shell || typeof shell.settingsJson !== 'function'
        || typeof shell.checkUpdate !== 'function') return;
    shell.settingsJson(function (json) {
      var o = {};
      try { o = JSON.parse(json) || {}; } catch (e) { return; }
      SET = o.settings || SET;
      if (!SET.checkOnStart) return;
      shell.checkUpdate(function (res) {
        var r = {};
        try { r = JSON.parse(res) || {}; } catch (e) { return; }
        applyCheck(r);
        if (!r.ok || !r.hasUpdate) return;
        later(function () {
          if (SET.autoDownload || SET.autoInstall) startDownload();
        });
      });
    });
  }

  function later(fn) { setTimeout(fn, 1200); }   // 让提醒条先亮一下再开始下

  function setPending(json) {
    try { PENDING = JSON.parse(json) || []; } catch (e) { PENDING = []; }
    renderWarn();
  }

  /* ---------- 长按拖动排序（阈值 300ms / 容差 4px） ---------- */
  var dragState = null;

  function bindSort(list) {
    list.onmousedown = function (e) {
      if (e.button !== 0) return;
      var btn = e.target.closest('.tool');
      if (!btn) return;
      var x0 = e.clientX, y0 = e.clientY;
      var hold = setTimeout(function () { beginDrag(list, btn); }, 300);
      function onMove(ev) {
        if (Math.abs(ev.clientY - y0) > 4 || Math.abs(ev.clientX - x0) > 4) off();
      }
      function off() {
        clearTimeout(hold);
        document.removeEventListener('mousemove', onMove);
        document.removeEventListener('mouseup', off);
      }
      document.addEventListener('mousemove', onMove);
      document.addEventListener('mouseup', off);
    };
  }

  function beginDrag(list, btn) {
    var items = Array.prototype.slice.call(list.querySelectorAll('.tool'));
    var from = items.indexOf(btn);
    if (from < 0) return;

    var first = items[0].getBoundingClientRect();
    var step = items.length > 1
      ? (items[1].getBoundingClientRect().top - first.top)
      : items[0].offsetHeight + 8;
    var r = btn.getBoundingClientRect();

    var ghost = document.createElement('div');
    ghost.className = 'tool-ghost';
    ghost.innerHTML = '<span class="lamp"></span><img class="t-ico" alt=""><span class="t-name"></span>';
    var gi = btn.querySelector('.t-ico');
    ghost.querySelector('.t-ico').src = gi ? gi.src : 'tool-default.png';
    ghost.querySelector('.t-name').textContent = btn.querySelector('.t-name').textContent;
    // 幽灵也要跟原件一个样：颜色、明暗档、状态灯，缺一样就会在拖起来那一下就"脱色"
    var gt = toolById(btn.dataset.id);
    if (gt) paint(ghost, gt);
    ghost.dataset.lamp = btn.dataset.lamp || 'ghost';
    ghost.style.width = r.width + 'px';
    ghost.style.left = r.left + 'px';
    ghost.style.top = r.top + 'px';
    document.body.appendChild(ghost);
    btn.classList.add('placeholder');

    dragState = { list: list, items: items, from: from, to: from, step: step, ghost: ghost, btn: btn, top: first.top, h: r.height };
    document.addEventListener('mousemove', onDragMove);
    document.addEventListener('mouseup', endDrag);
  }

  function onDragMove(e) {
    var d = dragState;
    if (!d) return;
    var mid = d.top + d.from * d.step + d.h / 2;
    d.ghost.style.top = (d.top + d.from * d.step + (e.clientY - mid)) + 'px';

    var idx = Math.round((e.clientY - d.top - d.h / 2) / d.step);
    idx = Math.max(0, Math.min(d.items.length - 1, idx));
    if (idx !== d.to) { d.to = idx; shiftItems(); }

    // 拖到列表上下 12px 内自动滚
    var box = d.list.getBoundingClientRect();
    if (e.clientY < box.top + 12) d.list.scrollTop -= 6;
    else if (e.clientY > box.bottom - 12) d.list.scrollTop += 6;
  }

  function shiftItems() {
    var d = dragState;
    if (!d) return;
    d.items.forEach(function (el, k) {
      if (k === d.from) return;
      var dy = 0;
      if (d.from < d.to && k > d.from && k <= d.to) dy = -d.step;
      else if (d.to < d.from && k >= d.to && k < d.from) dy = d.step;
      el.classList.add('shifting');
      el.style.transform = dy ? 'translateY(' + dy + 'px)' : '';
    });
  }

  function endDrag() {
    var d = dragState;
    if (!d) return;
    dragState = null;
    document.removeEventListener('mousemove', onDragMove);
    document.removeEventListener('mouseup', endDrag);

    d.ghost.remove();
    d.items.forEach(function (el) {
      el.classList.remove('placeholder', 'shifting');
      el.style.transform = '';
    });

    var ids = d.items.map(function (el) { return el.dataset.id; });
    var moved = ids.splice(d.from, 1)[0];
    ids.splice(d.to, 0, moved);

    if (d.to !== d.from) commitOrder(ids);
    else { renderSidebar(); renderGrid(); }
  }

  // 落盘并重排：侧栏与卡片墙共用同一份 order，改一处两边一起变
  function commitOrder(ids) {
    TOOLS.sort(function (a, b) {
      var ia = ids.indexOf(a.id), ib = ids.indexOf(b.id);
      return (ia < 0 ? 999 : ia) - (ib < 0 ? 999 : ib);
    });
    clickBlockedUntil = Date.now() + 200;
    if (shell && typeof shell.saveOrder === 'function') shell.saveOrder(JSON.stringify(ids));
    renderSidebar();
    renderGrid();
  }

  /* ---------- 卡片墙长按拖动排序（live-DOM + FLIP：不预测坐标，滚动也不受影响） ---------- */
  var gridDrag = null;

  function gridScrollBox() {
    return document.querySelector('.allapps-body') || document.getElementById('appGrid').parentNode;
  }

  // 记下所有卡片的当前位置（FLIP 第一帧）
  function captureCards(root) {
    var map = [];
    Array.prototype.forEach.call(root.querySelectorAll('.card'), function (el) {
      map.push([el, el.getBoundingClientRect()]);
    });
    return map;
  }

  // 改完 DOM 后用反位移抹平，再放开过渡（FLIP 第二、三帧）
  function playFlip(map) {
    map.forEach(function (pair) {
      var el = pair[0], old = pair[1];
      if (!el.parentNode || el.classList.contains('placeholder')) return;
      var now = el.getBoundingClientRect();
      var dx = old.left - now.left, dy = old.top - now.top;
      if (!dx && !dy) return;
      el.style.transition = 'none';
      el.style.transform = 'translate(' + dx + 'px,' + dy + 'px)';
    });
    requestAnimationFrame(function () {
      map.forEach(function (pair) {
        var el = pair[0];
        if (!el.parentNode) return;
        el.style.transition = '';
        el.style.transform = '';
      });
    });
  }

  function bindGridSort() {
    var grid = document.getElementById('appGrid');
    grid.onpointerdown = function (e) {
      if (e.button !== 0) return;
      var card = e.target.closest('.card[data-id]');
      if (!card) return;
      if (e.target.closest('.c-more')) return;      // ⋯ 菜单不参与拖拽
      var x0 = e.clientX, y0 = e.clientY;
      var hold = setTimeout(function () { beginGridDrag(card, e); }, 300);
      function onMove(ev) {
        if (Math.abs(ev.clientX - x0) > 4 || Math.abs(ev.clientY - y0) > 4) off();
      }
      function off() {
        clearTimeout(hold);
        grid.removeEventListener('pointermove', onMove);
        grid.removeEventListener('pointerup', off);
        grid.removeEventListener('pointercancel', off);
      }
      grid.addEventListener('pointermove', onMove);
      grid.addEventListener('pointerup', off);
      grid.addEventListener('pointercancel', off);
    };
  }

  function beginGridDrag(card, ev) {
    var grid = document.getElementById('appGrid');
    var r = card.getBoundingClientRect();
    if (!r.width) return;

    var ghost = card.cloneNode(true);
    ghost.classList.add('grid-ghost');
    ghost.style.width = r.width + 'px';
    ghost.style.height = r.height + 'px';
    ghost.style.left = '0px';
    ghost.style.top = '0px';
    document.body.appendChild(ghost);

    card.classList.add('placeholder');
    grid.classList.add('dragging');
    document.body.classList.add('grid-dragging');

    gridDrag = {
      grid: grid, box: gridScrollBox(), card: card, ghost: ghost,
      order0: Array.prototype.map.call(grid.querySelectorAll('.card[data-id]'), function (el) { return el.dataset.id; }),
      dx: r.left - ev.clientX, dy: r.top - ev.clientY,
      x: ev.clientX, y: ev.clientY, raf: 0
    };
    moveGhost();
    loopAutoScroll();

    document.addEventListener('pointermove', onGridMove);
    document.addEventListener('pointerup', endGridDrag);
    document.addEventListener('pointercancel', endGridDrag);
    if (grid.setPointerCapture && ev.pointerId !== undefined) {
      try { grid.setPointerCapture(ev.pointerId); } catch (err) { /* 忽略 */ }
    }
  }

  function moveGhost() {
    var g = gridDrag;
    if (!g) return;
    g.ghost.style.transform =
      'translate3d(' + (g.x + g.dx) + 'px,' + (g.y + g.dy) + 'px,0) rotate(-1.2deg) scale(1.03)';
  }

  // 拖到可见区上下边缘时持续滚动；滚动后 DOM 顺序不需要重算，FLIP 只在插入时跑
  function loopAutoScroll() {
    var g = gridDrag;
    if (!g) return;
    var box = g.box.getBoundingClientRect();
    var edge = 48, speed = 0;
    if (g.y < box.top + edge) speed = -Math.min(16, (box.top + edge - g.y) / 3);
    else if (g.y > box.bottom - edge) speed = Math.min(16, (g.y - (box.bottom - edge)) / 3);
    if (speed) g.box.scrollTop += speed;
    g.raf = requestAnimationFrame(loopAutoScroll);
  }

  function onGridMove(e) {
    var g = gridDrag;
    if (!g) return;
    g.x = e.clientX;
    g.y = e.clientY;
    moveGhost();

    // 目标卡：指针底下那张（幽灵 pointer-events:none，取到的是真实卡片）
    var el = document.elementFromPoint(e.clientX, e.clientY);
    var over = el && el.closest ? el.closest('.card[data-id]') : null;
    if (!over || over === g.card || !g.grid.contains(over)) return;

    var r = over.getBoundingClientRect();
    // 同一行的右侧、或下一行的上方 → 插到它后面
    var after = (e.clientY > r.top + r.height * 0.6)
             || (e.clientY > r.top + r.height * 0.4 && e.clientX > r.left + r.width * 0.5);
    var next = after ? over.nextSibling : over;
    if (g.card.nextSibling === next) return;

    var map = captureCards(g.grid);
    g.grid.insertBefore(g.card, next);
    playFlip(map);
  }

  function endGridDrag() {
    var g = gridDrag;
    if (!g) return;
    gridDrag = null;
    document.removeEventListener('pointermove', onGridMove);
    document.removeEventListener('pointerup', endGridDrag);
    document.removeEventListener('pointercancel', endGridDrag);
    if (g.raf) cancelAnimationFrame(g.raf);

    g.ghost.remove();
    g.grid.classList.remove('dragging');
    document.body.classList.remove('grid-dragging');
    g.card.classList.remove('placeholder');
    g.card.style.transition = '';
    g.card.style.transform = '';

    var ids = Array.prototype.map.call(g.grid.querySelectorAll('.card[data-id]'),
      function (el) { return el.dataset.id; });
    var changed = ids.join('|') !== g.order0.join('|');
    if (changed) commitOrder(ids);
  }

  /* ---------- 界面状态同步（环＝当前显示） ---------- */
  function syncChrome() {
    Array.prototype.forEach.call(document.querySelectorAll('.tool'), function (b) {
      var isCurrent = (state.base === 'tool' && state.overlay === null && state.toolId === b.dataset.id);
      b.classList.toggle('on', isCurrent);
    });

    document.getElementById('btnAllApps').classList.toggle('on', state.overlay === 'allapps');
    document.getElementById('btnSettings').classList.toggle('on', state.overlay === 'settings');

    if (state.base === 'tool' && state.toolId) {
      playToolEntry();
    } else {
      state.shownTool = null;      // 离开工具页：下次进来重新落一次
      state.entryDeferred = false;
    }

    // 工具视图盖上来时，藏掉底下的占位文字（视图已不透明，这条只剩占位文案语义）
    // 只有真跑起来才算 live：启动中/正在关都不算，占位文字在这两态里是空的
    var live = (state.base === 'tool' && state.toolId &&
                (states[state.toolId] === 'run')) ||
               (Date.now() < (state.holdLive || 0));
    var toolPage = pageEl('tool');
    if (toolPage) toolPage.classList.toggle('live', !!live);

    // 工具视图：工具页且无覆盖层时把该工具的视图交给 C++（首次会顺手拉起进程）
    var onTool = (state.base === 'tool' && !state.overlay && state.toolId);
    var curTool = onTool ? toolById(state.toolId) : null;
    // 损坏工具没有原生视图：要走 hideTools，否则上一个工具的视图会盖住故障说明
    // 弹窗升起时同理——外壳网页被原生视图压着，模态必须让它先让位。
    // 顶部小弹窗（toast）不在此列：它落在工具视图上沿之上，无需让位。
    var floating = (modalEl && !modalEl.hidden);
    var liveView = onTool && !(curTool && curTool.valid === false) && !floating;
    // 正在等视图就绪：这几百毫秒里 C++ 已经在换页了，网页这边一律不许再碰 show/hide——
    // 尤其是「工具页 → 另一个工具」：base 还停着旧工具，照旧调 showTool(旧)，会把
    // C++ 刚发起的 400ms 换页当场掐掉，界面就卡在旧工具上不动了。
    var waitingView = !!state.pendingTool && !state.overlay;
    if (shell && typeof shell.showTool === 'function') {
      if (waitingView) { /* 等 C++ 报就绪，别惊动它 */ }
      else if (liveView) shell.showTool(state.toolId);
      else shell.hideTools();
    }
    // 只有主页在眼前才需要每 2s 的内存读数（§4.3）
    var homeShown = (state.base === 'home' && !state.overlay);
    if (shell && typeof shell.setHomeVisible === 'function')
      shell.setHomeVisible(homeShown);

    // 提醒条跟着运行数走（数量变化由 state 回调触发）
    renderWarn();

    renderRunArea();
  }

  /* ---------- 动作 ---------- */
  function openTool(id) {
    if (closing[id]) return;      // 正在关，别又拉起来
    var sameTool = (state.base === 'tool' && state.toolId === id && state.overlay === null);
    if (sameTool) {
      state.base = 'home';
      state.toolId = null;
      state.pendingTool = null;
      render();
      return;
    }
    if (state.pendingTool === id && state.base !== 'tool') return;   // 已经在等它了

    // 记下从哪儿进来的：从「全部应用」浮层点进来，返回时回浮层而不是回桌面
    state.returnTo = state.overlay;
    // 已在工具页又点了另一个工具：页是同一个元素，标个 pulse 强制先出后入
    if (state.base === 'tool' && state.toolId && state.toolId !== id) {
      state.pulse = true;
      // 工具页→工具页：新页靠 pulse 先出后入，占位文字在这半拍里别翻出来
      state.holdLive = Date.now() + 420;
      setTimeout(syncChrome, 440);
    }
    state.overlay = null;      // 覆盖层销毁（设计决议 §5）
    state.faultPic = 0;        // 每次进故障页重新抽一张图

    var t = toolById(id);
    if (!t || t.valid === false) {
      // 坏工具没有原生视图：没什么可等的，直接落页看故障说明
      enterToolPage(id);
      return;
    }

    // 推迟落页：先把视图拉起来，等 C++ 报「内容就绪」再切过去。
    // 这几百毫秒里外壳还停在原页面——不空页、不闪白，两层淡入淡出可以直接叠上。
    // 只有「用户点开」才拉进程：syncChrome 每轮都会调 showTool，
    // 启动放那边会让启动即退出的工具形成 状态变→同步→再启动 的死循环。
    state.pendingTool = id;
    if (shell && typeof shell.startTool === 'function') shell.startTool(id);
    if (shell && typeof shell.showTool === 'function') shell.showTool(id);
    render();
  }

  // C++ 报视图已露脸：这时才把 base 切到工具页，外壳淡出与视图淡入重叠
  function onViewReady(id) {
    if (!id || id !== state.pendingTool) return;
    state.pendingTool = null;
    state.base = 'tool';
    state.toolId = id;
    state.overlay = null;
    state.holdLive = Date.now() + HALF;    // 视图刚露脸，占位文字别在这半拍里翻出来
    // 回执不在这里发：跨层进入由 armSwap「贴」的那一帧发，页内换工具由
    // playToolEntry 的 400ms 定时器发。视图晚于外壳就绪时，C++ 那边凭
    // 「壳已让出位置」的记录（m_shellReadyId）在就绪时直接露脸，不用再等一次回执。
    render();
  }

  function toggleOverlay(name) {
    state.pendingTool = null;    // 开覆盖层：正在等的那个工具作废，视图由 hideTools 收走
    state.overlay = (state.overlay === name) ? null : name;
    if (state.overlay === 'settings') loadSettings();   // 每次进设置页回读一次权威值
    render();
  }

  function goHome() {
    state.base = 'home';
    state.toolId = null;
    state.pendingTool = null;
    state.overlay = null;
    state.returnTo = null;
    render();
  }

  function goBack() {
    if (state.overlay) {
      state.overlay = null;
    } else if (state.pendingTool) {
      state.pendingTool = null;    // 还没切过去：退回原页，视图交给 hideTools
    } else if (state.base === 'tool') {
      state.base = 'home';
      state.toolId = null;
      // 从全部应用点进来的，返回回全部应用（浮层还开着，工具页留在后面）
      if (state.returnTo === 'allapps') state.overlay = 'allapps';
      state.returnTo = null;
    }
    render();
  }

  /* ================= P5：浮层（⋯ 菜单 / 色板 / 导入卡菜单） ================= */
  var popEl = document.getElementById('pop');
  var popOpen = false;

  function closePop() {
    if (!popOpen) return;
    popOpen = false;
    popEl.hidden = true;
    popEl.innerHTML = '';
  }

  // 贴住锚点右下角；下方放不下就翻到上方，左右各留 8px
  function showPop(anchor, build) {
    closePop();
    popEl.innerHTML = '';
    build(popEl);
    popEl.hidden = false;
    popOpen = true;

    var r = anchor.getBoundingClientRect();
    var w = popEl.offsetWidth;
    var h = popEl.offsetHeight;
    var x = r.right - w;
    var y = r.bottom + 6;
    if (y + h > window.innerHeight - 8) y = Math.max(8, r.top - h - 6);
    if (x + w > window.innerWidth - 8) x = window.innerWidth - w - 8;
    if (x < 8) x = 8;
    popEl.style.left = Math.round(x) + 'px';
    popEl.style.top = Math.round(y) + 'px';
  }

  function popItem(pop, label, cls, fn) {
    var d = document.createElement('div');
    d.className = 'pop-item' + (cls ? ' ' + cls : '');
    d.textContent = label;
    d.addEventListener('click', function (e) {
      e.stopPropagation();
      closePop();
      fn();
    });
    pop.appendChild(d);
    return d;
  }

  // 卡片 ⋯：设置颜色 / 移除工具（移除是红字，§4.4）
  function openCardMenu(anchor, t) {
    showPop(anchor, function (pop) {
      popItem(pop, '设置颜色', '', function () { openPalette(anchor, t); });
      popItem(pop, '移除工具', 'danger', function () { askRemove(t); });
    });
  }

  // 8 格：首格「无色」，其余 7 个锚色；自定义走系统取色器
  var PRESETS = ['', '#e0524e', '#e09e32', '#cebc37',
                 '#3fb950', '#2aa0a8', '#4b7fd4', '#8b6bd6'];

  function openPalette(anchor, t) {
    showPop(anchor, function (pop) {
      var title = document.createElement('div');
      title.className = 'pop-title';
      title.textContent = '卡片颜色';
      pop.appendChild(title);

      var box = document.createElement('div');
      box.className = 'palette';
      var cur = String(t.color || '').toLowerCase();
      PRESETS.forEach(function (c) {
        var sw = document.createElement('div');
        sw.className = 'sw' + (c ? '' : ' none');
        if (c) sw.style.background = c;
        if (cur === c.toLowerCase()) sw.classList.add('on');
        sw.addEventListener('click', function (e) {
          e.stopPropagation();
          closePop();
          setColor(t.id, c);
        });
        box.appendChild(sw);
      });
      pop.appendChild(box);

      var sep = document.createElement('div');
      sep.className = 'pop-sep';
      pop.appendChild(sep);

      popItem(pop, '自定义…', '', function () { customColor(t); });
    });
  }

  // 只改这一张卡与侧栏那一行，不重建网格（重建会吃掉 hover 与滚动位置）
  function setColor(id, hex) {
    if (shell && shell.saveColor) shell.saveColor(id, hex || '');
    var t = toolById(id);
    if (t) t.color = hex || '';
    Array.prototype.forEach.call(
      document.querySelectorAll('.tool[data-id="' + id + '"], .card[data-id="' + id + '"]'
        + ', .run-card[data-id="' + id + '"]'),
      function (el) { applyColor(el, hex); });
  }

  function customColor(t) {
    if (!shell || typeof shell.pickColor !== 'function') return;
    shell.pickColor(t.id, t.color || '', function (hex) {
      if (hex) setColor(t.id, hex);
    });
  }

  /* ================= P5：弹窗 ================= */
  var modalEl = document.getElementById('modal');
  var toastEl = document.getElementById('toast');
  var dlgTitle = document.getElementById('dlgTitle');
  var dlgSub = document.getElementById('dlgSub');
  var dlgBar = document.getElementById('dlgBar');
  var dlgBtns = document.getElementById('dlgBtns');
  var dlgCloseTimer = 0;

  function subNode(html) {
    var d = document.createElement('div');
    d.innerHTML = html;
    return d;
  }

  function esc(s) {
    return String(s == null ? '' : s).replace(/[&<>"]/g, function (c) {
      return { '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' }[c];
    });
  }

  // 工具视图是独立原生 widget，压在外壳网页之上，弹窗盖不住它 —— 弹之前先让它让位。
  // 让位后露出的外壳工具页在 live 时只显示纯面板色，等于弹窗背景。
  var overlayHidTools = false;
  var restoreTimer = 0;
  function hideForOverlay() {
    clearTimeout(restoreTimer);
    if (overlayHidTools) return;
    if (state.base === 'tool' && shell && typeof shell.hideTools === 'function') {
      overlayHidTools = true;
      shell.hideTools();
    }
  }
  function restoreAfterOverlay() {
    if (!overlayHidTools) return;
    clearTimeout(restoreTimer);
    restoreTimer = setTimeout(function () {
      if (!overlayHidTools) return;
      overlayHidTools = false;
      render();
    }, 200);
  }

  // spec = { title, sub（字符串或节点）, bar（显示不确定进度条）, buttons:[{label,kind,value,focus}] }
  // 返回 Promise：点了哪个按钮就 resolve 它的 value
  function dialog(spec) {
    return new Promise(function (resolve) {
      hideForOverlay();
      clearTimeout(dlgCloseTimer);
      dlgTitle.textContent = spec.title || '';

      if (spec.sub) {
        dlgSub.innerHTML = '';
        dlgSub.appendChild(typeof spec.sub === 'string' ? subNode(spec.sub) : spec.sub);
        dlgSub.hidden = false;
      } else {
        dlgSub.innerHTML = '';
        dlgSub.hidden = true;
      }
      dlgBar.hidden = !spec.bar;
      dlgBtns.innerHTML = '';

      var focusEl = null;
      (spec.buttons || []).forEach(function (b) {
        var el = document.createElement('button');
        el.className = 'btn btn-' + (b.kind || 'sec');
        el.textContent = b.label;
        el.addEventListener('click', function (e) {
          e.stopPropagation();
          closeDialog();
          resolve(b.value);
        });
        dlgBtns.appendChild(el);
        if (b.focus) focusEl = el;
      });

      modalEl.hidden = false;
      requestAnimationFrame(function () { modalEl.classList.add('on'); });
      if (focusEl) setTimeout(function () { focusEl.focus(); }, 30);
    });
  }

  function closeDialog() {
    modalEl.classList.remove('on');
    clearTimeout(dlgCloseTimer);
    dlgCloseTimer = setTimeout(function () {
      modalEl.hidden = true;
      dlgBtns.innerHTML = '';
    }, 170);
    restoreAfterOverlay();
  }

  /* ================= P5：一次性提示 ================= */
  // 真正的提示控件在 Qt 侧（ShellWindow::showToast）：网页永远被工具视图压着，
  // 而提示要落在控件栏下方的工具视图区域里，只有独立控件 + raise() 才能盖住它。
  // 网页这边只保留一个兜底实现，供 shell 通道还没就绪时使用。
  var toastTimer = 0, toastOutTimer = 0;
  function toast(msg) {
    if (shell && typeof shell.toast === 'function') { shell.toast(msg); return; }
    var el = toastEl;
    if (!el) return;
    el.textContent = msg;
    el.hidden = false;
    clearTimeout(toastTimer);
    clearTimeout(toastOutTimer);
    requestAnimationFrame(function () { el.classList.add('on'); });
    toastTimer = setTimeout(function () {
      el.classList.remove('on');
      toastOutTimer = setTimeout(function () { el.hidden = true; }, 240);
    }, 3000);
  }

  /* ================= P5：导入 ================= */
  function baseName(p) {
    var s = String(p || '');
    var i = Math.max(s.lastIndexOf('\\'), s.lastIndexOf('/'));
    return i >= 0 ? s.slice(i + 1) : s;
  }

  function refreshTools() {
    if (!shell || typeof shell.toolsJson !== 'function') return;
    shell.toolsJson(function (json) { setTools(json); });
  }

  // 先让系统选择框出结果，再弹「正在导入」——两件事不能挤在同一帧
  function importPick(kind) {
    if (!shell) return;
    var fn = (kind === 'zip') ? shell.pickImportZip : shell.pickImportFolder;
    if (typeof fn !== 'function') return;
    fn(function (res) {
      var r = {};
      try { r = JSON.parse(res || '{}'); } catch (e) { r = {}; }
      if (!r.path) return;                 // 用户取消
      runImport(r.path, false);
    });
  }

  function runImport(path, overwrite) {
    var name = baseName(path) || '工具';
    dialog({
      title: '正在导入「' + name + '」',
      sub: '检查 tool.json → 复制文件',
      bar: true,
      buttons: []
    });
    // 60ms 后再发起同步导入：先把"进行中"画出来，否则用户只看到界面卡住
    setTimeout(function () {
      if (!shell || typeof shell.importPath !== 'function') return;
      shell.importPath(path, !!overwrite, function (json) {
        closeDialog();
        setTimeout(function () { handleResult(json); }, 40);
      });
    }, 60);
  }

  function handleResult(raw) {
    var r = {};
    try { r = JSON.parse(raw || '{}'); } catch (e) { r = { error: '结果读不出来' }; }
    if (r.cancel) return;

    // 拖放进来的：一句话就够，不弹模态
    if (r.via === 'drop') {
      if (r.ok) {
        refreshTools();
        toast('已导入「' + (r.name || r.id || '工具') + '」');
      } else if (r.conflict) {
        toast('已存在同名工具「' + (r.name || r.id) + '」');
      } else {
        toast(r.error || '导入失败');
      }
      return;
    }

    // 移除失败
    if (r.via === 'remove') {
      toast('移除失败：' + (r.error || '未知原因'));
      return;
    }

    if (r.ok) {
      refreshTools();
      dialog({
        title: '已导入「' + (r.name || r.id || '工具') + '」',
        sub: '已加入全部应用，排在最后。<br>不会自动启动。',
        buttons: [
          { label: '去看看', kind: 'pri', value: 'go', focus: true },
          { label: '知道了', kind: 'sec', value: 'ok' }
        ]
      }).then(function (v) {
        if (v === 'go') seeIt(r.id);
      });
      return;
    }

    if (r.conflict) {
      dialog({
        title: '已存在同名工具「' + (r.name || r.id) + '」',
        sub: 'id ' + esc(r.id) + ' 已被占用。覆盖会保留它的颜色、顺序和设置。',
        buttons: [
          { label: '取消', kind: 'sec', value: false, focus: true },
          { label: '覆盖安装', kind: 'pri', value: true }
        ]
      }).then(function (yes) {
        if (yes) runImport(r.path, true);
      });
      return;
    }

    dialog({
      title: '无法导入',
      sub: subNode('<div class="err">' + esc(r.error || '未知原因') + '</div>'
        + '<div style="margin-top:6px">检查 tool.json 里写的字段后重新导入。</div>'),
      buttons: [{ label: '知道了', kind: 'pri', value: 'ok', focus: true }]
    });
  }

  function openImportMenu(anchor) {
    showPop(anchor, function (pop) {
      popItem(pop, '选择文件夹…', '', function () { importPick('folder'); });
      popItem(pop, '选择 ZIP 文件…', '', function () { importPick('zip'); });
    });
  }

  // 「去看看」：关弹窗 → 主页 → 打开全部应用 → 新卡高亮 1.2s
  function seeIt(id) {
    state.base = 'home';
    state.toolId = null;
    state.overlay = 'allapps';
    render();
    setTimeout(function () {
      var card = document.querySelector('.card[data-id="' + id + '"]');
      if (!card) return;
      card.classList.add('fresh');
      setTimeout(function () { card.classList.remove('fresh'); }, 1300);
    }, 60);
  }

  /* ================= P5：移除 / 关箱 ================= */
  function askRemove(t) {
    dialog({
      title: '是否移除「' + (t.name || t.id) + '」',
      sub: '工具目录会移进回收站，之后还能捞回来。',
      buttons: [
        { label: '取消', kind: 'sec', value: false, focus: true },
        { label: '移除', kind: 'danger', value: true }
      ]
    }).then(function (yes) {
      if (!yes) return;
      if (shell && typeof shell.removeTool === 'function') {
        shell.removeTool(t.id);
        toast('已移除「' + (t.name || t.id) + '」，目录留在回收站');
      }
    });
  }

  function askClose() {
    dialog({
      title: '还有 ' + runningIds().length + ' 个工具在运行',
      buttons: [
        { label: '取消', kind: 'sec', value: false, focus: true },
        { label: '全部关闭并退出', kind: 'pri', value: true }
      ]
    }).then(function (yes) {
      if (yes && shell) shell.confirmQuit();
    });
  }

  // 「发现 2 个新工具：时钟、网页示例」——名字太多就截断，整条用省略号
  function pendingText() {
    var names = PENDING.map(function (p) { return p.name || p.id; });
    var body = names.join('、');
    if (body.length > 40) body = body.slice(0, 40) + '…';
    return '发现 ' + PENDING.length + ' 个新工具：' + body;
  }

  function adoptPending() {
    if (!PENDING.length) return;
    var ids = PENDING.map(function (p) { return p.id; });
    PENDING = [];
    renderWarn();
    if (shell && typeof shell.adoptPending === 'function') {
      shell.adoptPending(JSON.stringify(ids));
    }
  }

  /* ---------- 主题 ---------- */
  // 权威值在 C++ 的 shell.json（shell.theme）；localStorage 只做浏览器里的兜底，
  // 因为 Chromium 的 localStorage 是延迟落盘的，退出太快会丢。
  // 换色的过场统一 800ms：切主题瞬间挂 .theming，800ms 后摘掉（见 style.css 末尾）。
  var themeTimer = null;
  function applyTheme(t, fromHost) {
    var root = document.documentElement;
    if (root.dataset.theme !== t) {
      root.classList.add('theming');
      if (themeTimer) clearTimeout(themeTimer);
      themeTimer = setTimeout(function () {
        root.classList.remove('theming');
        themeTimer = null;
      }, 800);
    }
    root.dataset.theme = t;
    try { localStorage.setItem('susa.theme', t); } catch (e) { /* ignore */ }
    if (shell && !fromHost && shell.setTheme) shell.setTheme(t);
  }
  function initTheme() {
    var t = 'light';
    if (shell && shell.theme) {
      t = shell.theme;
    } else {
      try { t = localStorage.getItem('susa.theme') || 'light'; } catch (e) { /* ignore */ }
    }
    document.documentElement.dataset.theme = t;
    if (shell && shell.themeChanged && shell.themeChanged.connect) {
      shell.themeChanged.connect(function (v) {
        applyTheme(v, true);
        // 顶部快捷按钮换主题时，设置页里那个下拉要跟着显示当前值（跟随系统 / 夜间 / 日间）
        if (setBody && state.overlay === 'settings') loadSettings();
      });
    }
  }

  /* ---------- 设置页（P6） ---------- */
  // 权威值全在 C++ 的 shell.json → settings。网页只做展示与转发，
  // 打开设置页时拉一次 settingsJson()，下拉/开关/输入框都按它渲染。
  var SET = {};              // 最近一次拿到的 settings
  var setBody = document.querySelector('.settings-body');

  function renderSettings(json) {
    var o = {};
    try { o = JSON.parse(json) || {}; } catch (e) { return; }
    SET = o.settings || {};
    if (!setBody) return;

    Array.prototype.forEach.call(setBody.querySelectorAll('.tgl'), function (b) {
      var on = !!SET[b.dataset.key];
      b.classList.toggle('on', on);
      b.setAttribute('aria-checked', on ? 'true' : 'false');
    });
    Array.prototype.forEach.call(setBody.querySelectorAll('.sel'), function (s) {
      var v = SET[s.dataset.key];
      if (v !== undefined && v !== null && v !== '') s.value = String(v);
    });
    Array.prototype.forEach.call(setBody.querySelectorAll('.inp'), function (i) {
      var v = SET[i.dataset.key];
      i.value = (v === undefined || v === null) ? '' : String(v);
    });

    var ver = document.getElementById('setVersion');
    if (ver && o.version) ver.textContent = o.version;

    var lc = document.getElementById('setLastCheck');
    if (lc) lc.textContent = SET.lastCheck || '从未';

    // 打开设置页时，若已有 Token 顺手验一次额度
    var ts = document.getElementById('setTokenState');
    if (ts) {
      if (SET.ghToken && shell && typeof shell.verifyToken === 'function') {
        ts.textContent = '验证中…';
        ts.className = 's-val';
        shell.verifyToken(function (json) {
          var r = {};
          try { r = JSON.parse(json) || {}; } catch (e) { r = {}; }
          if (r.ok) { ts.textContent = '有效 · 额度 ' + r.remaining + '/' + r.limit; ts.className = 's-val ok'; }
          else { ts.textContent = r.error || 'Token 无效'; ts.className = 's-val bad'; }
        });
      } else {
        ts.textContent = '';
        ts.className = 's-val';
      }
    }

    syncProxyControls();
    renderUpdateRow();     // 重绘设置页时把更新行按当前状态写回去
  }

  // 代理地址与测试按钮只在 http / socks5 下可用
  function syncProxyControls() {
    var t = SET.proxyType || 'system';
    var on = (t === 'http' || t === 'socks5');
    var inp = document.getElementById('setProxyAddr');
    var btn = document.getElementById('btnTestProxy');
    if (inp) inp.disabled = !on;
    if (btn) btn.disabled = !on;
  }

  function loadSettings() {
    if (!shell || typeof shell.settingsJson !== 'function') return;
    shell.settingsJson(renderSettings);
  }

  function setSetting(key, value) {
    SET[key] = value;
    if (shell && typeof shell.setSetting === 'function') shell.setSetting(key, value);
  }

  function wireSettings() {
    if (!setBody) return;

    // 开关与目录按钮：整块委托，省得逐个绑
    setBody.addEventListener('click', function (e) {
      var sw = e.target.closest('.tgl');
      if (sw) {
        var on = !sw.classList.contains('on');
        sw.classList.toggle('on', on);
        sw.setAttribute('aria-checked', on ? 'true' : 'false');
        setSetting(sw.dataset.key, on);
        if (sw.dataset.key === 'autoInstall') {
          if (!on) {
            // 关掉自动安装：挂起的那次不再自动装，交给用户手点
            if (UPDATE) UPDATE.waiting = false;
          } else if (UPDATE && UPDATE.ready) {
            // 刚打开就已有包在等：工具有在跑就挂起，没有就直接装
            if (runningIds().length > 0) UPDATE.waiting = true;
            else if (shell && typeof shell.installUpdate === 'function') shell.installUpdate();
          }
          renderUpdateRow();
        }
        return;
      }
      var dir = e.target.closest('[data-dir]');
      if (dir) {
        if (shell && typeof shell.openDir === 'function') shell.openDir(dir.dataset.dir);
      }
    });

    setBody.addEventListener('change', function (e) {
      var el = e.target;
      if (el.classList.contains('sel')) {
        setSetting(el.dataset.key, el.value);
        if (el.dataset.key === 'proxyType') syncProxyControls();
        return;
      }
      if (el.classList.contains('inp')) setSetting(el.dataset.key, el.value.trim());
    });

    // 输入框失焦也算改完（change 只在不聚焦时补发，回车更即时）
    setBody.addEventListener('keydown', function (e) {
      if (e.key === 'Enter' && e.target.classList.contains('inp')) e.target.blur();
    });

    var test = document.getElementById('btnTestProxy');
    if (test) {
      test.addEventListener('click', function () {
        if (!shell || typeof shell.testProxy !== 'function') return;
        var res = document.getElementById('setProxyResult');
        test.disabled = true;
        if (res) { res.textContent = '测试中…'; res.className = 's-val'; }
        var t0 = Date.now();
        shell.testProxy(function (json) {
          test.disabled = false;
          var r = {};
          try { r = JSON.parse(json) || {}; } catch (e) { r = {}; }
          if (!res) return;
          if (r.ok) {
            res.textContent = '可用 · ' + (r.ms != null ? r.ms : Date.now() - t0) + ' ms';
            res.className = 's-val ok';
          } else {
            res.textContent = r.error || '连不上这个代理';
            res.className = 's-val bad';
          }
        });
      });
    }

    // Token：眼睛 / 复制 / 生成引导 / 自动验证
    var tok = document.getElementById('setGhToken');
    var eye = document.getElementById('btnTokenEye');
    var copy = document.getElementById('btnTokenCopy');
    var gen = document.getElementById('lnkGenToken');
    var tstate = document.getElementById('setTokenState');

    function setTokenState(text, cls) {
      if (!tstate) return;
      tstate.textContent = text || '';
      tstate.className = 's-val' + (cls ? ' ' + cls : '');
    }

    function verifyToken() {
      if (!shell || typeof shell.verifyToken !== 'function') return;
      if (!tok || !tok.value.trim()) { setTokenState(''); return; }
      setTokenState('验证中…');
      shell.verifyToken(function (json) {
        var r = {};
        try { r = JSON.parse(json) || {}; } catch (e) { r = {}; }
        if (r.ok) setTokenState('有效 · 额度 ' + r.remaining + '/' + r.limit, 'ok');
        else setTokenState(r.error || 'Token 无效', 'bad');
      });
    }

    if (eye && tok) {
      eye.addEventListener('click', function () {
        tok.type = tok.type === 'password' ? 'text' : 'password';
        eye.classList.toggle('on', tok.type === 'text');
      });
    }
    if (copy && tok) {
      copy.addEventListener('click', function () {
        var v = tok.value.trim();
        if (!v) { toast('还没填 Token'); return; }
        if (shell && typeof shell.copyText === 'function') {
          shell.copyText(v);
          toast('已复制');
        }
      });
    }
    if (gen) {
      gen.addEventListener('click', function (e) {
        e.preventDefault();
        if (shell) shell.openUrl(gen.getAttribute('href'));
      });
    }
    if (tok) {
      tok.addEventListener('change', verifyToken);
      tok.addEventListener('blur', verifyToken);
    }

    var home = document.getElementById('lnkHomePage');
    if (home) {
      home.addEventListener('click', function (e) {
        e.preventDefault();
        if (shell) shell.openUrl(home.getAttribute('href'));
      });
    }

    var chk = document.getElementById('btnCheckUpdate');
    if (chk) {
      chk.addEventListener('click', function () {
        if (!shell) return;

        // 同一个按钮三种动作：点安装 / 点下载 / 点检查
        var ph = updPhase();
        if (ph === 'ready') {
          if (runningIds().length > 0) return;      // 有工具在跑，按钮本来就灰着
          if (typeof shell.installUpdate === 'function') shell.installUpdate();
          return;
        }
        if (ph === 'found' || ph === 'error') { startDownload(); return; }

        if (typeof shell.checkUpdate !== 'function' || chkBusy) return;
        chkBusy = true;
        renderUpdateRow();
        shell.checkUpdate(function (json) {
          chkBusy = false;
          var r = {};
          try { r = JSON.parse(json) || {}; } catch (e) { r = {}; }
          applyCheck(r);
          if (r.ok) {
            if (r.hasUpdate) toast('发现新版本 ' + r.latest);
            else toast('已是最新版本 ' + (r.current || ''));
            loadSettings();
          } else {
            toast(r.error || '检查失败');
          }
          renderUpdateRow();
        });
      });
    }

    var log = document.getElementById('btnChangelog');
    if (log) {
      log.addEventListener('click', function () {
        if (!shell) return;
        shell.openUrl((UPDATE && UPDATE.url) || REPO_RELEASES);
      });
    }

    var uAct = document.getElementById('warnUpdAct');
    if (uAct) {
      uAct.addEventListener('click', function () {
        if (!shell || !UPDATE) return;
        if (UPDATE.ready) {
          shell.installUpdate();
        } else if (!UPDATE.downloading) {
          startDownload();
        }
      });
    }

    var uX = document.getElementById('warnUpdX');
    if (uX) {
      uX.addEventListener('click', function () {
        updOff = true;
        if (UPDATE && UPDATE.tag) setSetting('ignoredVersion', UPDATE.tag);
        renderWarn();
      });
    }

    var reset = document.getElementById('btnResetSettings');
    if (reset) {
      reset.addEventListener('click', function () {
        dialog({
          title: '恢复默认设置',
          sub: '主题、代理、日志级别和所有开关都会回到默认值；工具和它们的顺序不受影响。',
          buttons: [
            { label: '取消', kind: 'sec', value: false, focus: true },
            { label: '恢复默认', kind: 'danger', value: true }
          ]
        }).then(function (ok) {
          if (!ok) return;
          if (shell && typeof shell.resetSettings === 'function') shell.resetSettings();
          toast('已恢复默认设置');
          setTimeout(loadSettings, 80);   // 等 C++ 落盘回读，避免闪回旧值
        });
      });
    }
  }

  /* ---------- 接线 ---------- */
  function wire() {
    wireSettings();
    document.getElementById('brand').addEventListener('click', goHome);
    document.getElementById('btnAllApps').addEventListener('click', function () { toggleOverlay('allapps'); });
    document.getElementById('btnSettings').addEventListener('click', function () { toggleOverlay('settings'); });
    document.getElementById('btnTheme').addEventListener('click', function () {
      applyTheme(document.documentElement.dataset.theme === 'dark' ? 'light' : 'dark');
    });
    document.getElementById('btnMin').addEventListener('click', function () { if (shell) shell.minimizeWindow(); });
    document.getElementById('btnClose').addEventListener('click', function () { if (shell) shell.closeWindow(); });
    document.getElementById('btnGithub').addEventListener('click', function () {
      if (shell) shell.openUrl('https://github.com/Susa0720');
    });

    Array.prototype.forEach.call(document.querySelectorAll('[data-back]'), function (b) {
      b.addEventListener('click', goBack);
    });

    document.getElementById('warnPendX').addEventListener('click', function (e) {
      e.stopPropagation();
      pendingOff = true;                       // 本次运行不再提醒新工具（不落盘）
      adoptPending();                          // 顺带写进 order，免得下次开机又提醒一遍
    });

    document.getElementById('warnMemX').addEventListener('click', function (e) {
      e.stopPropagation();
      warnOff = true;                          // 关掉当次开机不再现（§4.3）
      renderWarn();
    });

    document.getElementById('warnAct').addEventListener('click', function (e) {
      e.stopPropagation();
      pendingOff = true;
      adoptPending();                          // 工具本来就已在列表里，这里只把它写进 order
      toggleOverlay('allapps');                // 「查看」= 去全部应用看这些新卡
    });

    // 拖窗口：按钮/列表/控件以外的地方按下即拖
    document.addEventListener('mousedown', function (e) {
      if (e.button !== 0) return;
      if (popOpen && !e.target.closest('#pop')) closePop();
      if (e.target.closest('button, a, input, select, textarea, .tool-list, .ctl-bar, .warn-bar, .modal, .pop, .no-drag, .srow, .settings-body')) return;
      if (shell) shell.beginDrag();
    });

    document.addEventListener('keydown', function (e) {
      if (e.key === 'Escape') closePop();
    });

    document.addEventListener('contextmenu', function (e) { e.preventDefault(); });
  }

  /* ---------- 启动 ---------- */
  function boot() {
    initTheme();
    wire();
    loadTools();
    render();
    if (shell && typeof shell.pendingJson === 'function') {
      shell.pendingJson(function (json) { setPending(json); });
    }
    autoCheckUpdate();
  }

  if (typeof QWebChannel !== 'undefined' && typeof qt !== 'undefined' && qt.webChannelTransport) {
    new QWebChannel(qt.webChannelTransport, function (ch) {
      shell = ch.objects.shell;
      if (shell && shell.toolsChanged && shell.toolsChanged.connect) {
        shell.toolsChanged.connect(function (json) { setTools(json); });
      }
      if (shell && shell.closeAsked && shell.closeAsked.connect) {
        shell.closeAsked.connect(askClose);
      }
      if (shell && shell.importResult && shell.importResult.connect) {
        shell.importResult.connect(function (json) { handleResult(json); });
      }
      if (shell && shell.pendingChanged && shell.pendingChanged.connect) {
        shell.pendingChanged.connect(setPending);
      }
      if (shell && shell.updateEvent && shell.updateEvent.connect) {
        shell.updateEvent.connect(onUpdateEvent);
      }
      if (shell && shell.toolState && shell.toolState.connect) {
        shell.toolState.connect(function (id, s) {
          var was = states[id];
          states[id] = s;
          if (was !== s) {
            var p = {}, n = {};
            p[id] = was; n[id] = s;
            notifyFaults(p, n);
          }
          if (s === 'start' || s === 'run') delete faultSeen[id];   // 再跑一次，之后再坏还要报
          if (s === 'ghost' || s === 'err') delete closing[id];   // 关完了，卡会消失
          // 硬规矩：工具一旦亮红灯（err），只要用户点的是它 / 正在看它，就必须停在报错界面。
          // 视图永远不会来了（进程没了），别让 pendingTool 把页面卡在原地。
          // 落页与故障页写入是同一个 render，同帧完成，标题与故障内容一起淡入 400ms。
          if (s === 'err' || s === 'ghost') {
            if (state.pendingTool === id) {
              enterToolPage(id);
            }
          }
          renderSidebar();
          renderGrid();
          renderRunArea();
          syncChrome();
          renderUpdateRow();     // 工具启停会改变"能不能装"的判断
          maybeAutoInstall();    // 自动安装挂起中、工具全停了就装
        });
      }
      if (shell && shell.toolViewReady && shell.toolViewReady.connect) {
        shell.toolViewReady.connect(onViewReady);   // 视图露脸了，这时才切页
      }
      if (shell && shell.memory && shell.memory.connect) {
        shell.memory.connect(function (json) {
          try { mem = JSON.parse(json) || {}; } catch (e) { mem = {}; }
          paintMemory();
          renderWarn();
        });
      }
      boot();
    });
  } else {
    boot();   // 浏览器里直接打开也能看骨架
  }
})();
