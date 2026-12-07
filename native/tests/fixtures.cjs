const fs = require('node:fs');
const path = require('node:path');
const { deflateSync } = require('node:zlib');

const output = path.resolve(__dirname, '../../work/native-fixtures');
const seedA = '123456789012345678912345678901';
const seedB = '123456789012345678912345678902';
const textA = '清晨的海岸，旧码头\nsoft morning light, orange clouds\n50 mm, low contrast';
const textB = '清晨的海岸，旧码头\nsoft evening light, violet clouds\n50 mm, low contrast';

function json(data) {
  return JSON.stringify(data, (_, value) => typeof value === 'bigint' ? 'RAW_SEED_' + value : value, 2)
    .replace(/"RAW_SEED_(-?\d+)"/g, '$1');
}

function node(id, title, x, y, mode, values, type = 'KSampler') {
  return { id, type, title, mode, pos: [x, y], size: [240, 108], widgets_values_named: values };
}

const graphs = ['A', 'B'].map(side => {
  const a = side === 'A';
  const nodes = [
    node(1, '海岸采样', 40, 70, 0, { seed: BigInt(a ? seedA : seedB), steps: a ? 20 : 28 }),
    node(2, '预览开关', 355, 70, a ? 0 : 4, { filename_prefix: 'preview' }, 'SaveImage'),
    node(3, '修复分支', 670, 70, a ? 4 : 0, { denoise: a ? 0.35 : 0.4 }),
    node(7, '正向提示词', 40, 256, 0, { text: a ? textA : textB }, 'CLIPTextEncode'),
    node(8, a ? '旧输出' : '新输出', 355, 256, 0, { value: a ? 5 : 11 }, a ? 'SaveImage' : 'PreviewImage'),
    node(9, '尺寸', 670, 256, 0, { width: 1024, height: 768 }, 'EmptyLatentImage')
  ];
  nodes[0].inputs = [{ name: 'positive', type: 'CONDITIONING', link: 101 }];
  nodes[3].outputs = [{ name: 'CONDITIONING', type: 'CONDITIONING', links: [101] }];
  return {
    nodes,
    links: [[101, 7, 0, 1, 0, 'CONDITIONING']],
    groups: [
      { title: '采样与提示词', bounding: [10, 30, 288, 360], color: '#537aa0' },
      { title: '输出与修复', bounding: [325, 30, 624, 360], color: '#7e6b91' }
    ]
  };
});

function crc32(data) {
  let crc = -1;
  for (const byte of data) {
    crc ^= byte;
    for (let i = 0; i < 8; ++i) crc = (crc >>> 1) ^ ((crc & 1) ? 0xedb88320 : 0);
  }
  return (~crc) >>> 0;
}
function png(fields) {
  function chunk(type, payload) {
    const body = Buffer.concat([Buffer.from(type), payload]);
    const len = Buffer.alloc(4), crc = Buffer.alloc(4);
    len.writeUInt32BE(payload.length); crc.writeUInt32BE(crc32(body));
    return Buffer.concat([len, body, crc]);
  }
  const ihdr = Buffer.alloc(13);
  ihdr.writeUInt32BE(1, 0); ihdr.writeUInt32BE(1, 4); ihdr[8] = 8; ihdr[9] = 6;
  return Buffer.concat([Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]), chunk('IHDR', ihdr),
    ...fields.map(([type, key, text, compressed]) => {
      const bytes = Buffer.from(text);
      const header = Buffer.from(key + '\0');
      const payload = type === 'zTXt' ? Buffer.concat([header, Buffer.from([0]), deflateSync(bytes)])
        : type === 'iTXt' ? Buffer.concat([header, Buffer.from([compressed ? 1 : 0, 0, 0, 0]),
          compressed ? deflateSync(bytes) : bytes])
          : Buffer.concat([header, bytes]);
      return chunk(type, payload);
    }), chunk('IDAT', deflateSync(Buffer.from([0, 36, 51, 63, 255]))), chunk('IEND', Buffer.alloc(0))]);
}

