import 'dart:convert';

import 'package:flutter_test/flutter_test.dart';
import 'package:sensecraft_voice/sensecraft_voice.dart';

/// Answers each command from a table, and remembers what was sent.
class _FakeDevice {
  final Map<String, Map<String, dynamic>> replies;
  final List<(String, Duration)> sent = [];

  _FakeDevice(this.replies);

  RouterConnector get connector => RouterConnector.withSender(send);

  Future<Map<String, dynamic>> send(
    String command, {
    Duration timeout = Duration.zero,
  }) async {
    sent.add((command, timeout));
    final reply = replies[command];
    if (reply == null) throw StateError('unexpected command $command');
    return (jsonDecode(jsonEncode(reply)) as Map).cast<String, dynamic>();
  }
}

Map<String, dynamic> network(
  String ssid, {
  String band = '2.4',
  int ch = 6,
  int rssi = -50,
  String sec = 'wpa2',
}) =>
    {'ssid': ssid, 'band': band, 'ch': ch, 'rssi': rssi, 'sec': sec};

Map<String, dynamic> scanPage(int page, int total, List<Map<String, dynamic>> networks) => {
      'ok': true,
      'data': {'total': total, 'page': page, 'per_page': 7, 'age_s': 0, 'networks': networks},
    };

const _joined = <String, dynamic>{
  'ok': true,
  'data': {'mode': 'sta', 'ssid': 'Office', 'ip': '192.168.1.23', 'port': 8089},
};

List<Map<String, dynamic>> _seven(String prefix) =>
    List.generate(7, (i) => network('$prefix$i'));

