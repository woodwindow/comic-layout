import { defineConfig } from 'vite';
import { svelte } from '@sveltejs/vite-plugin-svelte';

/**
 * Build configuration for the WebView2 shell.
 *
 * `base: './'` produces relative asset URLs, which is required because the packaged app
 * serves everything from a custom https origin via WebResourceRequested rather than from a
 * filesystem path.  Absolute "/assets/..." URLs happen to work too, but relative ones also
 * work under `vite preview`, which keeps the browser-side check honest.
 */
export default defineConfig({
  plugins: [svelte()],
  base: './',
  build: {
    target: 'chrome110',
    outDir: 'dist',
    emptyOutDir: true,
    sourcemap: false,
    assetsInlineLimit: 0,
    rollupOptions: {
      output: {
        // Stable, content-addressed asset names so the resource bridge can cache them.
        entryFileNames: 'assets/[name]-[hash].js',
        chunkFileNames: 'assets/[name]-[hash].js',
        assetFileNames: 'assets/[name]-[hash][extname]',
      },
    },
  },
  server: {
    strictPort: true,
    port: 5173,
  },
});