// 1×1 RGB pixels generated with Pillow. Only synthetic metadata is inserted.
const jpegPixel = Buffer.from('/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDAAgGBgcGBQgHBwcJCQgKDBQNDAsLDBkSEw8UHRofHh0aHBwgJC4nICIsIxwcKDcpLDAxNDQ0Hyc5PTgyPC4zNDL/2wBDAQkJCQwLDBgNDRgyIRwhMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjL/wAARCAABAAEDASIAAhEBAxEB/8QAFQABAQAAAAAAAAAAAAAAAAAAAAf/xAAUEAEAAAAAAAAAAAAAAAAAAAAA/8QAFQEBAQAAAAAAAAAAAAAAAAAAAwT/xAAUEQEAAAAAAAAAAAAAAAAAAAAA/9oADAMBAAIRAxEAPwCXgKAP/9k=', 'base64');
const webpPixel = Buffer.from('UklGRh4AAABXRUJQVlA4TBEAAAAvAAAAAAfQmZL0p/+BiOh/AAA=', 'base64');
function jpeg(...segments) {
  return Buffer.concat([jpegPixel.subarray(0, 2), ...segments.map(([marker, payload]) => {
    const header = Buffer.from([255, marker, 0, 0]);
    header.writeUInt16BE(payload.length + 2, 2);
    return Buffer.concat([header, payload]);
  }), jpegPixel.subarray(2)]);
}
function webp(flags, ...chunks) {
  function chunk(type, value) {
    const header = Buffer.alloc(8);
    header.write(type); header.writeUInt32LE(value.length, 4);
    return Buffer.concat([header, value, Buffer.alloc(value.length % 2)]);
  }
  const header = Buffer.from('RIFF\0\0\0\0WEBP');
  const vp8x = Buffer.alloc(10);
  vp8x[0] = flags;
  const result = Buffer.concat([header, chunk('VP8X', vp8x), webpPixel.subarray(12),
    ...chunks.map(([tag, data]) => chunk(tag, data))]);
  result.writeUInt32LE(result.length - 8, 4);
  return result;
}
function exif(little, make, model, description, userComment) {
  const ifd0 = 8, ifdExif = ifd0 + 2 + 4 * 12 + 4;
  const directory = Buffer.alloc(ifdExif + 2 + 12 + 4);
  const word = (buffer, value, offset) => little ? buffer.writeUInt16LE(value, offset) : buffer.writeUInt16BE(value, offset);
  const long = (buffer, value, offset) => little ? buffer.writeUInt32LE(value, offset) : buffer.writeUInt32BE(value, offset);
  directory.write(little ? 'II' : 'MM');
  word(directory, 42, 2);
  long(directory, ifd0, 4);
  word(directory, 4, ifd0);
  word(directory, 1, ifdExif);
  const payloads = [];
  let end = directory.length;
  function entry(offset, tag, type, data) {
    word(directory, tag, offset);
    word(directory, type, offset + 2);
    long(directory, Buffer.isBuffer(data) ? data.length : 1, offset + 4);
    if (!Buffer.isBuffer(data)) long(directory, data, offset + 8);
    else if (data.length <= 4) data.copy(directory, offset + 8);
    else {
      long(directory, end, offset + 8);
      end += data.length;
      payloads.push(data);
    }
  }
  entry(ifd0 + 2, 0x010e, 2, Buffer.from(description + '\0'));
  entry(ifd0 + 14, 0x010f, 2, Buffer.from(make + '\0'));
  entry(ifd0 + 26, 0x0110, 2, Buffer.from(model + '\0'));
  entry(ifd0 + 38, 0x8769, 4, ifdExif);
  entry(ifdExif + 2, 0x9286, 7, userComment);
  return Buffer.concat([directory, ...payloads]);
}

