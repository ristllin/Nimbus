// The reading half of check_page_script.py: node --expose-internals page_script_scan.cjs <app.js> <page.html>
// Node carries the acorn parser it uses itself, so the scan needs no package. It prints one finding per line:
//   <line of app.js>: <what is wrong>
// and nothing when the page's script is sound.
//   undeclared   a name that is read or written and declared nowhere: not in the script, not in the browser
//                (`typeof x` of an unknown name is allowed: that is how a script asks whether it exists)
//   no element   $('x').something where no id=x is written anywhere in the page or in the script
//   swallowed    a catch clause that neither looks at its error nor hands it to _quiet
const fs = require('fs');
const acorn = require('internal/deps/acorn/acorn/dist/acorn');
const walk = require('internal/deps/acorn/acorn-walk/dist/walk');

const [, , jsFile, htmlFile] = process.argv;
const js = fs.readFileSync(jsFile, 'utf8');
const html = fs.readFileSync(htmlFile, 'utf8');

// What the language and the browser declare, as far as the page uses it. A new one is added here on purpose.
const KNOWN = new Set(`undefined NaN Infinity arguments Array Boolean Date Error Function Intl JSON Map Math Number Object
Promise Proxy RangeError ReferenceError RegExp Set String Symbol SyntaxError TypeError Uint8Array Int16Array WeakMap WeakSet
isFinite isNaN parseFloat parseInt decodeURIComponent encodeURIComponent atob btoa
window document location history navigator localStorage sessionStorage console performance matchMedia getComputedStyle
innerWidth innerHeight devicePixelRatio scrollTo alert confirm prompt
fetch Headers Request Response FormData URL URLSearchParams XMLHttpRequest AbortController Blob File FileReader
setTimeout clearTimeout setInterval clearInterval requestAnimationFrame cancelAnimationFrame queueMicrotask
CustomEvent Event KeyboardEvent MutationObserver ResizeObserver IntersectionObserver CSS DOMException Image Option Audio NodeFilter scrollBy`.split(/\s+/));

const FN = new Set(['FunctionDeclaration', 'FunctionExpression', 'ArrowFunctionExpression']);
const BLOCK = new Set(['Program', 'BlockStatement', 'ForStatement', 'ForInStatement', 'ForOfStatement', 'SwitchStatement', 'CatchClause', 'ClassExpression', 'ClassDeclaration']);

function names(pattern, out) {
  if (!pattern) return;
  if (pattern.type === 'Identifier') out.push(pattern.name);
  else if (pattern.type === 'ObjectPattern') pattern.properties.forEach((p) => names(p.type === 'RestElement' ? p.argument : p.value, out));
  else if (pattern.type === 'ArrayPattern') pattern.elements.forEach((e) => names(e, out));
  else if (pattern.type === 'AssignmentPattern') names(pattern.left, out);
  else if (pattern.type === 'RestElement') names(pattern.argument, out);
}

const children = (node) => Object.keys(node).flatMap((k) => {
  const v = node[k];
  return Array.isArray(v) ? v.filter((x) => x && x.type) : v && typeof v.type === 'string' ? [v] : [];
});

function declare(ast) {     // every scope's own names, on the node that opens it
  (function go(node, fn, block) {
    if (FN.has(node.type)) {
      if (node.type === 'FunctionDeclaration' && node.id) block.names.add(node.id.name);
      node.names = new Set(node.type === 'FunctionExpression' && node.id ? [node.id.name] : []);
      const ps = []; node.params.forEach((p) => names(p, ps)); ps.forEach((p) => node.names.add(p));
      children(node).forEach((c) => go(c, node, node));
      return;
    }
    if (node.type === 'ClassDeclaration' && node.id) block.names.add(node.id.name);
    let b = block;
    if (BLOCK.has(node.type)) {
      node.names = node.names || new Set(); b = node;
      if (node.type === 'CatchClause') { const ps = []; names(node.param, ps); ps.forEach((p) => node.names.add(p)); }
    }
    if (node.type === 'VariableDeclaration') {
      const ds = []; node.declarations.forEach((d) => names(d.id, ds));
      ds.forEach((n) => (node.kind === 'var' ? fn : b).names.add(n));
    }
    children(node).forEach((c) => go(c, fn, b));
  })(ast, (ast.names = new Set(), ast), ast);
}

function unknown(ast, outer) {     // [name, position] of each name no scope declares
  const out = [];
  (function go(node, scopes) {
    if (node.names) scopes = [node.names, ...scopes];
    if (node.type === 'UnaryExpression' && node.operator === 'typeof' && node.argument.type === 'Identifier') return;
    if (node.type === 'Identifier') {
      if (!KNOWN.has(node.name) && !outer.has(node.name) && !scopes.some((s) => s.has(node.name))) out.push([node.name, node.start]);
      return;
    }
    for (const k of Object.keys(node)) {
      if ((node.type === 'MemberExpression' && k === 'property' && !node.computed) || (node.type === 'Property' && k === 'key' && !node.computed)
        || ((node.type === 'MethodDefinition' || node.type === 'PropertyDefinition') && k === 'key' && !node.computed)
        || ((node.type === 'LabeledStatement' || node.type === 'BreakStatement' || node.type === 'ContinueStatement') && k === 'label')) continue;
      const v = node[k];
      if (Array.isArray(v)) v.forEach((c) => c && c.type && go(c, scopes)); else if (v && typeof v.type === 'string') go(v, scopes);
    }
  })(ast, []);
  return out;
}

const found = [];
const at = (pos) => js.slice(0, pos).split('\n').length;
const ast = acorn.parse(js, { ecmaVersion: 'latest', sourceType: 'script' });
declare(ast);
unknown(ast, new Set()).forEach(([n, pos]) => found.push([at(pos), `undeclared name: ${n}`]));

// The page's own handler attributes (onclick="...") run in the script's global scope.
for (const m of html.matchAll(/\son[a-z]+=(?:"([^"]*)"|([^\s">]+))/g)) {
  const h = acorn.parse(`function _(event){${m[1] ?? m[2]}\n}`, { ecmaVersion: 'latest', sourceType: 'script' });
  declare(h);
  unknown(h, ast.names).forEach(([n]) => found.push([0, `undeclared name in a handler of the page: ${n} (${m[0].trim().slice(0, 60)})`]));
}

const ids = new Set();
for (const m of (html + '\n' + js).matchAll(/\bid\s*=\s*\\?["']?([A-Za-z_][\w-]*)/g)) ids.add(m[1]);
walk.simple(ast, {
  MemberExpression(node) {
    const c = node.object;
    if (c.type === 'CallExpression' && c.callee.type === 'Identifier' && c.callee.name === '$' && c.arguments[0] && c.arguments[0].type === 'Literal'
      && !node.optional && !ids.has(c.arguments[0].value)) found.push([at(node.start), `no element: $('${c.arguments[0].value}') is used, and the page has no such id`]);
  },
  CatchClause(node) {
    const own = []; names(node.param, own);
    let used = false;
    walk.full(node.body, (n) => { if (n.type === 'Identifier' && own.includes(n.name)) used = true; });
    if (!used) found.push([at(node.start), 'swallowed: this catch drops its error; hand it to _quiet(e) first']);
  },
});
found.sort((a, b) => a[0] - b[0]).forEach(([l, t]) => console.log(`${l}: ${t}`));
