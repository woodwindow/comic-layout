<script lang="ts">
  export let page = 1;
  export let instance = 'main';
  $: hatch = `hatch-${instance}-${page}`;
  $: dots = `dots-${instance}-${page}`;
</script>
<svg class="page-art" viewBox="0 0 420 594" fill="none" xmlns="http://www.w3.org/2000/svg" role="img" aria-label={`原创示例漫画第 ${page} 页`}>
  <defs>
    <pattern id={hatch} width="6" height="6" patternUnits="userSpaceOnUse" patternTransform="rotate(28)"><path d="M0 0v6" stroke="#6a6e6a" stroke-width="1"/></pattern>
    <pattern id={dots} width="5" height="5" patternUnits="userSpaceOnUse"><circle cx="1" cy="1" r=".65" fill="#6b6c65"/></pattern>
  </defs>
  <rect width="420" height="594" fill="#f9f7f0"/>
  {#if page % 3 === 1 && page < 30}
    <rect x="22" y="22" width="376" height="548" stroke="#292d29" stroke-width="1.4"/>
    <rect x="22" y="22" width="376" height="548" fill={`url(#${dots})`} opacity=".28"/>
    <circle cx="224" cy="210" r="111" fill="#f9f7f0" stroke="#2d322e" stroke-width="1.4"/>
    <circle cx="224" cy="210" r="101" stroke="#2d322e" stroke-width=".8"/>
    <circle cx="224" cy="210" r="84" fill={`url(#${hatch})`} stroke="#2d322e"/>
    <circle cx="224" cy="210" r="75" fill="#f9f7f0" stroke="#2d322e" stroke-width="2"/>
    <path d="m55 271 329-122M62 285 390 163" stroke="#2d322e" stroke-width="1.3"/>
    <path d="M22 487 131 448l78 8 56-31 133 56v89H22Z" fill="#d7d7cd" stroke="#2d322e"/>
    <g stroke="#2d322e" stroke-width="1.3">
      <path d="M35 547V401l39-15 30 22v139M74 386v161M106 547V354l43-23 28 18v198M149 331v216M182 547V280l29-16 34 21v262M211 264v283M254 547V377l32-13 32 17v166M286 364v183M327 547V425l24-16 31 20v118" fill="#f9f7f0"/>
      <path d="m35 423 39-14 30 20m-69 22 39-14 30 20m2-78 43-23 28 18m-71 24 43-23 28 18m-71 24 43-23 28 18m5-107 29-16 34 21m-63 22 29-16 34 21m-63 22 29-16 34 21m9 53 32-13 32 17m-64 22 32-13 32 17"/>
      <path d="M22 547h376M22 554h376M28 563h364"/>
    </g>
    <rect x="39" y="40" width="107" height="19" fill="#292d29"/>
    <text x="47" y="53" fill="#f9f7f0" font-family="monospace" font-size="9" letter-spacing="2">CHAPTER / 01</text>
    <text x="44" y="92" fill="#292d29" font-family="sans-serif" font-size="29" font-weight="700" letter-spacing="6">轨道来信</text>
    <text x="45" y="111" fill="#292d29" font-family="monospace" font-size="8" letter-spacing="3">LETTERS FROM THE ORBIT</text>
    <path d="M192 550v-26q7-9 14 0v26m-12-26v-13q5-7 10 0v13m-12 12-7 12m21-12 7 12" fill="#292d29" stroke="#292d29"/>
  {:else if page % 3 === 2}
    <g stroke="#313630" stroke-width="1.4">
      <rect x="22" y="22" width="376" height="195" fill="#e1e2d9"/>
      <circle cx="315" cy="85" r="37" fill="#f9f7f0"/>
      <path d="M22 172 125 120l75 40 100-29 98 36v50H22Z" fill={`url(#${hatch})`}/>
      <path d="M22 200h376M40 200v-54l22-12 24 10v56m14 0v-73l22-9 22 10v72m17 0v-38l25-8 25 10v36m23 0v-61l29-10 30 13v58m22 0v-45l28-14 27 17v42" fill="#f9f7f0"/>
      <path d="M22 186h376m-300 0 58-36 107 16 59-19 76 24"/>
      <rect x="22" y="230" width="177" height="163" fill="#333a34"/>
      <path d="m22 390 177-150m-155 153 155-132m-119 132 119-103m-82 103 82-72" stroke="#969a8e"/>
      <circle cx="113" cy="283" r="27" fill="#f9f7f0"/>
      <path d="m81 393 7-75 29-12 29 18 16 69" fill="#bfc3b6"/>
      <path d="m90 319 25 18 28-15M113 338v55"/>
      <rect x="212" y="230" width="186" height="163" fill="#f0efe6"/>
      <circle cx="307" cy="314" r="54" fill={`url(#${dots})`}/>
      <circle cx="307" cy="314" r="42" fill="#f9f7f0"/>
      <path d="m259 358 96-88m-80 102 94-87"/>
      <rect x="22" y="406" width="376" height="164" fill="#e6e5dc"/>
      <path d="M22 555 165 415l74 4 159 140M205 419v151M22 471h376M67 514h284M23 554h375"/>
      <path d="m166 462-6 41h33l-6-41Zm7-4v-12q5-6 10 0v12m-17 45-6 30m27-30 6 30" fill="#2e342f"/>
      <path d="m247 469-6 39h30l-6-39Zm7-4v-11q5-7 10 0v11m-17 43-5 28m24-28 5 28" fill="#2e342f"/>
      <ellipse cx="75" cy="262" rx="37" ry="19" fill="#f9f7f0"/>
      <ellipse cx="333" cy="438" rx="40" ry="17" fill="#f9f7f0"/>
    </g>
    <text x="48" y="264" fill="#292d29" font-size="8" font-family="sans-serif">你也收到了吗？</text>
    <text x="305" y="441" fill="#292d29" font-size="8" font-family="sans-serif">来自轨道的信。</text>
  {:else}
    <g stroke="#30352e" stroke-width="1.4">
      <rect x="22" y="22" width="376" height="120" fill="#e2e1d7"/>
      <path d="m22 117 93-44 51 18 87-40 145 61v30H22Z" fill={`url(#${hatch})`}/>
      <path d="M22 126h376m-355-3 46-26 49 5 80-34 84 27 96 10"/>
      <rect x="22" y="155" width="376" height="256" fill="#f9f7f0"/>
      <circle cx="205" cy="284" r="108" fill={`url(#${dots})`}/>
      <circle cx="205" cy="284" r="96" fill="#f9f7f0"/>
      <circle cx="205" cy="284" r="80" stroke-width="5"/>
      <circle cx="205" cy="284" r="69"/>
      <path d="M22 384 132 246h42l74 165m-182 0 83-140h19l64 140M205 155v60m0 138v58M22 284h104m159 0h113"/>
      <path d="m205 223 14 35 37 5-27 24 8 37-32-19-32 19 8-37-27-24 37-5Z" fill="#e6e3d8"/>
      <rect x="22" y="424" width="179" height="146" fill="#343a33"/>
      <path d="m22 570 179-130M22 539l158-115M53 570l148-106" stroke="#747d71"/>
      <rect x="216" y="424" width="182" height="146" fill="#e7e5dc"/>
      <path d="M216 555h182m-182-24h182m-182-24h182M270 424v146M342 424v146"/>
      <path d="m276 550 8-45 21-7 23 11 7 41m-47-46v-20q11-12 22 0v20" fill="#2e342f"/>
      <ellipse cx="105" cy="458" rx="52" ry="18" fill="#f9f7f0"/>
    </g>
    <text x="68" y="461" fill="#292d29" font-size="8" font-family="sans-serif">下一站，地球。</text>
  {/if}
  <text x="210" y="585" text-anchor="middle" font-family="monospace" font-size="9" fill="#4f544a">{String(page).padStart(2,'0')}</text>
</svg>
