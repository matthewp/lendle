import { cloudflare } from "@cloudflare/vite-plugin";
import { cgull } from "create-cgull/vite";
import { defineConfig } from "vite";

// public/ holds the stylesheet, fonts and _headers; every page is the C
// program in src/.
export default defineConfig({
	plugins: [cgull(), cloudflare()],
	// The local preview is shown through a cloudflared quick tunnel.
	preview: { allowedHosts: [".trycloudflare.com"] },
});
