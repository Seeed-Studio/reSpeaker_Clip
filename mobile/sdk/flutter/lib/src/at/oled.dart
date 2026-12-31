import 'dart:math';

class Oled {
  static String text(String value, int seconds, {bool priority = false}) {
    final lines = value.replaceAll('\n', '|').split('|');
    if (seconds < 1 ||
        seconds > 60 ||
        lines.length > 2 ||
        lines.any((s) =>
            s.trim().isEmpty ||
            s.length > 64 ||
            s.codeUnits.any((v) => v < 32 || v > 126))) {
      throw ArgumentError(
          'Expected 1-2 ASCII lines of 1-64 characters and 1-60 seconds');
    }
    final duration = priority ? '$seconds:1' : '$seconds';
    return 'AT+TEXTFOR=$duration,${lines.join('|')}';
  }

  static List<int> _rle(List<int> p) {
    final out = <int>[];
    int pos = 0, start = 0;
    void flush() {
      if (pos > start) {
        out.add(pos - start - 1);
        out.addAll(p.getRange(start, pos));
        start = pos;
      }
    }

    while (pos < p.length) {
      int end = pos + 1;
      while (end < p.length && end - pos < 128 && p[pos] == p[end]) {
        end++;
      }
      if (end - pos >= 3) {
        flush();
        out.addAll([127 + end - pos, p[pos]]);
        start = pos = end;
      } else {
        pos++;
        if (pos - start == 128) flush();
      }
    }
    flush();
    return out;
  }

  static List<int> _delta(List<int> p, List<int> base) {
    int crc = 0xffffffff;
    for (final b in base) {
      crc ^= b;
      for (int i = 0; i < 8; i++) {
        crc = (crc >>> 1) ^ (crc.isOdd ? 0xedb88320 : 0);
      }
    }
    crc ^= 0xffffffff;
    final out =
        List<int>.generate(4, (i) => (crc >>> (i * 8)) & 255, growable: true);
    int i = 0;
    while (i < p.length) {
      if (p[i] == base[i]) {
        i++;
        continue;
      }
      final start = i;
      int end = ++i;
      while (i < p.length && i - start < 255 && i - end <= 3) {
        if (p[i] != base[i]) end = i + 1;
        i++;
      }
      out.addAll(
          [start & 255, start >> 8, end - start, ...p.getRange(start, end)]);
    }
    return out;
  }

  static List<List<int>> packets(
      List<int> p, List<int>? base, int seconds, int id, int limit,
      {bool priority = false}) {
    if (p.length != 528 ||
        seconds < 1 ||
        seconds > 60 ||
        limit < 20 ||
        p.any((v) => v < 0 || v > 255)) {
      throw ArgumentError(
          'Expected 528 bytes, 1-60 seconds and at least 20 bytes per write');
    }
    int mode = 16;
    var data = p;
    final packed = _rle(p);
    if (packed.length < data.length) {
      mode = 17;
      data = packed;
    }
    if (base != null) {
      final diff = _delta(p, base);
      if (diff.length < data.length) {
        mode = 18;
        data = diff;
      }
    }
    final step = min(limit, 182) - 6;
    final packets = <List<int>>[];
    for (int i = 0; i < data.length; i += step) {
      final end = min(data.length, i + step);
      packets.add([
        137,
        79,
        mode,
        id & 255,
        packets.length | (end == data.length ? 128 : 0),
        seconds | (priority ? 128 : 0),
        ...data.getRange(i, end)
      ]);
    }
    return packets;
  }
}
