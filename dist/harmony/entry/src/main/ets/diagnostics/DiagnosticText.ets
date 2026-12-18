// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors

// The native exportLogs bridge accepts at most 4095 UTF-8 bytes. Bound bytes,
// not UTF-16 string length, and never split a valid surrogate pair. A lone
// surrogate costs three bytes when converted to the replacement character.
export function limitDiagnosticUtf8(value: string, maxBytes: number): string {
  const text: string = value.replace(/\u0000/g, '');
  if (!Number.isFinite(maxBytes) || maxBytes <= 0) {
    return '';
  }
  let bytes: number = 0;
  let end: number = 0;
  while (end < text.length) {
    const code: number = text.charCodeAt(end);
    let units: number = 1;
    let width: number = code < 0x80 ? 1 : (code < 0x800 ? 2 : 3);
    if (code >= 0xD800 && code <= 0xDBFF && end + 1 < text.length) {
      const next: number = text.charCodeAt(end + 1);
      if (next >= 0xDC00 && next <= 0xDFFF) {
        units = 2;
        width = 4;
      }
    }
    if (bytes + width > maxBytes) {
      break;
    }
    bytes += width;
    end += units;
  }
  return text.slice(0, end);
}

export function diagnosticLine(value: string, maxBytes: number): string {
  return limitDiagnosticUtf8(value.replace(/[\r\n]/g, ' '), maxBytes);
}
