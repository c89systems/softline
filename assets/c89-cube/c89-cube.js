(() => {
  const stage = document.querySelector("[data-cube-stage]");
  const model = window.C89CubeModel;
  const three = window.THREE;
  if (!stage || !model || !three) return;

  const canvas = stage.querySelector("canvas");
  const vertexShader = `
    varying vec3 vPosition;
    varying vec3 vNormal;
    void main() {
      vPosition = (modelMatrix * vec4(position, 1.0)).xyz;
      vNormal = mat3(modelMatrix) * normal;
      gl_Position = projectionMatrix * viewMatrix * vec4(vPosition, 1.0);
    }
  `;
  const vector3 = (values) => new three.Vector3(...values);

  function geometry({ positions, indices }) {
    const mesh = new three.BufferGeometry();
    mesh.setAttribute("position", new three.Float32BufferAttribute(positions, 3));
    mesh.setIndex(indices);
    mesh.computeVertexNormals();
    return mesh;
  }

  function solid(pigment, inlay) {
    return new three.ShaderMaterial({
      side: inlay ? three.DoubleSide : three.FrontSide,
      vertexShader,
      uniforms: {
        pigment: { value: new three.Color(pigment) },
        backing: { value: new three.Color("#17202d") },
        inlay: { value: inlay },
      },
      fragmentShader: `
        varying vec3 vNormal;
        uniform vec3 pigment;
        uniform vec3 backing;
        uniform bool inlay;
        void main() {
          vec3 normal = normalize(vNormal) * (gl_FrontFacing ? 1.0 : -1.0);
          float key = max(dot(normal, normalize(vec3(-0.45, -0.75, 0.48))), 0.0);
          float fill = max(dot(normal, normalize(vec3(0.55, -0.77, -0.32))), 0.0);
          vec3 color = inlay && !gl_FrontFacing ? backing : pigment;
          gl_FragColor = vec4(color * (0.44 + 0.42 * key + 0.55 * fill), 1.0);
          #include <colorspace_fragment>
        }
      `,
    });
  }

  function glass(side, rear) {
    const cardVectors = (key) => ({ value: model.cards.map((card) => new three.Vector4(...card[key])) });
    return new three.ShaderMaterial({
      side,
      transparent: true,
      depthWrite: false,
      vertexShader,
      defines: { CARD_COUNT: model.cards.length },
      uniforms: {
        towardCamera: { value: vector3(model.view.direction) },
        headOnRays: { value: model.headOnRays.map(vector3) },
        centers: { value: model.cards.map(({ center, strength }) => new three.Vector4(...center, strength)) },
        normals: { value: model.cards.map(({ normal }) => vector3(normal)) },
        rights: cardVectors("right"),
        ups: cardVectors("up"),
        rear: { value: rear },
      },
      fragmentShader: `
        varying vec3 vPosition;
        varying vec3 vNormal;
        uniform vec3 towardCamera;
        uniform vec3 headOnRays[3];
        uniform vec4 centers[CARD_COUNT];
        uniform vec3 normals[CARD_COUNT];
        uniform vec4 rights[CARD_COUNT];
        uniform vec4 ups[CARD_COUNT];
        uniform float rear;

        float fade(float low, float high, float value) {
          float t = clamp((value - low) / (high - low), 0.0, 1.0);
          return t * t * t * (t * (6.0 * t - 15.0) + 10.0);
        }

        void main() {
          vec3 normal = normalize(vNormal);
          vec3 reflected = reflect(-towardCamera, normal);
          float upperFill = mix(0.018, 0.23, fade(-1.0, 1.0, dot(reflected, vec3(0.32, -0.46, 0.83))));
          float alignment = max(dot(reflected, headOnRays[0]),
            max(dot(reflected, headOnRays[1]), dot(reflected, headOnRays[2])));
          float illumination = upperFill + 0.16 * (1.0 - fade(0.809017, 0.987688, alignment));
          // Use the Blender scene's fixed studio cards, reflected in each plane.
          for (int i = 0; i < CARD_COUNT; i++) {
            float facing = dot(reflected, normals[i]);
            vec3 toCard = centers[i].xyz - vPosition;
            vec3 offset = dot(toCard, normals[i]) / max(facing, 0.02) * reflected - toCard;
            float across = abs(dot(offset, rights[i].xyz)) / rights[i].w;
            float height = abs(dot(offset, ups[i].xyz)) / ups[i].w;
            illumination += step(0.02, facing) * centers[i].w *
              (1.0 - fade(0.56, 1.1, across)) * (1.0 - fade(0.56, 1.1, height));
          }
          float incidence = 1.0 - clamp(abs(dot(towardCamera, normal)), 0.0, 1.0);
          float reflectance = (0.06 + 0.32 * pow(incidence, 3.4)) * rear;
          // Composite the reflections over the page's actual galaxy pixels.
          float alpha = min(0.62, 1.45 * pow(illumination * reflectance, 0.82));
          gl_FragColor = vec4(0.82, 0.87, 0.94, alpha);
        }
      `,
    });
  }

  function mount(renderer) {
    const scene = new three.Scene();
    const camera = new three.OrthographicCamera(-1, 1, 1, -1, 0.1, 100);
    camera.position.fromArray(model.view.position);
    camera.quaternion.fromArray(model.view.rotation).normalize();
    const pivot = new three.Group();
    scene.add(pivot);
    pivot.add(new three.Mesh(geometry(model.mesh.inlay), solid("#e8e8e8", true)));
    pivot.add(new three.Mesh(geometry(model.mesh.blue), solid("#6696ee", false)));
    // Keep the rear glass behind the near glass regardless of mesh sorting.
    const shell = geometry(model.mesh.glass);
    for (const [side, strength, order] of [[three.BackSide, 0.22, 1], [three.FrontSide, 1, 2]]) {
      const mesh = new three.Mesh(shell, glass(side, strength));
      mesh.renderOrder = order;
      pivot.add(mesh);
    }

    renderer.setClearColor(0, 0);
    renderer.outputColorSpace = three.SRGBColorSpace;
    let drawFailed = false;
    renderer.debug.onShaderError = () => { drawFailed = true; };
    const reducedMotion = window.matchMedia("(prefers-reduced-motion: reduce)");
    let available = true;
    let live = false;
    let inView = true;
    let lastFrame;

    function render() {
      try {
        renderer.render(scene, camera);
      } catch {
        drawFailed = true;
      }
      if (drawFailed) available = false;
      if (live !== available) {
        live = available;
        // Three.js queues the next frame after its callback returns.
        queueMicrotask(sync);
      }
    }

    function step(now) {
      if (lastFrame !== undefined) {
        const turn = 2 * Math.PI;
        pivot.rotation.z = (pivot.rotation.z + (now - lastFrame) * turn / (model.turnSeconds * 1000)) % turn;
      }
      lastFrame = now;
      render();
    }

    function sync() {
      stage.classList.toggle("is-live", live);
      lastFrame = undefined;
      renderer.setAnimationLoop(live && !reducedMotion.matches && inView && !document.hidden ? step : null);
    }

    function resize() {
      if (!available) return;
      const { width, height } = stage.getBoundingClientRect();
      if (width < 1 || height < 1) return;
      const aspect = width / height;
      const half = model.view.size / 2;
      camera.right = half * Math.max(aspect, 1);
      camera.left = -camera.right;
      camera.top = half * Math.max(1 / aspect, 1);
      camera.bottom = -camera.top;
      camera.updateProjectionMatrix();
      renderer.setPixelRatio(Math.min(window.devicePixelRatio || 1, 1.5));
      renderer.setSize(width, height, false);
      render();
    }

    resize();
    if (!available) {
      renderer.dispose();
      return;
    }
    sync();
    new ResizeObserver(resize).observe(stage);
    new IntersectionObserver(([entry]) => {
      inView = entry.isIntersecting;
      sync();
    }).observe(stage);
    document.addEventListener("visibilitychange", sync);
    reducedMotion.addEventListener("change", () => {
      if (reducedMotion.matches) {
        pivot.rotation.z = 0;
        if (live) render();
      }
      sync();
    });
    canvas.addEventListener("webglcontextlost", () => {
      available = false;
      live = false;
      sync();
    });
    canvas.addEventListener("webglcontextrestored", () => {
      drawFailed = false;
      available = true;
      resize();
    });
  }

  try {
    mount(new three.WebGLRenderer({ canvas, alpha: true, antialias: true, powerPreference: "low-power" }));
  } catch {
    // The static mark also covers browsers without a usable WebGL context.
  }
})();
