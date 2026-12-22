import { cloudflare } from "@cloudflare/vite-plugin";
import { cgull } from "create-cgull/vite";
import { defineConfig } from "vite";
import { playWasm } from "./play-wasm.mjs";

// public/ holds the stylesheet, fonts, _headers and the playground's
// script; every page is the C program in src/. The playground's lendle
// (public/play/lendle-*) is fetched from its GitHub release first.
export default defineConfig({
	plugins: [
		{ name: "lendle-playground", buildStart: () => playWasm() },
		cgull(),
		cloudflare(),
	],
	// The local preview is shown through a cloudflared quick tunnel.
	preview: { allowedHosts: [".trycloudflare.com"] },
});
