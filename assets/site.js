const svgNamespace = 'http://www.w3.org/2000/svg';
const compact = matchMedia('(max-width: 900px)');
const narrow = matchMedia('(max-width: 360px)');
const labels = new Intl.NumberFormat('en-US');

function svgElement(name, attributes, text) {
  const element = document.createElementNS(svgNamespace, name);
  for (const [attribute, value] of Object.entries(attributes)) {
    element.setAttribute(attribute, value);
  }
  if (text !== undefined) element.textContent = text;
  return element;
}

// Recorded query counts for the 100,000-node chain in benchmarks/RESULTS.md.
const outcomes = {
  cold: [399988, 100002],
  warm: [0, 499990],
  edit: [7, 499983],
  test: [1, 499989],
};
const benchmark = document.querySelector('#field-say');
const changeButtons = document.querySelectorAll('[data-change]');
const canvas = document.querySelector('#field-dots');
const fieldReads = document.querySelector('#field-reads');
const fieldLabels = document.querySelector('#field-labels');
const queryNames = ['Contract', 'Type check', 'MLIR', 'LLVM IR', 'Object code', 'Test', 'Test'];
const labelSide = ['r', 'l', 'l', 'l', 'r', 'r', 't'];
const dependencies = [[0, 1], [1, 2], [2, 3], [3, 4], [4, 5], [4, 6]];
let change = 'edit';

function describeBenchmark(id) {
  const [executed, reused] = outcomes[id].map(amount => labels.format(amount));
  if (id === 'cold') return `The first build executes ${executed} queries and reuses ${reused} results.`;
  if (id === 'warm') return `Build again with nothing changed and all ${reused} results are reused.`;
  if (id === 'test') return `Edit one test and only that test runs. ${reused} results are reused.`;
  return `Edit one function and seven results are recomputed. The other ${reused} are reused.`;
}

function drawField() {
  const [executed, reused] = outcomes[change];
  const scale = compact.matches ? 10 : 1;
  const total = (executed + reused) / scale;
  const columns = compact.matches ? 260 : 1440;
  const pitch = compact.matches ? 3 : 2;
  const dot = pitch - 1;
  const width = columns * pitch;
  const height = Math.ceil(total / columns) * pitch;
  const context = canvas.getContext('2d');
  if (!context) return;

  canvas.width = width;
  canvas.height = height;
  const image = context.createImageData(width, height);
  const pixels = new Uint32Array(image.data.buffer);
  // Colors in ABGR byte order. The grain within each palette carries no meaning.
  const greens = [0xff5a7a3a, 0xff7ba055, 0xff93bd6c, 0xff486a2c];
  const pinks = [0xffce9fff, 0xffce9fff, 0xffddb9ff, 0xffb57fee];
  const highlighted = new Uint8Array(total);

  // The sparse edit and test states use the labeled dots over the field.
  if (change === 'cold') {
    const stride = 387421;
    let position = 0;
    for (let i = 0; i < Math.round(executed / scale); i++) {
      while (highlighted[position]) position = (position + 1) % total;
      highlighted[position] = 1;
      position = (position + stride) % total;
    }
  }

  let grain = 7;
  for (let i = 0; i < total; i++) {
    grain = (Math.imul(grain, 1103515245) + 12345) >>> 0;
    const palette = highlighted[i] ? pinks : greens;
    const color = palette[(grain >>> 16) & 3];
    const x = (i % columns) * pitch;
    const y = Math.floor(i / columns) * pitch;
    for (let row = y; row < y + dot; row++) {
      const start = row * width + x;
      pixels.fill(color, start, start + dot);
    }
  }
  context.putImageData(image, 0, 0);
}

