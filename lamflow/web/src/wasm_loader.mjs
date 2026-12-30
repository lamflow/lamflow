import initWasmModule, * as wasmBindings from "../dist/pkg-web/lamflow_web.js";

let initialized = false;
let initPromise = null;
let cachedMemory = null;

function isNodeRuntime() {
  return (
    typeof process !== "undefined" &&
    process.versions != null &&
    typeof process.versions.node === "string"
  );
}

/**
 * Initialize the LamFlow WebAssembly runtime. Safe to call multiple times concurrently.
 *
 * @param {object} [options]
 * @param {string | URL | ArrayBuffer | Uint8Array | WebAssembly.Module | Response} [options.wasm]
 *   Optional override for the .wasm binary URL, bytes, or compiled module.
 */
export async function initLamflow(options = {}) {
  if (initialized) {
    return wasmBindings;
  }
  if (initPromise) {
    await initPromise;
    return wasmBindings;
  }

  initPromise = (async () => {
    let source = options.wasm;
    if (source === undefined) {
      const defaultUrl = new URL("../dist/pkg-web/lamflow_web_bg.wasm", import.meta.url);
      if (isNodeRuntime() && defaultUrl.protocol === "file:") {
        const { readFile } = await import("node:fs/promises");
        source = await readFile(defaultUrl);
      } else {
        source = defaultUrl;
      }
    }
    const exportsObj = await initWasmModule({ module_or_path: source });
    cachedMemory = exportsObj?.memory ?? wasmBindings.wasm_memory();
    initialized = true;
  })();

  try {
    await initPromise;
  } catch (err) {
    initPromise = null;
    throw err;
  }
  return wasmBindings;
}

export function isInitialized() {
  return initialized;
}

export function getWasm() {
  if (!initialized) {
    throw new Error("LamFlow WebAssembly runtime is not initialized; call await initLamflow() first");
  }
  return wasmBindings;
}

/**
 * Return the live WebAssembly.Memory instance backing LamFlow's linear memory heap.
 * Note: always read `.buffer` freshly when constructing views because `memory.grow()`
 * detaches previously captured ArrayBuffer references.
 */
export function getWasmMemory() {
  const wasm = getWasm();
  if (!cachedMemory) {
    cachedMemory = wasm.wasm_memory();
  }
  return cachedMemory;
}
