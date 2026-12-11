import { defineConfig } from 'vite';
import { svelte } from '@sveltejs/vite-plugin-svelte';
export default defineConfig({ plugins: [svelte()], base: './', build: {cssCodeSplit: false}, server: {port: 5184, strictPort: true} });
