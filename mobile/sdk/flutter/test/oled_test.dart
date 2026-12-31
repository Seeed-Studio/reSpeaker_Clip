import 'package:flutter_test/flutter_test.dart';
import 'package:sensecraft_voice/src/at/oled.dart';

void main() {
  test('OLED frame encoding', () {
    expect(Oled.text("Live", 8, priority: true), "AT+TEXTFOR=8:1,Live");
    expect(
        Oled.packets(List.filled(528, 0), null, 8, 0, 182, priority: true)
            .single[5],
        136);
    final base = List.generate(528, (i) => i & 255);
    final frame = List.of(base)..[527] = 42;
    expect(Oled.packets(frame, base, 5, 7, 182).single,
        [137, 79, 18, 7, 128, 5, 81, 86, 118, 130, 15, 2, 1, 42]);
    expect(Oled.packets(base, null, 5, 0, 182).length, 3);
    expect(Oled.packets(List.filled(528, 0), null, 5, 0, 20).single.length, 16);
    expect(Oled.text('Hello\nClip', 3), 'AT+TEXTFOR=3,Hello|Clip');
  });
}
