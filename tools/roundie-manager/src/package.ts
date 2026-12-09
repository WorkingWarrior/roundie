// RPK2 (ABI 4) adds a copy of the ELF's .rep.abi record, at most 544 bytes.
export const MAX_PACKAGE = 224 + 544 + 65536;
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
export interface PackageMetadata {
  id: string; name: string; version: string; abi: number; target: string; api: number;
  elfSize: number; elfDigest: string; size: number;
  format: number; elfOffset: number; // 1: RPK1, ABI 1-3; 2: RPK2, ABI 4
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
  // ELF of 52..65536 bytes, as the device decoder (components/roundie_packages/format.c).
  const elfSize = bytes.length - 224 - requirements;
  if (!requirementsValid || view.getUint16(6, true) !== 64 || view.getUint32(8, true) !== bytes.length ||
      view.getUint32(12, true) !== 160 || view.getUint32(16, true) !== elfSize || elfSize < 52 || elfSize > 65536 ||
      !zero(56, 64) || !zero(218, 224)) { fail(); }
  const id = text(64, 64);
  const name = text(128, 64);
  const target = text(200, 16);
  const abi = view.getUint16(198, true);
  const api = view.getUint16(216, true);
  // ABI 1-3 stay RPK1; ABI 4 needs RPK2 and RPK2 is ABI 4.
  const abiValid = rpk1 ? abi >= 1 && abi <= 3 : abi === 4;
  if (!validId(id) || !abiValid || api !== 1 || target !== 'esp32s3.rep1') { fail(); }
  const elfOffset = 224 + requirements;
  return { id, name, target, abi, api, version: [192, 194, 196].map(at => view.getUint16(at, true)).join('.'),
    elfSize: bytes.length - elfOffset, elfDigest: hex(bytes.subarray(24, 56)), size: bytes.length,
    format: rpk2 ? 2 : 1, elfOffset };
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
  if (await sha256(bytes.subarray(metadata.elfOffset)) !== metadata.elfDigest) { throw new Error('Embedded ELF digest mismatch.'); }
  return { ...metadata, bytes, digest, filename: file.name, hashMs: performance.now() - started };
}
