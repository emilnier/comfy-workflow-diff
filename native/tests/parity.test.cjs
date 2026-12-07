const assert = require('node:assert/strict');
const { test } = require('node:test');
const { execFileSync } = require('node:child_process');
const { readFileSync } = require('node:fs');
const path = require('node:path');
const core = require('../../core.js');
const { generate, output, seedA, seedB, textA, textB } = require('./fixtures.cjs');

generate();
const native = path.resolve(__dirname, '../../work/native-build/core-tests.exe');
const file = name => path.join(output, name);
const js = name => core.parseFileBuffer(readFileSync(file(name)), name);
function cpp(a, b, compareLinks) {
  const args = ['--dump', file(a)];
  if (b) args.push(file(b));
  if (compareLinks) args.push('--links');
  return core.parseJSONLossless(execFileSync(native, args, { encoding: 'utf8', windowsHide: true, maxBuffer: 24 * 1024 * 1024 }));
}

const tag = value => value === undefined ? { missing: true } : { value };
const matching = (actual, expected, message) => assert.equal(core.canonical(actual), core.canonical(expected), message);
function source(actual, model) {
  const { kind, filename, label, metadataKeys, nodes, links, width, height } = model;
  matching(actual, { kind, filename, label, metadataKeys, width: width || 0, height: height || 0,
    links: links.map(l => [l.id, l.source, l.sourceSlot, l.target, l.targetSlot, l.type]),
    nodes: nodes.map(n => ({
      id: n.id, type: n.type, label: n.label, subtitle: n.subtitle, mode: n.mode, group: n.group.title,
      rect: [n.x, n.y, n.w, n.h], params: n.params.map(({ key, label, localized, value }) => ({ key, label, localized, value }))
    })) }, filename);
}

function normalizeMarkdown(text) {
  return text.replace(/^(- 生成时间：).*$/m, '$1@TIME@')
    .replace(/^\| 待复制参数项 \| \d+ \|\n/m, '')
    .replace(/\n\*\*.*? · .*?\*\*\n\n(\x60{3,})text\n[\s\S]*?\n\1\n\n/g, '')
    .replace(/\n{3,}/g, '\n\n').trimEnd();
}
function compare(actual, model) {
  matching(actual.stats, model.stats, 'stats');
  matching(actual.results, model.nodeResults.map(n => ({
    key: n.key, pairBy: n.pairBy || '', action: n.action, label: n.actionLabel, copyCount: n.copyCount,
    items: n.items.map(i => ({
      kind: i.kind, key: i.paramKey, label: i.label, localized: i.localized || '',
      a: tag(i.valueA), b: tag(i.valueB), hasA: i.hasA, hasB: i.hasB
    }))
  })), 'grouped nodes, actions, parameters and item values');
  assert.equal(actual.mode, model.mode);
  assert.equal(actual.identical, model.identical);
  assert.equal(actual.pairs, model.pairInfo.pairs);
  assert.ok(Math.abs(actual.ratio - model.pairInfo.idRatio) < 0.000001);
  assert.equal(normalizeMarkdown(actual.report), normalizeMarkdown(core.buildMarkdownReport(model)));
  assert.equal(normalizeMarkdown(actual.checklist), normalizeMarkdown(core.buildActionChecklist(model)));
}

for (const [a, b, links] of [
  ['01-A-当前.json', '02-B-目标.json', false],
  ['02-B-目标.json', '01-A-当前.json', false],
  ['02-B-目标.json', '03-相同目标.json', false],
  ['prompt-a.json', 'prompt-b.json', false],
  ['prompt-a.json', 'prompt-b.json', true],
  ['wrapped-workflow.json', 'summary.png', false],
  ['06-千节点.json', '07-千节点目标.json', false],
]) {
  test(a + ' → ' + b + (links ? ' with link comparison' : ''), async () => {
    const [left, right] = await Promise.all([js(a), js(b)]);
    const model = core.compareParsed(left, right, { compareLinks: links });
    const actual = cpp(a, b, links);
    source(actual.a, left);
    source(actual.b, right);
    compare(actual.diff, model);
    if (a === '01-A-当前.json') {
      assert.ok(actual.diff.report.includes(seedA) && actual.diff.report.includes(seedB));
      assert.ok(actual.diff.report.includes(textA) && actual.diff.report.includes(textB));
      assert.ok(actual.diff.checklist.includes(textB));
    }
  });
}

for (const name of ['priority.png', 'compressed.png', 'prompt.png', 'cp1252.png', 'jpeg-exif.jpg', 'jpeg-xmp.jpg',
  'jpeg-app13.jpg', 'webp-exif.webp', 'webp-xmp.webp']) {
  test('image metadata ' + name, async () => source(cpp(name).a, await js(name)));
}

test('XML-escaped WebP XMP expands the workflow', () => {
  const source = cpp('webp-xmp-escaped.webp').a;
  assert.equal(source.kind, 'workflow');
  assert.equal(source.nodes[0].params[1].value, BigInt(seedB));
  assert.equal(source.width, 1);
});
