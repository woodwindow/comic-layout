import fs from 'node:fs';
import path from 'node:path';
const dir=path.resolve('dist');
let html=fs.readFileSync(path.join(dir,'index.html'),'utf8');
html=html.replace(/<script\b[^>]*src="([^"]+)"[^>]*><\/script>/g, (_,file)=>`<script type="module">${fs.readFileSync(path.join(dir,file),'utf8').replace(/<\/script/gi,'<\\/script')}</script>`);
html=html.replace(/<link\b[^>]*href="([^"]+\.css)"[^>]*>/g,(_,file)=>`<style>${fs.readFileSync(path.join(dir,file),'utf8')}</style>`);
fs.writeFileSync(path.join(dir,'双击预览.html'),html);
fs.writeFileSync(path.join(dir,'preview.html'),html);
console.log('独立预览已生成：dist/双击预览.html');