void main() {
  group('RouterConnector.scanNetworks', () {
    test('reads every page until the list is complete', () async {
      final device = _FakeDevice({
        'AT+WSCAN': scanPage(1, 12, _seven('net')),
        'AT+WSCAN?2': scanPage(2, 12, [for (var i = 7; i < 12; i++) network('net$i')]),
      });
      final networks = await device.connector.scanNetworks();
      expect(networks.map((n) => n.ssid), [for (var i = 0; i < 12; i++) 'net$i']);
      expect(device.sent.map((s) => s.$1), ['AT+WSCAN', 'AT+WSCAN?2']);
      // A scan powers the radio for seconds: the first command waits it out.
      expect(device.sent.first.$2, RouterConnector.scanTimeout);
      expect(RouterConnector.scanTimeout.inSeconds >= 20, isTrue);
    });

    test('the list of the last scan is read again without a scan', () async {
      final device = _FakeDevice({
        'AT+WSCAN?': scanPage(1, 1, [network('ASUS_5G', band: '5', ch: 149, rssi: -37)]),
      });
      final networks = await device.connector.scanNetworks(rescan: false);
      expect(device.sent.map((s) => s.$1), ['AT+WSCAN?']);
      expect(networks.single.band, '5');
      expect(networks.single.channel, 149);
      expect(networks.single.rssiDbm, -37);
    });

    test('a page that comes back empty ends the list', () async {
      final device = _FakeDevice({
        'AT+WSCAN': scanPage(1, 9, _seven('net')),
        'AT+WSCAN?2': scanPage(2, 9, []),
      });
      final networks = await device.connector.scanNetworks();
      expect(networks, hasLength(7));
      expect(device.sent, hasLength(2));
    });

    test('a refusal carries the device reason', () async {
      final device = _FakeDevice({
        'AT+WSCAN': {'ok': false, 'msg': 'WiFi is running, turn it off first'},
      });
      await expectLater(
        device.connector.scanNetworks(),
        throwsA(isA<StateError>().having((e) => e.message, 'message', contains('WiFi is running'))),
      );
    });

    test('a reply without the networks list is a format error', () async {
      final device = _FakeDevice({
        'AT+WSCAN': {
          'ok': true,
          'data': {'total': 0, 'page': 1, 'per_page': 7, 'networks': 'none'},
        },
      });
      await expectLater(
        device.connector.scanNetworks(),
        throwsA(isA<FormatException>()),
      );
    });
  });

  group('WifiNetwork', () {
    test('says whether the device can join and whether it needs a password', () {
      WifiNetwork at(String sec) => WifiNetwork.fromJson(network('x', sec: sec));
      expect(at('open').joinable, isTrue);
      expect(at('open').needsPassword, isFalse);
      expect(at('wpa2').joinable, isTrue);
      expect(at('wpa2').needsPassword, isTrue);
      for (final notJoinable in ['wpa3', 'wpa', 'wep', 'enterprise', 'other']) {
        expect(at(notJoinable).joinable, isFalse, reason: notJoinable);
      }
    });
  });

  group('RouterConnector.join', () {
    test('sends the network and the password and waits out the association', () async {
      final device = _FakeDevice({'AT+WSTA=Office,secret,with,commas': _joined});
      final router = await device.connector.join('Office', password: 'secret,with,commas');
      expect(device.sent.single.$1, 'AT+WSTA=Office,secret,with,commas');
      expect(device.sent.single.$2, RouterConnector.joinTimeout);
      expect(RouterConnector.joinTimeout.inSeconds >= 40, isTrue);
      expect(router.running, isTrue);
      expect(router.ssid, 'Office');
      expect(router.ip, '192.168.1.23');
      expect(router.port, 8089);
    });

    test('an open network is joined with an empty password', () async {
      for (final password in [null, '']) {
        final device = _FakeDevice({
          'AT+WSTA=Cafe,': {
            'ok': true,
            'data': {'mode': 'sta', 'ssid': 'Cafe', 'ip': '10.0.0.2', 'port': 8089},
          },
        });
        final router = await device.connector.join('Cafe', password: password);
        expect(device.sent.single.$1, 'AT+WSTA=Cafe,');
        expect(router.ssid, 'Cafe');
      }
    });

    test('what the device cannot take is refused before anything is sent', () async {
      final device = _FakeDevice({});
      for (final badSsid in ['', 'x' * 33, 'a,b', 'a"b', r'a\b', 'a\tb']) {
        await expectLater(
          device.connector.join(badSsid, password: 'secret123'),
          throwsA(isA<ArgumentError>()),
          reason: badSsid,
        );
      }
      for (final badPassword in ['short', 'x' * 65, 'secret123\n']) {
        await expectLater(
          device.connector.join('Office', password: badPassword),
          throwsA(isA<ArgumentError>()),
          reason: badPassword,
        );
      }
      expect(device.sent, isEmpty);
    });

    test('a name is measured in bytes', () async {
      final device = _FakeDevice({
        'AT+WSTA=办公室,secret123': {
          'ok': true,
          'data': {'mode': 'sta', 'ssid': '办公室', 'ip': '10.0.0.3', 'port': 8089},
        },
      });
      final router = await device.connector.join('办公室', password: 'secret123');
      expect(router.ssid, '办公室'); // 9 bytes
      await expectLater(
        device.connector.join('办' * 11, password: 'secret123'), // 33 bytes
        throwsA(isA<ArgumentError>()),
      );
    });

    test('a failed join names the stage the device stopped at', () async {
      final device = _FakeDevice({
        'AT+WSTA=Office,wrong-password': {
          'ok': false,
          'msg': 'Failed to connect (sta:assoc=2@3,4012 rc=-116 c=1/0/3 m=0)',
        },
      });
      await expectLater(
        device.connector.join('Office', password: 'wrong-password'),
        throwsA(isA<StateError>().having((e) => e.message, 'message', contains('sta:assoc=2'))),
      );
    });
  });

  group('RouterConnector status, rejoin, leave', () {
    test('use the status, on and off forms', () async {
      final device = _FakeDevice({
        'AT+WSTA?': {
          'ok': true,
          'data': {'running': false, 'mode': 'ap', 'ssid': 'Office', 'supp': 'none', 'last_error': ''},
        },
        'AT+WSTA=on': _joined,
        'AT+WSTA=off': {
          'ok': true,
          'data': {'mode': 'ap'},
        },
      });
      final saved = await device.connector.status();
      final again = await device.connector.rejoin();
      await device.connector.leave();
      expect(saved.running, isFalse);
      expect(saved.ssid, 'Office');
      expect(saved.ip, isNull);
      expect(again.running, isTrue);
      expect(device.sent.map((s) => s.$1), ['AT+WSTA?', 'AT+WSTA=on', 'AT+WSTA=off']);
      expect(RouterConnector.joinTimeout, device.sent[1].$2);
    });

    test('a session that runs reports the leased address', () {
      final running = RouterConnection.fromJson({
        'ok': true,
        'data': {'running': true, 'mode': 'sta', 'ssid': 'Office', 'ip': '10.0.0.9', 'port': 8089},
      });
      expect(running.running, isTrue);
      expect(running.ip, '10.0.0.9');
      expect(running.port, 8089);
    });
  });

  group('AtTransport.commandForLog', () {
    test('never shows a network password', () {
      expect(AtTransport.commandForLog('AT+WSTA=Office,secret123'), 'AT+WSTA=Office,…');
      expect(AtTransport.commandForLog('at+wsta=Office,secret123'), 'at+wsta=Office,…');
      expect(AtTransport.commandForLog('AT+WSTA=on'), 'AT+WSTA=on');
      expect(AtTransport.commandForLog('AT+WSTA=off'), 'AT+WSTA=off');
      expect(AtTransport.commandForLog('AT+NAME="Clip 828B"'), 'AT+NAME="Clip 828B"');
    });
  });
}
