import {Resvg} from '@resvg/resvg-js'; import fs from 'fs';
const s='fill="none" stroke="#fff" stroke-width="2.6" stroke-linecap="round" stroke-linejoin="round"', f='fill="#fff"';
const I={
music:`<path d="M-6 12V-12L12-16V8" ${s}/><circle cx="-11" cy="12" r="6" ${f}/><circle cx="7" cy="8" r="6" ${f}/>`,
dial:`<circle r="14" ${s}/><path d="M0-3V-11" ${s}/>`,
timer:`<circle r="15" ${s}/><path d="M0 0V-13A13 13 0 0 1 13 0z" ${f}/>`,
call:`<rect x="-6" y="-17" width="12" height="21" rx="6" ${f}/><path d="M-12-2a12 12 0 0 0 24 0M0 10v7" ${s}/>`,
settings:`<path d="M-15-8H15M-15 8H15" ${s}/><circle cx="-5" cy="-8" r="5.5" ${f}/><circle cx="6" cy="8" r="5.5" ${f}/>`,
play:`<path d="M-8-14L15 0-8 14z" ${f} stroke="#fff" stroke-width="3" stroke-linejoin="round"/>`,
pause:`<rect x="-12" y="-14" width="8" height="28" rx="2.5" ${f}/><rect x="4" y="-14" width="8" height="28" rx="2.5" ${f}/>`,
camera:`<rect x="-16" y="-10" width="22" height="20" rx="4" ${s}/><path d="M6-3L16-9V9L6 3" ${s}/>`,
hand:`<path d="M-8 6V-6M-2-3V-15M4-3V-13M10 3V-9M-8-6V-13" ${s}/><path d="M-8 5C-8 13-3 16 3 16C9 16 10 10 10 3" ${s}/>`,
leave:`<path d="M-17 5C-7-6 7-6 17 5L13 10L6 6V1C2-1-2-1-6 1V6L-13 10Z" ${f} stroke="#fff" stroke-width="2" stroke-linejoin="round"/>`,
sun:`<circle r="7" ${s}/><path d="M0-15V-12M0 12V15M-15 0H-12M12 0H15M-10.6-10.6L-8.5-8.5M8.5 8.5L10.6 10.6M-10.6 10.6L-8.5 8.5M8.5-8.5L10.6-10.6" ${s}/>`,
moon:`<path d="M6-13A12 12 0 1 0 13 6A9 9 0 0 1 6-13Z" ${s}/>`,
cloud:`<path d="M-9 10H9A7 7 0 0 0 8-4A10 10 0 0 0-11-1A6 6 0 0 0-9 10Z" ${s}/>`,
rain:`<path d="M-9 4H9A7 7 0 0 0 8-10A10 10 0 0 0-11-7A6 6 0 0 0-9 4Z" ${s}/><path d="M-6 9L-8 15M1 9L-1 15M8 9L6 15" ${s}/>`,
snow:`<path d="M-9 4H9A7 7 0 0 0 8-10A10 10 0 0 0-11-7A6 6 0 0 0-9 4Z" ${s}/><circle cx="-6" cy="12" r="1.8" ${f}/><circle cx="1" cy="14" r="1.8" ${f}/><circle cx="8" cy="11" r="1.8" ${f}/>`,
storm:`<path d="M-9 4H9A7 7 0 0 0 8-10A10 10 0 0 0-11-7A6 6 0 0 0-9 4Z" ${s}/><path d="M1 6L-4 12H2L-2 17" ${s}/>`,
fog:`<path d="M-14-6H14M-14 1H14M-10 8H10M-6 15H6" ${s}/>`,
wifi:`<path d="M-15-3A21 21 0 0 1 15-3M-10 3A14 14 0 0 1 10 3M-5 9A7 7 0 0 1 5 9" ${s}/><circle cy="14" r="2.2" ${f}/>`,
globe:`<circle r="14" ${s}/><path d="M-14 0H14M0-14C-7-6-7 6 0 14M0-14C7-6 7 6 0 14" ${s}/>`,
next:`<path d="M-14-12L3 0-14 12z" ${f} stroke="#fff" stroke-width="3" stroke-linejoin="round"/><rect x="8" y="-13" width="5" height="26" rx="2" ${f}/>`,
prev:`<path d="M14-12L-3 0 14 12z" ${f} stroke="#fff" stroke-width="3" stroke-linejoin="round"/><rect x="-13" y="-13" width="5" height="26" rx="2" ${f}/>`,
drop:`<path d="M0-15C6-6 10-1 10 5A10 10 0 0 1-10 5C-10-1-6-6 0-15Z" ${f}/>`,
sunrise:`<path d="M-9 8A9 9 0 0 1 9 8M-16 8H16M0-6V-15M-5-11L0-15 5-11M-13-2L-10 0M13-2L10 0" ${s}/>`,
sunset:`<path d="M-9 8A9 9 0 0 1 9 8M-16 8H16M0-15V-6M-5-10L0-6 5-10M-13-2L-10 0M13-2L10 0" ${s}/>`,
house:`<path d="M-15 1L0-13L15 1M-10-4V14H10V-4" ${s}/><path d="M-3 14V5H3V14" ${s}/>`,
bulb:`<path d="M-6 8C-6 3-11 0-11-5A11 11 0 0 1 11-5C11 0 6 3 6 8Z" ${s}/><path d="M-5 12H5M-3 16H3" ${s}/>`,
power:`<path d="M-8-10A13 13 0 1 0 8-10M0-15V-2" ${s}/>`,
spark:`<path d="M0-15L3-3L15 0L3 3L0 15L-3 3L-15 0L-3-3Z" ${f}/>`,
bell:`<path d="M-11 8C-8 5-9 0-9-5A9 9 0 0 1 9-5C9 0 8 5 11 8Z" ${s}/><path d="M-4 12A4 4 0 0 0 4 12M0-14V-16" ${s}/>`,
laptop:`<rect x="-13" y="-12" width="26" height="18" rx="2.5" ${s}/><path d="M-17 11H17" ${s}/>`,
check:`<path d="M-13 1L-4 10L14-9" ${s} style="stroke-width:3.4"/>`};
let out='// Generated icons: 8-bit alpha, tinted when drawn.\n#include "lvgl.h"\n',h='#pragma once\n#include "lvgl.h"\n';
for(const[n,b]of Object.entries(I)){const z=48,p=new Resvg(`<svg xmlns="http://www.w3.org/2000/svg" viewBox="-20 -20 40 40" width="${z}" height="${z}">${b}</svg>`).render().pixels,a=[];for(let i=3;i<p.length;i+=4)a.push(p[i]);
out+=`static const uint8_t d_${n}[]={${a.join(',')}};\nconst lv_image_dsc_t ic_${n}={.header={.magic=LV_IMAGE_HEADER_MAGIC,.cf=LV_COLOR_FORMAT_A8,.w=${z},.h=${z},.stride=${z}},.data_size=${z*z},.data=d_${n}};\n`;h+=`extern const lv_image_dsc_t ic_${n};\n`}
fs.writeFileSync(process.argv[2]+'/icons.c',out);fs.writeFileSync(process.argv[2]+'/icons.h',h+'LV_FONT_DECLARE(c20);\nLV_FONT_DECLARE(l26);\nLV_FONT_DECLARE(h28);\nLV_FONT_DECLARE(h34);\nLV_FONT_DECLARE(h38);\nLV_FONT_DECLARE(n84);\nLV_FONT_DECLARE(n120);\nLV_FONT_DECLARE(n136);\n');
