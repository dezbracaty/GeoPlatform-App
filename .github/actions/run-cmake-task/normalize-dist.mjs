import { readdirSync, readFileSync, writeFileSync } from 'node:fs';
import { extname, join } from 'node:path';

const dist = new URL('./dist/', import.meta.url);
const textExtensions = new Set(['.js', '.json', '.txt']);

for (const entry of readdirSync(dist, { recursive: true, withFileTypes: true })) {
  if (!entry.isFile() || !textExtensions.has(extname(entry.name))) continue;

  const path = join(entry.parentPath, entry.name);
  const text = readFileSync(path, 'utf8');
  const normalized = text.replaceAll('\r\n', '\n');
  if (normalized !== text) writeFileSync(path, normalized, 'utf8');
}