function drawFieldLabels() {
  fieldReads.replaceChildren();
  fieldLabels.replaceChildren();
  if (change !== 'edit' && change !== 'test') return;

  const radius = narrow.matches ? 65 : compact.matches ? 88 : 122;
  const points = [-60, -120, 180, 120, 60, 0].map(degrees => {
    const angle = degrees * Math.PI / 180;
    return [radius * Math.cos(angle), radius * Math.sin(angle)];
  });
  points.push([0, 0]);

  if (change === 'edit') {
    for (const [from, to] of dependencies) {
      const [x1, y1] = points[from];
      const [x2, y2] = points[to];
      fieldReads.append(svgElement('line', { x1, y1, x2, y2 }));
    }
  }

  const visible = change === 'edit' ? points.keys() : [6];
  for (const index of visible) {
    const [x, y] = points[index];
    const marker = document.createElement('div');
    marker.classList.add('hot', labelSide[index]);
    marker.style.marginLeft = `${x}px`;
    marker.style.marginTop = `${y}px`;
    const name = document.createElement('span');
    name.textContent = queryNames[index];
    marker.append(document.createElement('i'), name);
    fieldLabels.append(marker);
  }
}

function showChange(id) {
  change = id;
  benchmark.textContent = describeBenchmark(id);
  for (const button of changeButtons) {
    button.setAttribute('aria-pressed', button.dataset.change === id);
  }
  drawField();
  drawFieldLabels();
}

for (const button of changeButtons) {
  button.disabled = false;
  button.addEventListener('click', () => showChange(button.dataset.change));
}

// A recorded run of examples/capacity.py. The two labels named "test" represent
// different examples, one on page_count and one on fits.
const capacityNodes = [
  { id: 'page_count', label: 'page_count', x: 0, y: 0 },
  { id: 'rounding', label: 'rounding', x: 0.5, y: -1 },
  { id: 'test_a', label: 'test', x: -0.5, y: -1 },
  { id: 'fits', label: 'fits', x: 1, y: 0 },
  { id: 'budget', label: 'budget', x: 1.5, y: -1 },
  { id: 'test_b', label: 'test', x: 2, y: 0 },
];
const capacityEdges = [
  ['page_count', 'rounding'], ['page_count', 'test_a'], ['page_count', 'fits'],
  ['fits', 'budget'], ['rounding', 'budget'], ['fits', 'test_b'],
];
const capacityStatuses = [
  ['Edited', 'Stale', 'Stale', 'Stale', 'Stale', 'Stale'],
  ['Edited', 'Stale', 'Passed', 'Stale', 'Stale', 'Passed'],
  ['Disproven', 'Disproven', 'Passed', 'Unsupported', 'Unsupported', 'Passed'],
  ['Proven', 'Proven', 'Passed', 'Proven', 'Proven', 'Passed'],
];
const stepButtons = [...document.querySelectorAll('.steps button')];
const proofGraph = document.querySelector('#proof-graph');
const formula = document.querySelector('#formula');
const witness = document.querySelector('#witness');
let activeStep = 2;

function drawLattice(svg, nodes, edges, { unit, radius, stroke, weight, font }) {
  const placed = nodes.map(node => ({
    ...node,
    px: node.x * unit,
    py: node.y * unit * Math.sqrt(3) / 2,
  }));
  const byId = Object.fromEntries(placed.map(node => [node.id, node]));
  const padding = radius + 6;
  const minX = Math.min(...placed.map(node => node.px)) - padding;
  const maxX = Math.max(...placed.map(node => node.px)) + padding;
  const minY = Math.min(...placed.map(node => node.py)) - padding;
  const maxY = Math.max(...placed.map(node => node.py)) + padding;
  const width = maxX - minX;
  const height = maxY - minY;
  svg.setAttribute('viewBox', `${minX} ${minY} ${width} ${height}`);
  svg.setAttribute('width', width);
  svg.setAttribute('height', height);

  const drawing = document.createDocumentFragment();
  for (const [from, to] of edges) {
    const a = byId[from];
    const b = byId[to];
    drawing.append(svgElement('line', {
      x1: a.px, y1: a.py, x2: b.px, y2: b.py, stroke, 'stroke-width': weight,
    }));
  }
  for (const { px, py, label, status, fill } of placed) {
    const node = svgElement('g', { transform: `translate(${px} ${py})` });
    node.append(svgElement('circle', { r: radius, fill }));
    node.append(svgElement('text', {
      class: 'name', y: status ? -font * 0.22 : font * 0.34, 'font-size': font,
    }, label));
    if (status) {
      node.append(svgElement('text', {
        class: 'sub', y: font * 1.02, 'font-size': font * 0.86,
      }, status));
    }
    drawing.append(node);
  }
  svg.replaceChildren(drawing);
}

