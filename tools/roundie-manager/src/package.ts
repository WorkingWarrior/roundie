// RPK2 (ABI 4) adds a copy of the ELF's .rep.abi record, at most 544 bytes,
// and may end with a resource section of at most 196608 bytes
// (docs/package-format.md, "Resources").
export const MAX_RESOURCES = 196608;
export const MAX_PACKAGE = 224 + 544 + 65536 + MAX_RESOURCES;
export const ID_PATTERN = /^[a-z][a-z0-9]*(?:\.[a-z][a-z0-9]*)+$(?![\s\S])/;
export const DIGEST_PATTERN = /^[0-9a-f]{64}$(?![\s\S])/;
export function validId(value: string): boolean { return value.length >= 3 && value.length < 64 && ID_PATTERN.test(value); }
export function validVersion(value: string): boolean {
  return /^(0|[1-9][0-9]{0,4})\.(0|[1-9][0-9]{0,4})\.(0|[1-9][0-9]{0,4})$/.test(value) && value.split('.').every(v => Number(v) <= 65535);
}
export function compareVersion(left: string, right: string): number {
  const a = left.split('.').map(Number);
  const b = right.split('.').map(Number);
  for (let i = 0; i < 3; i++) { if (a[i] !== b[i]) { return a[i] - b[i]; } }
  return 0;
}
export function hex(bytes: Uint8Array): string { return Array.from(bytes, v => v.toString(16).padStart(2, '0')).join(''); }
export async function sha256(bytes: Uint8Array): Promise<string> {
  return hex(new Uint8Array(await crypto.subtle.digest('SHA-256', Uint8Array.from(bytes))));
}
// The ABI 4 requirement record (rep4.h, rep4_manifest_header_t and
// rep4_service_decl_t), for display only: the device decides what it accepts.
const SERVICE_NAMES = ['core', 'ui', 'display', 'input', 'draw', 'audio_out', 'audio_in', 'motion', 'power',
  'time', 'deadline', 'storage', 'settings', 'random', 'network', 'http', 'media'];
const PERMISSION_NAMES = ['microphone', 'network', 'removable storage'];
export interface Requirements { required: string[]; optional: string[]; permissions: string[] }
/** null when the record is not one this Manager can read. */
export function parseRequirements(record: Uint8Array): Requirements | null {
  if (record.length < 48) { return null; }
  const view = new DataView(record.buffer, record.byteOffset, record.byteLength);
  const count = view.getUint32(16, true);
  if (view.getUint32(0, true) !== 0x31504552 || view.getUint32(4, true) !== 4 ||
      view.getUint32(8, true) !== record.length || count < 1 || record.length !== 32 + 16 * count) { return null; }
  const bits = view.getUint32(12, true);
  const permissions = [0, 1, 2].filter(bit => (bits & (1 << bit)) !== 0).map(bit => PERMISSION_NAMES[bit]);
  if ((bits >>> 3) !== 0) { permissions.push(`unknown (0x${(bits >>> 3 << 3).toString(16)})`); }
  const result: Requirements = { required: [], optional: [], permissions };
  for (let i = 0; i < count; i++) {
    const at = 32 + 16 * i;
    const id = view.getUint16(at, true);
    const [low, high, minor] = [view.getUint8(at + 2), view.getUint8(at + 3), view.getUint16(at + 4, true)];
    const version = `${low}${minor > 0 ? `.${minor}+` : ''}${high > low ? `–${high}` : ''}`;
    const entry = `${SERVICE_NAMES[id - 1] ?? `service 0x${id.toString(16)}`} ${version}`;
    ((view.getUint16(at + 6, true) & 1) !== 0 ? result.required : result.optional).push(entry);
  }
  return result;
}
export interface PackageMetadata {
  id: string; name: string; version: string; abi: number; target: string; api: number;
  elfSize: number; elfDigest: string; size: number;
  format: number; elfOffset: number; // 1: RPK1, ABI 1-3; 2: RPK2, ABI 4
  resourcesSize: number; resourceCount: number; // RPK2 resource section, 0 when absent
  requirements: Requirements | null;
}
export interface InspectedPackage extends PackageMetadata {
  bytes: Uint8Array; digest: string; hashMs: number; filename: string;
}