function generate() {
  fs.mkdirSync(output, { recursive: true });
  const save = (name, data) => fs.writeFileSync(path.join(output, name), data);
  const [a, b] = graphs;
  save('01-A-当前.json', json(a));
  save('02-B-目标.json', json(b));
  save('03-相同目标.json', json(b));
  save('04-无元数据.png', png([]));
  save('05-损坏.json', '{"nodes":[}');

  const many = { groups: [], nodes: [], links: [] };
  for (let i = 0; i < 1000; ++i) {
    const n = node(i + 1, '批量测试 ' + (i + 1), (i % 40) * 270, Math.floor(i / 40) * 145, 0, { steps: 20, text: '测试参数' });
    many.nodes.push(n);
    if (i) many.links.push([i, i, 0, i + 1, 0, 'TEST']);
  }
  many.groups.push({ title: '千节点', bounding: [-30, -50, 10800, 3700] });
  save('06-千节点.json', json(many));
  many.nodes[0].widgets_values_named.steps = 22;
  many.nodes[999].mode = 4;
  save('07-千节点目标.json', json(many));

  const small = { nodes: [node(1, '测试采样', 24, 48, 0, { steps: 24, seed: BigInt(seedB) })] };
  const promptA = { 1: { class_type: 'Source', inputs: {} }, 2: { class_type: 'KSampler', inputs: {
    image: ['1', 0], dims: [512, 768], cfg: 7, seed: BigInt(seedB)
  } } };
  const promptB = { ...promptA, 2: { ...promptA[2], inputs: { ...promptA[2].inputs, image: ['1', 1] } } };
  save('prompt-a.json', json({ prompt: json(promptA) }));
  save('prompt-b.json', json(promptB));
  save('wrapped-workflow.json', json({ workflow: json(small), prompt: promptA }));

  const settings = 'a landscape\nNegative prompt: blurry\nSteps: 20, Sampler: Euler, CFG scale: 7, Seed: ' +
    seedB + ', Size: 512x512, Model: sample, Schedule type: Simple';
  save('summary.png', png([['tEXt', 'parameters', settings]]));
  save('priority.png', png([['tEXt', 'parameters', settings], ['tEXt', 'prompt', json(promptA)], ['iTXt', 'workflow', json(small), false]]));
  save('compressed.png', png([['zTXt', 'workflow', json(small)], ['iTXt', 'notes', '测试', true]]));
  save('prompt.png', png([['iTXt', 'prompt', json(promptA), true]]));
  save('cp1252.png', png([['tEXt', 'parameters', Buffer.from('café\nSteps: 5, Seed: 1', 'latin1')]]));
  const xmpHeader = Buffer.from('http://ns.adobe.com/xap/1.0/\0');
  const rawXmp = Buffer.from('<x:xmpmeta>workflow: ' + json(small) + '</x:xmpmeta>');
  const escapedXmp = Buffer.from('<x:xmpmeta><dc:description>' +
    json(small).replaceAll('&', '&amp;').replaceAll('"', '&quot;') + '</dc:description></x:xmpmeta>');
  const unicodeBE = Buffer.concat([Buffer.from('UNICODE\0'), Buffer.from([0xfe, 0xff]),
    Buffer.from('workflow: ' + json(small), 'utf16le').swap16()]);
  const unicodeLE = Buffer.concat([Buffer.from('UNICODE\0'), Buffer.from([0xff, 0xfe]),
    Buffer.from('workflow: ' + json(small), 'utf16le')]);
  save('jpeg-exif.jpg', jpeg([0xe1, Buffer.concat([Buffer.from('Exif\0\0'),
    exif(true, 'ComfyUI', json(promptA), settings, unicodeBE)])]));
  save('jpeg-xmp.jpg', jpeg([0xe1, Buffer.concat([xmpHeader, rawXmp])]));
  save('jpeg-app13.jpg', jpeg([0xed, Buffer.from('Photoshop 3.0\0workflow: ' + json(small))]));
  save('webp-exif.webp', webp(0x08, ['EXIF', exif(false, 'ComfyUI', json(promptA), settings, unicodeLE)]));
  save('webp-xmp.webp', webp(0x04, ['XMP ', rawXmp]));
  save('webp-xmp-escaped.webp', webp(0x04, ['XMP ', escapedXmp]));
}

if (require.main === module) generate();
module.exports = { output, generate, graphs, json, seedA, seedB, textA, textB };