function drawProof() {
  const nodes = capacityNodes.map((node, i) => {
    const status = capacityStatuses[activeStep][i];
    const color = status === 'Unsupported' ? 'stale' : status.toLowerCase();
    return { ...node, status, fill: `var(--${color})` };
  });
  const diagramLabel = nodes.map(({ id, status }) => `${id} ${status.toLowerCase()}`).join(', ');
  proofGraph.setAttribute('aria-label', diagramLabel);
  const layout = compact.matches
    ? { unit: 132, radius: 47, weight: 12, font: 12.5 }
    : { unit: 212, radius: 76, weight: 20, font: 18 };
  drawLattice(proofGraph, nodes, capacityEdges, { ...layout, stroke: '#a3cdb1' });
}

function showProof(step) {
  activeStep = step;
  for (const [index, button] of stepButtons.entries()) {
    const selected = index === step;
    if (selected) button.setAttribute('aria-current', 'step');
    else button.removeAttribute('aria-current');
    document.getElementById(button.getAttribute('aria-controls')).hidden = !selected;
  }

  formula.textContent = step === 3 ? 'n / 4096 + (n % 4096 != 0)' : '(n + 4095) / 4096';
  const example = [
    '8,193 bytes gives 3 pages',
    '8,193 bytes gives 3 pages',
    '9,223,372,036,854,771,713 bytes gives −2,251,799,813,685,248 pages',
    '9,223,372,036,854,771,713 bytes gives 2,251,799,813,685,248 pages',
  ];
  witness.textContent = example[step];
  drawProof();
}

for (const [index, button] of stepButtons.entries()) {
  button.disabled = false;
  button.addEventListener('click', () => showProof(index));
}

const expressionEdges = [['sum', 'product'], ['sum', 'one'], ['product', 'x'], ['product', 'factor']];
const wrapperEdges = [['double', 'sum'], ['double', 'two']];
const editedFactor = [
  ['sum', 0, 0, '+'], ['product', -0.5, 1, '*'], ['one', 0.5, 1, '1'],
  ['x', -1, 2, 'x'], ['factor', 0, 2, '4', true],
];

function doubledExpression(factor, edited) {
  return [
    ['double', 0, -1, '*', true], ['two', 0.5, 0, '2', true],
    ['sum', -0.5, 0, '+'], ['product', -1, 1, '*'], ['one', 0, 1, '1'],
    ['x', -1.5, 2, 'x'], ['factor', -0.5, 2, factor, edited],
  ];
}

function drawMergeTrees() {
  const diagrams = [
    ['merge-factor', editedFactor, expressionEdges],
    ['merge-double', doubledExpression('2', false), [...wrapperEdges, ...expressionEdges]],
    ['merge-both', doubledExpression('4', true), [...wrapperEdges, ...expressionEdges]],
  ];
  const layout = compact.matches
    ? { unit: 58, radius: 19, weight: 6, font: 18 }
    : { unit: 84, radius: 28, weight: 8, font: 25 };

  for (const [id, positions, edges] of diagrams) {
    const nodes = positions.map(([id, x, y, label, edited]) => ({
      id, x, y, label, fill: edited ? 'var(--edited)' : 'var(--mint)',
    }));
    drawLattice(document.getElementById(id), nodes, edges, { ...layout, stroke: '#6fa58c' });
  }
}

function redraw() {
  drawField();
  drawFieldLabels();
  drawProof();
  drawMergeTrees();
}

compact.addEventListener('change', redraw);
narrow.addEventListener('change', drawFieldLabels);
redraw();
