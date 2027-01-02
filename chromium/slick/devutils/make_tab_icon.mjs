import fs from 'fs';
// Slick's wheel, drawn for a tab. Writes w16.svg and w32.svg, which become resources/art/favicon_ntp_*.png: the tire from the side, its stripe, the rim and the compass needle. How light a part is, is how solid it is.
const svg = (px) => {
  const k = px <= 16 ? 1.35 : 1;
  const stripe = 105 * k, rim = 80 * k, n = 92 * k;
  const d = `M ${1340} ${700} L ${1160 + n} ${960 + n*.72} L 975 1235 L ${1160 - n} ${960 - n*.72} Z`;
  return `<svg xmlns="http://www.w3.org/2000/svg" width="${px}" height="${px}" viewBox="206 196 1520 1520">
  <g fill="#7d838c">
   <path opacity=".5" fill-rule="evenodd" d="M1167 222 C 900 222 660 250 520 340 C 330 470 237 720 237 955 C 237 1200 330 1440 520 1560 C 660 1650 900 1690 1167 1690 A 527 734 0 0 1 1167 222 Z"/>
   <path opacity=".78" fill-rule="evenodd" d="M1167 222 A 527 734 0 0 1 1167 1690 A 527 734 0 0 1 1167 222 Z M1190 ${955-560} A 395 560 0 0 0 1190 ${955+560} A 395 560 0 0 0 1190 ${955-560} Z"/>
   <path opacity=".22" d="M1190 395 A 395 560 0 0 0 1190 1515 A 395 560 0 0 0 1190 395 Z"/>
   <path opacity="1" d="${d}"/>
  </g>
  <ellipse cx="1190" cy="955" rx="395" ry="560" fill="none" stroke="#7d838c" stroke-width="${stripe}"/>
  </svg>`;
};
for (const p of [16,32]) fs.writeFileSync(`w${p}.svg`, svg(p));
