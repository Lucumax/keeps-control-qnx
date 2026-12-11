/* 3D view of the simulated 2-link planar arm, extruded into 3D on a work table.
 * Uses the vendored three.js bundle (window.THREE). Joint angles come only from the
 * samples handed to update(); nothing here advances an angle by itself.
 * World frame = the arm's base frame: x right, y up, z toward the camera.
 * Link 1 sits in the plane z = 0, link 2 in the plane z = Z2 (offset so the links clear
 * each other). The planar model is the physics; the extrusion is decoration. */
(function () {
  'use strict';
  var KC = (window.KC = window.KC || {});
  var T = window.THREE;

  var Z2 = 0.06;               // link-2 plane
  var TABLE_Y = -0.43;         // table top surface
  var FLOOR_Y = -1.15;
  var CYAN = 0x2fe6ff, AMBER = 0xffc21a, RED = 0xff3b4e, GREEN = 0x37f08a;

  function tex(w, h, draw, opts) {
    var c = document.createElement('canvas');
    c.width = w; c.height = h;
    draw(c.getContext('2d'), w, h);
    var t = new T.CanvasTexture(c);
    t.colorSpace = T.SRGBColorSpace;
    t.anisotropy = 8;
    if (opts && opts.repeat) { t.wrapS = t.wrapT = T.RepeatWrapping; t.repeat.set(opts.repeat[0], opts.repeat[1]); }
    return t;
  }

  function rrShape(w, h, r) {
    var s = new T.Shape(), x = -w / 2, y = -h / 2;
    s.moveTo(x + r, y); s.lineTo(x + w - r, y); s.absarc(x + w - r, y + r, r, -Math.PI / 2, 0, false);
    s.lineTo(x + w, y + h - r); s.absarc(x + w - r, y + h - r, r, 0, Math.PI / 2, false);
    s.lineTo(x + r, y + h); s.absarc(x + r, y + h - r, r, Math.PI / 2, Math.PI, false);
    s.lineTo(x, y + r); s.absarc(x + r, y + r, r, Math.PI, Math.PI * 1.5, false);
    return s;
  }
  /** Rounded plate w x h (xy), depth d (z), centred on the origin. */
  function rplate(w, h, d, r, bevel) {
    var b = bevel || 0.004;
    var g = new T.ExtrudeGeometry(rrShape(w - 2 * b, h - 2 * b, Math.max(r - b, 0.001)),
      { depth: d - 2 * b, bevelEnabled: true, bevelThickness: b, bevelSize: b, bevelSegments: 3, curveSegments: 10 });
    g.translate(0, 0, -(d - 2 * b) / 2);
    return g;
  }
  function stadiumGeom(L, halfW, depth, bevel) {
    var r = halfW - bevel, s = new T.Shape();
    s.moveTo(0, -r); s.lineTo(L, -r); s.absarc(L, 0, r, -Math.PI / 2, Math.PI / 2, false);
    s.lineTo(0, r); s.absarc(0, 0, r, Math.PI / 2, Math.PI * 1.5, false);
    var g = new T.ExtrudeGeometry(s, { depth: depth - 2 * bevel, bevelEnabled: true, bevelThickness: bevel, bevelSize: bevel, bevelSegments: 4, curveSegments: 28 });
    g.translate(0, 0, -(depth - 2 * bevel) / 2);
    return g;
  }

  function mesh(geo, mat, x, y, z, shadow) {
    var m = new T.Mesh(geo, mat);
    m.position.set(x || 0, y || 0, z || 0);
    if (shadow !== false) { m.castShadow = true; m.receiveShadow = true; }
    return m;
  }
  function box(w, h, d, mat, x, y, z, shadow) { return mesh(new T.BoxGeometry(w, h, d), mat, x, y, z, shadow); }
  function cylZ(r, len, mat, x, y, z, seg) {
    var m = mesh(new T.CylinderGeometry(r, r, len, seg || 40), mat, x, y, z);
    m.rotation.x = Math.PI / 2;
    return m;
  }

  /* Ribbon: a thin square tube that can grow one point at a time (applied path) or be
   * built once (rejected ghost). Vertex colours carry the per-point colour. */
  function Ribbon(cap, radius, z) {
    this.cap = cap; this.r = radius; this.z = z; this.n = 0; this.last = null; this.prevDir = null;
    this.pos = new Float32Array(cap * 4 * 3);
    this.col = new Float32Array(cap * 4 * 3);
    var idx = new Uint32Array((cap - 1) * 8 * 3);
    for (var i = 0; i < cap - 1; i++) {
      for (var k = 0; k < 4; k++) {
        var a = i * 4 + k, b = i * 4 + (k + 1) % 4, c = (i + 1) * 4 + k, d = (i + 1) * 4 + (k + 1) % 4;
        var o = (i * 4 + k) * 6;
        idx[o] = a; idx[o + 1] = c; idx[o + 2] = b; idx[o + 3] = b; idx[o + 4] = c; idx[o + 5] = d;
      }
    }
    this.geo = new T.BufferGeometry();
    this.geo.setAttribute('position', new T.BufferAttribute(this.pos, 3));
    this.geo.setAttribute('color', new T.BufferAttribute(this.col, 3));
    this.geo.setIndex(new T.BufferAttribute(idx, 1));
    this.geo.setDrawRange(0, 0);
    this.mesh = new T.Mesh(this.geo, new T.MeshBasicMaterial({ vertexColors: true, toneMapped: false, side: T.DoubleSide }));
    this.mesh.frustumCulled = false;
  }
  Ribbon.prototype.reset = function () { this.n = 0; this.last = null; this.prevDir = null; this.geo.setDrawRange(0, 0); };
  Ribbon.prototype.push = function (x, y, color) {
    if (this.n >= this.cap) return;
    if (this.last) {
      var dx = x - this.last[0], dy = y - this.last[1], len = Math.hypot(dx, dy);
      if (len < 0.0004) return;
      this.prevDir = [dx / len, dy / len];
    }
    var d = this.prevDir || [1, 0], nx = -d[1], ny = d[0], r = this.r, z = this.z, i = this.n * 12;
    var p = this.pos, c = this.col;
    var v = [[x, y, z + r], [x + nx * r, y + ny * r, z], [x, y, z - r], [x - nx * r, y - ny * r, z]];
    for (var k = 0; k < 4; k++) {
      p[i + k * 3] = v[k][0]; p[i + k * 3 + 1] = v[k][1]; p[i + k * 3 + 2] = v[k][2];
      c[i + k * 3] = color[0]; c[i + k * 3 + 1] = color[1]; c[i + k * 3 + 2] = color[2];
    }
    if (this.n === 1) {                      // align the first ring with the first direction
      for (var q = 0; q < 4; q++) {
        var j = q * 3;
        var vv = [[this.last[0], this.last[1], z + r], [this.last[0] + nx * r, this.last[1] + ny * r, z],
                  [this.last[0], this.last[1], z - r], [this.last[0] - nx * r, this.last[1] - ny * r, z]][q];
        p[j] = vv[0]; p[j + 1] = vv[1]; p[j + 2] = vv[2];
      }
    }
    this.last = [x, y];
    this.n++;
    this.geo.attributes.position.needsUpdate = true;
    this.geo.attributes.color.needsUpdate = true;
    this.geo.setDrawRange(0, Math.max(0, this.n - 1) * 24);
  };

  function dashedRibbon(points, radius, z, color, on, off) {
    // points: [[x,y]...]; build separate dash meshes in one group
    var g = new T.Group(), i = 0;
    while (i < points.length - 1) {
      var seg = points.slice(i, Math.min(points.length, i + on + 1));
      if (seg.length >= 2) {
        var rb = new Ribbon(seg.length, radius, z);
        seg.forEach(function (p) { rb.push(p[0], p[1], color); });
        g.add(rb.mesh);
      }
      i += on + off;
    }
    return g;
  }

  /* ------------------------------------------------------------------------------------ */
  function Scene3D(container, opts) {
    opts = opts || {};
    this.container = container;
    this.scene3 = null;
    this.ready = false;
    this.error = null;
    this.mode = 'fixed';
    this.angles = [0, 0];
    this.anchors = {};
    this.time = 0;
    var self = this;
    try {
      self.renderer = new T.WebGLRenderer({ antialias: true, alpha: false, powerPreference: 'high-performance', preserveDrawingBuffer: !!opts.preserve });
      if (!self.renderer.getContext()) throw new Error('no WebGL context');
    } catch (e) {
      self.error = e;
      return;
    }
    var r = self.renderer;
    r.setPixelRatio(Math.min(window.devicePixelRatio || 1, 2));
    r.outputColorSpace = T.SRGBColorSpace;
    r.toneMapping = T.ACESFilmicToneMapping;
    r.toneMappingExposure = 1.12;
    r.shadowMap.enabled = true;
    r.shadowMap.type = T.PCFShadowMap;
    r.domElement.setAttribute('aria-label', '3D view of the simulated arm');
    r.domElement.className = 'gl';
    container.appendChild(r.domElement);

    var scene = (self.scene3 = new T.Scene());
    scene.background = new T.Color(0x060b12);
    scene.fog = new T.Fog(0x060b12, 4.5, 11);
    self.camera = new T.PerspectiveCamera(32, 1.6, 0.05, 40);
    self.camHome = { pos: new T.Vector3(1.55, 0.55, 1.75), target: new T.Vector3(0.22, -0.12, 0.05) };
    self.buildEnvironment();
    self.buildLights();
    self.buildCell();
    self.buildTable();
    self.buildArm();
    self.buildMarkers();
    self.buildTrails();
    self.setCameraHome();
    self.controls = new T.OrbitControls(self.camera, r.domElement);
    self.controls.enableDamping = true;
    self.controls.target.copy(self.camHome.target);
    self.controls.enabled = false;
    self.controls.maxPolarAngle = Math.PI * 0.49;
    self.controls.minDistance = 0.9;
    self.controls.maxDistance = 6;
    self.resize();
    self.ready = true;
  }

  var P = Scene3D.prototype;

  P.buildEnvironment = function () {
    var env = new T.Scene();
    env.background = new T.Color(0x0a1220);
    var room = new T.Mesh(new T.BoxGeometry(14, 6, 14), new T.MeshBasicMaterial({ color: 0x0d1624, side: T.BackSide }));
    env.add(room);
    function panel(w, h, x, y, z, color, mult, ry) {
      var m = new T.Mesh(new T.PlaneGeometry(w, h), new T.MeshBasicMaterial({ color: new T.Color(color).multiplyScalar(mult), side: T.DoubleSide }));
      m.position.set(x, y, z); m.rotation.y = ry || 0; env.add(m);
    }
    panel(5, 1.6, -2.5, 2.9, 3.5, 0xfff4e6, 9, 0.35);       // key softbox, front left
    panel(1.4, 2.8, 4, 1.2, -1, 0xcfe8ff, 5, -Math.PI / 2);   // cool window, right
    panel(6, 0.25, 0, 2.9, -5, 0x2fe6ff, 7, 0);             // cyan strip, back
    panel(3, 0.2, -4, 1.0, 1, 0x2fe6ff, 4, Math.PI / 2);
    panel(4, 4, 0, 3.1, 0, 0xffffff, 1.4, 0);               // soft ceiling
    var pm = new T.PMREMGenerator(this.renderer);
    this.envTex = pm.fromScene(env, 0.03).texture;
    this.scene3.environment = this.envTex;
    this.scene3.environmentIntensity = 1.0;
    pm.dispose();
  };

  P.buildLights = function () {
    var s = this.scene3;
    s.add(new T.HemisphereLight(0x8fb4e8, 0x0a0f18, 0.72));
    var key = new T.SpotLight(0xfff0dd, 115, 14, 0.62, 0.7, 1.6);
    key.position.set(-1.1, 3.1, 2.6);
    key.target.position.set(0.3, -0.3, 0);
    key.castShadow = true;
    key.shadow.mapSize.set(2048, 2048);
    key.shadow.bias = -0.00025;
    key.shadow.normalBias = 0.01;
    key.shadow.radius = 5;
    key.shadow.camera.near = 1.5; key.shadow.camera.far = 9;
    s.add(key); s.add(key.target);
    var rim = new T.PointLight(0x2fe6ff, 7, 6, 1.8);
    rim.position.set(1.4, 0.7, -1.3); s.add(rim);
    var rim2 = new T.PointLight(0x3a7bff, 5, 6, 1.8);
    rim2.position.set(-1.6, 0.9, -0.6); s.add(rim2);
    this.tipLight = new T.PointLight(AMBER, 0, 1.2, 2);
    s.add(this.tipLight);
    this.keyLight = key;
  };

  P.buildCell = function () {
    var s = this.scene3;
    // floor: dark polished concrete, faint grid, light pool
    var floorMat = new T.MeshStandardMaterial({ color: 0x0f1824, roughness: 0.3, metalness: 0.4 });
    var floor = new T.Mesh(new T.PlaneGeometry(16, 16), floorMat);
    floor.rotation.x = -Math.PI / 2; floor.position.y = FLOOR_Y; floor.receiveShadow = true; s.add(floor);
    var grid = new T.GridHelper(12, 60, 0x1d5b73, 0x14323f);
    grid.position.y = FLOOR_Y + 0.002; grid.material.transparent = true; grid.material.opacity = 0.35; s.add(grid);
    var pool = new T.Mesh(new T.PlaneGeometry(6, 6), new T.MeshBasicMaterial({
      map: tex(256, 256, function (c, w, h) {
        var g = c.createRadialGradient(w / 2, h / 2, 4, w / 2, h / 2, w / 2);
        g.addColorStop(0, 'rgba(120,170,230,0.30)'); g.addColorStop(1, 'rgba(120,170,230,0)');
        c.fillStyle = g; c.fillRect(0, 0, w, h);
      }), transparent: true, depthWrite: false, blending: T.AdditiveBlending }));
    pool.rotation.x = -Math.PI / 2; pool.position.set(0.25, FLOOR_Y + 0.004, 0.15); s.add(pool);

    // hazard-stripe floor frame around the table footprint, glowing border
    var haz = tex(256, 256, function (c, w, h) {
      c.fillStyle = '#14171c'; c.fillRect(0, 0, w, h);
      c.fillStyle = '#f2c200';
      for (var i = -h; i < w + h; i += 64) { c.beginPath(); c.moveTo(i, h); c.lineTo(i + 32, h); c.lineTo(i + 32 + h, 0); c.lineTo(i + h, 0); c.fill(); }
    });
    haz.wrapS = haz.wrapT = T.RepeatWrapping;
    var hm = new T.MeshStandardMaterial({ map: haz, roughness: 0.5, metalness: 0.1, emissive: 0xf2c200, emissiveMap: haz, emissiveIntensity: 0.22 });
    var X0 = -0.95, X1 = 1.45, Z0 = -0.95, Z1 = 1.05, band = 0.28, y = FLOOR_Y + 0.006;
    function strip(x, z, w, d, rx, rz) {
      var m = new T.Mesh(new T.PlaneGeometry(w, d), hm.clone());
      m.material.map = haz.clone(); m.material.map.repeat.set(w / 0.45, d / 0.45); m.material.map.needsUpdate = true;
      m.material.emissiveMap = m.material.map;
      m.rotation.x = -Math.PI / 2; m.position.set(x, y, z); m.receiveShadow = true; s.add(m);
    }
    strip((X0 + X1) / 2, Z1 - band / 2, X1 - X0, band);
    strip((X0 + X1) / 2, Z0 + band / 2, X1 - X0, band);
    strip(X0 + band / 2, (Z0 + Z1) / 2, band, Z1 - Z0 - 2 * band);
    strip(X1 - band / 2, (Z0 + Z1) / 2, band, Z1 - Z0 - 2 * band);
    var glowMat = new T.MeshBasicMaterial({ color: new T.Color(0xffd21f).multiplyScalar(1.6), toneMapped: false });
    [[(X0 + X1) / 2, Z1, X1 - X0, 0.012], [(X0 + X1) / 2, Z0, X1 - X0, 0.012], [X0, (Z0 + Z1) / 2, 0.012, Z1 - Z0], [X1, (Z0 + Z1) / 2, 0.012, Z1 - Z0]]
      .forEach(function (e) {
        var m = new T.Mesh(new T.PlaneGeometry(e[2], e[3]), glowMat);
        m.rotation.x = -Math.PI / 2; m.position.set(e[0], y + 0.002, e[1]); s.add(m);
      });

    // back wall: panels and light strips
    var wallTex = tex(1024, 512, function (c, w, h) {
      var g = c.createLinearGradient(0, 0, 0, h);
      g.addColorStop(0, '#101b2b'); g.addColorStop(1, '#070d15');
      c.fillStyle = g; c.fillRect(0, 0, w, h);
      c.strokeStyle = 'rgba(80,130,180,0.22)'; c.lineWidth = 2;
      for (var x = 0; x <= w; x += 128) { c.beginPath(); c.moveTo(x, 0); c.lineTo(x, h); c.stroke(); }
      c.strokeStyle = 'rgba(80,130,180,0.12)';
      for (var y = 96; y < h; y += 160) { c.beginPath(); c.moveTo(0, y); c.lineTo(w, y); c.stroke(); }
    });
    var wall = new T.Mesh(new T.PlaneGeometry(14, 4.5), new T.MeshStandardMaterial({ map: wallTex, roughness: 0.8, metalness: 0.3 }));
    wall.position.set(0.2, FLOOR_Y + 2.25, -2.9); wall.receiveShadow = true; s.add(wall);
    var strMat = new T.MeshBasicMaterial({ color: new T.Color(CYAN).multiplyScalar(2.4), toneMapped: false });
    [[-3.2, 1.95, 2.2], [0.6, 2.05, 3.0], [3.8, 1.9, 2.0]].forEach(function (p) {
      var m = new T.Mesh(new T.BoxGeometry(p[2], 0.05, 0.05), strMat); m.position.set(p[0], p[1], -2.85); s.add(m);
      var glow = new T.Mesh(new T.PlaneGeometry(p[2] + 0.6, 0.7), new T.MeshBasicMaterial({
        map: tex(64, 64, function (c, w, h) { var g = c.createRadialGradient(w / 2, h / 2, 1, w / 2, h / 2, w / 2); g.addColorStop(0, 'rgba(47,230,255,0.35)'); g.addColorStop(1, 'rgba(47,230,255,0)'); c.fillStyle = g; c.fillRect(0, 0, w, h); }),
        transparent: true, depthWrite: false, blending: T.AdditiveBlending }));
      glow.position.set(p[0], p[1] - 0.05, -2.82); s.add(glow);
    });

    // safety fence: yellow posts, wire mesh
    var meshTex = tex(256, 256, function (c, w, h) {
      c.clearRect(0, 0, w, h); c.strokeStyle = 'rgba(150,185,215,0.85)'; c.lineWidth = 3;
      for (var i = 0; i <= w; i += 32) { c.beginPath(); c.moveTo(i, 0); c.lineTo(i, h); c.stroke(); c.beginPath(); c.moveTo(0, i); c.lineTo(w, i); c.stroke(); }
    }, { repeat: [1, 1] });
    var postMat = new T.MeshStandardMaterial({ color: 0xd7a90c, roughness: 0.45, metalness: 0.4, emissive: 0x3a2d00 });
    function fence(x0, z0, x1, z1) {
      var len = Math.hypot(x1 - x0, z1 - z0), h = 1.35, mt = meshTex.clone();
      mt.repeat.set(len / 0.18, h / 0.18); mt.wrapS = mt.wrapT = T.RepeatWrapping; mt.needsUpdate = true;
      var pm = new T.Mesh(new T.PlaneGeometry(len, h), new T.MeshBasicMaterial({ map: mt, transparent: true, opacity: 0.35, depthWrite: false, side: T.DoubleSide }));
      pm.position.set((x0 + x1) / 2, FLOOR_Y + h / 2, (z0 + z1) / 2);
      pm.rotation.y = -Math.atan2(z1 - z0, x1 - x0); s.add(pm);
      var n = Math.max(2, Math.round(len / 0.9) + 1);
      for (var i = 0; i < n; i++) {
        var f = i / (n - 1), p = box(0.05, h + 0.05, 0.05, postMat, x0 + (x1 - x0) * f, FLOOR_Y + h / 2, z0 + (z1 - z0) * f);
        s.add(p);
      }
      [FLOOR_Y + 0.04, FLOOR_Y + h].forEach(function (yy) {
        var rail = box(len, 0.035, 0.035, postMat, (x0 + x1) / 2, yy, (z0 + z1) / 2, false);
        rail.rotation.y = -Math.atan2(z1 - z0, x1 - x0); s.add(rail);
      });
    }
    fence(-2.3, -1.75, 2.4, -1.75);
    fence(-2.3, -1.75, -2.3, 0.6);
    fence(2.4, -1.75, 2.4, 0.4);

    // control cabinet with a status screen
    var cabMat = new T.MeshStandardMaterial({ color: 0x3b4655, roughness: 0.55, metalness: 0.6 });
    var cab = box(0.55, 1.05, 0.38, cabMat, -1.55, FLOOR_Y + 0.525, -1.15); s.add(cab);
    var scr = box(0.2, 0.12, 0.01, new T.MeshBasicMaterial({ color: new T.Color(CYAN).multiplyScalar(1.3), toneMapped: false }), -1.47, FLOOR_Y + 0.82, -0.955, false);
    s.add(scr);
    var vents = tex(128, 128, function (c, w, h) { c.fillStyle = '#222b36'; c.fillRect(0, 0, w, h); c.fillStyle = '#0d131a'; for (var y = 8; y < h; y += 10) c.fillRect(8, y, w - 16, 4); });
    var vent = box(0.34, 0.3, 0.01, new T.MeshStandardMaterial({ map: vents, roughness: 0.7 }), -1.57, FLOOR_Y + 0.4, -0.955, false); s.add(vent);
  };

  P.buildTable = function () {
    var s = this.scene3, W = 1.5, D = 0.95, TH = 0.06;
    var holes = tex(512, 512, function (c, w, h) {
      c.fillStyle = '#4b5666'; c.fillRect(0, 0, w, h);
      var g = c.createLinearGradient(0, 0, w, h); g.addColorStop(0, 'rgba(255,255,255,0.06)'); g.addColorStop(1, 'rgba(0,0,0,0.10)');
      c.fillStyle = g; c.fillRect(0, 0, w, h);
      for (var x = 16; x < w; x += 32) for (var y = 16; y < h; y += 32) {
        c.fillStyle = '#0a0e13'; c.beginPath(); c.arc(x, y, 6.2, 0, 7); c.fill();
        c.strokeStyle = 'rgba(200,220,240,0.35)'; c.lineWidth = 1.4; c.beginPath(); c.arc(x, y, 7.6, 0, 7); c.stroke();
      }
    }, { repeat: [W / 0.4, D / 0.4] });
    var topMat = new T.MeshStandardMaterial({ map: holes, roughness: 0.38, metalness: 0.75 });
    var top = mesh(rplate(W, D, TH, 0.02, 0.006), topMat, 0.25, TABLE_Y - TH / 2, 0.0);
    top.rotation.x = Math.PI / 2;
    s.add(top);
    // rotate extrude: plate geometry is in xy with depth z; rotating puts depth along y
    var alu = new T.MeshStandardMaterial({ color: 0x8793a3, roughness: 0.4, metalness: 0.9 });
    var dark = new T.MeshStandardMaterial({ color: 0x1b222c, roughness: 0.5, metalness: 0.7 });
    // frame under the top
    var yTop = TABLE_Y - TH;
    [[-1, -1], [1, -1], [-1, 1], [1, 1]].forEach(function (c) {
      var leg = box(0.06, yTop - FLOOR_Y, 0.06, alu, 0.25 + c[0] * (W / 2 - 0.07), (yTop + FLOOR_Y) / 2, c[1] * (D / 2 - 0.07)); s.add(leg);
      var foot = box(0.11, 0.025, 0.11, dark, 0.25 + c[0] * (W / 2 - 0.07), FLOOR_Y + 0.0125, c[1] * (D / 2 - 0.07)); s.add(foot);
    });
    [[0, -1], [0, 1]].forEach(function (c) { s.add(box(W - 0.2, 0.05, 0.05, alu, 0.25, yTop - 0.06, c[1] * (D / 2 - 0.07))); });
    [[-1, 0], [1, 0]].forEach(function (c) { s.add(box(0.05, 0.05, D - 0.2, alu, 0.25 + c[0] * (W / 2 - 0.07), yTop - 0.06, 0)); });
    s.add(box(W - 0.2, 0.02, 0.4, dark, 0.25, FLOOR_Y + 0.38, 0));        // lower shelf
    // edge trim: cyan accent line along the front edge of the table top
    var trim = box(W - 0.06, 0.006, 0.006, new T.MeshBasicMaterial({ color: new T.Color(CYAN).multiplyScalar(1.8), toneMapped: false }), 0.25, TABLE_Y - TH + 0.012, D / 2 + 0.001, false);
    s.add(trim);

    // mast that carries the arm: base flange on the table, column behind the arm plane
    var steel = new T.MeshStandardMaterial({ color: 0x2a323d, roughness: 0.38, metalness: 0.85 });
    var white = this.matPaint = new T.MeshPhysicalMaterial({ color: 0xeaeff5, roughness: 0.3, metalness: 0.15, clearcoat: 0.7, clearcoatRoughness: 0.22 });
    this.matSteel = steel;
    var mast = mesh(new T.CylinderGeometry(0.06, 0.07, 0.58, 48), steel, 0, TABLE_Y + 0.29 + 0.03, -0.23); s.add(mast);
    var flange = mesh(new T.CylinderGeometry(0.15, 0.16, 0.03, 48), steel, 0, TABLE_Y + 0.015, -0.23); s.add(flange);
    for (var i = 0; i < 8; i++) {
      var a = i * Math.PI / 4, bolt = mesh(new T.CylinderGeometry(0.011, 0.011, 0.012, 14), alu, Math.cos(a) * 0.125, TABLE_Y + 0.036, -0.23 + Math.sin(a) * 0.125, false); s.add(bolt);
    }
    var cap = mesh(new T.CylinderGeometry(0.085, 0.075, 0.045, 48), steel, 0, 0.094, -0.23); s.add(cap);
    var br = mesh(rplate(0.095, 0.125, 0.15, 0.04, 0.006), white, 0, 0.0, -0.115); s.add(br);

    // pick stand (part) and place stand (pad): machined towers with a lit top plate
    this.pickStand = this.stand(0.55, -0.2, 'pick', 0xaab6c6);
    this.placeStand = this.stand(0.30, -0.02, 'place', 0x2fe6ff);
  };

  P.stand = function (x, tipY, kind, accent) {
    var s = this.scene3, topY = tipY - 0.0175, h = topY - TABLE_Y, g = new T.Group();
    var dark = new T.MeshStandardMaterial({ color: 0x59667a, roughness: 0.36, metalness: 0.85 });
    var alu = new T.MeshStandardMaterial({ color: 0xb4c0cf, roughness: 0.3, metalness: 0.9 });
    g.add(box(0.2, 0.02, 0.2, dark, 0, TABLE_Y + 0.01, 0));
    var col = mesh(new T.CylinderGeometry(0.036, 0.05, h - 0.04, 36), dark, 0, TABLE_Y + 0.02 + (h - 0.04) / 2, 0); g.add(col);
    var plate = mesh(rplate(0.12, 0.12, 0.018, 0.012, 0.004), alu, 0, topY - 0.009, 0); plate.rotation.x = Math.PI / 2; g.add(plate);
    if (kind === 'place') {
      var padGlow = new T.Mesh(new T.PlaneGeometry(0.1, 0.1), new T.MeshBasicMaterial({ color: new T.Color(CYAN).multiplyScalar(1.6), toneMapped: false, transparent: true, opacity: 0.85 }));
      padGlow.rotation.x = -Math.PI / 2; padGlow.position.y = topY + 0.0006; g.add(padGlow);
      var inner = new T.Mesh(new T.PlaneGeometry(0.082, 0.082), new T.MeshStandardMaterial({ color: 0x0d1822, roughness: 0.5, metalness: 0.5 }));
      inner.rotation.x = -Math.PI / 2; inner.position.y = topY + 0.0012; g.add(inner);
    } else {
      var ring = new T.Mesh(new T.RingGeometry(0.036, 0.04, 40), new T.MeshBasicMaterial({ color: new T.Color(0xaab6c6).multiplyScalar(1.2), toneMapped: false }));
      ring.rotation.x = -Math.PI / 2; ring.position.y = topY + 0.0008; g.add(ring);
    }
    g.position.set(x, 0, Z2);
    s.add(g);
    return g;
  };

  P.buildArm = function () {
    var s = this.scene3, w = 0.03, L1 = 0.4, L2 = 0.3;
    this.L = [L1, L2];
    var paint = this.matPaint;
    this.armMats = [paint];
    var dark = this.matHub = new T.MeshStandardMaterial({ color: 0x20262f, roughness: 0.35, metalness: 0.9, emissive: 0x000000 });
    var plate = this.matPlate = new T.MeshStandardMaterial({ color: 0x2a323d, roughness: 0.4, metalness: 0.7 });
    var led = this.matLed = new T.MeshBasicMaterial({ color: new T.Color(CYAN).multiplyScalar(2.0), toneMapped: false });
    var root = (this.arm = new T.Group());
    s.add(root);

    // shoulder housing
    root.add(cylZ(0.056, 0.11, dark, 0, 0, -0.02, 48));
    root.add(cylZ(0.04, 0.125, paint, 0, 0, -0.02, 48));
    var sled = new T.Mesh(new T.TorusGeometry(0.047, 0.0042, 12, 56), led); sled.position.z = 0.037; root.add(sled);

    // link 1
    var l1 = (this.link1 = new T.Group());
    root.add(l1);
    l1.add(mesh(stadiumGeom(L1, w, 0.05, 0.006), paint, 0, 0, 0));
    [-1, 1].forEach(function (sd) { l1.add(box(L1 * 0.42, 0.014, 0.004, plate, L1 * 0.52, 0, sd * 0.0255, false)); });
    // elbow: pin through both links, hub, led ring
    var elbow = (this.elbow = new T.Group());
    elbow.position.set(L1, 0, 0);
    l1.add(elbow);
    elbow.add(cylZ(0.046, 0.058, dark, 0, 0, 0.0, 48));
    elbow.add(cylZ(0.019, 0.125, this.matSteel, 0, 0, Z2 / 2 - 0.0, 28));
    elbow.add(cylZ(0.046, 0.058, dark, 0, 0, Z2, 48));
    var eled = new T.Mesh(new T.TorusGeometry(0.0385, 0.0036, 12, 48), led); eled.position.z = Z2 + 0.0305; elbow.add(eled);

    // link 2
    var l2 = (this.link2 = new T.Group());
    l2.position.z = Z2;
    elbow.add(l2);
    l2.add(mesh(stadiumGeom(L2, w, 0.05, 0.006), paint, 0, 0, 0));
    [-1, 1].forEach(function (sd) { l2.add(box(L2 * 0.4, 0.012, 0.004, plate, L2 * 0.45, 0, sd * 0.0255, false)); });
    // gripper: housing, two fingers pinching the part at the tip
    var gh = box(0.045, 0.05, 0.07, dark, L2 - 0.06, 0, 0);
    l2.add(gh);
    this.fingers = [];
    var self = this;
    [-1, 1].forEach(function (sd) {
      var f = box(0.05, 0.026, 0.008, this.matSteel, L2 - 0.012, 0, sd * 0.022);
      l2.add(f); self.fingers.push(f);
    }, this);
    this.tipPulse = new T.Mesh(new T.RingGeometry(0.03, 0.042, 48), new T.MeshBasicMaterial({ color: new T.Color(AMBER).multiplyScalar(2.2), toneMapped: false, transparent: true, opacity: 0.0, depthWrite: false, side: T.DoubleSide }));
    this.tipPulse.position.set(L2, 0, 0.0);
    l2.add(this.tipPulse);

    // collars, cable harness and a soft glow behind the LED rings (decoration only)
    var cable = new T.MeshStandardMaterial({ color: 0x0c1015, roughness: 0.55, metalness: 0.2 });
    function band(g, x) { g.add(box(0.012, 2 * w - 0.0005, 0.0505, dark, x, 0, 0, false)); }
    [0.07, L1 - 0.07].forEach(function (x) { band(l1, x); });
    [0.07, L2 - 0.075].forEach(function (x) { band(l2, x); });
    function harness(g, L, z) {
      var cv = new T.CatmullRomCurve3([new T.Vector3(0.05, w + 0.004, z), new T.Vector3(L * 0.35, w + 0.016, z), new T.Vector3(L * 0.7, w + 0.012, z), new T.Vector3(L - 0.05, w + 0.004, z)]);
      g.add(mesh(new T.TubeGeometry(cv, 24, 0.0042, 8, false), cable, 0, 0, 0, false));
    }
    harness(l1, L1, 0.012); harness(l2, L2, 0.012);
    var glowTex = tex(64, 64, function (c, W, H) { var g = c.createRadialGradient(W / 2, H / 2, 1, W / 2, H / 2, W / 2); g.addColorStop(0, 'rgba(47,230,255,0.55)'); g.addColorStop(1, 'rgba(47,230,255,0)'); c.fillStyle = g; c.fillRect(0, 0, W, H); });
    this.glows = [];
    [[root, 0.0, 0.0, 0.05], [elbow, 0.0, 0.0, Z2 + 0.04]].forEach(function (e) {
      var sp = new T.Sprite(new T.SpriteMaterial({ map: glowTex, transparent: true, depthWrite: false, blending: T.AdditiveBlending, opacity: 0.6 }));
      sp.scale.set(0.2, 0.2, 1); sp.position.set(e[1], e[2], e[3]); e[0].add(sp); this.glows.push(sp);
    }, this);
    // pose at the observed fault: a translucent copy of the two links, set from a recorded sample
    var gm = new T.MeshBasicMaterial({ color: new T.Color(CYAN), transparent: true, opacity: 0.16, depthWrite: false });
    var gg = (this.faultGhost = new T.Group());
    var gl1 = new T.Group(), ge = new T.Group(), gl2 = new T.Group();
    gl1.add(mesh(stadiumGeom(L1, w, 0.05, 0.006), gm, 0, 0, 0, false));
    ge.position.set(L1, 0, 0); gl2.position.z = Z2;
    gl2.add(mesh(stadiumGeom(L2, w, 0.05, 0.006), gm, 0, 0, 0, false));
    gl1.add(ge); ge.add(gl2); gg.add(gl1); gg.visible = false; s.add(gg);
    this.ghostRot = [gl1, gl2];
    // the part
    var partMat = this.matPart = new T.MeshStandardMaterial({ color: 0xb9c3cf, roughness: 0.28, metalness: 0.95 });
    this.part = mesh(new T.BoxGeometry(0.035, 0.035, 0.035), partMat, 0, 0, 0);
    s.add(this.part);
    this.armMats.push(dark);
    this.armBase = { paint: paint.color.clone(), hub: dark.color.clone(), plate: plate.color.clone() };
  };

  P.buildMarkers = function () {
    var s = this.scene3;
    // keep-out volume, from the run's scene constants (set in setRun); placeholder built lazily
    this.keepout = new T.Group(); s.add(this.keepout);
    // beacon light on the table
    var bg = (this.beacon = new T.Group());
    var pole = mesh(new T.CylinderGeometry(0.008, 0.008, 0.2, 12), this.matSteel, 0, 0.1, 0);
    bg.add(pole);
    this.lamps = [];
    var cols = [GREEN, AMBER, RED];
    for (var i = 0; i < 3; i++) {
      var m = new T.MeshStandardMaterial({ color: 0x1d2630, emissive: cols[2 - i], emissiveIntensity: 0.0, roughness: 0.3, metalness: 0.1 });
      var lamp = mesh(new T.CylinderGeometry(0.024, 0.024, 0.04, 24), m, 0, 0.215 + i * 0.043, 0);
      bg.add(lamp); this.lamps.push({ mat: m, color: cols[2 - i] });
    }
    bg.add(mesh(new T.CylinderGeometry(0.03, 0.036, 0.03, 24), this.matSteel, 0, 0.012, 0));
    bg.position.set(0.88, TABLE_Y, -0.34);
    s.add(bg);
    this.beaconLight = new T.PointLight(GREEN, 0.06, 0.7, 2);
    this.beaconLight.position.set(0.88, TABLE_Y + 0.3, -0.3); s.add(this.beaconLight);
    // x marker where the rejected path enters the box
    this.xMark = new T.Group();
    var xm = new T.MeshBasicMaterial({ color: new T.Color(RED).multiplyScalar(1.8), toneMapped: false, depthTest: false, transparent: true });
    [-1, 1].forEach(function (sd) {
      var bar = new T.Mesh(new T.BoxGeometry(0.075, 0.012, 0.012), xm); bar.rotation.z = sd * Math.PI / 4; bar.renderOrder = 10; this.xMark.add(bar);
    }, this);
    this.xMark.visible = false; s.add(this.xMark);
  };

  P.buildTrails = function () {
    this.trail = new Ribbon(9000, 0.0055, Z2);
    this.scene3.add(this.trail.mesh);
    this.ghostGroup = new T.Group(); this.scene3.add(this.ghostGroup);
  };

  /** Install the run's constants: keep-out box, scene geometry, rejected path. */
  P.setRun = function (run) {
    var sc = run.header.scene;
    this.scene = sc;
    // keep-out volume
    var k = this.keepout;
    while (k.children.length) k.remove(k.children[0]);
    var b = sc.box, w = b[2] - b[0], h = b[3] - b[1], d = 0.26, cx = (b[0] + b[2]) / 2, cy = (b[1] + b[3]) / 2, cz = 0.07;
    var hatch = tex(128, 128, function (c, W, H) {
      c.clearRect(0, 0, W, H); c.strokeStyle = 'rgba(255,90,100,0.85)'; c.lineWidth = 5;
      for (var i = -H; i < W + H; i += 26) { c.beginPath(); c.moveTo(i, H); c.lineTo(i + H, 0); c.stroke(); }
    });
    hatch.wrapS = hatch.wrapT = T.RepeatWrapping; hatch.repeat.set(2.2, 2.2);
    var vol = new T.Mesh(new T.BoxGeometry(w, h, d), new T.MeshBasicMaterial({ color: new T.Color(0xff2a3c), transparent: true, opacity: 0.16, depthWrite: false }));
    vol.position.set(cx, cy, cz); vol.renderOrder = 3; k.add(vol);
    var hat = new T.Mesh(new T.BoxGeometry(w + 0.001, h + 0.001, d + 0.001), new T.MeshBasicMaterial({ map: hatch, transparent: true, opacity: 0.55, depthWrite: false, toneMapped: false }));
    hat.position.set(cx, cy, cz); hat.renderOrder = 4; k.add(hat);
    var edges = new T.LineSegments(new T.EdgesGeometry(new T.BoxGeometry(w, h, d)), new T.LineBasicMaterial({ color: new T.Color(RED).multiplyScalar(1.6), toneMapped: false }));
    edges.position.set(cx, cy, cz); k.add(edges);
    this.anchors.keepout = new T.Vector3(cx, cy - h / 2, cz + d / 2);
    this.keepBox = { x0: b[0], x1: b[2], y0: b[1], y1: b[3], z0: cz - d / 2, z1: cz + d / 2 };
    // rejected ghost path
    while (this.ghostGroup.children.length) this.ghostGroup.remove(this.ghostGroup.children[0]);
    this.ghostGroup.visible = false; this.xMark.visible = false; this.rejectAnchor = null;
    var plan = run.check && run.check.plan;
    if (plan && plan.reject && plan.reject.path_theta) {
      var pts = [], hit = null;
      plan.reject.path_theta.forEach(function (q) {
        var f = KC.ring.fk(q[0], q[1], sc.L1, sc.L2);
        pts.push([f.tx, f.ty]);
        if (!hit && f.tx > b[0] && f.tx < b[2] && f.ty > b[1] && f.ty < b[3]) hit = [f.tx, f.ty];
      });
      this.ghostGroup.add(dashedRibbon(pts, 0.0042, Z2, [1.0, 0.2, 0.28], 3, 2));
      if (hit) { this.xMark.position.set(hit[0], hit[1], Z2 + 0.02); this.rejectAnchor = new T.Vector3(hit[0], hit[1], Z2 + 0.02); }
    }
    // pick and place anchors
    var pk = (plan && plan.pick_tip) || [0.55, -0.2], pl = (plan && plan.place_tip) || [0.30, -0.02];
    this.pickTip = pk; this.placeTip = pl;
    this.pickStand.position.set(pk[0], 0, Z2);
    this.placeStand.position.set(pl[0], 0, Z2);
    this.anchors.pick = new T.Vector3(pk[0], pk[1] - 0.03, Z2 + 0.06);
    this.anchors.place = new T.Vector3(pl[0], pl[1] - 0.03, Z2 + 0.06);
    this.resetTrail();
  };

  P.setFaultGhost = function (th) {
    this.faultGhost.visible = !!th;
    if (th) { this.ghostRot[0].rotation.z = th[0]; this.ghostRot[1].rotation.z = th[1]; }
  };
  P.showReject = function (on) {
    this.ghostGroup.visible = !!on;
    this.xMark.visible = !!on && !!this.rejectAnchor;
  };
  P.resetTrail = function () { this.trail.reset(); };
  P.pushTrail = function (x, y, mode) {
    var c = mode === 1 ? [1.0, 0.82, 0.12] : mode === 2 ? [1.0, 0.82, 0.12] : [0.22, 0.94, 0.54];
    this.trail.push(x, y, c);
  };

  /** Apply one sample to the arm. st: {th1, th2, mode (0 run, 1 brake, 2 hold), stale, blk} */
  P.setPose = function (st) {
    this.link1.rotation.z = st.th1;
    this.link2.rotation.z = st.th2;
    this.angles = [st.th1, st.th2];
  };
  /** Angles read back from the scene graph (what was drawn), degrees. */
  P.getDrawnAngles = function () {
    return [this.link1.rotation.z * 180 / Math.PI, this.link2.rotation.z * 180 / Math.PI];
  };

  P.setLook = function (st, dt) {
    this.time += dt;
    var stale = !!st.stale, mode = st.mode;
    var paint = this.matPaint, hub = this.matHub;
    var grey = new T.Color(0x56606c);
    if (stale) {
      paint.color.copy(grey); paint.clearcoat = 0; paint.emissive.set(0x000000);
      hub.color.set(0x2a2f36); this.matLed.color.set(0x5a6570); this.glows.forEach(function (g) { g.material.opacity = 0.05; });
    } else {
      paint.color.copy(this.armBase.paint); paint.clearcoat = 0.7; hub.color.copy(this.armBase.hub);
      this.matLed.color.set(CYAN).multiplyScalar(2.0); this.glows.forEach(function (g) { g.material.opacity = 0.6; });
      if (mode === 1) {
        var p = 0.5 + 0.5 * Math.sin(this.time * 2 * Math.PI * 4.0);
        paint.emissive.set(AMBER); paint.emissiveIntensity = 0.4 + 0.6 * p;
      } else if (mode === 2) {
        paint.emissive.set(AMBER); paint.emissiveIntensity = 0.18;
      } else {
        paint.emissive.set(0x000000); paint.emissiveIntensity = 0;
      }
    }
    // tip pulse ring: billboard toward the camera
    var pulse = !stale && (mode === 1 || mode === 2);
    var tp = this.tipPulse;
    var f = mode === 1 ? (this.time * 3.0) % 1 : 0.5;
    tp.material.opacity = pulse ? (mode === 1 ? 0.35 + 0.65 * (1 - f) : 0.55) : 0;
    var sc = mode === 1 ? 1.0 + f * 2.6 : 1.5;
    tp.scale.set(sc, sc, 1);
    tp.lookAt(this.camera.position);
    this.tipLight.intensity = pulse ? (mode === 1 ? 3.0 : 0.8) : 0;
    this.tipLight.color.set(AMBER);
    var tipw = new T.Vector3(); this.link2.localToWorld(tipw.set(this.L[1], 0, 0));
    this.tipLight.position.copy(tipw).add(new T.Vector3(0, 0.12, 0.12));
    // beacon
    var beaconState = stale ? 'off' : (mode === 0 ? 'run' : 'hold');
    this.lamps[0].mat.emissiveIntensity = beaconState === 'run' ? 2.4 : 0.05;
    this.lamps[1].mat.emissiveIntensity = beaconState === 'hold' ? (mode === 1 ? 1.2 + 1.4 * (0.5 + 0.5 * Math.sin(this.time * 14)) : 2.4) : 0.05;
    this.lamps[2].mat.emissiveIntensity = 0.0;
    this.beaconLight.color.set(beaconState === 'hold' ? AMBER : GREEN);
    this.beaconLight.intensity = beaconState === "off" ? 0 : 0.06;
    // fingers and the part
    var holding = st.blk === 1;
    var gap = holding ? 0.0215 : 0.03;
    this.fingers[0].position.z = -gap; this.fingers[1].position.z = gap;
    var part = this.part;
    if (st.blk === 1) {
      this.link2.localToWorld(part.position.set(this.L[1], 0, 0));
      part.quaternion.setFromEuler(new T.Euler(0, 0, st.th1 + st.th2));
    } else if (st.blk === 2) {
      part.position.set(this.placeTip[0], this.placeTip[1], Z2); part.rotation.set(0, 0, 0);
    } else {
      part.position.set(this.pickTip[0], this.pickTip[1], Z2); part.rotation.set(0, 0, 0);
    }
    this.matPart.color.set(stale && holding ? 0x6b7480 : 0xb9c3cf);
  };

  P.setCameraHome = function () {
    var h = this.camHome, a = this.camera.aspect || 1.6;
    // pull back on narrow aspect ratios so the whole cell stays in frame
    var k = a >= 1.1 ? (a > 1.7 ? 1 - Math.min(0.2, (a - 1.7) * 0.32) : 1) : (1 + (1.1 - a) * 0.6);
    var dir = h.pos.clone().sub(h.target).multiplyScalar(k);
    this.camera.position.copy(h.target).add(dir);
    this.camera.lookAt(h.target);
  };
  P.setOrbit = function (on) {
    this.mode = on ? 'orbit' : 'fixed';
    this.controls.enabled = !!on;
    if (!on) { this.controls.target.copy(this.camHome.target); this.setCameraHome(); }
  };

  P.resize = function () {
    var c = this.container, w = Math.max(1, c.clientWidth), h = Math.max(1, c.clientHeight);
    this.renderer.setSize(w, h, false);
    this.camera.aspect = w / h;
    this.camera.updateProjectionMatrix();
    if (this.mode === 'fixed') this.setCameraHome();
  };

  /** World point -> CSS pixels in the container. */
  P.project = function (v) {
    var p = new T.Vector3(v.x, v.y, v.z).project(this.camera), c = this.container;
    return { x: (p.x * 0.5 + 0.5) * c.clientWidth, y: (-p.y * 0.5 + 0.5) * c.clientHeight, visible: p.z < 1 };
  };

  /** Screen bounds (CSS pixels in the container) of the projected keep-out volume, for placing callouts clear of it. */
  P.keepoutScreen = function () {
    var k = this.keepBox; if (!k) return null;
    var minX = 1e9, maxX = -1e9, minY = 1e9, maxY = -1e9, self = this;
    [k.x0, k.x1].forEach(function (x) { [k.y0, k.y1].forEach(function (y) { [k.z0, k.z1].forEach(function (z) {
      var q = self.project({ x: x, y: y, z: z });
      minX = Math.min(minX, q.x); maxX = Math.max(maxX, q.x); minY = Math.min(minY, q.y); maxY = Math.max(maxY, q.y);
    }); }); });
    return { minX: minX, maxX: maxX, minY: minY, maxY: maxY };
  };

  P.render = function () {
    if (this.mode === 'orbit') this.controls.update();
    this.renderer.render(this.scene3, this.camera);
  };

  P.screenshotDataUrl = function () { return this.renderer.domElement.toDataURL('image/png'); };

  KC.Scene3D = Scene3D;
})();
