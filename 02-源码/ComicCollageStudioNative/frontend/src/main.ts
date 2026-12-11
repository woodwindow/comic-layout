/**
 * Entry point.
 *
 * Mounts the shell.  Svelte 5's `mount` replaces the old `new App({ target })` form.
 */
import './app.css';
import App from './App.svelte';
import { mount } from 'svelte';

const target = document.getElementById('app');
if (target === null) {
  // A missing mount point means the embedded index.html and this bundle disagree; fail
  // loudly rather than rendering nothing.
  throw new Error('缺少 #app 挂载点。');
}

mount(App, { target });
