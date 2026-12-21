import { defineConfig } from "cf/config";

// Not deployed yet; this runs locally (npm run build, then npm run preview).
export default defineConfig({
	worker: {
		name: "lendle-site",
		compatibilityDate: "2026-12-21",
		// Written by cgull's Vite plugin, which compiles src/ first.
		entrypoint: "./build/worker.js",
	},
});