export function inspectMetadata(bytes: Uint8Array): PackageMetadata {
  const fail = (): never => { throw new Error('Invalid or unsupported RPK1/RPK2 header / metadata.'); };
  if (bytes.length < 276 || bytes.length > MAX_PACKAGE) { fail(); }
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  const zero = (start: number, end: number) => bytes.subarray(start, end).every(v => v === 0);
  const text = (start: number, length: number): string => {
    const field = bytes.subarray(start, start + length);
    const end = field.indexOf(0);
    if (end <= 0 || !field.subarray(end).every(v => v === 0)) { return fail(); }
    let value: string;
    try { value = new TextDecoder('utf-8', { fatal: true, ignoreBOM: true }).decode(field.subarray(0, end)); }
    catch { return fail(); }
    if (/[\u0000-\u001f\u007f-\u009f]/u.test(value)) { return fail(); }
    return value;
  };
  const magic = new TextDecoder().decode(bytes.subarray(0, 4));
  const format = view.getUint16(4, true);
  const rpk1 = magic === 'RPK1' && format === 1;
  const rpk2 = magic === 'RPK2' && format === 2;
  const requirements = view.getUint32(20, true);
  const requirementsValid = rpk1 ? requirements === 0 :
    rpk2 && requirements >= 48 && requirements <= 544 && requirements % 16 === 0;
  // Resource section S at offset 56: RPK2 only, 0 or 64..196608 bytes.
  const resources = view.getUint32(56, true);
  const resourcesValid = resources === 0 || (rpk2 && resources >= 16 + 48 && resources <= MAX_RESOURCES);
  // ELF of 52..65536 bytes, as the device decoder (components/roundie_packages/format.c).
  const elfSize = bytes.length - 224 - requirements - resources;
  if (!requirementsValid || !resourcesValid || view.getUint16(6, true) !== 64 ||
      view.getUint32(8, true) !== bytes.length || view.getUint32(12, true) !== 160 ||
      view.getUint32(16, true) !== elfSize || elfSize < 52 || elfSize > 65536 ||
      !zero(60, 64) || !zero(218, 224)) { fail(); }
  // The section header, as the device's staging check (resources.c): magic
  // RRS1, 1..64 entries, table 16 + 48 N inside the section, reserved zero.
  // The device checks the entries and the data.
  let resourceCount = 0;
  if (resources !== 0) {
    const start = bytes.length - resources;
    resourceCount = view.getUint16(start + 4, true);
    if (new TextDecoder().decode(bytes.subarray(start, start + 4)) !== 'RRS1' || resourceCount < 1 ||
        resourceCount > 64 || view.getUint16(start + 6, true) !== 0 ||
        view.getUint32(start + 8, true) !== 16 + 48 * resourceCount || 16 + 48 * resourceCount > resources ||
        view.getUint32(start + 12, true) !== 0) { fail(); }
  }
  const id = text(64, 64);
  const name = text(128, 64);
  const target = text(200, 16);
  const abi = view.getUint16(198, true);
  const api = view.getUint16(216, true);
  if (rpk1 && abi >= 1 && abi <= 3) {
    throw new Error(`This package uses ABI ${abi}, which Roundie no longer runs. Rebuild it with the ABI 4 SDK.`);
  }
  // ABI 4 needs RPK2 and RPK2 is ABI 4.
  if (!validId(id) || rpk1 || abi !== 4 || api !== 1 || target !== 'esp32s3.rep1') { fail(); }
  const elfOffset = 224 + requirements;
  return { id, name, target, abi, api, version: [192, 194, 196].map(at => view.getUint16(at, true)).join('.'),
    elfSize, elfDigest: hex(bytes.subarray(24, 56)), size: bytes.length,
    format: rpk2 ? 2 : 1, elfOffset, resourcesSize: resources, resourceCount,
    requirements: parseRequirements(bytes.subarray(224, elfOffset)) };
}

export async function inspectFile(file: File): Promise<InspectedPackage> {
  // Check size before allocating from untrusted File metadata.
  if (file.size < 276 || file.size > MAX_PACKAGE || !file.name.toLowerCase().endsWith('.rpk')) {
    throw new Error(`Choose an .rpk file of 276–${MAX_PACKAGE} bytes.`);
  }
  const bytes = new Uint8Array(await file.arrayBuffer());
  const metadata = inspectMetadata(bytes);
  const started = performance.now();
  const digest = await sha256(bytes);
  const elf = bytes.subarray(metadata.elfOffset, metadata.elfOffset + metadata.elfSize);
  if (await sha256(elf) !== metadata.elfDigest) { throw new Error('Embedded ELF digest mismatch.'); }
  return { ...metadata, bytes, digest, filename: file.name, hashMs: performance.now() - started };
}
