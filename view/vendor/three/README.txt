three.bundle.js: three@0.187.0 (MIT, see LICENSE in this folder), minified, IIFE, exposes window.THREE
(all of the three.js core exports plus THREE.OrbitControls).

Why a bundle: three@0.187.0 ships no build/three.module.min.js (only unminified ES modules), and browsers
refuse ES-module imports over file://. One bundle keeps the page working offline from file://.

Recipe (run in a throwaway folder outside the repo, not in the repo):
  npm pack three@0.187.0 --ignore-scripts ; extract it to node_modules/three
  npm i esbuild --ignore-scripts
  entry.js:
    import * as THREE_NS from 'three';
    import { OrbitControls } from 'three/examples/jsm/controls/OrbitControls.js';
    window.THREE = Object.assign({}, THREE_NS, { OrbitControls });
  esbuild entry.js --bundle --minify --format=iife --legal-comments=none --outfile=three.bundle.js
No CDN is used at run time.
