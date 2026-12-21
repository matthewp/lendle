import { defineConfig } from "cf/config";

// Deployed by Workers Builds from main (root directory site/) to
// lendle.cgull.org. Branch previews are off: <branch>.lendle.cgull.org
// would be two levels under cgull.org, which its certificate doesn't cover.
export default defineConfig({
	worker: {
		name: "lendle-site",
		compatibilityDate: "2026-12-21",
		// Written by cgull's Vite plugin, which compiles src/ first.
		entrypoint: "./build/worker.js",
		domains: [{ hostname: "lendle.cgull.org", production: true, previews: false }],
		workersDev: false,
	},
});
